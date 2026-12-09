#include "hashvault/store.h"

#include <chrono>
#include <ctime>

#include "hashvault/error.h"
#include "hashvault/log.h"
#include "hashvault/sqlite.h"
#include "hashvault/text.h"

namespace hv {

int64_t now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

namespace {

constexpr int kSchemaVersion = 4;

// v4: video analyses. Sampled frames and the per-second fingerprint are packed BLOBs
// (see pack_frames / pack_fingerprint); they are always read whole for one video.
constexpr const char* kSchemaV4 = R"sql(
CREATE TABLE video_files(
  item_id        INTEGER PRIMARY KEY REFERENCES items(id) ON DELETE CASCADE,
  job_id         INTEGER NOT NULL,
  container      TEXT NOT NULL,
  codec          TEXT NOT NULL,
  width          INTEGER NOT NULL,
  height         INTEGER NOT NULL,
  duration_ms    INTEGER NOT NULL,
  fps            REAL NOT NULL,
  frames_decoded INTEGER NOT NULL,
  mode           TEXT NOT NULL,
  interval_ms    INTEGER NOT NULL DEFAULT 0,
  frame_count    INTEGER NOT NULL DEFAULT 0,
  frames         BLOB,
  fingerprint    BLOB,
  thumb          BLOB
);
CREATE INDEX video_files_job ON video_files(job_id);
)sql";

// v3: image hashes. 64-bit perceptual hashes are stored as INTEGER (same bits, signed);
// SHA-256 and PDQ values as 32-byte BLOBs.
constexpr const char* kSchemaV3 = R"sql(
CREATE TABLE image_hashes(
  item_id      INTEGER PRIMARY KEY REFERENCES items(id) ON DELETE CASCADE,
  job_id       INTEGER NOT NULL,
  format       TEXT NOT NULL,
  width        INTEGER NOT NULL,
  height       INTEGER NOT NULL,
  frames       INTEGER NOT NULL DEFAULT 1,
  pixel_sha256 BLOB,
  meta_sha256  BLOB,
  ahash        INTEGER,
  dhash        INTEGER,
  phash        INTEGER,
  whash        INTEGER,
  pdq          BLOB,
  pdq_quality  INTEGER,
  thumb        INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX image_hashes_job ON image_hashes(job_id);
CREATE INDEX image_hashes_pixel ON image_hashes(pixel_sha256);
)sql";

// v2: hash libraries. Digests are stored as raw bytes; (value, algo) leads the key so a
// lookup is one index seek even with hundreds of millions of NSRL rows.
constexpr const char* kSchemaV2 = R"sql(
CREATE TABLE hash_sets(
  id             INTEGER PRIMARY KEY,
  name           TEXT NOT NULL,
  classification TEXT NOT NULL CHECK(classification IN ('known_good','known_bad','unknown')),
  source         TEXT NOT NULL,
  format         TEXT NOT NULL,
  algorithms     TEXT NOT NULL DEFAULT '[]',
  entries        INTEGER NOT NULL DEFAULT 0,
  imported_utc   INTEGER NOT NULL,
  job_id         INTEGER,
  complete       INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE known_hashes(
  value  BLOB NOT NULL,
  algo   TEXT NOT NULL,
  set_id INTEGER NOT NULL REFERENCES hash_sets(id) ON DELETE CASCADE,
  name   TEXT NOT NULL DEFAULT '',
  PRIMARY KEY(value, algo, set_id)
) WITHOUT ROWID;
)sql";

constexpr const char* kSchemaV1 = R"sql(
CREATE TABLE settings(
  key   TEXT PRIMARY KEY,
  value TEXT NOT NULL
);
CREATE TABLE cases(
  id          INTEGER PRIMARY KEY,
  code        TEXT NOT NULL UNIQUE,
  title       TEXT NOT NULL,
  created_utc INTEGER NOT NULL,
  archived    INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE jobs(
  id           INTEGER PRIMARY KEY,
  display_id   TEXT NOT NULL UNIQUE,
  kind         TEXT NOT NULL,
  state        TEXT NOT NULL,
  case_id      INTEGER REFERENCES cases(id) ON DELETE SET NULL,
  params       TEXT NOT NULL,
  created_utc  INTEGER NOT NULL,
  started_utc  INTEGER,
  finished_utc INTEGER,
  files_total  INTEGER NOT NULL DEFAULT 0,
  bytes_total  INTEGER NOT NULL DEFAULT 0,
  files_done   INTEGER NOT NULL DEFAULT 0,
  bytes_done   INTEGER NOT NULL DEFAULT 0,
  files_failed INTEGER NOT NULL DEFAULT 0,
  mismatches   INTEGER NOT NULL DEFAULT 0,
  device       TEXT NOT NULL DEFAULT '',
  summary      TEXT NOT NULL DEFAULT '{}',
  error        TEXT NOT NULL DEFAULT ''
);
CREATE INDEX jobs_created ON jobs(created_utc);
CREATE TABLE items(
  id               INTEGER PRIMARY KEY,
  job_id           INTEGER NOT NULL REFERENCES jobs(id) ON DELETE CASCADE,
  seq              INTEGER NOT NULL,
  kind             TEXT NOT NULL,
  path             TEXT NOT NULL,
  rel              TEXT NOT NULL DEFAULT '',
  size             INTEGER,
  mtime            INTEGER,
  status           TEXT NOT NULL,
  error            TEXT NOT NULL DEFAULT '',
  cached           INTEGER NOT NULL DEFAULT 0,
  seconds          REAL NOT NULL DEFAULT 0,
  finished_utc     INTEGER NOT NULL,
  digests          TEXT NOT NULL DEFAULT '{}',
  detail           TEXT,
  acknowledged_by  TEXT NOT NULL DEFAULT '',
  acknowledged_utc INTEGER
);
CREATE INDEX items_job ON items(job_id, seq);
CREATE INDEX items_path ON items(path);
CREATE INDEX items_finished ON items(finished_utc);
CREATE INDEX items_status ON items(status) WHERE status IN ('mismatch','changed');
CREATE TABLE digests(
  item_id INTEGER NOT NULL REFERENCES items(id) ON DELETE CASCADE,
  algo    TEXT NOT NULL,
  value   TEXT NOT NULL,
  PRIMARY KEY(item_id, algo)
) WITHOUT ROWID;
CREATE INDEX digests_value ON digests(value);
CREATE TABLE file_cache(
  path       TEXT NOT NULL,
  algo       TEXT NOT NULL,
  size       INTEGER NOT NULL,
  mtime      INTEGER NOT NULL,
  value      TEXT NOT NULL,
  hashed_utc INTEGER NOT NULL,
  PRIMARY KEY(path, algo)
) WITHOUT ROWID;
CREATE TABLE audit_log(
  id        INTEGER PRIMARY KEY,
  ts_utc    INTEGER NOT NULL,
  actor     TEXT NOT NULL,
  action    TEXT NOT NULL,
  details   TEXT NOT NULL,
  prev_hash TEXT NOT NULL,
  hash      TEXT NOT NULL
);
-- Append-only. The hash chain detects edits made by other tools; these triggers stop
-- accidental edits through this database connection.
CREATE TRIGGER audit_log_no_update BEFORE UPDATE ON audit_log
  BEGIN SELECT RAISE(ABORT, 'audit log is append-only'); END;
CREATE TRIGGER audit_log_no_delete BEFORE DELETE ON audit_log
  BEGIN SELECT RAISE(ABORT, 'audit log is append-only'); END;
)sql";

const std::string kGenesis(64, '0');

std::string audit_hash(const std::string& prev, int64_t id, int64_t ts, const std::string& actor,
                       const std::string& action, const std::string& details) {
  // Canonical form: compact JSON with keys in fixed order (nlohmann::ordered_json keeps insertion order).
  nlohmann::ordered_json e;
  e["id"] = id;
  e["ts"] = ts;
  e["actor"] = actor;
  e["action"] = action;
  e["details"] = details;
  const std::string payload = prev + e.dump();
  return to_hex(hash_bytes(Algo::SHA256, {reinterpret_cast<const uint8_t*>(payload.data()), payload.size()}));
}

json parse_json(const std::string& s, json fallback) {
  if (s.empty()) return fallback;
  auto j = json::parse(s, nullptr, false);
  return j.is_discarded() ? fallback : j;
}

JobRow read_job(sql::Stmt& s) {
  JobRow j;
  j.id = s.i64(0);
  j.display_id = s.text(1);
  j.kind = s.text(2);
  j.state = s.text(3);
  j.case_id = s.opt_i64(4);
  j.params = parse_json(s.text(5), json::object());
  j.created_utc = s.i64(6);
  j.started_utc = s.opt_i64(7);
  j.finished_utc = s.opt_i64(8);
  j.files_total = s.i64(9);
  j.bytes_total = s.i64(10);
  j.files_done = s.i64(11);
  j.bytes_done = s.i64(12);
  j.files_failed = s.i64(13);
  j.mismatches = s.i64(14);
  j.device = s.text(15);
  j.summary = parse_json(s.text(16), json::object());
  j.error = s.text(17);
  return j;
}

constexpr const char* kJobCols =
    "id,display_id,kind,state,case_id,params,created_utc,started_utc,finished_utc,files_total,bytes_total,"
    "files_done,bytes_done,files_failed,mismatches,device,summary,error";
constexpr const char* kItemCols =
    "id,job_id,seq,kind,path,rel,size,mtime,status,error,cached,seconds,finished_utc,digests,detail,"
    "acknowledged_by,acknowledged_utc";

}  // namespace

ItemRow Store::read_item_row(void* p) {
  auto& s = *static_cast<sql::Stmt*>(p);
  ItemRow r;
  r.id = s.i64(0);
  r.job_id = s.i64(1);
  r.seq = s.i64(2);
  r.kind = s.text(3);
  r.path = s.text(4);
  r.rel = s.text(5);
  r.size = s.opt_i64(6);
  r.mtime = s.opt_i64(7);
  r.status = s.text(8);
  r.error = s.text(9);
  r.cached = s.i64(10) != 0;
  r.seconds = s.f64(11);
  r.finished_utc = s.i64(12);
  r.digests = parse_json(s.text(13), json::object());
  r.detail = s.is_null(14) ? json(nullptr) : parse_json(s.text(14), nullptr);
  r.ack_by = s.text(15);
  r.ack_utc = s.opt_i64(16);
  return r;
}

// The latest earlier result for a path and algorithm, from any other job.
constexpr const char* kPriorSql =
    "SELECT d.value, i.size, i.mtime, j.display_id, i.finished_utc FROM items i "
    "JOIN digests d ON d.item_id=i.id JOIN jobs j ON j.id=i.job_id "
    "WHERE i.path=?1 AND d.algo=?2 AND i.job_id<>?3 AND i.kind='file' AND i.status<>'error' "
    "ORDER BY i.id DESC LIMIT 1";

struct Store::Lookup {
  explicit Lookup(const std::filesystem::path& f)
      : db(f),
        cache(db, "SELECT value FROM file_cache WHERE path=?1 AND algo=?2 AND size=?3 AND mtime=?4"),
        prior(db, kPriorSql),
        known(db,
              "SELECT k.set_id, h.name, h.classification, k.name FROM known_hashes k JOIN hash_sets h ON h.id=k.set_id "
              "WHERE k.value=?1 AND k.algo=?2 AND h.complete=1 ORDER BY h.classification='known_bad' DESC, h.id") {}
  sql::Db db;
  sql::Stmt cache, prior, known;
};

// Borrows an idle lookup connection and returns it on destruction. Resetting
// the statement on return ends its read transaction so the WAL can checkpoint.
class Store::LookupLease {
 public:
  LookupLease(Store& s, std::unique_ptr<Lookup> l) : s_(s), l_(std::move(l)) {}
  LookupLease(LookupLease&&) = default;
  ~LookupLease() {
    if (!l_) return;
    l_->cache.reset();
    l_->prior.reset();
    l_->known.reset();
    std::lock_guard lk(s_.lookup_m_);
    s_.lookups_.push_back(std::move(l_));
  }
  Lookup* operator->() { return l_.get(); }

 private:
  Store& s_;
  std::unique_ptr<Lookup> l_;
};

Store::LookupLease Store::lease() {
  {
    std::lock_guard lk(lookup_m_);
    if (!lookups_.empty()) {
      auto l = std::move(lookups_.back());
      lookups_.pop_back();
      return LookupLease(*this, std::move(l));
    }
  }
  return LookupLease(*this, std::make_unique<Lookup>(file_));
}

sql::Stmt& Store::writer_stmt(sql::Db& db, const char* sql) {
  auto& p = writer_stmts_[sql];
  if (!p) p = std::make_unique<sql::Stmt>(db, sql);
  p->reset();  // clears any state left by an operation that threw part-way
  return *p;
}

Store::Store(const std::filesystem::path& db_file) : file_(db_file) {
  std::error_code ec;
  std::filesystem::create_directories(db_file.parent_path(), ec);
  writer_db_ = std::make_unique<sql::Db>(db_file);
  migrate(*writer_db_);
  reader_db_ = std::make_unique<sql::Db>(db_file);
  writer_ = std::thread([this] { writer_loop(); });
}

Store::~Store() {
  {
    std::lock_guard lk(q_m_);
    stop_ = true;
  }
  q_cv_.notify_all();
  if (writer_.joinable()) writer_.join();
}

void Store::migrate(sql::Db& db) {
  sql::Stmt v(db, "PRAGMA user_version");
  v.step();
  const int64_t ver = v.i64(0);
  v.reset();
  if (ver > kSchemaVersion)
    throw Error(ErrorCode::Unsupported,
                "The HashVault database was created by a newer version of HashVault. Update HashVault to open it.");
  if (ver < 1) {
    sql::Transaction t(db);
    db.exec(kSchemaV1);
    db.exec("PRAGMA user_version = 1");
    t.commit();
  }
  if (ver < 2) {
    sql::Transaction t(db);
    db.exec(kSchemaV2);
    db.exec("PRAGMA user_version = 2");
    t.commit();
  }
  if (ver < 3) {
    sql::Transaction t(db);
    db.exec(kSchemaV3);
    db.exec("PRAGMA user_version = 3");
    t.commit();
  }
  if (ver < 4) {
    sql::Transaction t(db);
    db.exec(kSchemaV4);
    db.exec("PRAGMA user_version = 4");
    t.commit();
  }
  // Imports that never finished (engine crashed or was killed) leave partial sets behind.
  // (Checked first: the delete scans the whole known_hashes table.)
  bool partial = false;
  {
    sql::Stmt q(db, "SELECT 1 FROM hash_sets WHERE complete=0 LIMIT 1");
    partial = q.step();
  }
  if (partial) {
    sql::Transaction t(db);
    db.exec("DELETE FROM hash_sets WHERE complete=0");  // cascades to known_hashes
    t.commit();
  }
  sql::Stmt c(db, "SELECT COUNT(*) FROM hash_sets WHERE complete=1");
  c.step();
  complete_sets_ = c.i64(0);
}

void Store::writer_loop() {
  for (;;) {
    std::deque<Op> batch;
    {
      std::unique_lock lk(q_m_);
      q_cv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
      if (queue_.empty() && stop_) break;
      // Small delay lets bursts of item inserts share one transaction.
      if (!stop_ && queue_.size() < 256) q_cv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return stop_ || queue_.size() >= 256; });
      batch.swap(queue_);
      busy_ = true;
    }
    std::exception_ptr commit_error;
    try {
      sql::Transaction t(*writer_db_);
      for (auto& op : batch) {
        // Each operation is atomic on its own: a failing one is rolled back without
        // losing the rest of the batch.
        writer_db_->exec("SAVEPOINT op");
        try {
          op(*writer_db_);
          writer_db_->exec("RELEASE op");
        } catch (const std::exception& e) {
          writer_db_->exec("ROLLBACK TO op");
          writer_db_->exec("RELEASE op");
          log::error("store.write_failed", {{"error", e.what()}});
        }
      }
      t.commit();
    } catch (const std::exception& e) {
      commit_error = std::current_exception();
      log::error("store.commit_failed", {{"error", e.what()}, {"ops", batch.size()}});
    }
    // Synchronous callers learn the outcome only once it is durable and visible to readers.
    auto completions = std::move(after_commit_);
    after_commit_.clear();
    for (auto& c : completions) c(commit_error);
    {
      std::lock_guard lk(q_m_);
      busy_ = false;
    }
    idle_cv_.notify_all();
  }
}

void Store::enqueue(Op op) {
  {
    std::lock_guard lk(q_m_);
    queue_.push_back(std::move(op));
  }
  q_cv_.notify_one();
}

template <class R>
R Store::run_sync(std::function<R(sql::Db&)> fn) {
  auto prom = std::make_shared<std::promise<R>>();
  auto fut = prom->get_future();
  enqueue([this, fn = std::move(fn), prom](sql::Db& db) {
    // Runs on the writer thread inside the batch transaction. The promise is fulfilled
    // after COMMIT (see writer_loop), so the caller's next read sees this write.
    try {
      if constexpr (std::is_void_v<R>) {
        fn(db);
        after_commit_.push_back([prom](std::exception_ptr e) { e ? prom->set_exception(e) : prom->set_value(); });
      } else {
        auto value = std::make_shared<R>(fn(db));
        after_commit_.push_back([prom, value](std::exception_ptr e) {
          e ? prom->set_exception(e) : prom->set_value(std::move(*value));
        });
      }
    } catch (...) {
      auto err = std::current_exception();
      after_commit_.push_back([prom, err](std::exception_ptr) { prom->set_exception(err); });
      throw;  // roll back this operation's savepoint
    }
  });
  return fut.get();
}

void Store::flush() {
  std::unique_lock lk(q_m_);
  idle_cv_.wait(lk, [&] { return queue_.empty() && !busy_; });
}

// ---------------- settings ----------------
json Store::settings() {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, "SELECT key, value FROM settings");
  json out = json::object();
  while (s.step()) out[s.text(0)] = parse_json(s.text(1), nullptr);
  return out;
}

void Store::set_setting(const std::string& key, const json& value) {
  run_sync<void>([key, v = value.dump()](sql::Db& db) {
    sql::Stmt s(db, "INSERT INTO settings(key,value) VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    s.bind(1, key).bind(2, v).run();
  });
}

// ---------------- cases ----------------
json Store::list_cases(bool include_archived) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_,
              "SELECT c.id, c.code, c.title, c.created_utc, c.archived, "
              "(SELECT COUNT(*) FROM jobs j WHERE j.case_id=c.id) FROM cases c "
              "WHERE ?1 OR c.archived=0 ORDER BY c.created_utc DESC");
  s.bind(1, include_archived ? 1 : 0);
  json out = json::array();
  while (s.step())
    out.push_back({{"id", s.i64(0)}, {"code", s.text(1)}, {"title", s.text(2)}, {"createdUtc", s.i64(3)},
                   {"archived", s.i64(4) != 0}, {"jobCount", s.i64(5)}});
  return out;
}

int64_t Store::create_case(const std::string& code, const std::string& title) {
  return run_sync<int64_t>([code, title](sql::Db& db) {
    sql::Stmt s(db, "INSERT INTO cases(code,title,created_utc) VALUES(?1,?2,?3)");
    try {
      s.bind(1, code).bind(2, title).bind(3, now_ms()).run();
    } catch (const Error&) {
      throw Error(ErrorCode::InvalidArgument, "A case with the code \"" + code + "\" already exists.");
    }
    return db.last_insert_id();
  });
}

void Store::update_case(int64_t id, const std::string& title, bool archived) {
  run_sync<void>([=](sql::Db& db) {
    sql::Stmt s(db, "UPDATE cases SET title=?2, archived=?3 WHERE id=?1");
    s.bind(1, id).bind(2, title).bind(3, archived ? 1 : 0).run();
    if (db.changes() == 0) throw Error(ErrorCode::NotFound, "Case not found.");
  });
}

// ---------------- jobs ----------------
JobRow Store::create_job(const std::string& kind, const json& params, std::optional<int64_t> case_id) {
  return run_sync<JobRow>([=](sql::Db& db) {
    JobRow j;
    j.kind = kind;
    j.state = "queued";
    j.case_id = case_id;
    j.params = params;
    j.created_utc = now_ms();
    const std::time_t t = static_cast<std::time_t>(j.created_utc / 1000);
    std::tm tm{};
    gmtime_s(&tm, &t);
    const int year = tm.tm_year + 1900;
    const std::string prefix = "JOB-" + std::to_string(year) + "-";
    sql::Stmt n(db, "SELECT COALESCE(MAX(CAST(SUBSTR(display_id, 10) AS INTEGER)), 0) FROM jobs WHERE display_id LIKE ?1");
    n.bind(1, prefix + "%");
    n.step();
    const int64_t next = n.i64(0) + 1;
    n.reset();
    char buf[32];
    std::snprintf(buf, sizeof buf, "%s%04lld", prefix.c_str(), static_cast<long long>(next));
    j.display_id = buf;
    sql::Stmt s(db, "INSERT INTO jobs(display_id,kind,state,case_id,params,created_utc) VALUES(?1,?2,?3,?4,?5,?6)");
    s.bind(1, j.display_id).bind(2, j.kind).bind(3, j.state).bind(4, j.case_id).bind(5, j.params.dump()).bind(6, j.created_utc);
    s.run();
    j.id = db.last_insert_id();
    return j;
  });
}

void Store::save_job(const JobRow& j) {
  enqueue([j](sql::Db& db) {
    sql::Stmt s(db,
                "UPDATE jobs SET state=?2, started_utc=?3, finished_utc=?4, files_total=?5, bytes_total=?6, "
                "files_done=?7, bytes_done=?8, files_failed=?9, mismatches=?10, device=?11, summary=?12, error=?13 "
                "WHERE id=?1");
    s.bind(1, j.id).bind(2, j.state).bind(3, j.started_utc).bind(4, j.finished_utc).bind(5, j.files_total);
    s.bind(6, j.bytes_total).bind(7, j.files_done).bind(8, j.bytes_done).bind(9, j.files_failed);
    s.bind(10, j.mismatches).bind(11, j.device).bind(12, j.summary.dump()).bind(13, j.error);
    s.run();
  });
}

std::optional<JobRow> Store::job(int64_t id) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kJobCols + " FROM jobs WHERE id=?1");
  s.bind(1, id);
  if (!s.step()) return std::nullopt;
  return read_job(s);
}

std::optional<JobRow> Store::job_by_display_id(const std::string& d) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kJobCols + " FROM jobs WHERE display_id=?1");
  s.bind(1, d);
  if (!s.step()) return std::nullopt;
  return read_job(s);
}

std::vector<JobRow> Store::jobs(int limit, int offset, const std::string& state, std::optional<int64_t> case_id) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kJobCols +
                               " FROM jobs WHERE (?1='' OR state=?1) AND (?2 IS NULL OR case_id=?2) "
                               "ORDER BY id DESC LIMIT ?3 OFFSET ?4");
  s.bind(1, state).bind(2, case_id).bind(3, limit).bind(4, offset);
  std::vector<JobRow> out;
  while (s.step()) out.push_back(read_job(s));
  return out;
}

int64_t Store::count_jobs(const std::string& state, std::optional<int64_t> case_id) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, "SELECT COUNT(*) FROM jobs WHERE (?1='' OR state=?1) AND (?2 IS NULL OR case_id=?2)");
  s.bind(1, state).bind(2, case_id);
  s.step();
  return s.i64(0);
}

void Store::delete_job(int64_t id) {
  run_sync<void>([id](sql::Db& db) {
    sql::Stmt s(db, "DELETE FROM jobs WHERE id=?1 AND state NOT IN ('running','paused','queued')");
    s.bind(1, id).run();
    if (db.changes() == 0) throw Error(ErrorCode::InvalidArgument, "Only finished jobs can be deleted.");
  });
  ++image_version_;  // its image and video rows went with it (ON DELETE CASCADE)
  ++video_version_;
}

int Store::mark_interrupted_jobs() {
  return run_sync<int>([](sql::Db& db) {
    sql::Stmt s(db, "UPDATE jobs SET state='interrupted' WHERE state IN ('running','paused','queued')");
    s.run();
    return db.changes();
  });
}

// ---------------- items ----------------
void Store::add_item(ItemRow r, std::optional<ImageRecord> image, std::optional<VideoRecord> video, ItemHooks hooks) {
  enqueue([this, r = std::move(r), image = std::move(image), video = std::move(video),
           hooks = std::move(hooks)](sql::Db& db) mutable {
    if (hooks.before) {
      const PriorLookup prior = [&](Algo a) -> std::optional<PriorRecord> {
        auto& q = writer_stmt(db, kPriorSql);
        q.bind(1, r.path).bind(2, std::string(algo_info(a).key)).bind(3, r.job_id);
        std::optional<PriorRecord> out;
        if (q.step()) out = PriorRecord{q.text(0), q.opt_i64(1), q.opt_i64(2), q.text(3), q.i64(4)};
        q.reset();
        return out;
      };
      hooks.before(r, prior);
    }
    auto& s = writer_stmt(db,
                          "INSERT INTO items(job_id,seq,kind,path,rel,size,mtime,status,error,cached,seconds,"
                          "finished_utc,digests,detail) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14)");
    s.bind(1, r.job_id).bind(2, r.seq).bind(3, r.kind).bind(4, r.path).bind(5, r.rel).bind(6, r.size).bind(7, r.mtime);
    s.bind(8, r.status).bind(9, r.error).bind(10, r.cached ? 1 : 0).bind(11, r.seconds).bind(12, r.finished_utc);
    s.bind(13, r.digests.dump());
    if (r.detail.is_null()) s.bind_null(14);
    else s.bind(14, r.detail.dump(-1, ' ', false, json::error_handler_t::replace));
    s.run();
    const int64_t id = db.last_insert_id();
    if (r.digests.is_object() && !r.digests.empty()) {
      auto& d = writer_stmt(db, "INSERT OR REPLACE INTO digests(item_id,algo,value) VALUES(?1,?2,?3)");
      for (auto it = r.digests.begin(); it != r.digests.end(); ++it) {
        if (!it.value().is_string()) continue;
        d.bind(1, id).bind(2, it.key()).bind(3, it.value().get<std::string>());
        d.run();
      }
    }
    if (image) {
      sql::Stmt s2(db,
                   "INSERT INTO image_hashes(item_id,job_id,format,width,height,frames,pixel_sha256,meta_sha256,ahash,dhash,"
                   "phash,whash,pdq,pdq_quality,thumb) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15)");
      s2.bind(1, id).bind(2, r.job_id).bind(3, image->format).bind(4, int64_t{image->width}).bind(5, int64_t{image->height});
      s2.bind(6, int64_t{image->frames});
      auto blob32 = [&](int i, const std::optional<Hash256>& h) {
        if (h) s2.bind_blob(i, h->data(), h->size());
        else s2.bind_null(i);
      };
      blob32(7, image->pixel);
      blob32(8, image->meta);
      if (image->perceptual) {
        const auto& p = *image->perceptual;
        s2.bind(9, static_cast<int64_t>(p.ahash)).bind(10, static_cast<int64_t>(p.dhash));
        s2.bind(11, static_cast<int64_t>(p.phash)).bind(12, static_cast<int64_t>(p.whash));
        s2.bind_blob(13, p.pdq.data(), p.pdq.size()).bind(14, int64_t{p.pdq_quality});
      } else {
        for (int i = 9; i <= 14; ++i) s2.bind_null(i);
      }
      s2.bind(15, image->thumb ? 1 : 0);
      s2.run();
      ++image_version_;
    }
    if (video) {
      sql::Stmt s3(db,
                   "INSERT INTO video_files(item_id,job_id,container,codec,width,height,duration_ms,fps,frames_decoded,mode,"
                   "interval_ms,frame_count,frames,fingerprint,thumb) "
                   "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15)");
      const VideoRecord& v = *video;
      s3.bind(1, id).bind(2, r.job_id).bind(3, v.container).bind(4, v.codec).bind(5, int64_t{v.width});
      s3.bind(6, int64_t{v.height}).bind(7, v.duration_ms).bind(8, v.fps).bind(9, v.frames_decoded).bind(10, v.mode);
      s3.bind(11, v.interval_ms).bind(12, static_cast<int64_t>(v.frames.size()));
      const auto fb = pack_frames(v.frames);
      const auto pb = pack_fingerprint(v.fingerprint);
      if (fb.empty()) s3.bind_null(13);
      else s3.bind_blob(13, fb.data(), fb.size());
      if (pb.empty()) s3.bind_null(14);
      else s3.bind_blob(14, pb.data(), pb.size());
      if (v.thumb) s3.bind_blob(15, v.thumb->data(), v.thumb->size());
      else s3.bind_null(15);
      s3.run();
      ++video_version_;
    }
    if (hooks.after) {
      r.id = id;
      hooks.after(r);
    }
  });
}

// ---------------- video records ----------------
namespace {

void put_le(std::vector<uint8_t>& o, uint64_t v, int n) {
  for (int i = 0; i < n; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint64_t get_le(const uint8_t* p, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; ++i) v |= uint64_t{p[i]} << (8 * i);
  return v;
}
constexpr size_t kFrameRec = 65, kFpRec = 9;

}  // namespace

std::vector<uint8_t> pack_frames(const std::vector<FrameRecord>& f) {
  std::vector<uint8_t> o;
  o.reserve(f.size() * kFrameRec);
  for (const auto& r : f) {
    put_le(o, static_cast<uint64_t>(r.index), 8);
    put_le(o, static_cast<uint64_t>(r.pts_ms), 8);
    o.push_back(static_cast<uint8_t>((r.key ? 1 : 0) | (r.scene ? 2 : 0)));
    o.insert(o.end(), r.sha256.begin(), r.sha256.end());
    put_le(o, r.phash, 8);
    put_le(o, r.dhash, 8);
  }
  return o;
}

std::vector<FrameRecord> unpack_frames(std::span<const uint8_t> b) {
  std::vector<FrameRecord> out;
  out.reserve(b.size() / kFrameRec);
  for (size_t off = 0; off + kFrameRec <= b.size(); off += kFrameRec) {
    const uint8_t* p = b.data() + off;
    FrameRecord r;
    r.index = static_cast<int64_t>(get_le(p, 8));
    r.pts_ms = static_cast<int64_t>(get_le(p + 8, 8));
    r.key = (p[16] & 1) != 0;
    r.scene = (p[16] & 2) != 0;
    std::copy(p + 17, p + 49, r.sha256.begin());
    r.phash = get_le(p + 49, 8);
    r.dhash = get_le(p + 57, 8);
    out.push_back(r);
  }
  return out;
}

std::vector<uint8_t> pack_fingerprint(const std::vector<FingerprintEntry>& f) {
  std::vector<uint8_t> o;
  o.reserve(f.size() * kFpRec);
  for (const auto& e : f) {
    put_le(o, e.phash, 8);
    o.push_back(e.flat ? 1 : 0);
  }
  return o;
}

std::vector<FingerprintEntry> unpack_fingerprint(std::span<const uint8_t> b) {
  std::vector<FingerprintEntry> out;
  out.reserve(b.size() / kFpRec);
  for (size_t off = 0; off + kFpRec <= b.size(); off += kFpRec) out.push_back({get_le(b.data() + off, 8), b[off + 8] != 0});
  return out;
}

namespace {

constexpr const char* kVideoCols =
    "v.item_id,v.job_id,i.path,v.container,v.codec,v.width,v.height,v.duration_ms,v.fps,v.frames_decoded,v.mode,"
    "v.interval_ms,v.frame_count,v.fingerprint,v.thumb";

VideoRecord read_video(sql::Stmt& s) {
  VideoRecord r;
  r.item_id = s.i64(0);
  r.job_id = s.i64(1);
  r.path = s.text(2);
  r.container = s.text(3);
  r.codec = s.text(4);
  r.width = static_cast<int>(s.i64(5));
  r.height = static_cast<int>(s.i64(6));
  r.duration_ms = s.i64(7);
  r.fps = s.f64(8);
  r.frames_decoded = s.i64(9);
  r.mode = s.text(10);
  r.interval_ms = s.i64(11);
  r.frame_count = s.i64(12);
  if (!s.is_null(13)) r.fingerprint = unpack_fingerprint(s.blob(13));
  if (!s.is_null(14)) {
    const auto b = s.blob(14);
    if (b.size() == 32) {
      Hash256 h;
      std::copy(b.begin(), b.end(), h.begin());
      r.thumb = h;
    }
  }
  return r;
}

}  // namespace

std::vector<VideoRecord> Store::video_records(const ImageScope& scope) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kVideoCols +
                               " FROM video_files v JOIN items i ON i.id=v.item_id JOIN jobs j ON j.id=v.job_id"
                               " WHERE (?1 IS NULL OR v.job_id=?1) AND (?2 IS NULL OR j.case_id=?2) ORDER BY v.item_id");
  s.bind(1, scope.job_id).bind(2, scope.case_id);
  std::vector<VideoRecord> out;
  while (s.step()) out.push_back(read_video(s));
  return out;
}

std::optional<VideoRecord> Store::video_record(int64_t item_id, bool with_frames) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kVideoCols +
                               ",v.frames FROM video_files v JOIN items i ON i.id=v.item_id WHERE v.item_id=?1");
  s.bind(1, item_id);
  if (!s.step()) return std::nullopt;
  VideoRecord r = read_video(s);
  if (with_frames && !s.is_null(15)) r.frames = unpack_frames(s.blob(15));
  return r;
}

namespace {

constexpr const char* kImageCols =
    "h.item_id,h.job_id,i.path,h.format,h.width,h.height,h.frames,h.pixel_sha256,h.meta_sha256,h.ahash,h.dhash,h.phash,"
    "h.whash,h.pdq,h.pdq_quality,h.thumb";

ImageRecord read_image(sql::Stmt& s) {
  ImageRecord r;
  r.item_id = s.i64(0);
  r.job_id = s.i64(1);
  r.path = s.text(2);
  r.format = s.text(3);
  r.width = static_cast<uint32_t>(s.i64(4));
  r.height = static_cast<uint32_t>(s.i64(5));
  r.frames = static_cast<uint32_t>(s.i64(6));
  auto h32 = [&](int c) -> std::optional<Hash256> {
    if (s.is_null(c)) return std::nullopt;
    const auto b = s.blob(c);
    if (b.size() != 32) return std::nullopt;
    Hash256 h;
    std::copy(b.begin(), b.end(), h.begin());
    return h;
  };
  r.pixel = h32(7);
  r.meta = h32(8);
  if (!s.is_null(9)) {
    PerceptualHashes p;
    p.ahash = static_cast<uint64_t>(s.i64(9));
    p.dhash = static_cast<uint64_t>(s.i64(10));
    p.phash = static_cast<uint64_t>(s.i64(11));
    p.whash = static_cast<uint64_t>(s.i64(12));
    if (auto pdq = h32(13)) p.pdq = *pdq;
    p.pdq_quality = static_cast<int>(s.i64(14));
    r.perceptual = p;
  }
  r.thumb = s.i64(15) != 0;
  return r;
}

}  // namespace

std::vector<ImageRecord> Store::image_records(const ImageScope& scope) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kImageCols +
                               " FROM image_hashes h JOIN items i ON i.id=h.item_id JOIN jobs j ON j.id=h.job_id"
                               " WHERE (?1 IS NULL OR h.job_id=?1) AND (?2 IS NULL OR j.case_id=?2) ORDER BY h.item_id");
  s.bind(1, scope.job_id).bind(2, scope.case_id);
  std::vector<ImageRecord> out;
  while (s.step()) out.push_back(read_image(s));
  return out;
}

std::optional<ImageRecord> Store::image_record(int64_t item_id) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kImageCols +
                               " FROM image_hashes h JOIN items i ON i.id=h.item_id WHERE h.item_id=?1");
  s.bind(1, item_id);
  if (!s.step()) return std::nullopt;
  return read_image(s);
}

Store::ItemPage Store::items(int64_t job_id, int64_t offset, int limit, const std::string& status) {
  std::lock_guard lk(reader_m_);
  ItemPage page;
  {
    sql::Stmt c(*reader_db_, "SELECT COUNT(*) FROM items WHERE job_id=?1 AND (?2='' OR status=?2)");
    c.bind(1, job_id).bind(2, status);
    c.step();
    page.total = c.i64(0);
  }
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kItemCols +
                               " FROM items WHERE job_id=?1 AND (?2='' OR status=?2) ORDER BY seq LIMIT ?3 OFFSET ?4");
  s.bind(1, job_id).bind(2, status).bind(3, limit).bind(4, offset);
  while (s.step()) page.items.push_back(read_item_row(&s));
  return page;
}

std::optional<ItemRow> Store::item(int64_t id) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kItemCols + " FROM items WHERE id=?1");
  s.bind(1, id);
  if (!s.step()) return std::nullopt;
  return read_item_row(&s);
}

std::vector<std::string> Store::finished_paths(int64_t job_id) {
  flush();
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, "SELECT path FROM items WHERE job_id=?1 AND status NOT IN ('error','cancelled')");
  s.bind(1, job_id);
  std::vector<std::string> out;
  while (s.step()) out.push_back(s.text(0));
  return out;
}

std::optional<PriorRecord> Store::prior_digest(const std::string& path, Algo a, int64_t exclude_job) {
  auto l = lease();
  auto& s = l->prior;
  s.bind(1, path).bind(2, std::string(algo_info(a).key)).bind(3, exclude_job);
  if (!s.step()) return std::nullopt;
  return PriorRecord{s.text(0), s.opt_i64(1), s.opt_i64(2), s.text(3), s.i64(4)};
}

bool Store::acknowledge(int64_t item_id, const std::string& by) {
  return run_sync<bool>([=](sql::Db& db) {
    sql::Stmt s(db, "UPDATE items SET acknowledged_by=?2, acknowledged_utc=?3 WHERE id=?1 AND acknowledged_utc IS NULL");
    s.bind(1, item_id).bind(2, by).bind(3, now_ms()).run();
    return db.changes() > 0;
  });
}

std::vector<ItemRow> Store::find_by_digest(const std::string& value, int limit) {
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, std::string("SELECT ") + kItemCols +
                               " FROM items WHERE id IN (SELECT item_id FROM digests WHERE value=?1) ORDER BY id DESC LIMIT ?2");
  s.bind(1, value).bind(2, limit);
  std::vector<ItemRow> out;
  while (s.step()) out.push_back(read_item_row(&s));
  return out;
}

// ---------------- cache ----------------
std::optional<std::string> Store::cache_get(const std::string& path, uint64_t size, int64_t mtime, Algo a) {
  auto l = lease();
  auto& s = l->cache;
  s.bind(1, path).bind(2, std::string(algo_info(a).key)).bind(3, size).bind(4, mtime);
  if (!s.step()) return std::nullopt;
  return s.text(0);
}

void Store::cache_put(const std::string& path, uint64_t size, int64_t mtime,
                      const std::vector<std::pair<Algo, std::string>>& d) {
  enqueue([=](sql::Db& db) {
    auto& s = writer_stmt(
        db,
        "INSERT INTO file_cache(path,algo,size,mtime,value,hashed_utc) VALUES(?1,?2,?3,?4,?5,?6) "
        "ON CONFLICT(path,algo) DO UPDATE SET size=excluded.size, mtime=excluded.mtime, value=excluded.value, "
        "hashed_utc=excluded.hashed_utc");
    const int64_t t = now_ms();
    for (const auto& [a, v] : d) {
      if (algo_info(a).keyed) continue;  // keyed digests depend on a secret; never cached
      s.bind(1, path).bind(2, std::string(algo_info(a).key)).bind(3, size).bind(4, mtime).bind(5, v).bind(6, t);
      s.run();
    }
  });
}

int64_t Store::clear_cache() {
  return run_sync<int64_t>([](sql::Db& db) {
    db.exec("DELETE FROM file_cache");
    return static_cast<int64_t>(db.changes());
  });
}

// ---------------- hash libraries ----------------
int64_t Store::create_hash_set(const std::string& name, const std::string& classification, const std::string& source,
                               const std::string& format, int64_t job_id) {
  return run_sync<int64_t>([=](sql::Db& db) {
    sql::Stmt s(db,
                "INSERT INTO hash_sets(name,classification,source,format,imported_utc,job_id) VALUES(?1,?2,?3,?4,?5,?6)");
    s.bind(1, name).bind(2, classification).bind(3, source).bind(4, format).bind(5, now_ms()).bind(6, job_id).run();
    return db.last_insert_id();
  });
}

int64_t Store::add_known_hashes(int64_t set_id, const std::vector<KnownHash>& rows) {
  // Runs as one write operation so a chunk is committed as a whole.
  return run_sync<int64_t>([set_id, &rows](sql::Db& db) {
    sql::Stmt s(db, "INSERT OR IGNORE INTO known_hashes(value,algo,set_id,name) VALUES(?1,?2,?3,?4)");
    int64_t added = 0;
    for (const auto& r : rows) {
      s.bind_blob(1, r.value.data(), r.value.size()).bind(2, std::string(algo_info(r.algo).key)).bind(3, set_id).bind(4, r.name);
      s.run();
      added += db.changes();
    }
    return added;
  });
}

void Store::finish_hash_set(int64_t set_id, int64_t entries, const std::vector<Algo>& algos) {
  json a = json::array();
  for (Algo x : algos) a.push_back(std::string(algo_info(x).key));
  run_sync<void>([=, as = a.dump()](sql::Db& db) {
    sql::Stmt s(db, "UPDATE hash_sets SET complete=1, entries=?2, algorithms=?3 WHERE id=?1");
    s.bind(1, set_id).bind(2, entries).bind(3, as).run();
  });
  ++complete_sets_;
}

void Store::delete_hash_set(int64_t set_id) {
  const bool was_complete = run_sync<bool>([set_id](sql::Db& db) {
    sql::Stmt q(db, "SELECT complete FROM hash_sets WHERE id=?1");
    q.bind(1, set_id);
    if (!q.step()) throw Error(ErrorCode::NotFound, "Hash library not found.");
    const bool complete = q.i64(0) != 0;
    q.reset();
    // known_hashes rows go with it (ON DELETE CASCADE, foreign keys are enabled per connection).
    sql::Stmt d(db, "DELETE FROM hash_sets WHERE id=?1");
    d.bind(1, set_id).run();
    return complete;
  });
  if (was_complete) --complete_sets_;
}

json Store::list_hash_sets() {
  flush();
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_,
              "SELECT id,name,classification,source,format,algorithms,entries,imported_utc,job_id FROM hash_sets "
              "WHERE complete=1 ORDER BY imported_utc DESC");
  json out = json::array();
  while (s.step())
    out.push_back({{"id", s.i64(0)},
                   {"name", s.text(1)},
                   {"classification", s.text(2)},
                   {"source", s.text(3)},
                   {"format", s.text(4)},
                   {"algorithms", parse_json(s.text(5), json::array())},
                   {"entries", s.i64(6)},
                   {"importedUtc", s.i64(7)},
                   {"jobId", s.is_null(8) ? json(nullptr) : json(s.i64(8))}});
  return out;
}

std::vector<KnownHit> Store::known_lookup(Algo a, const std::vector<uint8_t>& value) {
  std::vector<KnownHit> out;
  if (!has_hash_sets() || value.empty()) return out;
  auto l = lease();
  auto& s = l->known;
  s.bind_blob(1, value.data(), value.size()).bind(2, std::string(algo_info(a).key));
  while (s.step()) out.push_back({s.i64(0), s.text(1), s.text(2), a, s.text(3)});
  return out;
}

// ---------------- stats ----------------
json Store::stats(int64_t since) {
  flush();
  std::lock_guard lk(reader_m_);
  json out;
  {
    sql::Stmt s(*reader_db_,
                "SELECT COUNT(*), SUM(state='completed'), SUM(state IN ('queued','running','paused')), "
                "SUM(state IN ('failed','cancelled','interrupted')) FROM jobs WHERE created_utc>=?1");
    s.bind(1, since);
    s.step();
    out["jobsToday"] = {{"total", s.i64(0)}, {"completed", s.i64(1)}, {"active", s.i64(2)}, {"other", s.i64(3)}};
  }
  {
    sql::Stmt s(*reader_db_,
                "SELECT COUNT(*), COALESCE(SUM(size),0) FROM items WHERE finished_utc>=?1 AND kind='file' "
                "AND status NOT IN ('error','cancelled','missing')");
    s.bind(1, since);
    s.step();
    out["filesToday"] = {{"count", s.i64(0)}, {"bytes", s.i64(1)}};
  }
  {
    sql::Stmt s(*reader_db_,
                "SELECT SUM(status='mismatch'), SUM(status='changed') FROM items "
                "WHERE status IN ('mismatch','changed') AND acknowledged_utc IS NULL");
    s.step();
    out["unacknowledgedMismatches"] = s.i64(0);
    out["pendingReview"] = s.i64(1);
  }
  {
    sql::Stmt s(*reader_db_, "SELECT COUNT(*) FROM file_cache");
    s.step();
    out["cacheEntries"] = s.i64(0);
  }
  {
    sql::Stmt s(*reader_db_, "SELECT COUNT(*) FROM digests");
    s.step();
    out["digestRecords"] = s.i64(0);
  }
  return out;
}

// ---------------- audit ----------------
void Store::audit(const std::string& actor, const std::string& action, const json& details) {
  enqueue([=, d = details.dump()](sql::Db& db) {
    std::string prev = kGenesis;
    int64_t next_id = 1;
    {
      sql::Stmt s(db, "SELECT id, hash FROM audit_log ORDER BY id DESC LIMIT 1");
      if (s.step()) {
        next_id = s.i64(0) + 1;
        prev = s.text(1);
      }
    }
    const int64_t ts = now_ms();
    const std::string h = audit_hash(prev, next_id, ts, actor, action, d);
    sql::Stmt ins(db, "INSERT INTO audit_log(id,ts_utc,actor,action,details,prev_hash,hash) VALUES(?1,?2,?3,?4,?5,?6,?7)");
    ins.bind(1, next_id).bind(2, ts).bind(3, actor).bind(4, action).bind(5, d).bind(6, prev).bind(7, h).run();
  });
}

json Store::audit_page(int64_t offset, int limit) {
  flush();
  std::lock_guard lk(reader_m_);
  json out = {{"entries", json::array()}};
  {
    sql::Stmt c(*reader_db_, "SELECT COUNT(*) FROM audit_log");
    c.step();
    out["total"] = c.i64(0);
  }
  sql::Stmt s(*reader_db_,
              "SELECT id, ts_utc, actor, action, details, hash FROM audit_log ORDER BY id DESC LIMIT ?1 OFFSET ?2");
  s.bind(1, limit).bind(2, offset);
  while (s.step())
    out["entries"].push_back({{"id", s.i64(0)}, {"tsUtc", s.i64(1)}, {"actor", s.text(2)}, {"action", s.text(3)},
                              {"details", parse_json(s.text(4), json::object())}, {"hash", s.text(5)}});
  return out;
}

json Store::verify_audit_chain() {
  flush();
  std::lock_guard lk(reader_m_);
  sql::Stmt s(*reader_db_, "SELECT id, ts_utc, actor, action, details, prev_hash, hash FROM audit_log ORDER BY id");
  std::string prev = kGenesis;
  int64_t expected_id = 1, count = 0;
  while (s.step()) {
    const int64_t id = s.i64(0);
    const std::string recorded_prev = s.text(5), recorded = s.text(6);
    const std::string computed = audit_hash(prev, id, s.i64(1), s.text(2), s.text(3), s.text(4));
    if (id != expected_id || recorded_prev != prev || computed != recorded)
      return {{"valid", false}, {"entries", count}, {"brokenAt", id},
              {"reason", id != expected_id ? "An entry is missing (gap in the sequence)."
                                           : "An entry was modified after it was written."}};
    prev = recorded;
    ++expected_id;
    ++count;
  }
  return {{"valid", true}, {"entries", count}, {"head", prev}};
}

}  // namespace hv
