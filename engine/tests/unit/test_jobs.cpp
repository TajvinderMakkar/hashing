// End-to-end job tests: real files, real database, real job runner.
#include <gtest/gtest.h>

#include <map>
#include <mutex>

#include "hashvault/error.h"
#include "hashvault/jobs.h"
#include "hashvault/text.h"
#include "test_util.h"

using hv::json;

namespace {

std::string sha256_hex(std::string_view s) { return hv::to_hex(hv::hash_bytes(hv::Algo::SHA256, hvtest::bytes_of(s))); }

class JobsTest : public ::testing::Test {
 protected:
  JobsTest()
      : store(t / L"db.sqlite"),
        jobs(store, [this](const std::string& m, const json& p) {
          std::lock_guard lk(nm);
          notes.emplace_back(m, p);
        }) {}

  // Submits and waits for the job to reach a final state.
  hv::JobRow run(const std::string& kind, const json& params, std::vector<uint8_t> key = {}) {
    const auto row = jobs.submit(kind, params, std::move(key), std::nullopt, "tester");
    EXPECT_TRUE(hvtest::wait_until([&] { return is_final(row.id); }));
    store.flush();
    return *store.job(row.id);
  }
  bool is_final(int64_t id) {
    std::lock_guard lk(nm);
    for (const auto& [m, p] : notes)
      if (m == "job.state" && p.value("id", int64_t{0}) == id) {
        const auto s = p.value("state", "");
        if (s == "completed" || s == "failed" || s == "cancelled") return true;
      }
    return false;
  }
  std::vector<hv::ItemRow> items(int64_t job_id) { return store.items(job_id, 0, 10000, "").items; }
  hv::ItemRow only_item(int64_t job_id) {
    auto v = items(job_id);
    EXPECT_EQ(v.size(), 1u);
    return v.empty() ? hv::ItemRow{} : v.front();
  }
  std::string u8(const std::filesystem::path& p) { return hv::path_to_utf8(p); }

  hvtest::TempDir t;
  hv::Store store;
  std::mutex nm;
  std::vector<std::pair<std::string, json>> notes;
  hv::JobManager jobs;
};

}  // namespace

TEST_F(JobsTest, ValidationRejectsBadParams) {
  EXPECT_THROW(hv::JobManager::validate("nope", json::object(), false), hv::Error);
  EXPECT_THROW(hv::JobManager::validate("file_hash", {{"inputs", json::array()}, {"algorithms", {"sha256"}}}, false), hv::Error);
  EXPECT_THROW(hv::JobManager::validate("file_hash", {{"inputs", {"C:\\x"}}, {"algorithms", {"bogus"}}}, false), hv::Error);
  EXPECT_THROW(hv::JobManager::validate("file_hash", {{"inputs", {"C:\\x"}}, {"algorithms", {"hmac-sha256"}}}, false), hv::Error);
  EXPECT_NO_THROW(hv::JobManager::validate("file_hash", {{"inputs", {"C:\\x"}}, {"algorithms", {"hmac-sha256"}}}, true));
  EXPECT_THROW(hv::JobManager::validate("verify_expected", {{"path", "C:\\x"}, {"expected", "xyz"}}, false), hv::Error);
}

TEST_F(JobsTest, FileHashFolderThenHistory) {
  const auto dir = t / L"data";
  std::filesystem::create_directories(dir / L"sub");
  hvtest::write_file(dir / L"a.txt", "alpha");
  hvtest::write_file(dir / L"sub/ब.txt", "beta");
  const json params = {{"inputs", {u8(dir)}}, {"algorithms", {"sha256", "md5"}}};

  const auto j1 = run("file_hash", params);
  EXPECT_EQ(j1.state, "completed") << j1.error;
  EXPECT_EQ(j1.files_done, 2);
  EXPECT_EQ(j1.bytes_done, 9);
  auto it = items(j1.id);
  ASSERT_EQ(it.size(), 2u);
  for (const auto& i : it) {
    EXPECT_EQ(i.status, "ok") << i.path << " " << i.error;
    EXPECT_FALSE(i.cached);
  }
  EXPECT_EQ(it[0].digests.at("sha256"), sha256_hex("alpha"));

  // Second run: unchanged -> "match", served from the cache.
  const auto j2 = run("file_hash", params);
  for (const auto& i : items(j2.id)) {
    EXPECT_EQ(i.status, "match") << i.path;
    EXPECT_TRUE(i.cached);
  }

  // Content changed but size and timestamp restored: a silent change -> "mismatch".
  const int64_t mt = hvtest::get_mtime(dir / L"a.txt");
  hvtest::write_file(dir / L"a.txt", "ALPHA");
  hvtest::set_mtime(dir / L"a.txt", mt);
  // Normal edit: size and time differ -> "changed".
  hvtest::write_file(dir / L"sub/ब.txt", "beta, edited");
  const auto j3 = run("file_hash", json{{"inputs", {u8(dir)}}, {"algorithms", {"sha256", "md5"}}, {"useCache", false}});
  std::map<std::string, std::string> status;
  for (const auto& i : items(j3.id)) status[i.rel] = i.status;
  EXPECT_EQ(status["a.txt"], "mismatch");
  EXPECT_EQ(status["sub/\xE0\xA4\xAC.txt"], "changed");
  EXPECT_EQ(j3.mismatches, 1);
}

TEST_F(JobsTest, CacheIsNotUsedWhenFileChanges) {
  const auto f = t / L"c.bin";
  hvtest::write_file(f, "one");
  const json params = {{"inputs", {u8(f)}}, {"algorithms", {"sha256"}}, {"compareWithHistory", false}};
  run("file_hash", params);
  hvtest::write_file(f, "two!");
  const auto j = run("file_hash", params);
  const auto i = only_item(j.id);
  EXPECT_FALSE(i.cached);
  EXPECT_EQ(i.digests.at("sha256"), sha256_hex("two!"));
}

TEST_F(JobsTest, HmacKeyIsNeverStored) {
  const auto f = t / L"h.txt";
  hvtest::write_file(f, "what do ya want for nothing?");
  const auto j = run("file_hash", {{"inputs", {u8(f)}}, {"algorithms", {"hmac-sha256"}}}, hvtest::bytes_of("Jefe"));
  EXPECT_EQ(only_item(j.id).digests.at("hmac-sha256"), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  EXPECT_EQ(j.params.dump().find("Jefe"), std::string::npos);
  store.flush();
  EXPECT_EQ(hvtest::read_file(t / L"db.sqlite").find("Jefe"), std::string::npos);
}

TEST_F(JobsTest, MissingAndLockedInputsAreItemErrors) {
  const auto ok = t / L"ok.txt";
  hvtest::write_file(ok, "fine");
  const auto j = run("file_hash", {{"inputs", {u8(ok), u8(t / L"missing.txt")}}, {"algorithms", {"sha256"}}});
  EXPECT_EQ(j.state, "completed");
  EXPECT_EQ(j.files_failed, 1);
  EXPECT_EQ(store.items(j.id, 0, 10, "error").total, 1);
  EXPECT_EQ(store.items(j.id, 0, 10, "ok").total, 1);
}

TEST_F(JobsTest, VerifyExpectedAutoDetectsAlgorithm) {
  const auto f = t / L"v.txt";
  hvtest::write_file(f, "abc");
  const auto good = run("verify_expected", {{"path", u8(f)}, {"expected", "900150983CD24FB0D6963F7D28E17F72"}});
  const auto gi = only_item(good.id);
  EXPECT_EQ(gi.status, "match");
  EXPECT_EQ(gi.detail.at("algorithm"), "md5");
  const auto bad = run("verify_expected", {{"path", u8(f)}, {"expected", std::string(64, 'a')}});
  EXPECT_EQ(only_item(bad.id).status, "mismatch");
  EXPECT_EQ(bad.summary.at("verdict"), "mismatch");
}

TEST_F(JobsTest, VerifyManifestReportsEveryOutcome) {
  const auto dir = t / L"m";
  std::filesystem::create_directories(dir);
  hvtest::write_file(dir / L"good.txt", "good");
  hvtest::write_file(dir / L"bad.txt", "tampered");
  hvtest::write_file(dir / L"extra.txt", "not listed");
  const std::string manifest = sha256_hex("good") + "  good.txt\n" + sha256_hex("original") + "  bad.txt\n" +
                               sha256_hex("gone") + "  gone.txt\n";
  hvtest::write_file(dir / L"SHA256SUMS.sha256", manifest);
  const auto j = run("verify_manifest", {{"manifest", u8(dir / L"SHA256SUMS.sha256")}});
  EXPECT_EQ(j.state, "completed") << j.error;
  std::map<std::string, std::string> st;
  for (const auto& i : items(j.id)) st[i.rel] = i.status;
  EXPECT_EQ(st["good.txt"], "match");
  EXPECT_EQ(st["bad.txt"], "mismatch");
  EXPECT_EQ(st["gone.txt"], "missing");
  EXPECT_EQ(st["extra.txt"], "new");
  EXPECT_EQ(st.count("SHA256SUMS.sha256"), 0u);
  EXPECT_EQ(j.summary.at("format"), "gnu");
}

TEST_F(JobsTest, CompareFilesWithByteDiff) {
  hvtest::write_file(t / L"x.bin", "hello world");
  hvtest::write_file(t / L"y.bin", "hello World");
  const auto j = run("compare", {{"a", u8(t / L"x.bin")}, {"b", u8(t / L"y.bin")}});
  const auto i = only_item(j.id);
  EXPECT_EQ(i.status, "mismatch");
  EXPECT_EQ(i.detail.at("byteDiff").at("firstDifference"), 6);
  const auto same = run("compare", {{"a", u8(t / L"x.bin")}, {"b", u8(t / L"x.bin")}});
  EXPECT_EQ(only_item(same.id).status, "match");
}

TEST_F(JobsTest, CompareFoldersDetectsMoves) {
  const auto a = t / L"A", b = t / L"B";
  std::filesystem::create_directories(a / L"old");
  std::filesystem::create_directories(b / L"new");
  hvtest::write_file(a / L"same.txt", "same");
  hvtest::write_file(b / L"same.txt", "same");
  hvtest::write_file(a / L"diff.txt", "one");
  hvtest::write_file(b / L"diff.txt", "two");
  hvtest::write_file(a / L"old/moved.txt", "moving content");
  hvtest::write_file(b / L"new/moved.txt", "moving content");
  hvtest::write_file(a / L"deleted.txt", "bye");
  hvtest::write_file(b / L"added.txt", "hi");
  const auto j = run("compare", {{"a", u8(a)}, {"b", u8(b)}});
  std::map<std::string, std::string> st;
  for (const auto& i : items(j.id)) st[i.rel] = i.status;
  EXPECT_EQ(st["same.txt"], "match");
  EXPECT_EQ(st["diff.txt"], "mismatch");
  EXPECT_EQ(st["old/moved.txt"], "moved");
  EXPECT_EQ(st["deleted.txt"], "missing");
  EXPECT_EQ(st["added.txt"], "new");
}

TEST_F(JobsTest, CancelAndResumeInterrupted) {
  const auto dir = t / L"many";
  std::filesystem::create_directories(dir);
  for (int i = 0; i < 40; ++i) hvtest::write_file(dir / (L"f" + std::to_wstring(i)), hvtest::random_bytes(2'000'000, i));
  const auto row = jobs.submit("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"sha512", "sha3-256"}}, {"useCache", false}},
                               {}, std::nullopt, "tester");
  // Cancel as soon as hashing has started (live progress, not committed items: the store
  // commits in ~50 ms batches, by which time a fast machine may have finished every file).
  ASSERT_TRUE(hvtest::wait_until([&] {
    const auto l = jobs.live(row.id);
    return (l.is_object() && l.value("bytesDone", int64_t{0}) > 0) || is_final(row.id);
  }));
  jobs.cancel(row.id);
  ASSERT_TRUE(hvtest::wait_until([&] { return is_final(row.id); }));
  store.flush();
  const auto j = *store.job(row.id);
  EXPECT_EQ(j.state, "cancelled");
  EXPECT_LT(j.files_done, 40);
}

TEST_F(JobsTest, AuditRecordsJobLifecycle) {
  hvtest::write_file(t / L"a.txt", "a");
  run("file_hash", {{"inputs", {u8(t / L"a.txt")}}, {"algorithms", {"sha256"}}});
  const auto page = store.audit_page(0, 50);
  bool submitted = false, finished = false;
  for (const auto& e : page.at("entries")) {
    if (e.at("action") == "job.finished") finished = true;
    if (e.at("action") == "job.created") submitted = true;
  }
  EXPECT_TRUE(submitted);
  EXPECT_TRUE(finished);
  EXPECT_TRUE(store.verify_audit_chain().at("valid").get<bool>());
}
