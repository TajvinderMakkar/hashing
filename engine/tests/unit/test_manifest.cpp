#include <gtest/gtest.h>

#include "hashvault/error.h"
#include "hashvault/manifest.h"
#include "hashvault/text.h"
#include "test_util.h"

using hv::Algo;

namespace {
const std::string kAbc256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
const std::string kAbcMd5 = "900150983cd24fb0d6963f7d28e17f72";
}  // namespace

TEST(Manifest, GnuTextAndBinaryModes) {
  const auto m = hv::parse_manifest(kAbc256 + "  a.txt\n" + kAbc256 + " *sub/b c.bin\r\n# comment\n\n", Algo::SHA256);
  EXPECT_EQ(m.format, "gnu");
  ASSERT_EQ(m.entries.size(), 2u);
  EXPECT_EQ(m.entries[0].path, "a.txt");
  EXPECT_EQ(m.entries[1].path, "sub/b c.bin");
  EXPECT_EQ(m.entries[1].expected[0].first, Algo::SHA256);
  EXPECT_EQ(m.entries[1].line, 2u);
  EXPECT_TRUE(m.warnings.empty());
}

TEST(Manifest, GnuEscapedNames) {
  const auto m = hv::parse_manifest("\\" + kAbcMd5 + "  new\\nline\\\\back.txt\n", Algo::MD5);
  ASSERT_EQ(m.entries.size(), 1u);
  EXPECT_EQ(m.entries[0].path, "new\nline\\back.txt");
}

TEST(Manifest, GnuNameKeepsSpaces) {
  const auto m = hv::parse_manifest(kAbcMd5 + "   leading space.txt \n", Algo::MD5);
  ASSERT_EQ(m.entries.size(), 1u);
  EXPECT_EQ(m.entries[0].path, " leading space.txt ");
}

TEST(Manifest, AmbiguousLengthWarnsAndHintWins) {
  const auto guessed = hv::parse_manifest(kAbc256 + "  a\n", std::nullopt);
  EXPECT_EQ(guessed.entries[0].expected[0].first, Algo::SHA256);
  EXPECT_EQ(guessed.warnings.size(), 1u);
  const auto hinted = hv::parse_manifest(kAbc256 + "  a\n", Algo::BLAKE3);
  EXPECT_EQ(hinted.entries[0].expected[0].first, Algo::BLAKE3);
  EXPECT_TRUE(hinted.warnings.empty());
}

TEST(Manifest, BsdTags) {
  const auto m = hv::parse_manifest("SHA256 (a b.txt) = " + kAbc256 + "\nMD5 (x) = " + kAbcMd5 +
                                        "\nSHA3-256 (y) = " + kAbc256 + "\n",
                                    std::nullopt);
  EXPECT_EQ(m.format, "bsd");
  ASSERT_EQ(m.entries.size(), 3u);
  EXPECT_EQ(m.entries[0].path, "a b.txt");
  EXPECT_EQ(m.entries[1].expected[0].first, Algo::MD5);
  EXPECT_EQ(m.entries[2].expected[0].first, Algo::SHA3_256);
}

TEST(Manifest, Sfv) {
  const auto m = hv::parse_manifest("; generated\nfile one.bin CBF43926\nother.bin 00000000\n", Algo::CRC32);
  EXPECT_EQ(m.format, "sfv");
  ASSERT_EQ(m.entries.size(), 2u);
  EXPECT_EQ(m.entries[0].path, "file one.bin");
  EXPECT_EQ(m.entries[0].expected[0].second, "cbf43926");
}

TEST(Manifest, Hashdeep) {
  const std::string text =
      "%%%% HASHDEEP-1.0\n%%%% size,md5,sha256,filename\n## comment\n"
      "3," + kAbcMd5 + "," + kAbc256 + ",C:\\data\\abc.txt\n";
  const auto m = hv::parse_manifest(text, std::nullopt);
  EXPECT_EQ(m.format, "hashdeep");
  ASSERT_EQ(m.entries.size(), 1u);
  EXPECT_EQ(m.entries[0].size, 3u);
  EXPECT_EQ(m.entries[0].expected.size(), 2u);
  EXPECT_EQ(m.entries[0].path, "C:\\data\\abc.txt");
}

TEST(Manifest, CsvRoundTripsFormulaGuard) {
  const std::string text = "path,size,sha256\n" + hv::csv_escape("=cmd.txt") + ",3," + kAbc256 + "\n" +
                           hv::csv_escape("with, comma \"q\".txt") + ",3," + kAbc256 + "\n";
  const auto m = hv::parse_manifest(text, std::nullopt);
  EXPECT_EQ(m.format, "csv");
  ASSERT_EQ(m.entries.size(), 2u);
  EXPECT_EQ(m.entries[0].path, "=cmd.txt");
  EXPECT_EQ(m.entries[1].path, "with, comma \"q\".txt");
  EXPECT_EQ(m.entries[1].size, 3u);
}

TEST(Manifest, GarbageIsRejectedWithReason) {
  EXPECT_THROW(hv::parse_manifest("", std::nullopt), hv::Error);
  try {
    hv::parse_manifest("hello world\nnot a hash\n", std::nullopt);
    FAIL();
  } catch (const hv::Error& e) {
    EXPECT_EQ(e.code(), hv::ErrorCode::Corrupt);
    EXPECT_NE(std::string(e.what()).find("Line 1"), std::string::npos);
  }
}

TEST(Manifest, PartiallyBadFileKeepsGoodLines) {
  const auto m = hv::parse_manifest(kAbcMd5 + "  good\nzzzz  bad\n", Algo::MD5);
  EXPECT_EQ(m.entries.size(), 1u);
  EXPECT_EQ(m.warnings.size(), 1u);
}

TEST(Manifest, Encodings) {
  const std::string body = kAbcMd5 + "  \xE0\xA4\x95.txt\n";  // Devanagari KA
  EXPECT_EQ(hv::decode_text_file("\xEF\xBB\xBF" + body), body);
  std::string le = "\xFF\xFE";
  std::string be = "\xFE\xFF";
  for (wchar_t c : hv::utf8_to_wide(body)) {
    le.push_back(static_cast<char>(c & 0xFF));
    le.push_back(static_cast<char>(c >> 8));
    be.push_back(static_cast<char>(c >> 8));
    be.push_back(static_cast<char>(c & 0xFF));
  }
  EXPECT_EQ(hv::decode_text_file(le), body);
  EXPECT_EQ(hv::decode_text_file(be), body);
  EXPECT_EQ(hv::decode_text_file(body), body);
}

TEST(Manifest, LoadFromFileUsesExtension) {
  hvtest::TempDir t;
  const auto p = t / L"sums.sha256";
  hvtest::write_file(p, kAbc256 + "  a\n");
  const auto m = hv::load_manifest(p);
  EXPECT_EQ(m.entries[0].expected[0].first, Algo::SHA256);
  EXPECT_TRUE(m.warnings.empty());
  EXPECT_EQ(hv::algo_from_extension(L"x.MD5"), Algo::MD5);
  EXPECT_EQ(hv::algo_from_extension(L"x.sfv"), Algo::CRC32);
  EXPECT_FALSE(hv::algo_from_extension(L"x.txt").has_value());
}

TEST(Manifest, ResolvePaths) {
  const std::filesystem::path base = L"C:\\base";
  EXPECT_EQ(hv::resolve_manifest_path(base, "sub/a.txt").wstring(), L"C:\\base\\sub\\a.txt");
  EXPECT_EQ(hv::resolve_manifest_path(base, "./a.txt").wstring(), L"C:\\base\\a.txt");
  EXPECT_EQ(hv::resolve_manifest_path(base, "D:\\x.txt").wstring(), L"D:\\x.txt");
}

TEST(Csv, SplitAndEscape) {
  const auto f = hv::csv_split_line("a,\"b,c\",\"d\"\"e\",");
  ASSERT_EQ(f.size(), 4u);
  EXPECT_EQ(f[1], "b,c");
  EXPECT_EQ(f[2], "d\"e");
  EXPECT_EQ(f[3], "");
  EXPECT_EQ(hv::csv_escape("plain"), "plain");
  EXPECT_EQ(hv::csv_escape("+1"), "\"'+1\"");  // spreadsheet formula guard, quoted
  EXPECT_EQ(hv::csv_split_line(hv::csv_escape("+1")).at(0), "'+1");
}
