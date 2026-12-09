#pragma once
// Persistent state: settings, cases, jobs, result items, digest index, rehash cache and a
// hash-chained audit log. One SQLite database owned by the engine process.
//
// Writes run on a single writer thread and are committed in batches (at most ~100 ms
// apart), so recording thousands of small files does not cost one fsync each.
// Reads use a separate WAL connection and see committed data; call flush() when a
// reader must observe everything queued so far (e.g. before reporting a job complete).
#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "hashvault/algorithms.h"
#include "hashvault/image.h"
#include "hashvault/video.h"

namespace hv {

using json = nlohmann::json;

int64_t now_ms();  // Unix epoch milliseconds, UTC

namespace sql {
class Db;
class Stmt;
}

struct JobRow {
  int64_t id = 0;
  std::string display_id;      // "JOB-2026-0007"
  std::string kind;            // file_hash, verify_expected, verify_manifest, compare
  std::string state;           // queued, running, paused, completed, cancelled, failed, interrupted
  std::optional<int64_t> case_id;
  json params = json::object();
  int64_t created_utc = 0;
  std::optional<int64_t> started_utc, finished_utc;
  int64_t files_total = 0, bytes_total = 0, files_done = 0, bytes_done = 0, files_failed = 0, mismatches = 0;
  std::string device;          // e.g. "CPU · AVX2 · 12 threads"
  json summary = json::object();
  std::string error;
};

struct ItemRow {
  int64_t id = 0;
  int64_t job_id = 0;
  int64_t seq = 0;
  std::string kind;            // file, archive, manifest_entry, compare_pair
  std::string path;            // UTF-8
  std::string rel;             // relative path (folders / manifests)
  std::optional<int64_t> size, mtime;
  std::string status;          // ok, match, mismatch, changed, missing, new, error, cancelled
  std::string error;
  bool cached = false;
  double seconds = 0;
  int64_t finished_utc = 0;
  json digests = json::object();   // { "sha256": "..." }
  json detail = nullptr;           // piecewise, archive entries, expected values, previous record...
  std::string ack_by;
  std::optional<int64_t> ack_utc;
};

struct PriorRecord {
  std::string value;
  std::optional<int64_t> size, mtime;
  std::string job_display_id;
  int64_t finished_utc = 0;
};

// One entry of a hash library (known-file set such as the NIST NSRL).
struct KnownHash {
  Algo algo;
  std::vector<uint8_t> value;  // raw digest bytes
  std::string name;            // file name the source lists for it (may be empty)
};

struct KnownHit {
  int64_t set_id = 0;
  std::string set_name;
  std::string classification;  // known_good, known_bad, unknown
  Algo algo = Algo::SHA256;
  std::string name;
};

// Image hashes of one result item (table image_hashes), the source of the similarity index.
struct ImageRecord {
  int64_t item_id = 0, job_id = 0;
  std::string path;                  // read from items; ignored on insert
  std::string format;
  uint32_t width = 0, height = 0, frames = 1;
  std::optional<Hash256> pixel, meta;
  std::optional<PerceptualHashes> perceptual;
  bool thumb = false;                // a thumbnail exists for `pixel` in the thumbnail folder
};

struct ImageScope {
  std::optional<int64_t> job_id, case_id;  // both empty = every image (or video) ever hashed
};

// Video analysis of one result item (table video_files): the source of video duplicate
// groups, clip location and timeline compares.
struct VideoRecord {
  int64_t item_id = 0, job_id = 0;
  std::string path;                  // read from items; ignored on insert
  std::string container, codec;
  int width = 0, height = 0;
  int64_t duration_ms = 0;
  double fps = 0;
  int64_t frames_decoded = 0;
  std::string mode;                  // sampling mode of `frames` ("" when frames were not hashed)
  int64_t interval_ms = 0;
  int64_t frame_count = 0;           // number of sampled frames stored
  std::vector<FrameRecord> frames;   // loaded only when asked for
  std::vector<FingerprintEntry> fingerprint;
  std::optional<Hash256> thumb;      // thumbnail key (a frame hash)
};

// Packed forms stored in video_files (little-endian): frames are 65-byte records
// (i64 index, i64 pts_ms, u8 flags 1=key 2=scene, 32-byte SHA-256, u64 pHash, u64 dHash),
// fingerprints 9-byte records (u64 pHash, u8 flat).
std::vector<uint8_t> pack_frames(const std::vector<FrameRecord>& f);
std::vector<FrameRecord> unpack_frames(std::span<const uint8_t> b);
std::vector<uint8_t> pack_fingerprint(const std::vector<FingerprintEntry>& f);
std::vector<FingerprintEntry> unpack_fingerprint(std::span<const uint8_t> b);

class Store {
 public:
  explicit Store(const std::filesystem::path& db_file);
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  // Settings (JSON values).
  json settings();
  void set_setting(const std::string& key, const json& value);

  // Cases.
  json list_cases(bool include_archived);
  int64_t create_case(const std::string& code, const std::string& title);
  void update_case(int64_t id, const std::string& title, bool archived);

  // Jobs.
  JobRow create_job(const std::string& kind, const json& params, std::optional<int64_t> case_id);
  void save_job(const JobRow& j);  // async
  std::optional<JobRow> job(int64_t id);
  std::optional<JobRow> job_by_display_id(const std::string& display_id);
  std::vector<JobRow> jobs(int limit, int offset, const std::string& state_filter, std::optional<int64_t> case_id);
  int64_t count_jobs(const std::string& state_filter, std::optional<int64_t> case_id);
  void delete_job(int64_t id);
  int mark_interrupted_jobs();  // running/paused/queued at startup -> interrupted

  // Items.
  // Lookup of the latest earlier result for the item's path and an algorithm (other jobs only).
  using PriorLookup = std::function<std::optional<PriorRecord>(Algo)>;
  // Optional callbacks run on the writer thread. `before` may change the row
  // (status, detail) using the history lookup; `after` sees the stored row.
  // Comparing with history here, rather than on a reader thread, avoids reading
  // the items table while this very job is writing to it (Phase 6).
  struct ItemHooks {
    std::function<void(ItemRow&, const PriorLookup&)> before;
    std::function<void(const ItemRow&)> after;
  };
  // async; item.id is assigned by the database. `image` / `video` (optional) are stored with it.
  void add_item(ItemRow item, std::optional<ImageRecord> image = std::nullopt,
                std::optional<VideoRecord> video = std::nullopt, ItemHooks hooks = {});
  struct ItemPage {
    std::vector<ItemRow> items;
    int64_t total = 0;
  };
  ItemPage items(int64_t job_id, int64_t offset, int limit, const std::string& status_filter);
  std::optional<ItemRow> item(int64_t id);
  std::vector<std::string> finished_paths(int64_t job_id);  // for resuming interrupted jobs
  std::optional<PriorRecord> prior_digest(const std::string& path, Algo a, int64_t exclude_job_id);
  bool acknowledge(int64_t item_id, const std::string& by);
  // Items whose digest equals `value` (any algorithm), newest first.
  std::vector<ItemRow> find_by_digest(const std::string& value, int limit);

  // Rehash cache keyed by canonical path + size + modified time.
  std::optional<std::string> cache_get(const std::string& path, uint64_t size, int64_t mtime, Algo a);
  void cache_put(const std::string& path, uint64_t size, int64_t mtime, const std::vector<std::pair<Algo, std::string>>& d);
  int64_t clear_cache();

  // Hash libraries. A set becomes visible (listed, used for matching) once finish_hash_set
  // marks it complete; sets left incomplete by a crash are removed at startup.
  int64_t create_hash_set(const std::string& name, const std::string& classification, const std::string& source,
                          const std::string& format, int64_t job_id);
  int64_t add_known_hashes(int64_t set_id, const std::vector<KnownHash>& rows);  // returns rows newly added
  void finish_hash_set(int64_t set_id, int64_t entries, const std::vector<Algo>& algos);
  void delete_hash_set(int64_t set_id);
  json list_hash_sets();
  bool has_hash_sets() const { return complete_sets_.load() > 0; }
  std::vector<KnownHit> known_lookup(Algo a, const std::vector<uint8_t>& value);

  // Image hashes.
  std::vector<ImageRecord> image_records(const ImageScope& scope);
  std::optional<ImageRecord> image_record(int64_t item_id);
  // Changes whenever image rows are added or removed (cache key for similarity indexes).
  int64_t image_version() const { return image_version_.load(); }

  // Video analyses (fingerprints always; sampled frames only with `with_frames`).
  std::vector<VideoRecord> video_records(const ImageScope& scope);
  std::optional<VideoRecord> video_record(int64_t item_id, bool with_frames);
  int64_t video_version() const { return video_version_.load(); }

  // Dashboard metrics since a point in time (client's local midnight).
  json stats(int64_t since_utc_ms);

  // Audit log: each entry's hash = SHA-256(prev_hash || canonical JSON of the entry).
  void audit(const std::string& actor, const std::string& action, const json& details);  // async
  json audit_page(int64_t offset, int limit);
  json verify_audit_chain();

  void flush();  // blocks until every queued write is committed

 private:
  using Op = std::function<void(sql::Db&)>;
  void enqueue(Op op);
  template <class R>
  R run_sync(std::function<R(sql::Db&)> fn);
  void writer_loop();
  void migrate(sql::Db& db);
  ItemRow read_item_row(void* stmt);

  std::filesystem::path file_;
  std::unique_ptr<sql::Db> writer_db_;
  std::unique_ptr<sql::Db> reader_db_;
  std::mutex reader_m_;

  // Per-file lookups (cache, history, hash libraries) run on every reader
  // thread, so they use a pool of read connections with prepared statements
  // kept open instead of the single shared reader (Phase 6).
  struct Lookup;
  class LookupLease;
  LookupLease lease();
  std::mutex lookup_m_;
  std::vector<std::unique_ptr<Lookup>> lookups_;  // idle connections
  // Writer thread only: statements run once per item stay prepared.
  std::unordered_map<const char*, std::unique_ptr<sql::Stmt>> writer_stmts_;
  sql::Stmt& writer_stmt(sql::Db& db, const char* sql);

  std::mutex q_m_;
  std::condition_variable q_cv_, idle_cv_;
  std::deque<Op> queue_;
  std::vector<std::function<void(std::exception_ptr)>> after_commit_;  // writer thread only
  bool busy_ = false;
  bool stop_ = false;
  std::atomic<int64_t> complete_sets_{0};
  std::atomic<int64_t> image_version_{0};
  std::atomic<int64_t> video_version_{0};
  std::thread writer_;
};

}  // namespace hv
