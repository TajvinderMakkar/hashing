// Hash libraries: list parsing, NSRL RDS import, known-file matching and DFXML export.
#include <gtest/gtest.h>

#include <mutex>

#include "hashvault/error.h"
#include "hashvault/export.h"
#include "hashvault/jobs.h"
#include "hashvault/library.h"
#include "hashvault/sqlite.h"
#include "hashvault/text.h"
#include "test_util.h"

using hv::json;

namespace {

std::string hex_of(hv::Algo a, std::string_view s) { return hv::to_hex(hv::hash_bytes(a, hvtest::bytes_of(s))); }

std::vector<hv::KnownHash> parse_all(std::string_view text) {
  hv::ListColumns cols;
  std::vector<hv::KnownHash> out;
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    bool header = false;
    hv::parse_list_line(text.substr(start, end - start), cols, out, header);
    start = end + 1;
  }
  return out;
}

class LibraryTest : public ::testing::Test {
 protected:
  LibraryTest()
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
  std::string u8(const std::filesystem::path& p) { return hv::path_to_utf8(p); }

  hvtest::TempDir t;
  hv::Store store;
  std::mutex nm;
  std::vector<std::pair<std::string, json>> notes;
  hv::JobManager jobs;
};

}  // namespace

TEST(LibraryParse, RecognizesCommonListFormats) {
  const std::string md5 = hex_of(hv::Algo::MD5, "a"), sha1 = hex_of(hv::Algo::SHA1, "a"),
                    sha256 = hex_of(hv::Algo::SHA256, "a"), sha512 = hex_of(hv::Algo::SHA512, "a");
  const std::string text = "# comment\n"
                           "\xEF\xBB\xBF" + md5 + "\n" +                        // bare MD5 with BOM
                           sha1 + "  dir/one.exe\n" +                            // GNU
                           "\\" + sha256 + " *two.dll\n" +                       // GNU binary + escape marker
                           "SHA512 (three.sys) = " + sha512 + "\n" +            // BSD tag
                           "not a hash at all\n"
                           "\n";
  const auto v = parse_all(text);
  ASSERT_EQ(v.size(), 4u);
  EXPECT_EQ(v[0].algo, hv::Algo::MD5);
  EXPECT_EQ(hv::to_hex(v[0].value), md5);
  EXPECT_EQ(v[1].algo, hv::Algo::SHA1);
  EXPECT_EQ(v[1].name, "one.exe");
  EXPECT_EQ(v[2].algo, hv::Algo::SHA256);
  EXPECT_EQ(v[2].name, "two.dll");
  EXPECT_EQ(v[3].algo, hv::Algo::SHA512);
  EXPECT_EQ(v[3].name, "three.sys");
}

TEST(LibraryParse, HeaderedCsvAndHashdeep) {
  const std::string md5 = hex_of(hv::Algo::MD5, "x"), sha1 = hex_of(hv::Algo::SHA1, "x"),
                    sha256 = hex_of(hv::Algo::SHA256, "x");
  // NSRL RDS 2.x NSRLFile.txt: quoted header, upper-case hex, CRC32 column ignored.
  std::string up1 = sha1, up5 = md5;
  for (auto& c : up1) c = static_cast<char>(toupper(c));
  for (auto& c : up5) c = static_cast<char>(toupper(c));
  const auto nsrl = parse_all("\"SHA-1\",\"MD5\",\"CRC32\",\"FileName\",\"FileSize\"\n\"" + up1 + "\",\"" + up5 +
                              "\",\"8C736521\",\"setup, final.exe\",\"1\"\n");
  ASSERT_EQ(nsrl.size(), 2u);
  EXPECT_EQ(nsrl[0].algo, hv::Algo::SHA1);
  EXPECT_EQ(hv::to_hex(nsrl[0].value), sha1);
  EXPECT_EQ(nsrl[1].algo, hv::Algo::MD5);
  EXPECT_EQ(nsrl[1].name, "setup, final.exe");

  // hashdeep: the file name is the last column and may contain commas.
  const auto hd = parse_all("%%%% HASHDEEP-1.0\n%%%% size,md5,sha256,filename\n## comment\n1," + md5 + "," + sha256 +
                            ",C:\\a, b\\c.txt\n");
  ASSERT_EQ(hd.size(), 2u);
  EXPECT_EQ(hd[1].algo, hv::Algo::SHA256);
  EXPECT_EQ(hd[1].name, "c.txt");
}

TEST_F(LibraryTest, StoreSetsLookupAndDelete) {
  EXPECT_FALSE(store.has_hash_sets());
  const int64_t id = store.create_hash_set("Test set", "known_bad", "C:\\list.txt", "list", 0);
  const auto raw = hv::hash_bytes(hv::Algo::SHA256, hvtest::bytes_of("evil"));
  EXPECT_EQ(store.add_known_hashes(id, {{hv::Algo::SHA256, raw, "evil.exe"}, {hv::Algo::SHA256, raw, "dup"}}), 1);
  // Incomplete sets are neither listed nor matched.
  EXPECT_TRUE(store.list_hash_sets().empty());
  EXPECT_TRUE(store.known_lookup(hv::Algo::SHA256, raw).empty());
  store.finish_hash_set(id, 1, {hv::Algo::SHA256});
  ASSERT_TRUE(store.has_hash_sets());
  const auto hits = store.known_lookup(hv::Algo::SHA256, raw);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].set_name, "Test set");
  EXPECT_EQ(hits[0].classification, "known_bad");
  EXPECT_EQ(hits[0].name, "evil.exe");
  // Same bytes under a different algorithm do not match.
  EXPECT_TRUE(store.known_lookup(hv::Algo::BLAKE3, raw).empty());
  const auto list = store.list_hash_sets();
  ASSERT_EQ(list.size(), 1u);
  EXPECT_EQ(list[0]["entries"], 1);
  EXPECT_EQ(list[0]["algorithms"], json::array({"sha256"}));
  store.delete_hash_set(id);
  EXPECT_FALSE(store.has_hash_sets());
  EXPECT_TRUE(store.known_lookup(hv::Algo::SHA256, raw).empty());
  EXPECT_THROW(store.delete_hash_set(id), hv::Error);
}

TEST_F(LibraryTest, ImportListThenFileHashFlagsKnownFiles) {
  const auto dir = t / L"evidence";
  std::filesystem::create_directories(dir);
  hvtest::write_file(dir / L"bad.bin", "malware sample");
  hvtest::write_file(dir / L"good.bin", "operating system file");
  hvtest::write_file(dir / L"other.bin", "unknown content");
  hvtest::write_file(t / L"bad.txt", hex_of(hv::Algo::SHA256, "malware sample") + "  bad.bin\n");
  hvtest::write_file(t / L"good.md5", hex_of(hv::Algo::MD5, "operating system file") + " *good.bin\r\nrubbish\r\n");

  const auto bad = run("library_import", {{"path", u8(t / L"bad.txt")}, {"name", "Malware"}, {"classification", "known_bad"}});
  ASSERT_EQ(bad.state, "completed") << bad.error;
  EXPECT_EQ(bad.summary["library"]["entries"], 1);
  const auto good = run("library_import", {{"path", u8(t / L"good.md5")}, {"name", "OS"}, {"classification", "known_good"}, {"format", "list"}});
  ASSERT_EQ(good.state, "completed") << good.error;
  EXPECT_EQ(good.summary["library"]["skippedLines"], 1);
  EXPECT_EQ(store.list_hash_sets().size(), 2u);

  const auto j = run("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"sha256", "md5"}}});
  ASSERT_EQ(j.state, "completed") << j.error;
  EXPECT_EQ(j.summary["known"]["bad"], 1);
  EXPECT_EQ(j.summary["known"]["good"], 1);
  for (const auto& it : store.items(j.id, 0, 100, "").items) {
    const std::string name = std::filesystem::path(hv::path_from_utf8(it.path)).filename().string();
    if (name == "other.bin") {
      EXPECT_TRUE(it.detail.is_null() || !it.detail.contains("known"));
      continue;
    }
    ASSERT_TRUE(it.detail.is_object() && it.detail.contains("known")) << name;
    const auto& k = it.detail["known"][0];
    if (name == "bad.bin") {
      EXPECT_EQ(k["classification"], "known_bad");
      EXPECT_EQ(k["libraryName"], "Malware");
      EXPECT_EQ(k["algorithm"], "sha256");
      EXPECT_EQ(k["fileName"], "bad.bin");
    } else {
      EXPECT_EQ(k["classification"], "known_good");
      EXPECT_EQ(k["algorithm"], "md5");
    }
  }
}

TEST_F(LibraryTest, ImportsNsrlRdsDatabase) {
  const auto db_path = t / L"RDS_2026.03.1_modern_minimal.db";
  {
    hv::sql::Db db(db_path);
    db.exec("CREATE TABLE FILE (sha256 VARCHAR NOT NULL, sha1 VARCHAR NOT NULL, md5 VARCHAR NOT NULL, "
            "crc32 VARCHAR NOT NULL, file_name VARCHAR NOT NULL, file_size INTEGER NOT NULL, package_id INTEGER NOT NULL)");
    hv::sql::Stmt s(db, "INSERT INTO FILE VALUES(upper(?1), upper(?2), upper(?3), '00000000', ?4, 1, 1)");
    for (int i = 0; i < 3; ++i) {
      const std::string content = "nsrl file " + std::to_string(i);
      s.bind(1, hex_of(hv::Algo::SHA256, content)).bind(2, hex_of(hv::Algo::SHA1, content))
          .bind(3, hex_of(hv::Algo::MD5, content)).bind(4, "file" + std::to_string(i) + ".dll").run();
    }
  }
  EXPECT_EQ(hv::detect_library_format(db_path), "nsrl");
  const auto j = run("library_import", {{"path", u8(db_path)}, {"name", "NSRL"}, {"classification", "known_good"}});
  ASSERT_EQ(j.state, "completed") << j.error;
  EXPECT_EQ(j.summary["library"]["format"], "nsrl");
  EXPECT_EQ(j.summary["library"]["entries"], 9);
  EXPECT_EQ(j.summary["library"]["records"], 3);
  const auto hits = store.known_lookup(hv::Algo::SHA1, hv::hash_bytes(hv::Algo::SHA1, hvtest::bytes_of("nsrl file 2")));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].name, "file2.dll");
}

TEST_F(LibraryTest, FailedImportLeavesNothingBehind) {
  hvtest::write_file(t / L"empty.txt", "no hashes here\njust text\n");
  const auto j = run("library_import", {{"path", u8(t / L"empty.txt")}, {"name", "Empty"}, {"classification", "unknown"}});
  EXPECT_EQ(j.state, "failed");
  EXPECT_NE(j.error.find("No MD5"), std::string::npos) << j.error;
  EXPECT_TRUE(store.list_hash_sets().empty());
  EXPECT_FALSE(store.has_hash_sets());

  EXPECT_THROW(hv::JobManager::validate("library_import", {{"path", "C:\\x"}, {"name", "n"}, {"classification", "maybe"}}, false), hv::Error);
  EXPECT_THROW(hv::JobManager::validate("library_import", {{"path", "C:\\x"}, {"classification", "unknown"}}, false), hv::Error);
}

TEST_F(LibraryTest, DfxmlExport) {
  const auto dir = t / L"dfx";
  std::filesystem::create_directories(dir);
  hvtest::write_file(dir / L"a&b 'x'.txt", "dfxml");
  const auto j = run("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"sha256", "md5"}}});
  ASSERT_EQ(j.state, "completed");
  hv::ExportRequest req;
  req.job_id = j.id;
  req.format = "dfxml";
  req.output = t / L"out.xml";
  const json r = hv::export_job(store, req, "9.9.9");
  EXPECT_EQ(r["items"], 1);
  const std::string xml = hvtest::read_file(req.output);
  EXPECT_NE(xml.find("<dfxml "), std::string::npos);
  EXPECT_NE(xml.find("<program>HashVault</program>"), std::string::npos);
  EXPECT_NE(xml.find("a&amp;b &apos;x&apos;.txt</filename>"), std::string::npos);
  EXPECT_NE(xml.find("<filesize>5</filesize>"), std::string::npos);
  EXPECT_NE(xml.find("<hashdigest type=\"sha256\">" + hex_of(hv::Algo::SHA256, "dfxml") + "</hashdigest>"), std::string::npos);
  EXPECT_NE(xml.find("<hashdigest type=\"md5\">" + hex_of(hv::Algo::MD5, "dfxml") + "</hashdigest>"), std::string::npos);
  EXPECT_EQ(xml.substr(xml.size() - 9), "</dfxml>\n");
}
