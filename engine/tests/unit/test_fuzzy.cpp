// TLSH similarity hashing: the upstream reference vectors (trendmicro/tlsh Testing/), the
// display form, refusal as an exact checksum, the compare job's similarity block and exports.
#include <gtest/gtest.h>

#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "hashvault/error.h"
#include "hashvault/export.h"
#include "hashvault/fuzzy.h"
#include "hashvault/jobs.h"
#include "hashvault/manifest.h"
#include "hashvault/rpc.h"
#include "hashvault/service.h"
#include "hashvault/text.h"
#include "test_util.h"

using hv::json;
namespace fs = std::filesystem;

namespace {

const fs::path kData = fs::path(HV_TEST_DATA_DIR) / "tlsh";

std::vector<std::vector<std::string>> read_tsv(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::vector<std::vector<std::string>> rows;
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> cols;
    std::stringstream ss(line);
    for (std::string c; std::getline(ss, c, '\t');) cols.push_back(c);
    rows.push_back(cols);
  }
  return rows;
}

// TLSH of a byte string, fed in pieces of `chunk` bytes; "" when TLSH has no digest for it.
std::string tlsh_of(std::string_view bytes, size_t chunk = 1 << 20) {
  auto h = hv::make_tlsh_hasher();
  for (size_t i = 0; i < bytes.size(); i += chunk)
    h->update(reinterpret_cast<const uint8_t*>(bytes.data()) + i, std::min(chunk, bytes.size() - i));
  return hv::to_hex(h->finish());
}

std::string tlsh_of_file(const std::string& rel) { return tlsh_of(hvtest::read_file(kData / rel)); }

}  // namespace

TEST(Tlsh, ReferenceDigests) {
  const auto rows = read_tsv(kData / "expected_hashes.txt");
  ASSERT_EQ(rows.size(), 80u);
  for (const auto& r : rows) {
    ASSERT_EQ(r.size(), 2u);
    EXPECT_EQ(hv::display_digest(hv::Algo::TLSH, tlsh_of_file(r[1])), r[0]) << r[1];
  }
}

TEST(Tlsh, ChunkingDoesNotChangeTheDigest) {
  const std::string bytes = hvtest::read_file(kData / "example_data/0Alice.txt");
  const std::string whole = tlsh_of(bytes);
  EXPECT_EQ(tlsh_of(bytes, 1), whole);
  EXPECT_EQ(tlsh_of(bytes, 7), whole);
  EXPECT_EQ(tlsh_of(bytes, 4096), whole);
}

TEST(Tlsh, ReferenceDistances) {
  for (const auto& [file, with_len] : {std::pair{"expected_scores_len.txt", true}, {"expected_scores_xlen.txt", false}}) {
    const auto rows = read_tsv(kData / file);
    ASSERT_EQ(rows.size(), 80u) << file;
    for (const auto& r : rows) {
      ASSERT_EQ(r.size(), 3u);
      const auto d = hv::tlsh_distance(tlsh_of_file(r[0]), tlsh_of_file(r[1]), with_len);
      ASSERT_TRUE(d) << r[0] << " " << r[1];
      EXPECT_EQ(*d, std::stoi(r[2])) << file << ": " << r[0] << " vs " << r[1];
    }
  }
}

TEST(Tlsh, SmallOrUniformInputHasNoDigest) {
  EXPECT_EQ(tlsh_of(""), "");
  EXPECT_EQ(tlsh_of(std::string(49, 'x') + "y"), "");          // 50 bytes, but only two byte values
  EXPECT_EQ(tlsh_of(std::string(100000, 'a')), "");             // one repeated byte
  EXPECT_EQ(tlsh_of(hvtest::random_bytes(4096, 7)).size(), 70u);  // 35 bytes
  EXPECT_FALSE(hv::tlsh_distance("", tlsh_of(hvtest::random_bytes(4096, 7))));
  EXPECT_FALSE(hv::tlsh_distance("zz", "T1"));
}

TEST(Tlsh, DisplayFormAndParsing) {
  const std::string hex = tlsh_of(hvtest::read_file(kData / "example_data/0Alice.txt"));
  ASSERT_EQ(hex.size(), 70u);
  const std::string shown = hv::display_digest(hv::Algo::TLSH, hex);
  EXPECT_EQ(shown.substr(0, 2), "T1");
  EXPECT_EQ(shown.size(), 72u);
  EXPECT_EQ(hv::ascii_lower(shown.substr(2)), hex);
  EXPECT_EQ(hv::display_digest("tlsh", ""), "");
  EXPECT_EQ(hv::display_digest("sha256", "abcd"), "abcd");  // exact hashes are shown as stored
  EXPECT_EQ(hv::tlsh_distance(hex, shown), 0);              // both forms are accepted
  EXPECT_EQ(hv::tlsh_distance(hex, hv::ascii_lower(shown)), 0);
}

TEST(Tlsh, VerdictTiers) {
  EXPECT_STREQ(hv::tlsh_verdict(0).key, "very_similar");
  EXPECT_STREQ(hv::tlsh_verdict(29).key, "very_similar");
  EXPECT_STREQ(hv::tlsh_verdict(30).key, "similar");
  EXPECT_STREQ(hv::tlsh_verdict(69).key, "similar");
  EXPECT_STREQ(hv::tlsh_verdict(70).key, "weakly_similar");
  EXPECT_STREQ(hv::tlsh_verdict(99).key, "weakly_similar");
  EXPECT_STREQ(hv::tlsh_verdict(100).key, "not_similar");
  EXPECT_STREQ(hv::tlsh_verdict(900).key, "not_similar");
}

TEST(Tlsh, IsNeverUsedAsAnExactChecksum) {
  EXPECT_THROW(hv::require_exact_algorithm(hv::Algo::TLSH), hv::Error);
  EXPECT_NO_THROW(hv::require_exact_algorithm(hv::Algo::SHA256));
  EXPECT_THROW(hv::JobManager::validate("verify_expected", {{"path", "C:\\x"}, {"expected", std::string(70, 'a')}, {"algorithm", "tlsh"}}, false),
               hv::Error);
  EXPECT_THROW(hv::JobManager::validate("verify_manifest", {{"manifest", "C:\\x"}, {"algorithm", "tlsh"}}, false), hv::Error);
  try {
    hv::JobManager::validate("verify_expected", {{"path", "C:\\x"}, {"expected", "T1" + std::string(70, 'A')}}, false);
    ADD_FAILURE() << "a TLSH value was accepted as an expected hash";
  } catch (const hv::Error& e) {
    EXPECT_NE(std::string(e.what()).find("similarity"), std::string::npos) << e.what();
  }
  // A 70-digit value is not mistaken for any exact algorithm.
  EXPECT_TRUE(hv::algos_for_hex_length(70).empty());
}

namespace {

class TlshJobs : public ::testing::Test {
 protected:
  TlshJobs()
      : store(t / L"db.sqlite"),
        jobs(store, [this](const std::string& m, const json& p) {
          std::lock_guard lk(nm);
          notes.emplace_back(m, p);
        }) {}

  hv::JobRow run(const std::string& kind, const json& params) {
    const auto row = jobs.submit(kind, params, {}, std::nullopt, "tester");
    EXPECT_TRUE(hvtest::wait_until([&] {
      std::lock_guard lk(nm);
      for (const auto& [m, p] : notes)
        if (m == "job.state" && p.value("id", int64_t{0}) == row.id) {
          const auto s = p.value("state", "");
          if (s == "completed" || s == "failed" || s == "cancelled") return true;
        }
      return false;
    }));
    store.flush();
    return *store.job(row.id);
  }
  hv::ItemRow only_item(int64_t id) {
    auto v = store.items(id, 0, 100, "").items;
    EXPECT_EQ(v.size(), 1u);
    return v.empty() ? hv::ItemRow{} : v.front();
  }
  std::string u8(const fs::path& p) { return hv::path_to_utf8(p); }

  hvtest::TempDir t;
  hv::Store store;
  std::mutex nm;
  std::vector<std::pair<std::string, json>> notes;
  hv::JobManager jobs;
};

}  // namespace

TEST_F(TlshJobs, CompareReportsSimilarity) {
  const std::string text = hvtest::read_file(kData / "example_data/0Alice.txt");
  std::string edited = text;
  edited.replace(edited.size() / 2, 20, "an edit in the middle");
  hvtest::write_file(t / L"a.txt", text);
  hvtest::write_file(t / L"b.txt", edited);
  hvtest::write_file(t / L"tiny.txt", "too small");

  const auto j = run("compare", {{"a", u8(t / L"a.txt")}, {"b", u8(t / L"b.txt")}, {"algorithms", {"sha256"}}});
  ASSERT_EQ(j.state, "completed") << j.error;
  const auto i = only_item(j.id);
  EXPECT_EQ(i.status, "mismatch");
  EXPECT_FALSE(i.digests.contains("tlsh"));  // computed for the comparison only, not listed as a hash
  const json& f = i.detail.at("fuzzy");
  EXPECT_EQ(f.at("algorithm"), "tlsh");
  EXPECT_EQ(f.at("a"), hv::display_digest(hv::Algo::TLSH, tlsh_of(text)));
  EXPECT_EQ(f.at("distance"), *hv::tlsh_distance(tlsh_of(text), tlsh_of(edited)));
  EXPECT_LT(f.at("distance").get<int>(), 30);
  EXPECT_EQ(f.at("verdict"), "very_similar");
  EXPECT_TRUE(f.contains("falsePositivePercent"));

  // Asked for explicitly: kept among the digests, stored as hex.
  const auto k = run("compare", {{"a", u8(t / L"a.txt")}, {"b", u8(t / L"a.txt")}, {"algorithms", {"sha256", "tlsh"}}});
  const auto ki = only_item(k.id);
  EXPECT_EQ(ki.status, "match");
  EXPECT_EQ(ki.digests.at("tlsh"), tlsh_of(text));
  EXPECT_EQ(ki.detail.at("fuzzy").at("distance"), 0);

  const auto s = run("compare", {{"a", u8(t / L"a.txt")}, {"b", u8(t / L"tiny.txt")}, {"algorithms", {"sha256"}}});
  const json sf = only_item(s.id).detail.at("fuzzy");
  EXPECT_TRUE(sf.at("b").is_null());
  EXPECT_FALSE(sf.contains("distance"));
  EXPECT_TRUE(sf.contains("note"));

  const auto off = run("compare", {{"a", u8(t / L"a.txt")}, {"b", u8(t / L"b.txt")}, {"algorithms", {"sha256"}}, {"fuzzyCompare", false}});
  EXPECT_FALSE(only_item(off.id).detail.contains("fuzzy"));
}

TEST_F(TlshJobs, ExportsUseTheDisplayFormAndChecksumsRefuseTlsh) {
  const auto dir = t / L"d";
  fs::create_directories(dir);
  const std::string text = hvtest::read_file(kData / "example_data/0Alice.txt");
  hvtest::write_file(dir / L"alice.txt", text);
  hvtest::write_file(dir / L"tiny.txt", "small");
  const auto j = run("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"tlsh", "sha256"}}});
  ASSERT_EQ(j.state, "completed") << j.error;
  const std::string shown = hv::display_digest(hv::Algo::TLSH, tlsh_of(text));

  hv::ExportRequest req;
  req.job_id = j.id;
  req.format = "csv";
  req.output = t / L"out.csv";
  hv::export_job(store, req, "9.9.9");
  const std::string csv = hvtest::read_file(req.output);
  EXPECT_NE(csv.find("," + shown), std::string::npos) << csv;
  EXPECT_EQ(csv.find("image_format"), std::string::npos);  // no image columns for a plain hash job

  req.format = "dfxml";
  req.output = t / L"out.xml";
  hv::export_job(store, req, "9.9.9");
  const std::string xml = hvtest::read_file(req.output);
  EXPECT_NE(xml.find("<hashdigest type=\"tlsh\">" + shown + "</hashdigest>"), std::string::npos);
  EXPECT_EQ(xml.find("<hashdigest type=\"tlsh\"></hashdigest>"), std::string::npos);

  req.format = "checksum";
  req.output = t / L"out.sha256";
  const json r = hv::export_job(store, req, "9.9.9");  // default skips TLSH
  EXPECT_EQ(r.at("algorithm"), "sha256");
  req.algorithm = hv::Algo::TLSH;
  EXPECT_THROW(hv::export_job(store, req, "9.9.9"), hv::Error);
}

TEST(TlshRpc, AlgorithmListAndLookupByDisplayForm) {
  hvtest::TempDir t;
  hv::RpcServer rpc;
  hv::Service svc(hv::ServiceConfig{t / L"data", "test"}, rpc);
  int id = 0;
  auto ok = [&](const std::string& m, const json& p) {
    bool n = false;
    const json r = rpc.handle_line(json{{"jsonrpc", "2.0"}, {"id", ++id}, {"method", m}, {"params", p}}.dump(), &n);
    EXPECT_FALSE(r.contains("error")) << m << ": " << r.dump();
    return r.value("result", json());
  };

  bool found = false;
  for (const auto& a : ok("algorithms.list", json::object()))
    if (a.at("key") == "tlsh") {
      found = true;
      EXPECT_EQ(a.at("family"), "fuzzy");
    }
  EXPECT_TRUE(found);

  std::string text;  // hash.text takes UTF-8; this sample has a few Windows-1252 quotes
  for (char c : hvtest::read_file(kData / "example_data/0Alice.txt"))
    if (static_cast<unsigned char>(c) < 0x80) text.push_back(c);
  const json h = ok("hash.text", {{"text", text}, {"algorithms", {"tlsh"}}});
  const std::string shown = h.at("digests").at("tlsh");
  EXPECT_EQ(shown, hv::display_digest(hv::Algo::TLSH, tlsh_of(text)));

  hvtest::write_file(t / L"alice.txt", text);
  const json started = ok("job.start", {{"kind", "file_hash"}, {"params", {{"inputs", {hv::path_to_utf8(t / L"alice.txt")}}, {"algorithms", {"tlsh"}}}}});
  const int64_t job = started.at("id");
  ASSERT_TRUE(hvtest::wait_until([&] { return ok("job.get", {{"jobId", job}}).at("state") == "completed"; }));
  const json hits = ok("results.findByDigest", {{"value", shown}});
  ASSERT_EQ(hits.size(), 1u) << hits.dump();
  EXPECT_EQ(hits[0].at("digests").at("tlsh"), shown);  // RPC results carry the display form
}
