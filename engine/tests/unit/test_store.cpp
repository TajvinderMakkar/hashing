#include <gtest/gtest.h>

#include "hashvault/error.h"
#include "hashvault/sqlite.h"
#include "hashvault/store.h"
#include "test_util.h"

using hv::json;

class StoreTest : public ::testing::Test {
 protected:
  std::filesystem::path db() const { return t / L"hashvault.db"; }
  hvtest::TempDir t;
};

TEST_F(StoreTest, SettingsAndCases) {
  hv::Store s(db());
  s.set_setting("theme", "dark");
  s.set_setting("maxConcurrentJobs", 2);
  s.flush();
  const auto st = s.settings();
  EXPECT_EQ(st.at("theme"), "dark");
  EXPECT_EQ(st.at("maxConcurrentJobs"), 2);

  const auto id = s.create_case("CASE-1", "Laptop seizure");
  EXPECT_THROW(s.create_case("CASE-1", "dup"), hv::Error);
  s.update_case(id, "Laptop seizure (2)", true);
  EXPECT_EQ(s.list_cases(false).size(), 0u);
  const auto all = s.list_cases(true);
  ASSERT_EQ(all.size(), 1u);
  EXPECT_EQ(all[0].at("title"), "Laptop seizure (2)");
}

TEST_F(StoreTest, JobsItemsAndHistory) {
  hv::Store s(db());
  auto j1 = s.create_job("file_hash", {{"inputs", {"C:\\x"}}}, std::nullopt);
  auto j2 = s.create_job("file_hash", json::object(), std::nullopt);
  EXPECT_EQ(j1.display_id.rfind("JOB-", 0), 0u);
  EXPECT_NE(j1.display_id, j2.display_id);
  EXPECT_EQ(j1.state, "queued");

  hv::ItemRow it;
  it.job_id = j1.id;
  it.kind = "file";
  it.path = "C:\\data\\a.txt";
  it.size = 3;
  it.mtime = 1000;
  it.status = "ok";
  it.finished_utc = hv::now_ms();
  it.digests = {{"sha256", "aa"}, {"md5", "bb"}};
  s.add_item(it);
  it.path = "C:\\data\\b.txt";
  it.status = "error";
  it.digests = json::object();
  s.add_item(it);
  j1.state = "completed";
  s.save_job(j1);
  s.flush();

  const auto page = s.items(j1.id, 0, 100, "");
  EXPECT_EQ(page.total, 2);
  EXPECT_EQ(s.items(j1.id, 0, 100, "error").total, 1);
  EXPECT_EQ(page.items[0].digests.at("sha256"), "aa");
  EXPECT_EQ(s.job(j1.id)->state, "completed");
  EXPECT_EQ(s.job_by_display_id(j1.display_id)->id, j1.id);

  const auto prior = s.prior_digest("C:\\data\\a.txt", hv::Algo::SHA256, j2.id);
  ASSERT_TRUE(prior.has_value());
  EXPECT_EQ(prior->value, "aa");
  EXPECT_EQ(prior->size, 3);
  EXPECT_EQ(prior->job_display_id, j1.display_id);
  EXPECT_FALSE(s.prior_digest("C:\\data\\a.txt", hv::Algo::SHA256, j1.id).has_value());  // own job excluded

  const auto found = s.find_by_digest("bb", 10);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].path, "C:\\data\\a.txt");

  const auto done = s.finished_paths(j1.id);
  ASSERT_EQ(done.size(), 1u);  // errors are retried on resume

  EXPECT_TRUE(s.acknowledge(page.items[0].id, "tester"));
  EXPECT_FALSE(s.acknowledge(page.items[0].id, "tester"));  // only once
  EXPECT_EQ(s.item(page.items[0].id)->ack_by, "tester");

  EXPECT_EQ(s.count_jobs("", std::nullopt), 2);
  EXPECT_THROW(s.delete_job(j2.id), hv::Error);  // still queued
  s.delete_job(j1.id);
  EXPECT_FALSE(s.job(j1.id).has_value());
  EXPECT_EQ(s.items(j1.id, 0, 10, "").total, 0);  // cascade
}

TEST_F(StoreTest, InterruptedJobsAfterRestart) {
  int64_t id = 0;
  {
    hv::Store s(db());
    auto j = s.create_job("file_hash", json::object(), std::nullopt);
    j.state = "running";
    s.save_job(j);
    id = j.id;
  }
  hv::Store s(db());
  EXPECT_EQ(s.mark_interrupted_jobs(), 1);
  EXPECT_EQ(s.job(id)->state, "interrupted");
}

TEST_F(StoreTest, Cache) {
  hv::Store s(db());
  s.cache_put("C:\\f", 10, 99, {{hv::Algo::SHA256, "cafe"}, {hv::Algo::HMAC_SHA256, "secret-derived"}});
  s.flush();
  EXPECT_EQ(s.cache_get("C:\\f", 10, 99, hv::Algo::SHA256), "cafe");
  EXPECT_FALSE(s.cache_get("C:\\f", 10, 100, hv::Algo::SHA256).has_value());  // modified time changed
  EXPECT_FALSE(s.cache_get("C:\\f", 11, 99, hv::Algo::SHA256).has_value());   // size changed
  EXPECT_FALSE(s.cache_get("C:\\f", 10, 99, hv::Algo::HMAC_SHA256).has_value());  // keyed never cached
  EXPECT_EQ(s.clear_cache(), 1);
}

TEST_F(StoreTest, AuditChainDetectsTampering) {
  {
    hv::Store s(db());
    for (int i = 0; i < 5; ++i) s.audit("tester", "test.event", {{"n", i}, {"text", "नमस्ते"}});
    const auto v = s.verify_audit_chain();
    EXPECT_TRUE(v.at("valid").get<bool>());
    EXPECT_EQ(v.at("entries"), 5);
    const auto page = s.audit_page(0, 10);
    EXPECT_EQ(page.at("entries").size(), 5u);

    // The application connection refuses edits.
    hv::sql::Db raw(db());
    EXPECT_THROW(raw.exec("UPDATE audit_log SET actor='mallory' WHERE id=3"), hv::Error);
    EXPECT_THROW(raw.exec("DELETE FROM audit_log WHERE id=3"), hv::Error);
  }
  {
    // Someone with direct database access drops the guard and edits an entry.
    hv::sql::Db raw(db());
    raw.exec("DROP TRIGGER audit_log_no_update");
    raw.exec("UPDATE audit_log SET actor='mallory' WHERE id=3");
  }
  hv::Store s(db());
  const auto v = s.verify_audit_chain();
  EXPECT_FALSE(v.at("valid").get<bool>());
  EXPECT_EQ(v.at("brokenAt"), 3);
}

TEST_F(StoreTest, AuditChainDetectsDeletedEntry) {
  {
    hv::Store s(db());
    for (int i = 0; i < 4; ++i) s.audit("tester", "test.event", {{"n", i}});
    s.flush();
  }
  {
    hv::sql::Db raw(db());
    raw.exec("DROP TRIGGER audit_log_no_delete");
    raw.exec("DELETE FROM audit_log WHERE id=2");
  }
  hv::Store s(db());
  EXPECT_FALSE(s.verify_audit_chain().at("valid").get<bool>());
}

TEST_F(StoreTest, StatsCountsTodaysWork) {
  hv::Store s(db());
  auto j = s.create_job("file_hash", json::object(), std::nullopt);
  hv::ItemRow it;
  it.job_id = j.id;
  it.kind = "file";
  it.path = "C:\\a";
  it.size = 100;
  it.status = "mismatch";
  it.finished_utc = hv::now_ms();
  s.add_item(it);
  const auto st = s.stats(hv::now_ms() - 60'000);
  EXPECT_EQ(st.at("jobsToday").at("total"), 1);
  EXPECT_EQ(st.at("filesToday").at("count"), 1);
  EXPECT_EQ(st.at("filesToday").at("bytes"), 100);
  EXPECT_EQ(st.at("unacknowledgedMismatches"), 1);
}
