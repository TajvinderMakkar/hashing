#include "hashvault/jobs.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "hashvault/error.h"
#include "hashvault/fuzzy.h"
#include "hashvault/file_hash.h"
#include "hashvault/image_analysis.h"
#include "hashvault/video_analysis.h"
#include "hashvault/json_views.h"
#include "hashvault/similarity.h"
#include "hashvault/library.h"
#include "hashvault/log.h"
#include "hashvault/manifest.h"
#include "hashvault/system_info.h"
#include "hashvault/text.h"
#include "hashvault/walker.h"
#include "hashvault/win.h"

namespace hv {

using Clock = std::chrono::steady_clock;

struct JobManager::Active {
  std::mutex m;
  JobRow row;
  JobControl ctl;
  std::vector<uint8_t> hmac_key;
  std::unordered_set<std::wstring> skip;  // upper-cased paths finished before an interruption
  std::string actor;
  std::string phase = "queued";
  std::string current;
  std::map<std::string, int64_t> counts;
  std::atomic<int64_t> files_total{0}, bytes_total{0}, files_done{0}, bytes_done{0}, files_failed{0}, mismatches{0};
  std::atomic<int64_t> known_good{0}, known_bad{0};  // files matching hash libraries
  // progress rate
  Clock::time_point last_tick = Clock::now();
  int64_t last_bytes = 0;
  double rate = 0;
  Clock::time_point last_save = Clock::now();
};

namespace {

std::wstring upper_key(const std::string& utf8) {
  std::wstring w = utf8_to_wide(utf8);
  std::replace(w.begin(), w.end(), L'\\', L'/');
  if (!w.empty()) ::CharUpperBuffW(w.data(), static_cast<DWORD>(w.size()));
  return w;
}

std::vector<Algo> parse_algos(const json& arr) {
  std::vector<Algo> out;
  if (!arr.is_array()) throw Error(ErrorCode::InvalidArgument, "\"algorithms\" must be a list.");
  for (const auto& v : arr) {
    if (!v.is_string()) throw Error(ErrorCode::InvalidArgument, "Algorithm names must be text.");
    auto a = parse_algo(v.get<std::string>());
    if (!a) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm \"" + v.get<std::string>() + "\".");
    if (std::find(out.begin(), out.end(), *a) == out.end()) out.push_back(*a);
  }
  return out;
}

std::string req_string(const json& p, const char* key) {
  if (!p.contains(key) || !p[key].is_string() || p[key].get<std::string>().empty())
    throw Error(ErrorCode::InvalidArgument, std::string("Missing \"") + key + "\".");
  const auto s = p[key].get<std::string>();
  if (!is_valid_utf8(s)) throw Error(ErrorCode::InvalidArgument, std::string("\"") + key + "\" is not valid text.");
  return s;
}

WalkOptions parse_walk(const json& p) {
  WalkOptions w;
  if (!p.contains("walk") || p["walk"].is_null()) return w;
  const auto& o = p["walk"];
  if (!o.is_object()) throw Error(ErrorCode::InvalidArgument, "\"walk\" must be an object.");
  w.recursive = o.value("recursive", true);
  w.include_hidden = o.value("includeHidden", false);
  w.include_system = o.value("includeSystem", false);
  w.follow_links = false;  // never: avoids cycles and hashing outside the chosen folder
  auto pats = [&](const char* k) {
    std::vector<std::string> v;
    if (!o.contains(k)) return v;
    if (!o[k].is_array()) throw Error(ErrorCode::InvalidArgument, std::string("\"") + k + "\" must be a list.");
    for (const auto& s : o[k]) {
      if (!s.is_string()) throw Error(ErrorCode::InvalidArgument, "Filter patterns must be text.");
      const auto str = s.get<std::string>();
      if (!str.empty()) v.push_back(str);
    }
    return v;
  };
  w.include = pats("include");
  w.exclude = pats("exclude");
  return w;
}

std::vector<std::filesystem::path> parse_inputs(const json& p) {
  if (!p.contains("inputs") || !p["inputs"].is_array() || p["inputs"].empty())
    throw Error(ErrorCode::InvalidArgument, "Add at least one file or folder.");
  std::vector<std::filesystem::path> out;
  for (const auto& v : p["inputs"]) {
    if (!v.is_string() || v.get<std::string>().empty()) throw Error(ErrorCode::InvalidArgument, "Invalid input path.");
    out.push_back(path_from_utf8(v.get<std::string>()));
  }
  return out;
}

json digests_json(const DigestList& d) {
  json o = json::object();
  for (const auto& [a, hex] : d) o[std::string(algo_info(a).key)] = hex;
  return o;
}

json piecewise_json(const PiecewiseResult& p) {
  return {{"blockSize", p.block_size},       {"blockCount", p.block_count}, {"merkleRoot", p.merkle_root},
          {"blocksOmitted", p.blocks_omitted}, {"blocks", p.block_sha256}};
}

json bytediff_json(const ByteDiff& d) {
  json r = {{"sizeA", d.size_a}, {"sizeB", d.size_b}, {"compared", d.compared}, {"differingBytes", d.differing_bytes},
            {"rangesTruncated", d.ranges_truncated}, {"ranges", json::array()}};
  r["firstDifference"] = d.first_difference ? json(*d.first_difference) : json(nullptr);
  for (const auto& x : d.ranges) r["ranges"].push_back({{"offset", x.offset}, {"length", x.length}});
  return r;
}

bool path_exists_as_file(const std::filesystem::path& p, uint64_t* size = nullptr, int64_t* mtime = nullptr) {
  std::wstring ext;
  try {
    ext = to_extended_path(p);
  } catch (const Error&) {
    return false;
  }
  WIN32_FILE_ATTRIBUTE_DATA ad{};
  if (!::GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &ad)) return false;
  if (ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  if (size) *size = (static_cast<uint64_t>(ad.nFileSizeHigh) << 32) | ad.nFileSizeLow;
  if (mtime) *mtime = filetime_to_int64(ad.ftLastWriteTime);
  return true;
}

// Hash-library entries matching any of the file's cryptographic digests, one per library.
json known_matches(Store& store, const DigestList& digests) {
  json out = json::array();
  std::set<int64_t> seen;
  for (const auto& [a, hex] : digests) {
    const auto& info = algo_info(a);
    if (info.family != AlgoFamily::Cryptographic || info.keyed) continue;
    const auto raw = from_hex(hex);
    if (!raw) continue;
    for (const auto& h : store.known_lookup(a, *raw)) {
      if (!seen.insert(h.set_id).second) continue;
      out.push_back({{"libraryId", h.set_id}, {"libraryName", h.set_name}, {"classification", h.classification},
                     {"algorithm", std::string(info.key)}, {"fileName", h.name}});
    }
  }
  return out;
}

bool is_folder(const std::filesystem::path& p) {
  std::wstring ext;
  try {
    ext = to_extended_path(p);
  } catch (const Error&) {
    return false;
  }
  const DWORD a = ::GetFileAttributesW(ext.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

// ------------------------------------------------------------------------------------
JobManager::JobManager(Store& store, Notify notify, std::filesystem::path thumbs_dir)
    : store_(store), notify_(std::move(notify)), thumbs_dir_(std::move(thumbs_dir)) {
  runner_ = std::thread([this] { runner_loop(); });
  ticker_ = std::thread([this] { ticker_loop(); });
}

JobManager::~JobManager() {
  cancel_all();
  {
    std::lock_guard lk(m_);
    stop_ = true;
  }
  cv_.notify_all();
  if (runner_.joinable()) runner_.join();
  if (ticker_.joinable()) ticker_.join();
}

void JobManager::validate(const std::string& kind, const json& p, bool has_key) {
  if (!p.is_object()) throw Error(ErrorCode::InvalidArgument, "Job parameters must be an object.");
  auto check_keyed = [&](const std::vector<Algo>& algos) {
    for (Algo a : algos)
      if (algo_info(a).keyed && !has_key)
        throw Error(ErrorCode::InvalidArgument, "Enter an HMAC secret key to use " + std::string(algo_info(a).name) + ".");
  };
  if (kind == "file_hash") {
    parse_inputs(p);
    const auto algos = parse_algos(p.value("algorithms", json::array()));
    const uint64_t block = p.value("piecewiseBlockSize", uint64_t{0});
    const auto image = parse_image_options(p);
    const auto video = parse_video_options(p);
    if (algos.empty() && block == 0 && !image && !video)
      throw Error(ErrorCode::InvalidArgument, "Select at least one algorithm.");
    check_keyed(algos);
    if (!algos.empty() || block != 0) {
      HashRequest r{algos, has_key ? std::vector<uint8_t>{1} : std::vector<uint8_t>{}, block};
      validate_request(r);
    }
    parse_walk(p);
  } else if (kind == "image_scan") {
    parse_inputs(p);
    check_keyed(parse_algos(p.value("algorithms", json::array({"sha256"}))));
    parse_walk(p);
    for (const char* k : {"thumbnails", "detectByContent"})
      if (p.contains(k) && !p[k].is_boolean()) throw Error(ErrorCode::InvalidArgument, std::string("\"") + k + "\" must be true or false.");
  } else if (kind == "video_scan") {
    parse_inputs(p);
    check_keyed(parse_algos(p.value("algorithms", json::array({"sha256"}))));
    parse_walk(p);
    video_scan_options(p);
    if (p.contains("detectByContent") && !p["detectByContent"].is_boolean())
      throw Error(ErrorCode::InvalidArgument, "\"detectByContent\" must be true or false.");
  } else if (kind == "verify_expected") {
    req_string(p, "path");
    const std::string hex = normalize_hex(req_string(p, "expected"));
    if (hex.size() == 72 && hex.rfind("t1", 0) == 0 && from_hex(hex.substr(2)))
      require_exact_algorithm(Algo::TLSH);  // a pasted TLSH value: explain instead of "not hexadecimal"
    if (!from_hex(hex)) throw Error(ErrorCode::InvalidArgument, "The expected hash must be hexadecimal (0-9, a-f).");
    if (p.contains("algorithm") && p["algorithm"].is_string()) {
      const auto a = parse_algo(p["algorithm"].get<std::string>());
      if (!a) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm.");
      require_exact_algorithm(*a);
      if (static_cast<size_t>(algo_info(*a).bits / 4) != hex.size())
        throw Error(ErrorCode::InvalidArgument, "The expected hash has " + std::to_string(hex.size()) +
                                                    " hex digits, but " + std::string(algo_info(*a).name) + " has " +
                                                    std::to_string(algo_info(*a).bits / 4) + ".");
      check_keyed({*a});
    } else if (algos_for_hex_length(hex.size()).empty()) {
      throw Error(ErrorCode::InvalidArgument, "A hash with " + std::to_string(hex.size()) +
                                                  " hex digits does not match any supported algorithm.");
    }
  } else if (kind == "verify_manifest") {
    req_string(p, "manifest");
    if (p.contains("algorithm") && p["algorithm"].is_string()) {
      const auto a = parse_algo(p["algorithm"].get<std::string>());
      if (!a) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm.");
      require_exact_algorithm(*a);
    }
  } else if (kind == "compare") {
    req_string(p, "a");
    req_string(p, "b");
    const auto algos = parse_algos(p.value("algorithms", json::array({"sha256"})));
    if (algos.empty()) throw Error(ErrorCode::InvalidArgument, "Select at least one algorithm.");
    check_keyed(algos);
    parse_walk(p);
    for (const char* k : {"imageCompare", "videoCompare"})
      if (p.contains(k) && !p[k].is_boolean()) throw Error(ErrorCode::InvalidArgument, std::string("\"") + k + "\" must be true or false.");
  } else if (kind == "library_import") {
    req_string(p, "path");
    const std::string name = req_string(p, "name");
    if (name.size() > 200) throw Error(ErrorCode::InvalidArgument, "The library name must be at most 200 characters.");
    const std::string cls = req_string(p, "classification");
    if (cls != "known_good" && cls != "known_bad" && cls != "unknown")
      throw Error(ErrorCode::InvalidArgument, "Classification must be known_good, known_bad or unknown.");
    const std::string fmt = p.value("format", std::string("auto"));
    if (fmt != "auto" && fmt != "nsrl" && fmt != "list")
      throw Error(ErrorCode::InvalidArgument, "Format must be auto, nsrl or list.");
  } else {
    throw Error(ErrorCode::InvalidArgument, "Unknown job type \"" + kind + "\".");
  }
}

JobRow JobManager::submit(const std::string& kind, const json& params, std::vector<uint8_t> key,
                          std::optional<int64_t> case_id, const std::string& actor) {
  validate(kind, params, !key.empty());
  auto job = std::make_shared<Active>();
  job->row = store_.create_job(kind, params, case_id);
  job->hmac_key = std::move(key);
  job->actor = actor;
  store_.audit(actor, "job.created",
               {{"job", job->row.display_id}, {"kind", kind}, {"params", params}, {"caseId", case_id ? json(*case_id) : json()}});
  {
    std::lock_guard lk(m_);
    queue_.push_back(job);
    active_[job->row.id] = job;
  }
  cv_.notify_all();
  notify_("job.state", job_to_json(job->row));
  return job->row;
}

JobRow JobManager::resume_interrupted(int64_t id, std::vector<uint8_t> key, const std::string& actor) {
  auto row = store_.job(id);
  if (!row) throw Error(ErrorCode::NotFound, "Job not found.");
  if (row->state != "interrupted" && row->state != "cancelled")
    throw Error(ErrorCode::InvalidArgument, "Only interrupted or cancelled jobs can be resumed.");
  validate(row->kind, row->params, !key.empty());
  auto job = std::make_shared<Active>();
  job->row = *row;
  job->row.state = "queued";
  job->hmac_key = std::move(key);
  job->actor = actor;
  for (const auto& p : store_.finished_paths(id)) job->skip.insert(upper_key(p));
  store_.save_job(job->row);
  store_.audit(actor, "job.resumed", {{"job", row->display_id}, {"alreadyDone", job->skip.size()}});
  {
    std::lock_guard lk(m_);
    if (active_.count(id)) throw Error(ErrorCode::InvalidArgument, "The job is already running.");
    queue_.push_back(job);
    active_[id] = job;
  }
  cv_.notify_all();
  notify_("job.state", job_to_json(job->row));
  return job->row;
}

bool JobManager::pause(int64_t id) {
  std::shared_ptr<Active> j;
  {
    std::lock_guard lk(m_);
    auto it = active_.find(id);
    if (it == active_.end()) return false;
    j = it->second;
  }
  std::lock_guard lk(j->m);
  if (j->row.state != "running") return false;
  j->ctl.pause();
  j->row.state = "paused";
  store_.save_job(j->row);
  notify_("job.state", job_to_json(j->row));
  return true;
}

bool JobManager::resume(int64_t id) {
  std::shared_ptr<Active> j;
  {
    std::lock_guard lk(m_);
    auto it = active_.find(id);
    if (it == active_.end()) return false;
    j = it->second;
  }
  std::lock_guard lk(j->m);
  if (j->row.state != "paused") return false;
  j->row.state = "running";
  j->last_tick = Clock::now();
  j->last_bytes = j->bytes_done.load();
  j->ctl.resume();
  store_.save_job(j->row);
  notify_("job.state", job_to_json(j->row));
  return true;
}

bool JobManager::cancel(int64_t id) {
  std::shared_ptr<Active> j;
  bool was_queued = false;
  {
    std::lock_guard lk(m_);
    auto it = active_.find(id);
    if (it == active_.end()) return false;
    j = it->second;
    auto q = std::find(queue_.begin(), queue_.end(), j);
    if (q != queue_.end()) {
      queue_.erase(q);
      active_.erase(it);
      was_queued = true;
    }
  }
  j->ctl.cancel();
  if (was_queued) {
    std::lock_guard lk(j->m);
    j->row.state = "cancelled";
    j->row.finished_utc = now_ms();
    store_.save_job(j->row);
    store_.audit(j->actor, "job.cancelled", {{"job", j->row.display_id}});
    notify_("job.state", job_to_json(j->row));
  }
  return true;
}

void JobManager::cancel_all() {
  std::vector<int64_t> ids;
  {
    std::lock_guard lk(m_);
    for (auto& [id, j] : active_) ids.push_back(id);
  }
  for (auto id : ids) cancel(id);
}

size_t JobManager::queue_length() {
  std::lock_guard lk(m_);
  return active_.size();
}

json JobManager::live(int64_t id) {
  std::shared_ptr<Active> j;
  {
    std::lock_guard lk(m_);
    auto it = active_.find(id);
    if (it == active_.end()) return nullptr;
    j = it->second;
  }
  std::lock_guard lk(j->m);
  const int64_t bt = j->bytes_total.load(), bd = std::min(j->bytes_done.load(), bt);
  json counts = json::object();
  for (const auto& [k, v] : j->counts) counts[k] = v;
  return {{"jobId", j->row.id},
          {"displayId", j->row.display_id},
          {"kind", j->row.kind},
          {"state", j->row.state},
          {"phase", j->phase},
          {"filesTotal", j->files_total.load()},
          {"filesDone", j->files_done.load()},
          {"filesFailed", j->files_failed.load()},
          {"bytesTotal", bt},
          {"bytesDone", bd},
          {"mismatches", j->mismatches.load()},
          {"bytesPerSec", j->rate},
          {"etaSeconds", (j->rate > 1 && j->row.state == "running") ? json((bt - bd) / j->rate) : json(nullptr)},
          {"currentFile", j->current},
          {"device", j->row.device},
          {"counts", counts}};
}

json JobManager::active_jobs() {
  std::vector<int64_t> ids;
  {
    std::lock_guard lk(m_);
    for (auto& [id, j] : active_) ids.push_back(id);
  }
  json out = json::array();
  for (auto id : ids)
    if (auto l = live(id); !l.is_null()) out.push_back(std::move(l));
  return out;
}

void JobManager::emit_progress(Active& j, bool force) {
  (void)force;
  json l = live(j.row.id);
  if (!l.is_null()) notify_("job.progress", l);
}

void JobManager::ticker_loop() {
  std::unique_lock lk(m_);
  while (!stop_) {
    cv_.wait_for(lk, std::chrono::milliseconds(100));
    if (stop_) break;
    std::vector<std::shared_ptr<Active>> running;
    for (auto& [id, j] : active_)
      if (std::find(queue_.begin(), queue_.end(), j) == queue_.end()) running.push_back(j);
    lk.unlock();
    for (auto& j : running) {
      {
        std::lock_guard jl(j->m);
        const auto now = Clock::now();
        const double dt = std::chrono::duration<double>(now - j->last_tick).count();
        if (dt >= 0.25 && j->row.state == "running") {
          const int64_t b = j->bytes_done.load();
          const double inst = static_cast<double>(b - j->last_bytes) / dt;
          j->rate = j->rate <= 0 ? inst : 0.7 * j->rate + 0.3 * inst;
          j->last_bytes = b;
          j->last_tick = now;
        }
        if (now - j->last_save > std::chrono::seconds(2)) {
          j->row.files_total = j->files_total;
          j->row.bytes_total = j->bytes_total;
          j->row.files_done = j->files_done;
          j->row.bytes_done = j->bytes_done;
          j->row.files_failed = j->files_failed;
          j->row.mismatches = j->mismatches;
          store_.save_job(j->row);
          j->last_save = now;
        }
      }
      emit_progress(*j, false);
    }
    lk.lock();
  }
}

void JobManager::runner_loop() {
  for (;;) {
    std::shared_ptr<Active> job;
    {
      std::unique_lock lk(m_);
      cv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
      if (stop_) return;
      job = queue_.front();
      queue_.pop_front();
    }
    run(*job);
    {
      std::lock_guard lk(m_);
      active_.erase(job->row.id);
    }
  }
}

// ------------------------------------------------------------------------------------
namespace {

// Processes `count` work items with per-drive concurrency. `root_of(i)` returns the folder
// used to identify the drive; `work(i)` must handle its own per-item errors and may throw
// Error(Cancelled). cpu_bound (image decoding) uses every hardware thread on solid-state and
// network storage, and two on spinning/removable disks so decoding overlaps the next read.
void run_parallel(JobControl& ctl, size_t count, const std::function<std::filesystem::path(size_t)>& root_of,
                  const std::function<void(size_t)>& work, bool cpu_bound = false) {
  std::map<std::wstring, std::vector<size_t>> groups;
  std::map<std::wstring, std::wstring> volume_of_root;
  for (size_t i = 0; i < count; ++i) {
    const auto root = root_of(i);
    auto it = volume_of_root.find(root.native());
    if (it == volume_of_root.end()) it = volume_of_root.emplace(root.native(), volume_root(root)).first;
    groups[it->second].push_back(i);
  }
  std::vector<std::thread> threads;
  std::vector<std::exception_ptr> errors;
  std::mutex em;
  std::vector<std::unique_ptr<std::atomic<size_t>>> cursors;
  for (auto& [vol, idx] : groups) {
    const StorageKind kind = classify_storage(vol.empty() ? std::filesystem::path(L"C:\\") : std::filesystem::path(vol));
    unsigned want = file_concurrency_for(kind);
    if (cpu_bound) {
      const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
      want = (kind == StorageKind::Rotational || kind == StorageKind::Removable) ? 2u : std::max(want, hw);
    }
    const unsigned n = std::min<unsigned>(want, static_cast<unsigned>(idx.size()));
    log::debug("io.group", {{"volume", wide_to_utf8(vol)}, {"storage", storage_kind_name(kind)}, {"files", idx.size()}, {"readers", n}});
    cursors.push_back(std::make_unique<std::atomic<size_t>>(0));
    auto* cur = cursors.back().get();
    const auto* list = &idx;
    for (unsigned t = 0; t < n; ++t) {
      threads.emplace_back([&, cur, list] {
        try {
          for (;;) {
            if (ctl.cancelled()) return;
            const size_t k = cur->fetch_add(1);
            if (k >= list->size()) return;
            work((*list)[k]);
          }
        } catch (const Error& e) {
          if (e.code() != ErrorCode::Cancelled) {
            std::lock_guard lk(em);
            errors.push_back(std::current_exception());
          }
        } catch (...) {
          std::lock_guard lk(em);
          errors.push_back(std::current_exception());
        }
      });
    }
  }
  for (auto& t : threads) t.join();
  if (!errors.empty()) std::rethrow_exception(errors.front());
  ctl.checkpoint();  // surfaces cancellation to the caller
}

}  // namespace

void JobManager::run(Active& j) {
  const auto set_phase = [&](const std::string& ph) {
    std::lock_guard lk(j.m);
    j.phase = ph;
  };
  const auto set_current = [&](const std::string& f) {
    std::lock_guard lk(j.m);
    j.current = f;
  };
  // Records a finished item and updates counters.
  const auto count = [&j](const std::string& status) {
    {
      std::lock_guard lk(j.m);
      ++j.counts[status];
    }
    if (status == "error") ++j.files_failed;
    if (status == "mismatch") ++j.mismatches;
  };
  // Records a finished item. With `history`, the status is settled on the
  // store's writer thread against the latest earlier result for the path, and
  // counted there; the job flushes the store before it reads the counts.
  const auto record = [&](ItemRow&& it, std::optional<ImageRecord> image = std::nullopt,
                          std::optional<VideoRecord> video = std::nullopt,
                          std::function<void(ItemRow&, const Store::PriorLookup&)> history = {}) {
    it.job_id = j.row.id;
    it.finished_utc = now_ms();
    Store::ItemHooks hooks;
    if (history) {
      hooks.before = std::move(history);
      hooks.after = [count](const ItemRow& stored) { count(stored.status); };
    } else {
      count(it.status);
    }
    ++j.files_done;
    if (image) image->job_id = j.row.id;
    if (video) video->job_id = j.row.id;
    // No per-item notification: the UI pages results with job.results, and a
    // notification per file cost more than hashing a small file (Phase 6).
    store_.add_item(std::move(it), std::move(image), std::move(video), std::move(hooks));
  };

  {
    std::lock_guard lk(j.m);
    j.row.state = "running";
    if (!j.row.started_utc) j.row.started_utc = now_ms();
    j.row.finished_utc.reset();
    j.row.device = cpu_device_label();
    j.row.error.clear();
    j.phase = "scanning";
    j.last_tick = Clock::now();
  }
  store_.save_job(j.row);
  notify_("job.state", job_to_json(j.row));
  store_.audit(j.actor, "job.started", {{"job", j.row.display_id}});
  log::info("job.started", {{"job", j.row.display_id}, {"kind", j.row.kind}});

  const json& p = j.row.params;
  json extra = json::object();
  try {
    if (j.row.kind == "file_hash") {
      const auto inputs = parse_inputs(p);
      const WalkOptions wopt = parse_walk(p);
      HashRequest req{parse_algos(p.value("algorithms", json::array())), j.hmac_key,
                      p.value("piecewiseBlockSize", uint64_t{0})};
      const bool use_cache = p.value("useCache", true) && req.piecewise_block_size == 0;
      const bool archive_entries = p.value("archiveEntries", false);
      const bool history = p.value("compareWithHistory", true);
      const auto image_opts = parse_image_options(p);
      const auto video_opts = parse_video_options(p);
      const bool crypto = !req.algos.empty() || req.piecewise_block_size != 0;
      std::atomic<int64_t> images_done{0}, image_errors{0}, videos_done{0}, video_errors{0};

      std::vector<WalkEntry> files;
      std::vector<WalkProblem> problems;
      walk(inputs, wopt, &j.ctl,
           [&](WalkEntry&& e) {
             if (!j.skip.empty() && j.skip.count(upper_key(path_to_utf8(e.path)))) return;
             ++j.files_total;
             j.bytes_total += static_cast<int64_t>(e.size);
             files.push_back(std::move(e));
           },
           [&](WalkProblem&& pr) { problems.push_back(std::move(pr)); });
      j.files_total += static_cast<int64_t>(problems.size());
      for (size_t k = 0; k < problems.size(); ++k) {
        ItemRow it;
        it.seq = static_cast<int64_t>(files.size() + k);
        it.kind = "file";
        it.path = path_to_utf8(problems[k].path);
        it.status = "error";
        it.error = problems[k].message;
        record(std::move(it));
      }
      extra["skippedAlreadyDone"] = j.skip.size();

      set_phase("hashing");
      run_parallel(
          j.ctl, files.size(), [&](size_t i) { return files[i].root; },
          [&](size_t i) {
            const WalkEntry& e = files[i];
            ItemRow it;
            it.seq = static_cast<int64_t>(i);
            it.kind = "file";
            it.path = path_to_utf8(e.path);
            it.rel = e.relative;
            it.size = static_cast<int64_t>(e.size);
            it.mtime = e.mtime;
            uint64_t streamed = 0;
            set_current(it.path);
            try {
              InputFile f = InputFile::open(e.path);
              const auto& id = f.identity();
              it.path = path_to_utf8(id.path);
              it.size = static_cast<int64_t>(id.size);
              it.mtime = id.mtime;
              DigestList digests;
              json detail = json::object();
              bool all_cached = use_cache && !req.algos.empty();
              if (all_cached) {
                for (Algo a : req.algos) {
                  if (algo_info(a).keyed) {
                    all_cached = false;
                    break;
                  }
                  auto v = store_.cache_get(it.path, id.size, id.mtime, a);
                  if (!v) {
                    all_cached = false;
                    break;
                  }
                  digests.emplace_back(a, *v);
                }
              }
              if (all_cached) {
                it.cached = true;
              } else if (crypto) {
                digests.clear();
                const auto t0 = Clock::now();
                FileHashResult r = hash_open_file(f, req, &j.ctl, [&](uint64_t n) {
                  streamed += n;
                  j.bytes_done += static_cast<int64_t>(n);
                });
                it.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
                digests = r.digests;
                if (r.piecewise) detail["piecewise"] = piecewise_json(*r.piecewise);
                if (r.changed_during_read) {
                  it.status = "error";
                  it.error = "The file was modified while it was being hashed, so this result is not reliable. Hash it "
                             "again when no program is writing to it.";
                  detail["errorCode"] = "ChangedDuringRead";
                } else if (use_cache) {
                  store_.cache_put(it.path, id.size, id.mtime, digests);
                }
              }
              if (archive_entries && is_archive_path(id.path) && it.status.empty()) {
                HashRequest areq{req.algos, req.hmac_key, 0};
                if (areq.algos.empty()) areq.algos = {Algo::SHA256};
                ArchiveResult ar = hash_archive_entries(id.path, areq, &j.ctl, nullptr);
                json entries = json::array();
                for (const auto& en : ar.entries)
                  entries.push_back({{"path", en.path}, {"size", en.size}, {"digests", digests_json(en.digests)},
                                     {"error", en.error}});
                detail["archive"] = {{"format", ar.format}, {"entries", entries}, {"error", ar.error}};
              }
              std::optional<ImageRecord> image_rec;
              if (image_opts && it.status.empty() && looks_like_image(id.path)) {
                set_current(it.path);
                try {
                  auto an = analyze_image_file(id.path, *image_opts, &j.ctl, thumbs_dir_);
                  detail["image"] = std::move(an.detail);
                  image_rec = std::move(an.record);
                  ++images_done;
                } catch (const Error& e) {
                  if (e.code() == ErrorCode::Cancelled) throw;
                  // The cryptographic result stands; only the image analysis failed.
                  detail["image"] = {{"error", e.what()}, {"errorCode", std::string(error_code_name(e.code()))}};
                  ++image_errors;
                }
              }
              std::optional<VideoRecord> video_rec;
              if (video_opts && it.status.empty() && video_candidate(id.path, false)) {
                try {
                  const auto va = analyze_video_file(id.path, *video_opts, &j.ctl, thumbs_dir_);
                  detail["video"] = video_detail_json(va);
                  video_rec = to_video_record(va);
                  ++videos_done;
                } catch (const Error& e) {
                  if (e.code() == ErrorCode::Cancelled) throw;
                  // The cryptographic result stands; only the video analysis failed.
                  detail["video"] = {{"error", e.what()}, {"errorCode", std::string(error_code_name(e.code()))}};
                  ++video_errors;
                }
              }
              it.digests = digests_json(digests);
              std::function<void(ItemRow&, const Store::PriorLookup&)> compare;
              if (it.status.empty()) {
                it.status = "ok";
                DigestList unkeyed;
                for (const auto& d : digests)
                  if (!algo_info(d.first).keyed) unkeyed.push_back(d);
                if (history && !unkeyed.empty()) {
                  // Runs on the store's writer thread, just before the row is stored.
                  compare = [unkeyed = std::move(unkeyed)](ItemRow& r, const Store::PriorLookup& prior) {
                    bool found = false, differ = false;
                    json prev;
                    for (const auto& [a, hex] : unkeyed) {
                      auto pr = prior(a);
                      if (!pr) continue;
                      if (!found) {
                        prev = {{"job", pr->job_display_id}, {"finishedUtc", pr->finished_utc},
                                {"algorithm", std::string(algo_info(a).key)}, {"value", pr->value}};
                        found = true;
                      }
                      if (pr->value != hex) {
                        differ = true;
                        prev = {{"job", pr->job_display_id}, {"finishedUtc", pr->finished_utc},
                                {"algorithm", std::string(algo_info(a).key)}, {"value", pr->value},
                                {"sameSizeAndTime", pr->size == r.size && pr->mtime == r.mtime}};
                        if (pr->size == r.size && pr->mtime == r.mtime) {
                          r.status = "mismatch";  // content changed but size and timestamp did not
                        } else if (r.status != "mismatch") {
                          r.status = "changed";
                        }
                      }
                    }
                    if (found && !differ) r.status = "match";
                    if (found) {
                      if (!r.detail.is_object()) r.detail = json::object();
                      r.detail["previous"] = std::move(prev);
                    }
                  };
                }
                if (store_.has_hash_sets()) {
                  json known = known_matches(store_, digests);
                  if (!known.empty()) {
                    bool bad = false;
                    for (const auto& k : known) bad |= k["classification"] == "known_bad";
                    ++(bad ? j.known_bad : j.known_good);
                    detail["known"] = std::move(known);
                  }
                }
              }
              if (!detail.empty()) it.detail = detail;
              const int64_t sz = static_cast<int64_t>(e.size);
              if (static_cast<int64_t>(streamed) < sz) j.bytes_done += sz - static_cast<int64_t>(streamed);
              streamed = e.size;
              record(std::move(it), std::move(image_rec), std::move(video_rec), std::move(compare));
              return;
            } catch (const Error& e) {
              if (e.code() == ErrorCode::Cancelled) throw;
              it.status = "error";
              it.error = e.what();
              it.detail = {{"errorCode", std::string(error_code_name(e.code()))}};
            } catch (const std::exception& e) {
              it.status = "error";
              it.error = std::string("Internal error: ") + e.what();
              log::error("job.item_internal_error", {{"path", it.path}, {"error", e.what()}});
            }
            const int64_t sz = static_cast<int64_t>(e.size);
            if (static_cast<int64_t>(streamed) < sz) j.bytes_done += sz - static_cast<int64_t>(streamed);
            record(std::move(it));
          },
          image_opts.has_value());
      if (image_opts) extra["images"] = {{"analysed", images_done.load()}, {"errors", image_errors.load()}};
      if (video_opts) extra["videos"] = {{"analysed", videos_done.load()}, {"errors", video_errors.load()}};

    } else if (j.row.kind == "image_scan") {
      const auto inputs = parse_inputs(p);
      const WalkOptions wopt = parse_walk(p);
      const bool by_content = p.value("detectByContent", false);
      const ImageOptions io{true, true, true, p.value("thumbnails", true)};
      const HashRequest req{parse_algos(p.value("algorithms", json::array({"sha256"}))), j.hmac_key, 0};
      // Files chosen one by one are always analysed; files found in folders are picked by
      // extension (or by content with detectByContent, which finds renamed images).
      std::unordered_set<std::wstring> chosen;
      for (const auto& in : inputs)
        if (!is_folder(in)) chosen.insert(upper_key(path_to_utf8(std::filesystem::absolute(in).lexically_normal())));
      std::vector<WalkEntry> files;
      std::vector<WalkProblem> problems;
      int64_t skipped_ext = 0;
      walk(inputs, wopt, &j.ctl,
           [&](WalkEntry&& e) {
             const auto key = upper_key(path_to_utf8(e.path));
             if (!j.skip.empty() && j.skip.count(key)) return;
             if (!by_content && !is_image_extension(e.path) && !chosen.count(key)) {
               ++skipped_ext;
               return;
             }
             ++j.files_total;
             j.bytes_total += static_cast<int64_t>(e.size);
             files.push_back(std::move(e));
           },
           [&](WalkProblem&& pr) { problems.push_back(std::move(pr)); });
      j.files_total += static_cast<int64_t>(problems.size());
      for (size_t k = 0; k < problems.size(); ++k) {
        ItemRow it;
        it.seq = static_cast<int64_t>(files.size() + k);
        it.kind = "image";
        it.path = path_to_utf8(problems[k].path);
        it.status = "error";
        it.error = problems[k].message;
        record(std::move(it));
      }
      std::atomic<int64_t> non_images{0};
      set_phase("analyzing");
      run_parallel(
          j.ctl, files.size(), [&](size_t i) { return files[i].root; },
          [&](size_t i) {
            const WalkEntry& e = files[i];
            ItemRow it;
            it.seq = static_cast<int64_t>(i);
            it.kind = "image";
            it.path = path_to_utf8(e.path);
            it.rel = e.relative;
            it.size = static_cast<int64_t>(e.size);
            it.mtime = e.mtime;
            set_current(it.path);
            uint64_t streamed = 0;
            std::optional<ImageRecord> rec;
            try {
              if (by_content && !is_image_extension(e.path) && !chosen.count(upper_key(it.path)) &&
                  sniff_image_file(e.path) == ImageFormat::Unknown) {
                ++non_images;  // not an image: not part of this scan
                ++j.files_done;
                j.bytes_done += static_cast<int64_t>(e.size);
                return;
              }
              const auto t0 = Clock::now();
              InputFile f = InputFile::open(e.path);
              const auto& id = f.identity();
              it.path = path_to_utf8(id.path);
              it.size = static_cast<int64_t>(id.size);
              it.mtime = id.mtime;
              DigestList digests;
              if (!req.algos.empty()) {
                FileHashResult r = hash_open_file(f, req, &j.ctl, [&](uint64_t n) {
                  streamed += n;
                  j.bytes_done += static_cast<int64_t>(n);
                });
                if (r.changed_during_read)
                  throw Error(ErrorCode::ChangedDuringRead,
                              "The file was modified while it was being read, so this result is not reliable.");
                digests = r.digests;
              }
              auto an = analyze_image_file(id.path, io, &j.ctl, thumbs_dir_);
              it.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
              it.status = "ok";
              it.digests = digests_json(digests);
              json detail = {{"image", std::move(an.detail)}};
              if (store_.has_hash_sets() && !digests.empty()) {
                json known = known_matches(store_, digests);
                if (!known.empty()) {
                  bool bad = false;
                  for (const auto& k : known) bad |= k["classification"] == "known_bad";
                  ++(bad ? j.known_bad : j.known_good);
                  detail["known"] = std::move(known);
                }
              }
              it.detail = std::move(detail);
              rec = std::move(an.record);
            } catch (const Error& ex) {
              if (ex.code() == ErrorCode::Cancelled) throw;
              it.status = "error";
              it.error = ex.what();
              it.detail = {{"errorCode", std::string(error_code_name(ex.code()))}};
            } catch (const std::exception& ex) {
              it.status = "error";
              it.error = std::string("Internal error: ") + ex.what();
              log::error("job.item_internal_error", {{"path", it.path}, {"error", ex.what()}});
            }
            if (streamed < e.size) j.bytes_done += static_cast<int64_t>(e.size - streamed);
            record(std::move(it), std::move(rec));
          },
          true);
      // Duplicate overview for the job summary (the Image Analysis screen explores it further).
      set_phase("grouping");
      store_.flush();
      const auto recs = store_.image_records({j.row.id, std::nullopt});
      const auto exact = group_images(recs, "pixel", 0, 0, &j.ctl);
      const int near_thr = default_threshold(PerceptualAlgo::PHash);
      const auto similar = group_images(recs, "phash", near_thr, 0, &j.ctl);
      size_t exact_files = 0, near_files = 0;
      for (const auto& g : exact.groups) exact_files += g.size();
      for (const auto& g : similar.groups) near_files += g.size();
      extra["images"] = {{"analysed", recs.size()},
                         {"nonImages", non_images.load()},
                         {"skippedByExtension", skipped_ext},
                         {"exactGroups", exact.groups.size()},
                         {"exactFiles", exact_files},
                         {"similarGroups", similar.groups.size()},
                         {"similarFiles", near_files},
                         {"similarAlgorithm", "phash"},
                         {"similarThreshold", near_thr}};

    } else if (j.row.kind == "video_scan") {
      const auto inputs = parse_inputs(p);
      const WalkOptions wopt = parse_walk(p);
      const bool by_content = p.value("detectByContent", false);
      const VideoOptions vo = video_scan_options(p);
      const HashRequest req{parse_algos(p.value("algorithms", json::array({"sha256"}))), j.hmac_key, 0};
      // Each file is read once for the file hash (if any) and once by the demuxer.
      const int64_t passes = req.algos.empty() ? 1 : 2;
      std::unordered_set<std::wstring> chosen;
      for (const auto& in : inputs)
        if (!is_folder(in)) chosen.insert(upper_key(path_to_utf8(std::filesystem::absolute(in).lexically_normal())));
      std::vector<WalkEntry> files;
      std::vector<WalkProblem> problems;
      int64_t skipped_ext = 0;
      walk(inputs, wopt, &j.ctl,
           [&](WalkEntry&& e) {
             const auto key = upper_key(path_to_utf8(e.path));
             if (!j.skip.empty() && j.skip.count(key)) return;
             if (!by_content && !is_video_extension(e.path) && !chosen.count(key)) {
               ++skipped_ext;
               return;
             }
             ++j.files_total;
             j.bytes_total += static_cast<int64_t>(e.size) * passes;
             files.push_back(std::move(e));
           },
           [&](WalkProblem&& pr) { problems.push_back(std::move(pr)); });
      j.files_total += static_cast<int64_t>(problems.size());
      for (size_t k = 0; k < problems.size(); ++k) {
        ItemRow it;
        it.seq = static_cast<int64_t>(files.size() + k);
        it.kind = "video";
        it.path = path_to_utf8(problems[k].path);
        it.status = "error";
        it.error = problems[k].message;
        record(std::move(it));
      }
      std::atomic<int64_t> non_videos{0}, sampled{0}, decode_errors{0};
      set_phase("analyzing");
      run_parallel(
          j.ctl, files.size(), [&](size_t i) { return files[i].root; },
          [&](size_t i) {
            const WalkEntry& e = files[i];
            const int64_t budget = static_cast<int64_t>(e.size) * passes;
            ItemRow it;
            it.seq = static_cast<int64_t>(i);
            it.kind = "video";
            it.path = path_to_utf8(e.path);
            it.rel = e.relative;
            it.size = static_cast<int64_t>(e.size);
            it.mtime = e.mtime;
            set_current(it.path);
            int64_t streamed = 0;
            auto prog = [&](uint64_t n) {
              // The demuxer may re-read (seeks); progress never exceeds this file's share.
              const int64_t add = std::min<int64_t>(static_cast<int64_t>(n), budget - streamed);
              if (add > 0) {
                streamed += add;
                j.bytes_done += add;
              }
            };
            std::optional<VideoRecord> rec;
            try {
              const bool picked = chosen.count(upper_key(it.path)) > 0;
              if (!picked && !video_candidate(e.path, by_content)) {
                ++non_videos;  // not a video: not part of this scan
                ++j.files_done;
                j.bytes_done += budget;
                return;
              }
              const auto t0 = Clock::now();
              InputFile f = InputFile::open(e.path);
              const auto& id = f.identity();
              it.path = path_to_utf8(id.path);
              it.size = static_cast<int64_t>(id.size);
              it.mtime = id.mtime;
              DigestList digests;
              if (!req.algos.empty()) {
                FileHashResult r = hash_open_file(f, req, &j.ctl, prog);
                if (r.changed_during_read)
                  throw Error(ErrorCode::ChangedDuringRead,
                              "The file was modified while it was being read, so this result is not reliable.");
                digests = r.digests;
              }
              const auto va = analyze_video_file(id.path, vo, &j.ctl, thumbs_dir_, prog);
              it.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
              it.status = "ok";
              it.digests = digests_json(digests);
              json detail = {{"video", video_detail_json(va)}};
              if (store_.has_hash_sets() && !digests.empty()) {
                json known = known_matches(store_, digests);
                if (!known.empty()) {
                  bool bad = false;
                  for (const auto& k : known) bad |= k["classification"] == "known_bad";
                  ++(bad ? j.known_bad : j.known_good);
                  detail["known"] = std::move(known);
                }
              }
              it.detail = std::move(detail);
              sampled += static_cast<int64_t>(va.frames.size());
              decode_errors += va.decode_errors;
              rec = to_video_record(va);
            } catch (const Error& ex) {
              if (ex.code() == ErrorCode::Cancelled) throw;
              it.status = "error";
              it.error = ex.what();
              it.detail = {{"errorCode", std::string(error_code_name(ex.code()))}};
            } catch (const std::exception& ex) {
              it.status = "error";
              it.error = std::string("Internal error: ") + ex.what();
              log::error("job.item_internal_error", {{"path", it.path}, {"error", ex.what()}});
            }
            if (streamed < budget) j.bytes_done += budget - streamed;
            record(std::move(it), std::nullopt, std::move(rec));
          });
      set_phase("grouping");
      store_.flush();
      const auto recs = store_.video_records({j.row.id, std::nullopt});
      const auto grouping = group_videos(recs, kVideoDefaultMaxDistance, &j.ctl);
      size_t grouped = 0;
      for (const auto& g : grouping.groups) grouped += g.size();
      extra["videos"] = {{"analysed", recs.size()},
                         {"nonVideos", non_videos.load()},
                         {"skippedByExtension", skipped_ext},
                         {"framesSampled", sampled.load()},
                         {"decodeErrors", decode_errors.load()},
                         {"mode", sample_mode_name(vo.mode)},
                         {"groups", grouping.groups.size()},
                         {"groupedFiles", grouped},
                         {"maxDistance", kVideoDefaultMaxDistance}};

    } else if (j.row.kind == "verify_expected") {
      const auto path = path_from_utf8(p["path"].get<std::string>());
      const std::string expected = normalize_hex(p["expected"].get<std::string>());
      std::vector<Algo> cands;
      if (p.contains("algorithm") && p["algorithm"].is_string()) cands = {*parse_algo(p["algorithm"].get<std::string>())};
      else cands = algos_for_hex_length(expected.size());
      std::erase_if(cands, [&](Algo a) { return algo_info(a).keyed && j.hmac_key.empty(); });
      ItemRow it;
      it.kind = "file";
      it.path = path_to_utf8(path);
      j.files_total = 1;
      set_phase("hashing");
      set_current(it.path);
      try {
        InputFile f = InputFile::open(path);
        it.path = path_to_utf8(f.identity().path);
        it.size = static_cast<int64_t>(f.identity().size);
        it.mtime = f.identity().mtime;
        j.bytes_total = *it.size;
        const auto t0 = Clock::now();
        FileHashResult r = hash_open_file(f, HashRequest{cands, j.hmac_key, 0}, &j.ctl,
                                          [&](uint64_t n) { j.bytes_done += static_cast<int64_t>(n); });
        it.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        it.digests = digests_json(r.digests);
        std::optional<Algo> matched;
        for (const auto& [a, hex] : r.digests)
          if (hex == expected) matched = a;
        it.status = r.changed_during_read ? "error" : (matched ? "match" : "mismatch");
        if (r.changed_during_read) it.error = "The file was modified while it was being hashed; verify it again.";
        json tried = json::array();
        for (Algo a : cands) tried.push_back(std::string(algo_info(a).key));
        it.detail = {{"expected", expected},
                     {"algorithm", std::string(algo_info(matched.value_or(cands.front())).key)},
                     {"algorithmMatched", matched.has_value()},
                     {"candidates", tried}};
      } catch (const Error& e) {
        if (e.code() == ErrorCode::Cancelled) throw;
        it.status = "error";
        it.error = e.what();
        it.detail = {{"expected", expected}, {"errorCode", std::string(error_code_name(e.code()))}};
      }
      record(std::move(it));
      extra["verdict"] = j.counts.count("match") ? "match" : (j.counts.count("mismatch") ? "mismatch" : "error");

    } else if (j.row.kind == "verify_manifest") {
      const auto manifest_path = path_from_utf8(p["manifest"].get<std::string>());
      std::optional<Algo> algo_override;
      if (p.contains("algorithm") && p["algorithm"].is_string()) algo_override = parse_algo(p["algorithm"].get<std::string>());
      Manifest man = load_manifest(manifest_path, algo_override);
      std::filesystem::path base = manifest_path.parent_path();
      if (p.contains("baseDir") && p["baseDir"].is_string() && !p["baseDir"].get<std::string>().empty())
        base = path_from_utf8(p["baseDir"].get<std::string>());
      extra["format"] = man.format;
      extra["warnings"] = man.warnings;
      extra["baseDir"] = path_to_utf8(base);

      struct Work {
        std::filesystem::path path;
        const ManifestEntry* entry;
        uint64_t size;
      };
      std::vector<Work> work;
      std::unordered_set<std::wstring> listed;
      int64_t seq = 0;
      for (const auto& e : man.entries) {
        const auto resolved = resolve_manifest_path(base, e.path);
        std::wstring key;
        try {
          key = upper_key(path_to_utf8(std::filesystem::path(to_extended_path(resolved))));
        } catch (const Error&) {
          key = upper_key(path_to_utf8(resolved));
        }
        listed.insert(key);
        uint64_t size = 0;
        if (!path_exists_as_file(resolved, &size)) {
          ItemRow it;
          it.seq = seq++;
          it.kind = "manifest_entry";
          it.path = path_to_utf8(resolved);
          it.rel = e.path;
          it.status = "missing";
          json exp = json::object();
          for (const auto& [a, h] : e.expected) exp[std::string(algo_info(a).key)] = h;
          it.detail = {{"expected", exp}, {"line", e.line}};
          ++j.files_total;
          record(std::move(it));
          continue;
        }
        ++j.files_total;
        j.bytes_total += static_cast<int64_t>(size);
        work.push_back({resolved, &e, size});
      }
      const int64_t base_seq = seq;
      set_phase("hashing");
      run_parallel(
          j.ctl, work.size(), [&](size_t) { return base; },
          [&](size_t i) {
            const Work& w = work[i];
            ItemRow it;
            it.seq = base_seq + static_cast<int64_t>(i);
            it.kind = "manifest_entry";
            it.path = path_to_utf8(w.path);
            it.rel = w.entry->path;
            set_current(it.path);
            uint64_t streamed = 0;
            json exp = json::object();
            std::vector<Algo> algos;
            for (const auto& [a, h] : w.entry->expected) {
              exp[std::string(algo_info(a).key)] = h;
              if (!algo_info(a).keyed) algos.push_back(a);
            }
            try {
              InputFile f = InputFile::open(w.path);
              it.size = static_cast<int64_t>(f.identity().size);
              it.mtime = f.identity().mtime;
              const auto t0 = Clock::now();
              FileHashResult r = hash_open_file(f, HashRequest{algos, {}, 0}, &j.ctl, [&](uint64_t n) {
                streamed += n;
                j.bytes_done += static_cast<int64_t>(n);
              });
              it.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
              it.digests = digests_json(r.digests);
              bool ok = !r.digests.empty();
              for (const auto& [a, hex] : r.digests)
                if (exp.value(std::string(algo_info(a).key), "") != hex) ok = false;
              it.status = r.changed_during_read ? "error" : (ok ? "match" : "mismatch");
              if (r.changed_during_read) it.error = "The file was modified while it was being hashed; verify it again.";
              it.detail = {{"expected", exp}, {"line", w.entry->line}};
              if (w.entry->size && static_cast<int64_t>(*w.entry->size) != *it.size)
                it.detail["expectedSize"] = *w.entry->size;
            } catch (const Error& e) {
              if (e.code() == ErrorCode::Cancelled) throw;
              it.status = "error";
              it.error = e.what();
              it.detail = {{"expected", exp}, {"line", w.entry->line}, {"errorCode", std::string(error_code_name(e.code()))}};
            }
            if (streamed < w.size) j.bytes_done += static_cast<int64_t>(w.size - streamed);
            record(std::move(it));
          });

      if (p.value("detectNew", true)) {
        set_phase("scanning");
        int64_t nseq = base_seq + static_cast<int64_t>(work.size());
        std::wstring manifest_key;
        try {
          manifest_key = upper_key(path_to_utf8(std::filesystem::path(to_extended_path(manifest_path))));
        } catch (const Error&) {
        }
        WalkOptions wopt;
        walk({base}, wopt, &j.ctl,
             [&](WalkEntry&& e) {
               std::wstring key;
               try {
                 key = upper_key(path_to_utf8(std::filesystem::path(to_extended_path(e.path))));
               } catch (const Error&) {
                 return;
               }
               if (key == manifest_key || listed.count(key)) return;
               ItemRow it;
               it.seq = nseq++;
               it.kind = "manifest_entry";
               it.path = path_to_utf8(e.path);
               it.rel = e.relative;
               it.size = static_cast<int64_t>(e.size);
               it.mtime = e.mtime;
               it.status = "new";
               ++j.files_total;
               record(std::move(it));
             },
             [&](WalkProblem&&) {});
      }

    } else if (j.row.kind == "compare") {
      const auto a = path_from_utf8(p["a"].get<std::string>());
      const auto b = path_from_utf8(p["b"].get<std::string>());
      const auto algos = parse_algos(p.value("algorithms", json::array({"sha256"})));
      const bool dir_a = is_folder(a), dir_b = is_folder(b);
      // Two files: TLSH is computed in the same read to say how alike they are. It is
      // listed among the digests only when the user asked for it.
      const bool fuzzy = !dir_a && p.value("fuzzyCompare", true);
      const bool tlsh_asked = std::find(algos.begin(), algos.end(), Algo::TLSH) != algos.end();
      std::vector<Algo> read_algos = algos;
      if (fuzzy && !tlsh_asked) read_algos.push_back(Algo::TLSH);
      const HashRequest req{read_algos, j.hmac_key, 0};
      if (dir_a != dir_b) throw Error(ErrorCode::InvalidArgument, "Compare two files or two folders, not a file with a folder.");
      set_phase("hashing");
      if (!dir_a) {
        uint64_t sa = 0, sb = 0;
        if (!path_exists_as_file(a, &sa)) throw Error(ErrorCode::NotFound, "Item A was not found: \"" + path_to_utf8(a) + "\".");
        if (!path_exists_as_file(b, &sb)) throw Error(ErrorCode::NotFound, "Item B was not found: \"" + path_to_utf8(b) + "\".");
        j.files_total = 2;
        j.bytes_total = static_cast<int64_t>(sa + sb);
        FileHashResult ra, rb;
        std::exception_ptr ea, eb;
        auto prog = [&](uint64_t n) { j.bytes_done += static_cast<int64_t>(n); };
        std::thread tb([&] {
          try {
            rb = hash_file(b, req, &j.ctl, prog);
          } catch (...) {
            eb = std::current_exception();
          }
        });
        try {
          ra = hash_file(a, req, &j.ctl, prog);
        } catch (...) {
          ea = std::current_exception();
        }
        tb.join();
        if (ea) std::rethrow_exception(ea);
        if (eb) std::rethrow_exception(eb);
        json fuzzy_json;
        if (fuzzy) {
          const auto take = [&](DigestList& d) {
            std::string v;
            for (auto it = d.begin(); it != d.end(); ++it)
              if (it->first == Algo::TLSH) {
                v = it->second;
                if (!tlsh_asked) d.erase(it);
                break;
              }
            return v;
          };
          const std::string tl_a = take(ra.digests), tl_b = take(rb.digests);
          fuzzy_json = {{"algorithm", "tlsh"},
                        {"a", tl_a.empty() ? json() : json(display_digest(Algo::TLSH, tl_a))},
                        {"b", tl_b.empty() ? json() : json(display_digest(Algo::TLSH, tl_b))}};
          if (const auto d = tlsh_distance(tl_a, tl_b, true)) {
            const auto v = tlsh_verdict(*d);
            fuzzy_json["distance"] = *d;
            fuzzy_json["distanceIgnoringLength"] = *tlsh_distance(tl_a, tl_b, false);
            fuzzy_json["verdict"] = v.key;
            if (std::string_view(v.key) != "not_similar") fuzzy_json["falsePositivePercent"] = v.false_positive_percent;
          } else {
            fuzzy_json["note"] = "TLSH needs at least 50 bytes with enough variety; at least one file is too small or "
                                 "too uniform to compare this way.";
          }
        }
        const bool identical = ra.digests == rb.digests && ra.id.size == rb.id.size;
        ItemRow it;
        it.kind = "compare_pair";
        it.path = path_to_utf8(ra.id.path);
        it.rel = path_to_utf8(rb.id.path);
        it.size = static_cast<int64_t>(ra.id.size);
        it.status = identical ? "match" : "mismatch";
        it.digests = digests_json(ra.digests);
        json detail = {{"a", {{"path", path_to_utf8(ra.id.path)}, {"size", ra.id.size}, {"digests", digests_json(ra.digests)}}},
                       {"b", {{"path", path_to_utf8(rb.id.path)}, {"size", rb.id.size}, {"digests", digests_json(rb.digests)}}},
                       {"identical", identical}};
        if (fuzzy) detail["fuzzy"] = std::move(fuzzy_json);
        if (p.value("imageCompare", true) && looks_like_image(ra.id.path) && looks_like_image(rb.id.path)) {
          set_phase("analyzing");
          try {
            const ImageOptions io{true, true, true, true};
            const auto ia = analyze_image_file(ra.id.path, io, &j.ctl, thumbs_dir_);
            const auto ib = analyze_image_file(rb.id.path, io, &j.ctl, thumbs_dir_);
            detail["image"] = image_compare_json(ia, ib);
          } catch (const Error& e) {
            if (e.code() == ErrorCode::Cancelled) throw;
            detail["image"] = {{"error", e.what()}, {"errorCode", std::string(error_code_name(e.code()))}};
          }
        }
        if (p.value("videoCompare", true) && video_candidate(ra.id.path, false) && video_candidate(rb.id.path, false)) {
          set_phase("analyzing");
          try {
            // Every frame is hashed, so "all frames identical" is a complete statement.
            VideoOptions vo;
            vo.streams = vo.frames = vo.fingerprint = vo.thumbnail = true;
            vo.mode = SampleMode::All;
            j.bytes_total += static_cast<int64_t>(sa + sb);
            VideoAnalysis va, vb;
            std::exception_ptr xa, xb;
            std::thread t2([&] {
              try {
                vb = analyze_video_file(rb.id.path, vo, &j.ctl, thumbs_dir_, prog);
              } catch (...) {
                xb = std::current_exception();
              }
            });
            try {
              va = analyze_video_file(ra.id.path, vo, &j.ctl, thumbs_dir_, prog);
            } catch (...) {
              xa = std::current_exception();
            }
            t2.join();
            if (xa) std::rethrow_exception(xa);
            if (xb) std::rethrow_exception(xb);
            detail["video"] = video_compare_json(va, vb, kVideoDefaultMaxDistance);
          } catch (const Error& e) {
            if (e.code() == ErrorCode::Cancelled) throw;
            detail["video"] = {{"error", e.what()}, {"errorCode", std::string(error_code_name(e.code()))}};
          }
        }
        if (!identical && p.value("byteDiff", true)) {
          set_phase("comparing");
          j.bytes_total += static_cast<int64_t>(sa);
          detail["byteDiff"] = bytediff_json(compare_bytes(a, b, &j.ctl, prog));
        }
        it.detail = detail;
        j.files_done = 1;  // record() adds the second
        record(std::move(it));
        extra["identical"] = identical;
      } else {
        const WalkOptions wopt = parse_walk(p);
        std::vector<WalkEntry> fa, fb;
        std::vector<WalkProblem> problems;
        walk({a}, wopt, &j.ctl, [&](WalkEntry&& e) { fa.push_back(std::move(e)); }, [&](WalkProblem&& x) { problems.push_back(std::move(x)); });
        walk({b}, wopt, &j.ctl, [&](WalkEntry&& e) { fb.push_back(std::move(e)); }, [&](WalkProblem&& x) { problems.push_back(std::move(x)); });
        std::vector<const WalkEntry*> all;
        for (auto& e : fa) all.push_back(&e);
        for (auto& e : fb) all.push_back(&e);
        for (auto* e : all) j.bytes_total += static_cast<int64_t>(e->size);
        std::vector<std::optional<DigestList>> dig(all.size());
        std::vector<std::string> errs(all.size());
        run_parallel(
            j.ctl, all.size(), [&](size_t i) { return all[i]->root; },
            [&](size_t i) {
              uint64_t streamed = 0;
              set_current(path_to_utf8(all[i]->path));
              try {
                auto r = hash_file(all[i]->path, req, &j.ctl, [&](uint64_t n) {
                  streamed += n;
                  j.bytes_done += static_cast<int64_t>(n);
                });
                dig[i] = r.digests;
              } catch (const Error& e) {
                if (e.code() == ErrorCode::Cancelled) throw;
                errs[i] = e.what();
              }
              if (streamed < all[i]->size) j.bytes_done += static_cast<int64_t>(all[i]->size - streamed);
            });
        // Pair by relative path (case-insensitive, like Windows).
        std::map<std::wstring, std::pair<int, int>> pairs;  // key -> (index in all for A, for B)
        for (size_t i = 0; i < all.size(); ++i) {
          auto& slot = pairs.try_emplace(upper_key(all[i]->relative), std::pair{-1, -1}).first->second;
          (i < fa.size() ? slot.first : slot.second) = static_cast<int>(i);
        }
        // Moved/renamed detection: identical content under a different relative path.
        std::unordered_map<std::string, std::string> only_b_by_digest;
        for (auto& [k, pr] : pairs)
          if (pr.first < 0 && pr.second >= 0 && dig[pr.second] && !dig[pr.second]->empty())
            only_b_by_digest.emplace(dig[pr.second]->front().second, all[pr.second]->relative);
        int64_t seq = 0;
        j.files_total = static_cast<int64_t>(pairs.size() + problems.size());
        for (auto& [k, pr] : pairs) {
          ItemRow it;
          it.seq = seq++;
          it.kind = "compare_pair";
          const WalkEntry* ea = pr.first >= 0 ? all[pr.first] : nullptr;
          const WalkEntry* eb = pr.second >= 0 ? all[pr.second] : nullptr;
          it.rel = (ea ? ea : eb)->relative;
          it.path = path_to_utf8((ea ? ea : eb)->path);
          it.size = static_cast<int64_t>((ea ? ea : eb)->size);
          json detail = json::object();
          auto side = [&](const WalkEntry* e, int idx) -> json {
            if (!e) return nullptr;
            json s = {{"path", path_to_utf8(e->path)}, {"size", e->size}};
            if (dig[idx]) s["digests"] = digests_json(*dig[idx]);
            if (!errs[idx].empty()) s["error"] = errs[idx];
            return s;
          };
          detail["a"] = side(ea, pr.first);
          detail["b"] = side(eb, pr.second);
          if (ea && eb) {
            if (!errs[pr.first].empty() || !errs[pr.second].empty()) {
              it.status = "error";
              it.error = !errs[pr.first].empty() ? errs[pr.first] : errs[pr.second];
            } else {
              it.status = (*dig[pr.first] == *dig[pr.second] && ea->size == eb->size) ? "match" : "mismatch";
              it.digests = digests_json(*dig[pr.first]);
            }
          } else if (ea) {
            it.status = "missing";  // present in A only
            if (dig[pr.first] && !dig[pr.first]->empty()) {
              it.digests = digests_json(*dig[pr.first]);
              if (auto m = only_b_by_digest.find(dig[pr.first]->front().second); m != only_b_by_digest.end()) {
                it.status = "moved";
                detail["movedTo"] = m->second;
              }
            }
            if (!errs[pr.first].empty()) {
              it.status = "error";
              it.error = errs[pr.first];
            }
          } else {
            it.status = "new";  // present in B only
            if (dig[pr.second]) it.digests = digests_json(*dig[pr.second]);
            if (!errs[pr.second].empty()) {
              it.status = "error";
              it.error = errs[pr.second];
            }
          }
          it.detail = detail;
          record(std::move(it));
        }
        for (auto& pr : problems) {
          ItemRow it;
          it.seq = seq++;
          it.kind = "compare_pair";
          it.path = path_to_utf8(pr.path);
          it.status = "error";
          it.error = pr.message;
          record(std::move(it));
        }
      }
    } else if (j.row.kind == "library_import") {
      const auto src = path_from_utf8(p["path"].get<std::string>());
      uint64_t size = 0;
      if (!path_exists_as_file(src, &size))
        throw Error(ErrorCode::NotFound, "The file \"" + path_to_utf8(src) + "\" does not exist or is a folder.");
      j.bytes_total = static_cast<int64_t>(size);
      std::string fmt = p.value("format", std::string("auto"));
      if (fmt == "auto") fmt = detect_library_format(src);
      set_phase("importing");
      set_current(path_to_utf8(src));
      const int64_t set_id = store_.create_hash_set(p["name"].get<std::string>(), p["classification"].get<std::string>(),
                                                    path_to_utf8(src), fmt, j.row.id);
      try {
        const LibraryImportResult r = import_library(
            src, fmt, [&](const std::vector<KnownHash>& rows) { return store_.add_known_hashes(set_id, rows); }, &j.ctl,
            [&](uint64_t done, uint64_t) { j.bytes_done = static_cast<int64_t>(done); });
        j.ctl.checkpoint();
        if (r.entries == 0)
          throw Error(ErrorCode::Corrupt,
                      "No MD5, SHA-1, SHA-256 or SHA-512 hashes were found in this file" +
                          (r.warnings.empty() ? std::string(".") : " (" + r.warnings.front() + ")"));
        store_.finish_hash_set(set_id, r.entries, r.algos);
        json algos = json::array();
        for (Algo a : r.algos) algos.push_back(std::string(algo_info(a).key));
        extra["library"] = {{"id", set_id},           {"entries", r.entries}, {"records", r.records},
                            {"skippedLines", r.skipped}, {"format", r.format},   {"algorithms", algos},
                            {"warnings", r.warnings}};
        j.files_done = r.records;
        j.files_total = r.records;
        store_.audit(j.actor, "library.imported",
                     {{"library", p["name"]}, {"classification", p["classification"]}, {"source", path_to_utf8(src)},
                      {"format", r.format}, {"entries", r.entries}});
      } catch (...) {
        try {
          store_.delete_hash_set(set_id);
        } catch (const std::exception& e) {
          log::error("library.cleanup_failed", {{"set", set_id}, {"error", e.what()}});
        }
        throw;
      }
    }
    std::lock_guard lk(j.m);
    j.row.state = j.ctl.cancelled() ? "cancelled" : "completed";
  } catch (const Error& e) {
    std::lock_guard lk(j.m);
    if (e.code() == ErrorCode::Cancelled || j.ctl.cancelled()) {
      j.row.state = "cancelled";
    } else {
      j.row.state = "failed";
      j.row.error = e.what();
    }
  } catch (const std::exception& e) {
    std::lock_guard lk(j.m);
    j.row.state = "failed";
    j.row.error = std::string("Internal error: ") + e.what();
    log::error("job.internal_error", {{"job", j.row.display_id}, {"error", e.what()}});
  }

  store_.flush();  // item statuses compared with history are counted on the writer thread
  {
    std::lock_guard lk(j.m);
    j.phase = "finished";
    j.current.clear();
    j.row.finished_utc = now_ms();
    j.row.files_total = std::max(j.files_total.load(), j.files_done.load());
    j.row.bytes_total = j.bytes_total;
    j.row.files_done = j.files_done;
    j.row.bytes_done = std::min(j.bytes_done.load(), j.bytes_total.load());
    j.row.files_failed = j.files_failed;
    j.row.mismatches = j.mismatches;
    json counts = json::object();
    for (const auto& [k, v] : j.counts) counts[k] = v;
    extra["counts"] = counts;
    if (j.known_good > 0 || j.known_bad > 0) extra["known"] = {{"good", j.known_good.load()}, {"bad", j.known_bad.load()}};
    const double secs = j.row.started_utc ? (*j.row.finished_utc - *j.row.started_utc) / 1000.0 : 0;
    extra["seconds"] = secs;
    extra["averageBytesPerSec"] = secs > 0 ? j.row.bytes_done / secs : 0;
    j.row.summary = extra;
  }
  store_.save_job(j.row);
  store_.flush();  // readers must see every item before we announce completion
  store_.audit(j.actor, "job.finished",
               {{"job", j.row.display_id}, {"state", j.row.state}, {"files", j.row.files_done},
                {"failed", j.row.files_failed}, {"mismatches", j.row.mismatches}});
  log::info("job.finished", {{"job", j.row.display_id}, {"state", j.row.state}, {"files", j.row.files_done},
                             {"bytes", j.row.bytes_done}, {"error", j.row.error}});
  emit_progress(j, true);
  notify_("job.state", job_to_json(j.row));
}

}  // namespace hv
