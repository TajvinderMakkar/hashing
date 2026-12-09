#include "hashvault/service.h"

#define SECURITY_WIN32
#include "hashvault/win.h"
#include <security.h>
#include <shlobj.h>

#include <algorithm>
#include <set>

#include "hashvault/error.h"
#include "hashvault/export.h"
#include "hashvault/json_views.h"
#include "hashvault/log.h"
#include "hashvault/manifest.h"
#include "hashvault/multi_hasher.h"
#include "hashvault/probe.h"
#include "hashvault/system_info.h"
#include "hashvault/text.h"

namespace hv {
namespace {

int64_t get_id(const json& p, const char* key) {
  if (!p.contains(key) || !p[key].is_number_integer())
    throw Error(ErrorCode::InvalidArgument, std::string("Missing \"") + key + "\".");
  return p[key].get<int64_t>();
}

std::string get_str(const json& p, const char* key, bool required = true) {
  if (!p.contains(key) || p[key].is_null()) {
    if (required) throw Error(ErrorCode::InvalidArgument, std::string("Missing \"") + key + "\".");
    return {};
  }
  if (!p[key].is_string()) throw Error(ErrorCode::InvalidArgument, std::string("\"") + key + "\" must be text.");
  auto s = p[key].get<std::string>();
  if (!is_valid_utf8(s)) throw Error(ErrorCode::InvalidArgument, std::string("\"") + key + "\" is not valid text.");
  return s;
}

int clamp_limit(const json& p, int def, int max) {
  const int v = p.value("limit", def);
  return std::clamp(v, 1, max);
}

// { "hmacKey": { "encoding": "utf8" | "hex", "value": "..." } } -> key bytes (empty if absent)
std::vector<uint8_t> read_hmac_key(const json& p) {
  if (!p.contains("hmacKey") || p["hmacKey"].is_null()) return {};
  const auto& k = p["hmacKey"];
  if (!k.is_object()) throw Error(ErrorCode::InvalidArgument, "Invalid HMAC key.");
  const std::string enc = k.value("encoding", "utf8");
  const std::string v = get_str(k, "value");
  if (v.empty()) return {};
  if (enc == "hex") {
    auto b = from_hex(normalize_hex(v));
    if (!b) throw Error(ErrorCode::InvalidArgument, "The HMAC key is not valid hexadecimal.");
    return *b;
  }
  if (enc != "utf8") throw Error(ErrorCode::InvalidArgument, "Unknown HMAC key encoding.");
  return {v.begin(), v.end()};
}

json algorithms_json() {
  json out = json::array();
  for (const auto& a : all_algorithms()) {
    const char* fam = a.family == AlgoFamily::Cryptographic ? "cryptographic"
                      : a.family == AlgoFamily::Checksum    ? "checksum"
                                                            : "keyed";
    out.push_back({{"key", std::string(a.key)},
                   {"name", std::string(a.name)},
                   {"bits", a.bits},
                   {"family", fam},
                   {"fipsApproved", a.fips_approved},
                   {"legacy", a.legacy},
                   {"keyed", a.keyed}});
  }
  return out;
}

}  // namespace

std::filesystem::path default_data_dir() {
  PWSTR p = nullptr;
  std::filesystem::path out;
  if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &p))) out = std::filesystem::path(p) / L"HashVault";
  ::CoTaskMemFree(p);
  if (out.empty()) out = std::filesystem::temp_directory_path() / L"HashVault";
  return out;
}

std::string windows_user_display_name() {
  wchar_t buf[512];
  ULONG n = 512;
  if (::GetUserNameExW(NameDisplay, buf, &n) && n > 0) return wide_to_utf8(std::wstring_view(buf, n));
  DWORD m = 512;
  if (::GetUserNameW(buf, &m) && m > 1) return wide_to_utf8(std::wstring_view(buf, m - 1));
  return "Unknown user";
}

Service::Service(const ServiceConfig& cfg, RpcServer& rpc) : cfg_(cfg), rpc_(rpc), started_ms_(now_ms()) {
  store_ = std::make_unique<Store>(cfg_.data_dir / L"hashvault.db");
  const int interrupted = store_->mark_interrupted_jobs();
  if (interrupted > 0) log::warn("jobs.interrupted_at_startup", {{"count", interrupted}});
  jobs_ = std::make_unique<JobManager>(*store_, [this](const std::string& m, const json& p) { rpc_.notify(m, p); });
  store_->audit(actor(), "engine.started", {{"version", cfg_.version}});
  register_methods();
}

Service::~Service() {
  jobs_.reset();   // cancels and joins running jobs
  store_.reset();  // flushes pending writes
}

std::string Service::actor() {
  try {
    auto s = store_->settings();
    if (s.contains("examinerName") && s["examinerName"].is_string() && !s["examinerName"].get<std::string>().empty())
      return s["examinerName"].get<std::string>();
  } catch (const std::exception&) {
  }
  return windows_user_display_name();
}

json Service::engine_info() {
  const auto& c = cpu_info();
  json libs = json::array();
  for (const auto& [n, v] : crypto_library_versions()) libs.push_back({{"name", n}, {"version", v}});
  return {{"name", "HashVault Engine"},
          {"version", cfg_.version},
          {"protocolVersion", RpcServer::kProtocolVersion},
          {"pid", static_cast<int64_t>(::GetCurrentProcessId())},
          {"cpu", {{"brand", c.brand}, {"threads", c.logical_threads}, {"simd", simd_level_name()}, {"shaNi", c.sha_ni}}},
          {"device", cpu_device_label()},
          {"gpu", {{"available", false}, {"included", false},
                   {"reason", "GPU acceleration is not included in this build."}}},
          {"libraries", libs},
          {"dataDir", path_to_utf8(cfg_.data_dir)},
          {"logFile", path_to_utf8(log::current_log_file())},
          {"network", "none"},
          {"windowsUser", windows_user_display_name()}};
}

void Service::register_methods() {
  auto& r = rpc_;

  // ---- engine ----
  r.on("engine.info", [this](const json&) { return engine_info(); });
  r.on("engine.health", [this](const json&) {
    const auto active = jobs_->active_jobs();
    bool busy = false;
    for (const auto& j : active)
      if (j.value("state", "") == "running") busy = true;
    return json{{"state", busy ? "busy" : "ready"},
                {"cpuPercent", process_cpu_percent()},
                {"queue", jobs_->queue_length()},
                {"activeJobs", active},
                {"uptimeSeconds", (now_ms() - started_ms_) / 1000}};
  });
  r.on("engine.shutdown", [this](const json&) {
    rpc_.shutdown();
    return json{{"ok", true}};
  });
  r.on("algorithms.list", [](const json&) { return algorithms_json(); });

  // ---- quick operations ----
  r.on("hash.text", [](const json& p) {
    const std::string text = get_str(p, "text", false);
    std::vector<Algo> algos;
    for (const auto& a : p.value("algorithms", json::array({"sha256"}))) {
      auto al = a.is_string() ? parse_algo(a.get<std::string>()) : std::nullopt;
      if (!al) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm.");
      algos.push_back(*al);
    }
    HashRequest req{algos, read_hmac_key(p), 0};
    MultiHasher mh(req);
    mh.update({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
    json d = json::object();
    for (const auto& [a, hex] : mh.finish()) d[std::string(algo_info(a).key)] = hex;
    return json{{"bytes", text.size()}, {"encoding", "utf-8"}, {"digests", d}};
  });
  r.on("fs.probe", [](const json& p) {
    if (!p.contains("paths") || !p["paths"].is_array()) throw Error(ErrorCode::InvalidArgument, "Missing \"paths\".");
    if (p["paths"].size() > 10000) throw Error(ErrorCode::InvalidArgument, "Too many paths in one request.");
    json out = json::array();
    for (const auto& v : p["paths"]) {
      if (!v.is_string()) throw Error(ErrorCode::InvalidArgument, "Paths must be text.");
      out.push_back(probe_path(path_from_utf8(v.get<std::string>())));
    }
    return out;
  });
  r.on("manifest.inspect", [](const json& p) {
    std::optional<Algo> a;
    if (p.contains("algorithm") && p["algorithm"].is_string()) a = parse_algo(p["algorithm"].get<std::string>());
    const auto path = path_from_utf8(get_str(p, "path"));
    Manifest m = load_manifest(path, a);
    std::set<std::string> algos;
    for (const auto& e : m.entries)
      for (const auto& [al, h] : e.expected) algos.insert(std::string(algo_info(al).key));
    json preview = json::array();
    for (size_t i = 0; i < m.entries.size() && i < 20; ++i) preview.push_back(m.entries[i].path);
    return json{{"format", m.format}, {"entries", m.entries.size()}, {"algorithms", algos},
                {"warnings", m.warnings}, {"preview", preview}, {"baseDir", path_to_utf8(path.parent_path())}};
  });

  // ---- jobs ----
  r.on("job.start", [this](const json& p) {
    const std::string kind = get_str(p, "kind");
    const json params = p.value("params", json::object());
    std::optional<int64_t> case_id;
    if (p.contains("caseId") && p["caseId"].is_number_integer()) case_id = p["caseId"].get<int64_t>();
    return job_to_json(jobs_->submit(kind, params, read_hmac_key(p), case_id, actor()));
  });
  r.on("job.validate", [](const json& p) {
    JobManager::validate(get_str(p, "kind"), p.value("params", json::object()), p.contains("hmacKey"));
    return json{{"ok", true}};
  });
  r.on("job.pause", [this](const json& p) { return json{{"ok", jobs_->pause(get_id(p, "jobId"))}}; });
  r.on("job.resume", [this](const json& p) { return json{{"ok", jobs_->resume(get_id(p, "jobId"))}}; });
  r.on("job.cancel", [this](const json& p) {
    const bool ok = jobs_->cancel(get_id(p, "jobId"));
    return json{{"ok", ok}};
  });
  r.on("job.resumeInterrupted", [this](const json& p) {
    return job_to_json(jobs_->resume_interrupted(get_id(p, "jobId"), read_hmac_key(p), actor()));
  });
  r.on("job.list", [this](const json& p) {
    std::optional<int64_t> case_id;
    if (p.contains("caseId") && p["caseId"].is_number_integer()) case_id = p["caseId"].get<int64_t>();
    const std::string state = get_str(p, "state", false);
    json out = json::array();
    for (const auto& j : store_->jobs(clamp_limit(p, 50, 500), std::max(0, p.value("offset", 0)), state, case_id)) {
      json v = job_to_json(j);
      if (auto l = jobs_->live(j.id); !l.is_null()) v["live"] = l;
      out.push_back(std::move(v));
    }
    return json{{"jobs", out}, {"total", store_->count_jobs(state, case_id)}};
  });
  r.on("job.get", [this](const json& p) {
    std::optional<JobRow> j;
    if (p.contains("displayId")) j = store_->job_by_display_id(get_str(p, "displayId"));
    else j = store_->job(get_id(p, "jobId"));
    if (!j) throw Error(ErrorCode::NotFound, "Job not found.");
    json v = job_to_json(*j);
    v["live"] = jobs_->live(j->id);
    return v;
  });
  r.on("job.results", [this](const json& p) {
    const auto page = store_->items(get_id(p, "jobId"), std::max<int64_t>(0, p.value("offset", int64_t{0})),
                                    clamp_limit(p, 200, 5000), get_str(p, "status", false));
    json items = json::array();
    for (const auto& it : page.items) items.push_back(item_to_json(it));
    return json{{"items", items}, {"total", page.total}};
  });
  r.on("job.item", [this](const json& p) {
    auto it = store_->item(get_id(p, "itemId"));
    if (!it) throw Error(ErrorCode::NotFound, "Result not found.");
    return item_to_json(*it);
  });
  r.on("job.delete", [this](const json& p) {
    const int64_t id = get_id(p, "jobId");
    auto j = store_->job(id);
    store_->delete_job(id);
    store_->audit(actor(), "job.deleted", {{"job", j ? j->display_id : std::to_string(id)}});
    return json{{"ok", true}};
  });
  r.on("results.acknowledge", [this](const json& p) {
    const int64_t id = get_id(p, "itemId");
    const std::string by = actor();
    const bool ok = store_->acknowledge(id, by);
    if (ok) {
      auto it = store_->item(id);
      store_->audit(by, "result.acknowledged", {{"itemId", id}, {"path", it ? it->path : ""}, {"status", it ? it->status : ""}});
    }
    return json{{"ok", ok}, {"by", by}};
  });
  r.on("results.findByDigest", [this](const json& p) {
    json out = json::array();
    for (const auto& it : store_->find_by_digest(normalize_hex(get_str(p, "value")), clamp_limit(p, 50, 500)))
      out.push_back(item_to_json(it));
    return out;
  });

  // ---- export ----
  r.on("export.write", [this](const json& p) {
    ExportRequest req;
    req.job_id = get_id(p, "jobId");
    req.format = get_str(p, "format");
    req.output = path_from_utf8(get_str(p, "path"));
    if (p.contains("algorithm") && p["algorithm"].is_string()) {
      req.algorithm = parse_algo(p["algorithm"].get<std::string>());
      if (!req.algorithm) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm.");
    }
    json res = export_job(*store_, req, cfg_.version);
    auto j = store_->job(req.job_id);
    store_->audit(actor(), "results.exported",
                  {{"job", j ? j->display_id : ""}, {"format", req.format}, {"path", res["path"]}, {"items", res["items"]}});
    return res;
  });

  // ---- dashboard / settings / cache ----
  r.on("db.stats", [this](const json& p) {
    json s = store_->stats(p.value("sinceUtc", int64_t{0}));
    s["queue"] = jobs_->queue_length();
    return s;
  });
  r.on("settings.get", [this](const json&) { return store_->settings(); });
  r.on("settings.set", [this](const json& p) {
    const std::string key = get_str(p, "key");
    if (key.empty() || key.size() > 100) throw Error(ErrorCode::InvalidArgument, "Invalid setting name.");
    if (!p.contains("value")) throw Error(ErrorCode::InvalidArgument, "Missing \"value\".");
    store_->set_setting(key, p["value"]);
    if (key == "examinerName") store_->audit(actor(), "settings.examinerName", {{"value", p["value"]}});
    return json{{"ok", true}};
  });
  r.on("cache.clear", [this](const json&) {
    const int64_t n = store_->clear_cache();
    store_->audit(actor(), "cache.cleared", {{"entries", n}});
    return json{{"removed", n}};
  });

  // ---- cases ----
  r.on("cases.list", [this](const json& p) { return store_->list_cases(p.value("includeArchived", false)); });
  r.on("cases.create", [this](const json& p) {
    const std::string code = get_str(p, "code"), title = get_str(p, "title");
    if (code.empty() || code.size() > 64) throw Error(ErrorCode::InvalidArgument, "The case code must be 1–64 characters.");
    if (title.empty() || title.size() > 200) throw Error(ErrorCode::InvalidArgument, "The case title must be 1–200 characters.");
    const int64_t id = store_->create_case(code, title);
    store_->audit(actor(), "case.created", {{"caseId", id}, {"code", code}, {"title", title}});
    return json{{"id", id}};
  });
  r.on("cases.update", [this](const json& p) {
    const int64_t id = get_id(p, "caseId");
    const std::string title = get_str(p, "title");
    const bool archived = p.value("archived", false);
    store_->update_case(id, title, archived);
    store_->audit(actor(), "case.updated", {{"caseId", id}, {"title", title}, {"archived", archived}});
    return json{{"ok", true}};
  });

  // ---- audit ----
  r.on("audit.list", [this](const json& p) {
    return store_->audit_page(std::max<int64_t>(0, p.value("offset", int64_t{0})), clamp_limit(p, 100, 1000));
  });
  r.on("audit.verify", [this](const json&) { return store_->verify_audit_chain(); });

  // ---- hash libraries ----
  r.on("libraries.list", [this](const json&) { return store_->list_hash_sets(); });
  r.on("libraries.delete", [this](const json& p) {
    const int64_t id = get_id(p, "libraryId");
    std::string name;
    for (const auto& l : store_->list_hash_sets())
      if (l["id"] == id) name = l["name"].get<std::string>();
    store_->delete_hash_set(id);
    store_->audit(actor(), "library.deleted", {{"libraryId", id}, {"library", name}});
    return json{{"ok", true}};
  });
  r.on("libraries.lookup", [this](const json& p) {
    const std::string hex = normalize_hex(get_str(p, "value"));
    const auto raw = from_hex(hex);
    if (!raw || raw->empty()) throw Error(ErrorCode::InvalidArgument, "The hash must be hexadecimal (0-9, a-f).");
    json out = json::array();
    for (Algo a : algos_for_hex_length(hex.size())) {
      const auto& info = algo_info(a);
      if (info.family != AlgoFamily::Cryptographic || info.keyed) continue;
      for (const auto& h : store_->known_lookup(a, *raw))
        out.push_back({{"libraryId", h.set_id}, {"libraryName", h.set_name}, {"classification", h.classification},
                       {"algorithm", std::string(info.key)}, {"fileName", h.name}});
    }
    return out;
  });
}

}  // namespace hv
