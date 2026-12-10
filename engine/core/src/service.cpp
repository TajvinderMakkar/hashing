#include "hashvault/service.h"

#define SECURITY_WIN32
#include "hashvault/win.h"
#include <security.h>
#include <shlobj.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <set>

#include "hashvault/compute.h"
#include "hashvault/error.h"
#include "hashvault/export.h"
#include "hashvault/image_analysis.h"
#include "hashvault/json_views.h"
#include "hashvault/similarity.h"
#include "hashvault/log.h"
#include "hashvault/manifest.h"
#include "hashvault/multi_hasher.h"
#include "hashvault/probe.h"
#include "hashvault/system_info.h"
#include "hashvault/text.h"
#include "hashvault/video_analysis.h"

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
                      : a.family == AlgoFamily::Fuzzy       ? "fuzzy"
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

// ---- similarity helpers ----
ImageScope read_scope(const json& p) {
  ImageScope s;
  if (!p.contains("scope") || p["scope"].is_null()) return s;
  const auto& o = p["scope"];
  if (!o.is_object()) throw Error(ErrorCode::InvalidArgument, "\"scope\" must be an object.");
  if (o.contains("jobId") && o["jobId"].is_number_integer()) s.job_id = o["jobId"].get<int64_t>();
  if (o.contains("caseId") && o["caseId"].is_number_integer()) s.case_id = o["caseId"].get<int64_t>();
  return s;
}

std::string read_similarity_algorithm(const json& p) {
  const std::string a = p.value("algorithm", std::string("phash"));
  if (a != "pixel" && !parse_perceptual(a))
    throw Error(ErrorCode::InvalidArgument, "Unknown similarity algorithm \"" + a + "\" (use pixel, ahash, dhash, phash, whash or pdq).");
  return a;
}

int read_max_distance(const json& p, const std::string& algo) {
  if (algo == "pixel") return 0;
  const auto a = *parse_perceptual(algo);
  if (!p.contains("maxDistance") || p["maxDistance"].is_null()) return default_threshold(a);
  if (!p["maxDistance"].is_number_integer()) throw Error(ErrorCode::InvalidArgument, "\"maxDistance\" must be a whole number.");
  const int d = p["maxDistance"].get<int>();
  if (d < 0 || d > perceptual_bits(a)) throw Error(ErrorCode::InvalidArgument, "\"maxDistance\" is out of range for " + algo + ".");
  return d;
}

int record_distance(const ImageRecord& a, const ImageRecord& b, const std::string& algo) {
  if (algo == "pixel") return 0;
  const auto al = *parse_perceptual(algo);
  uint64_t x[4], y[4];
  if (!perceptual_words(a, al, 0, x) || !perceptual_words(b, al, 0, y)) return -1;
  int d = 0;
  for (int w = 0; w < perceptual_bits(al) / 64; ++w) d += std::popcount(x[w] ^ y[w]);
  return d;
}

json member_json(const ImageRecord& r, int distance) {
  return {{"itemId", r.item_id},
          {"jobId", r.job_id},
          {"path", r.path},
          {"format", r.format},
          {"width", r.width},
          {"height", r.height},
          {"thumbnail", (r.thumb && r.pixel) ? json(to_hex(*r.pixel)) : json(nullptr)},
          {"distance", distance}};
}

// ---- video helpers ----
int read_video_distance(const json& p) {
  if (!p.contains("maxDistance") || p["maxDistance"].is_null()) return kVideoDefaultMaxDistance;
  if (!p["maxDistance"].is_number_integer()) throw Error(ErrorCode::InvalidArgument, "\"maxDistance\" must be a whole number.");
  const int d = p["maxDistance"].get<int>();
  if (d < 0 || d > 32) throw Error(ErrorCode::InvalidArgument, "\"maxDistance\" must be between 0 and 32.");
  return d;
}

json video_member_json(const VideoRecord& r) {
  return {{"itemId", r.item_id},
          {"jobId", r.job_id},
          {"path", r.path},
          {"container", r.container},
          {"codec", r.codec},
          {"width", r.width},
          {"height", r.height},
          {"durationMs", r.duration_ms},
          {"fps", std::round(r.fps * 1000) / 1000},
          {"seconds", r.fingerprint.size()},
          {"usableSeconds", usable_seconds(r.fingerprint)},
          {"mode", r.mode},
          {"framesSampled", r.frame_count},
          {"thumbnail", r.thumb ? json(to_hex(*r.thumb)) : json(nullptr)}};
}

json alignment_json(const Alignment& a) {
  return {{"offsetSec", a.offset},
          {"matchedSeconds", a.matched},
          {"comparedSeconds", a.compared},
          {"meanDistance", std::round(a.mean_distance * 100) / 100}};
}

}  // namespace

std::shared_ptr<const std::vector<ImageRecord>> Service::image_records(const ImageScope& scope) {
  // Version first, then flush: rows counted in `version` are committed and visible below.
  const int64_t version = store_->image_version();
  store_->flush();
  std::lock_guard lk(image_cache_m_);
  auto same = [&](const ImageCacheEntry& e) { return e.scope.job_id == scope.job_id && e.scope.case_id == scope.case_id; };
  for (size_t i = 0; i < image_cache_.size(); ++i)
    if (same(image_cache_[i]) && image_cache_[i].version == version) {
      auto hit = image_cache_[i];
      image_cache_.erase(image_cache_.begin() + static_cast<std::ptrdiff_t>(i));
      image_cache_.insert(image_cache_.begin(), hit);
      return hit.recs;
    }
  auto recs = std::make_shared<const std::vector<ImageRecord>>(store_->image_records(scope));
  std::erase_if(image_cache_, same);
  image_cache_.insert(image_cache_.begin(), ImageCacheEntry{scope, version, recs});
  if (image_cache_.size() > 4) image_cache_.resize(4);
  return recs;
}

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
  jobs_ = std::make_unique<JobManager>(*store_, [this](const std::string& m, const json& p) { rpc_.notify(m, p); },
                                       cfg_.data_dir / L"thumbs");
  store_->audit(actor(), "engine.started", {{"version", cfg_.version}});
  apply_compute_settings();
  register_methods();
}

// Settings: computeMode ("auto" | "cpu"); computeCalibration { "<device name>": thresholds }
// written by the GPU self-test.
void Service::apply_compute_settings() {
  auto& router = compute::Router::global();
  json s;
  try {
    s = store_->settings();
  } catch (const std::exception&) {
    return;
  }
  router.set_mode(s.value("computeMode", "auto") == "cpu" ? compute::Mode::Cpu : compute::Mode::Auto);
  const json cal = s.value("computeCalibration", json::object());
  const std::string dev = router.device_label();
  if (router.gpu_active() && cal.is_object() && cal.contains(dev) && cal[dev].is_object()) {
    const json& c = cal[dev];
    auto t = router.thresholds();
    if (c.contains("pairsMinComparisons") && c["pairsMinComparisons"].is_number())
      t.pairs_min_comparisons = c["pairsMinComparisons"].get<double>();
    if (c.contains("pairsGpuSpeedup") && c["pairsGpuSpeedup"].is_number()) t.pairs_gpu_speedup = c["pairsGpuSpeedup"].get<double>();
    if (c.contains("tilesMinBatch"))
      t.tiles_min_batch = c["tilesMinBatch"].is_number_unsigned() ? c["tilesMinBatch"].get<size_t>() : SIZE_MAX;
    router.set_thresholds(t);
    log::info("compute.calibration_applied", {{"device", dev}});
  }
}

json Service::compute_status() {
  json s = compute::Router::global().status();
  json dec = json::array();
  for (const auto& d : hw_decoders_in_use()) dec.push_back(d);
  s["videoDecoders"] = dec;
  s["nvdecBuiltIn"] = nvdec_built_in();
  return s;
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
  for (const auto& [n, v] : ffmpeg_versions()) libs.push_back({{"name", n}, {"version", v}});
  const json cs = compute::Router::global().status();
  json gpu = {{"available", cs["active"]}, {"included", cs["included"]}, {"reason", cs["reason"]}};
  if (cs["active"].get<bool>()) gpu["name"] = cs["device"];
  std::string decoders;
  for (const auto& d : hw_decoders_in_use()) decoders += (decoders.empty() ? "" : ", ") + d;
  return {{"name", "HashVault Engine"},
          {"version", cfg_.version},
          {"protocolVersion", RpcServer::kProtocolVersion},
          {"pid", static_cast<int64_t>(::GetCurrentProcessId())},
          {"cpu", {{"brand", c.brand}, {"threads", c.logical_threads}, {"simd", simd_level_name()}, {"shaNi", c.sha_ni}}},
          {"device", cpu_device_label()},
          {"gpu", gpu},
          {"libraries", libs},
          {"videoHardwareDecode", decoders.empty() ? "none" : decoders},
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

  // ---- compute (CPU / GPU) ----
  r.on("compute.status", [this](const json&) { return compute_status(); });
  r.on("compute.setMode", [this](const json& p) {
    const std::string m = p.value("mode", "");
    if (m != "auto" && m != "cpu") throw Error(ErrorCode::InvalidArgument, "mode must be \"auto\" or \"cpu\".");
    compute::Router::global().set_mode(m == "cpu" ? compute::Mode::Cpu : compute::Mode::Auto);
    store_->set_setting("computeMode", m);
    store_->audit(actor(), "settings.computeMode", {{"value", m}});
    apply_compute_settings();
    json s = compute_status();
    rpc_.notify("compute.changed", s);
    return s;
  });
  r.on("compute.selectDevice", [this](const json& p) {
    const int index = p.value("index", -1);
    std::string why;
    const bool ok = compute::Router::global().select_device(index, &why);
    json s = compute_status();
    rpc_.notify("compute.changed", s);
    return json{{"ok", ok}, {"reason", why}, {"status", s}};
  });
  r.on("compute.selftest", [this](const json&) {
    auto& router = compute::Router::global();
    json rep = router.selftest([this](const std::string& step) { rpc_.notify("compute.selftestProgress", {{"step", step}}); });
    rep["status"] = compute_status();  // same shape as compute.status (with video decoders)
    rep["engineVersion"] = cfg_.version;
    rep["cpu"] = cpu_info().brand;
    rep["windows"] = windows_version();
    rep["createdUtc"] = iso_utc(now_ms());
    // Calibration is stored per device and applied at every start.
    if (rep.value("gpuTested", false) && rep.value("passed", false) && rep.contains("calibration")) {
      json all = store_->settings().value("computeCalibration", json::object());
      if (!all.is_object()) all = json::object();
      json c = rep["calibration"];
      const std::string dev = c["device"].get<std::string>();
      c.erase("device");
      all[dev] = c;
      store_->set_setting("computeCalibration", all);
    }
    const auto dir = cfg_.data_dir / L"reports";
    std::filesystem::create_directories(dir);
    std::string stamp = rep["createdUtc"].get<std::string>();
    std::replace(stamp.begin(), stamp.end(), ':', '-');
    const auto file = dir / path_from_utf8("gpu-selftest-" + stamp + ".json");
    {
      AtomicFileWriter w(file);
      w.write(rep.dump(2));
      w.commit();
    }
    rep["reportFile"] = path_to_utf8(file);
    store_->audit(actor(), "compute.selftest", {{"passed", rep["passed"]}, {"gpuTested", rep["gpuTested"]}, {"file", rep["reportFile"]}});
    rpc_.notify("compute.changed", compute_status());
    return rep;
  });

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
    for (const auto& [a, hex] : mh.finish()) d[std::string(algo_info(a).key)] = display_digest(a, hex);
    return json{{"bytes", text.size()}, {"encoding", "utf-8"}, {"digests", d}};
  });
  r.on("fs.probe", [](const json& p) {
    if (!p.contains("paths") || !p["paths"].is_array()) throw Error(ErrorCode::InvalidArgument, "Missing \"paths\".");
    if (p["paths"].size() > 10000) throw Error(ErrorCode::InvalidArgument, "Too many paths in one request.");
    json out = json::array();
    for (const auto& v : p["paths"]) {
      if (!v.is_string()) throw Error(ErrorCode::InvalidArgument, "Paths must be text.");
      const auto path = path_from_utf8(v.get<std::string>());
      json r = probe_path(path);
      // Videos: container and codecs from the header, e.g. "MP4 Video (H.264 + AAC)".
      if (r.value("category", "") == "video" || (r.value("exists", false) && !r.value("isDir", false) &&
                                                 is_video_extension(path) && r.value("category", "") != "image")) {
        try {
          const VideoProbe vp = probe_video_file(path);
          r["category"] = vp.video_stream >= 0 ? "video" : "audio";
          r["label"] = describe_video(vp, path);
          json media = {{"durationMs", vp.duration_ms}};
          if (vp.video_stream >= 0) {
            const auto& s = vp.streams[static_cast<size_t>(vp.video_stream)];
            media["width"] = s.width;
            media["height"] = s.height;
            media["codec"] = s.codec;
            media["fps"] = std::round(s.fps * 1000) / 1000;
          }
          r["media"] = media;
        } catch (const Error&) {
          // Not readable as media: keep the signature-based label.
        }
      }
      out.push_back(std::move(r));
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
    // A TLSH digest may be pasted in its display form ("T1" + hex); the database keeps the hex alone.
    std::string value = normalize_hex(get_str(p, "value"));
    if (value.size() == 72 && value.rfind("t1", 0) == 0) value.erase(0, 2);
    for (const auto& it : store_->find_by_digest(value, clamp_limit(p, 50, 500)))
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

  // ---- image similarity ----
  // Duplicate groups: identical pixels ("pixel") or perceptual hashes within maxDistance,
  // connected transitively (single linkage). Paged by group, largest first.
  r.on("similarity.groups", [this](const json& p) {
    const ImageScope scope = read_scope(p);
    const std::string algo = read_similarity_algorithm(p);
    const int maxd = read_max_distance(p, algo);
    const int min_q = std::clamp(p.value("minPdqQuality", 50), 0, 100);
    const auto recs = image_records(scope);
    const auto g = group_images(*recs, algo, maxd, min_q, nullptr);
    const size_t offset = static_cast<size_t>(std::max(0, p.value("offset", 0)));
    const size_t limit = static_cast<size_t>(clamp_limit(p, 50, 500));
    constexpr size_t kMaxMembers = 200;
    size_t files = 0;
    for (const auto& grp : g.groups) files += grp.size();
    json groups = json::array();
    for (size_t gi = offset; gi < g.groups.size() && groups.size() < limit; ++gi) {
      const auto& m = g.groups[gi];
      const ImageRecord& rep = (*recs)[m[0]];
      json members = json::array();
      int worst = 0;
      for (size_t k = 0; k < m.size(); ++k) {
        const int d = record_distance(rep, (*recs)[m[k]], algo);
        worst = std::max(worst, d);
        if (k < kMaxMembers) members.push_back(member_json((*recs)[m[k]], d));
      }
      groups.push_back({{"index", gi}, {"size", m.size()}, {"maxDistance", worst}, {"truncated", m.size() > kMaxMembers}, {"members", members}});
    }
    return json{{"algorithm", algo},          {"maxDistance", maxd},           {"images", recs->size()},
                {"considered", g.considered}, {"totalGroups", g.groups.size()}, {"totalFiles", files},
                {"groups", groups}};
  });

  // Images similar to one query image: an analysed result (itemId), a file (path) or a hash value.
  r.on("similarity.query", [this](const json& p) {
    const ImageScope scope = read_scope(p);
    const std::string algo = read_similarity_algorithm(p);
    const int maxd = read_max_distance(p, algo);
    const int min_q = std::clamp(p.value("minPdqQuality", 50), 0, 100);
    const size_t limit = static_cast<size_t>(clamp_limit(p, 100, 1000));
    ImageRecord q;
    json qj = json::object();
    if (p.contains("itemId")) {
      auto r = store_->image_record(get_id(p, "itemId"));
      if (!r) throw Error(ErrorCode::NotFound, "This result has no image hashes.");
      q = *r;
      qj = member_json(q, 0);
    } else if (p.contains("path")) {
      const auto path = path_from_utf8(get_str(p, "path"));
      auto an = analyze_image_file(path, ImageOptions{true, true, true, true}, nullptr, cfg_.data_dir / L"thumbs");
      q = an.record;
      q.item_id = -1;
      qj = {{"path", path_to_utf8(path)}, {"image", an.detail}};
    } else if (p.contains("hash")) {
      const std::string hex = normalize_hex(get_str(p, "hash"));
      q.item_id = -1;
      if (algo == "pixel" || algo == "pdq") {
        const auto b = from_hex(hex);
        if (!b || b->size() != 32) throw Error(ErrorCode::InvalidArgument, "A " + algo + " hash has 64 hex digits.");
        Hash256 h;
        std::copy(b->begin(), b->end(), h.begin());
        if (algo == "pixel") {
          q.pixel = h;
        } else {
          q.perceptual = PerceptualHashes{};
          q.perceptual->pdq = h;
          q.perceptual->pdq_quality = 100;
        }
      } else {
        const auto v = parse_hex64(hex);
        if (!v) throw Error(ErrorCode::InvalidArgument, "A " + algo + " hash has 16 hex digits.");
        q.perceptual = PerceptualHashes{};
        auto& ph = *q.perceptual;
        (algo == "ahash" ? ph.ahash : algo == "dhash" ? ph.dhash : algo == "phash" ? ph.phash : ph.whash) = *v;
      }
      qj = {{"hash", hex}};
    } else {
      throw Error(ErrorCode::InvalidArgument, "Give \"itemId\", \"path\" or \"hash\".");
    }
    const auto recs = image_records(scope);
    json hits = json::array();
    size_t searched = 0, found = 0;
    bool used_index = false;
    if (algo == "pixel") {
      if (!q.pixel) throw Error(ErrorCode::InvalidArgument, "The query image has no pixel hash.");
      for (const auto& r : *recs) {
        if (!r.pixel) continue;
        ++searched;
        if (*r.pixel == *q.pixel && r.item_id != q.item_id && found++ < limit) hits.push_back(member_json(r, 0));
      }
    } else {
      const auto al = *parse_perceptual(algo);
      const int words = perceptual_bits(al) / 64;
      uint64_t qw[4];
      if (!perceptual_words(q, al, 0, qw)) throw Error(ErrorCode::InvalidArgument, "The query image has no " + algo + " hash.");
      std::vector<uint64_t> data;
      std::vector<size_t> map;
      uint64_t w[4];
      for (size_t i = 0; i < recs->size(); ++i)
        if (perceptual_words((*recs)[i], al, min_q, w)) {
          data.insert(data.end(), w, w + words);
          map.push_back(i);
        }
      searched = map.size();
      HammingIndex idx(words, std::move(data));
      used_index = idx.uses_index(maxd);
      for (const auto& h : idx.query(qw, maxd)) {
        const auto& r = (*recs)[map[h.index]];
        if (r.item_id == q.item_id) continue;
        if (found++ < limit) hits.push_back(member_json(r, h.distance));
      }
    }
    return json{{"algorithm", algo}, {"maxDistance", maxd}, {"query", qj},       {"searched", searched},
                {"found", found},    {"usedIndex", used_index}, {"truncated", found > limit}, {"hits", hits}};
  });

  // ---- video ----
  // Sampled frames of one analysed video, paged.
  r.on("video.frames", [this](const json& p) {
    store_->flush();
    const auto rec = store_->video_record(get_id(p, "itemId"), true);
    if (!rec) throw Error(ErrorCode::NotFound, "This result has no video analysis.");
    const size_t offset = static_cast<size_t>(std::max<int64_t>(0, p.value("offset", int64_t{0})));
    const size_t limit = static_cast<size_t>(clamp_limit(p, 100, 1000));
    json frames = json::array();
    for (size_t i = offset; i < rec->frames.size() && frames.size() < limit; ++i) frames.push_back(frame_json(rec->frames[i]));
    return json{{"video", video_member_json(*rec)}, {"intervalMs", rec->interval_ms}, {"total", rec->frames.size()},
                {"offset", offset}, {"frames", frames}};
  });

  // Duplicate groups: videos whose per-second fingerprints line up (any offset) on at least
  // half of the shorter video, connected transitively. Paged by group, largest first.
  r.on("video.groups", [this](const json& p) {
    const ImageScope scope = read_scope(p);
    const int maxd = read_video_distance(p);
    store_->flush();
    const auto recs = store_->video_records(scope);
    const auto g = group_videos(recs, maxd, nullptr);
    const size_t offset = static_cast<size_t>(std::max(0, p.value("offset", 0)));
    const size_t limit = static_cast<size_t>(clamp_limit(p, 50, 500));
    constexpr size_t kMaxMembers = 200;
    size_t files = 0;
    for (const auto& grp : g.groups) files += grp.size();
    json groups = json::array();
    for (size_t gi = offset; gi < g.groups.size() && groups.size() < limit; ++gi) {
      const auto& m = g.groups[gi];
      const VideoRecord& rep = recs[m[0]];
      json members = json::array();
      for (size_t k = 0; k < m.size() && k < kMaxMembers; ++k) {
        json mj = video_member_json(recs[m[k]]);
        if (k > 0) {
          // Position against the first member (linked members may only match through others).
          const auto al = align_fingerprints(rep.fingerprint, recs[m[k]].fingerprint, maxd);
          mj["alignment"] = al ? alignment_json(*al) : json(nullptr);
        }
        members.push_back(std::move(mj));
      }
      groups.push_back({{"index", gi}, {"size", m.size()}, {"truncated", m.size() > kMaxMembers}, {"members", members}});
    }
    return json{{"maxDistance", maxd},           {"videos", recs.size()},     {"considered", g.considered},
                {"totalGroups", g.groups.size()}, {"totalFiles", files},      {"groups", groups}};
  });

  // Where does a picture or a clip appear? An image (path, or a 16-digit pHash) is compared
  // with every sampled frame and fingerprint second; a video is aligned second by second.
  r.on("video.locate", [this](const json& p) {
    const ImageScope scope = read_scope(p);
    const int maxd = read_video_distance(p);
    const size_t limit = static_cast<size_t>(clamp_limit(p, 50, 500));
    std::optional<uint64_t> qhash;
    std::vector<FingerprintEntry> clip;
    json query = json::object();
    if (p.contains("path")) {
      const auto path = path_from_utf8(get_str(p, "path"));
      if (looks_like_image(path)) {
        const DecodedImage img = decode_image_file(path, nullptr);
        qhash = perceptual_hashes(img).phash;
        query = {{"kind", "image"}, {"path", path_to_utf8(path)}, {"phash", hex64(*qhash)}};
      } else {
        VideoOptions vo;
        vo.streams = vo.frames = vo.thumbnail = false;
        vo.fingerprint = true;
        const auto va = analyze_video_file(path, vo, nullptr, {});
        clip = va.fingerprint;
        if (usable_seconds(clip) == 0)
          throw Error(ErrorCode::InvalidArgument, "The clip has no usable second (it is blank or too short).");
        query = {{"kind", "video"}, {"path", path_to_utf8(path)}, {"seconds", clip.size()}, {"usableSeconds", usable_seconds(clip)}};
      }
    } else if (p.contains("hash")) {
      qhash = parse_hex64(normalize_hex(get_str(p, "hash")));
      if (!qhash) throw Error(ErrorCode::InvalidArgument, "A pHash has 16 hex digits.");
      query = {{"kind", "image"}, {"phash", hex64(*qhash)}};
    } else {
      throw Error(ErrorCode::InvalidArgument, "Give \"path\" or \"hash\".");
    }
    store_->flush();
    const auto recs = store_->video_records(scope);
    struct Hit {
      json j;
      int distance;
      int matched;
    };
    std::vector<Hit> hits;
    for (const auto& r0 : recs) {
      if (qhash) {
        int best = maxd + 1;
        int64_t at = 0;
        json where = json::object();
        for (size_t s = 0; s < r0.fingerprint.size(); ++s) {
          if (r0.fingerprint[s].flat) continue;
          const int d = hamming64(r0.fingerprint[s].phash, *qhash);
          if (d < best) {
            best = d;
            at = static_cast<int64_t>(s) * kFingerprintStepMs;
            where = {{"source", "fingerprint"}, {"second", s}};
          }
        }
        // Sampled frames give exact times (they are loaded only for videos that have them).
        if (r0.frame_count > 0) {
          const auto full = store_->video_record(r0.item_id, true);
          if (full)
            for (const auto& f : full->frames) {
              const int d = hamming64(f.phash, *qhash);
              if (d < best || (d == best && where.value("source", "") != "frame")) {
                best = d;
                at = f.pts_ms;
                where = {{"source", "frame"}, {"frameIndex", f.index}, {"frameSha256", to_hex(f.sha256)}};
              }
            }
        }
        if (best <= maxd) {
          json j = video_member_json(r0);
          j["atMs"] = at;
          j["distance"] = best;
          j["match"] = where;
          hits.push_back({std::move(j), best, 0});
        }
      } else {
        const auto al = align_fingerprints(r0.fingerprint, clip, maxd);
        if (al && is_clip_alignment(*al, usable_seconds(clip))) {
          json j = video_member_json(r0);
          j["atMs"] = -al->offset * kFingerprintStepMs;  // clip second 0 = this video's second -offset
          j["alignment"] = alignment_json(*al);
          hits.push_back({std::move(j), static_cast<int>(std::lround(al->mean_distance)), al->matched});
        }
      }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
      return a.matched != b.matched ? a.matched > b.matched : a.distance < b.distance;
    });
    json out = json::array();
    for (size_t i = 0; i < hits.size() && i < limit; ++i) out.push_back(std::move(hits[i].j));
    return json{{"query", query},          {"maxDistance", maxd}, {"searched", recs.size()},
                {"found", hits.size()},    {"truncated", hits.size() > limit}, {"hits", out}};
  });

  // Second-by-second comparison of two videos: analysed results (itemId) or files (path).
  r.on("video.compareTimeline", [this](const json& p) {
    const int maxd = read_video_distance(p);
    auto side = [&](const char* key, json& info) -> std::vector<FingerprintEntry> {
      if (!p.contains(key) || !p[key].is_object()) throw Error(ErrorCode::InvalidArgument, std::string("Missing \"") + key + "\".");
      const json& o = p[key];
      if (o.contains("itemId")) {
        store_->flush();
        const auto rec = store_->video_record(get_id(o, "itemId"), false);
        if (!rec) throw Error(ErrorCode::NotFound, "This result has no video analysis.");
        if (rec->fingerprint.empty()) throw Error(ErrorCode::InvalidArgument, "This video was analysed without a fingerprint.");
        info = video_member_json(*rec);
        return rec->fingerprint;
      }
      const auto path = path_from_utf8(get_str(o, "path"));
      VideoOptions vo;
      vo.streams = vo.frames = false;
      vo.fingerprint = vo.thumbnail = true;
      const auto va = analyze_video_file(path, vo, nullptr, cfg_.data_dir / L"thumbs");
      info = {{"path", path_to_utf8(path)}, {"video", video_detail_json(va)}};
      return va.fingerprint;
    };
    json ia, ib;
    const auto fa = side("a", ia);
    const auto fb = side("b", ib);
    json t = timeline_json(compare_timeline(fa, fb, maxd), usable_seconds(fa), usable_seconds(fb), maxd);
    t["a"] = ia;
    t["b"] = ib;
    return t;
  });
}

}  // namespace hv
