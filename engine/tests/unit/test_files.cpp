#include <gtest/gtest.h>

#include "hashvault/error.h"
#include "hashvault/file_hash.h"
#include "hashvault/text.h"
#include "hashvault/win.h"
#include "test_util.h"

using hv::Algo;
using hvtest::TempDir;

namespace {
std::string sha256_hex(std::string_view s) { return hv::to_hex(hv::hash_bytes(Algo::SHA256, hvtest::bytes_of(s))); }

std::string digest_of(const hv::FileHashResult& r, Algo a) {
  for (const auto& [x, h] : r.digests)
    if (x == a) return h;
  return {};
}
}  // namespace

TEST(Files, UnicodeNameAndContent) {
  TempDir t;
  const auto p = t / L"हिंदी फ़ाइल \U0001F600.bin";
  const std::string data = hvtest::random_bytes(10'000'123, 3);
  hvtest::write_file(p, data);
  hv::HashRequest req{{Algo::SHA256, Algo::MD5, Algo::BLAKE3}, {}, 0};
  uint64_t progressed = 0;
  const auto r = hv::hash_file(p, req, nullptr, [&](uint64_t n) { progressed += n; });
  EXPECT_EQ(r.bytes_read, data.size());
  EXPECT_EQ(progressed, data.size());
  EXPECT_EQ(r.id.size, data.size());
  EXPECT_FALSE(r.changed_during_read);
  EXPECT_EQ(digest_of(r, Algo::SHA256), sha256_hex(data));
  EXPECT_EQ(digest_of(r, Algo::MD5), hv::to_hex(hv::hash_bytes(Algo::MD5, hvtest::bytes_of(data))));
  EXPECT_EQ(r.id.path.filename().wstring(), L"हिंदी फ़ाइल \U0001F600.bin");
}

TEST(Files, EmptyFile) {
  TempDir t;
  const auto p = t / L"empty.txt";
  hvtest::write_file(p, "");
  const auto r = hv::hash_file(p, {{Algo::SHA256, Algo::CRC32}, {}, 0}, nullptr, nullptr);
  EXPECT_EQ(r.bytes_read, 0u);
  EXPECT_EQ(digest_of(r, Algo::SHA256), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(digest_of(r, Algo::CRC32), "00000000");
}

TEST(Files, SmallChunkSizesGiveSameResult) {
  TempDir t;
  const auto p = t / L"chunks.bin";
  const std::string data = hvtest::random_bytes(1'000'003, 4);
  hvtest::write_file(p, data);
  hv::HashRequest req{{Algo::SHA256}, {}, 0};
  for (size_t chunk : {size_t{4096}, size_t{65536}, size_t{1} << 20, hv::kDefaultChunkSize}) {
    const auto r = hv::hash_file(p, req, nullptr, nullptr, chunk);
    EXPECT_EQ(digest_of(r, Algo::SHA256), sha256_hex(data)) << chunk;
  }
}

TEST(Files, PathLongerThanMaxPath) {
  TempDir t;
  std::filesystem::path dir = t.path();
  for (int i = 0; i < 12; ++i) dir /= std::wstring(30, static_cast<wchar_t>(L'a' + i));
  std::filesystem::create_directories(std::filesystem::path(hv::to_extended_path(dir)));
  const auto p = dir / L"deep file.txt";
  ASSERT_GT(p.wstring().size(), 260u);
  hvtest::write_file(p, "deep");
  const auto r = hv::hash_file(p, {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
  EXPECT_EQ(digest_of(r, Algo::SHA256), sha256_hex("deep"));
  EXPECT_EQ(r.id.path.wstring().rfind(L"\\\\?\\", 0), std::wstring::npos) << "identity path must not carry the prefix";
}

TEST(Files, MissingFileIsNotFound) {
  TempDir t;
  try {
    hv::hash_file(t / L"nope.bin", {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
    FAIL() << "expected an error";
  } catch (const hv::Error& e) {
    EXPECT_EQ(e.code(), hv::ErrorCode::NotFound);
    EXPECT_NE(std::string(e.what()).find("nope.bin"), std::string::npos) << "message names the file";
  }
}

TEST(Files, ExclusivelyLockedFileIsInUse) {
  TempDir t;
  const auto p = t / L"locked.bin";
  hvtest::write_file(p, "data");
  HANDLE h = ::CreateFileW(hv::to_extended_path(p).c_str(), GENERIC_READ, 0 /* no sharing */, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(h, INVALID_HANDLE_VALUE);
  try {
    hv::hash_file(p, {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
    ADD_FAILURE() << "expected an error";
  } catch (const hv::Error& e) {
    EXPECT_EQ(e.code(), hv::ErrorCode::InUse);
  }
  ::CloseHandle(h);
}

TEST(Files, FileOpenForWritingByAnotherProgramCanBeRead) {
  TempDir t;
  const auto p = t / L"shared.log";
  hvtest::write_file(p, "log line\n");
  HANDLE h = ::CreateFileW(hv::to_extended_path(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(h, INVALID_HANDLE_VALUE);
  const auto r = hv::hash_file(p, {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
  EXPECT_EQ(digest_of(r, Algo::SHA256), sha256_hex("log line\n"));
  ::CloseHandle(h);
}

TEST(Files, ChangeDuringReadIsDetected) {
  TempDir t;
  const auto p = t / L"growing.bin";
  hvtest::write_file(p, hvtest::random_bytes(2'000'000, 5));
  bool appended = false;
  const auto r = hv::hash_file(
      p, {{Algo::SHA256}, {}, 0}, nullptr,
      [&](uint64_t) {
        if (appended) return;
        appended = true;
        HANDLE h = ::CreateFileW(hv::to_extended_path(p).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, 0, nullptr);
        ASSERT_NE(h, INVALID_HANDLE_VALUE);
        DWORD n = 0;
        ::WriteFile(h, "more", 4, &n, nullptr);
        ::CloseHandle(h);
      },
      65536);
  EXPECT_TRUE(appended);
  EXPECT_TRUE(r.changed_during_read);
}

TEST(Files, CancelStopsHashing) {
  TempDir t;
  const auto p = t / L"big.bin";
  hvtest::write_file(p, hvtest::random_bytes(3'000'000, 6));
  hv::JobControl ctl;
  int calls = 0;
  try {
    hv::hash_file(p, {{Algo::SHA256}, {}, 0}, &ctl, [&](uint64_t) {
      if (++calls == 2) ctl.cancel();
    }, 65536);
    FAIL() << "expected cancellation";
  } catch (const hv::Error& e) {
    EXPECT_EQ(e.code(), hv::ErrorCode::Cancelled);
  }
  EXPECT_LT(calls, 10);
}

TEST(Files, PiecewiseThroughFile) {
  TempDir t;
  const auto p = t / L"pw.bin";
  hvtest::write_file(p, hvtest::random_bytes(300'000, 8));
  const auto r = hv::hash_file(p, {{Algo::SHA256}, {}, 65536}, nullptr, nullptr, 50'000);
  ASSERT_TRUE(r.piecewise.has_value());
  EXPECT_EQ(r.piecewise->block_count, 5u);
  EXPECT_EQ(r.piecewise->merkle_root.size(), 64u);
}

TEST(Files, CompareBytes) {
  TempDir t;
  std::string a = hvtest::random_bytes(500'000, 9);
  std::string b = a;
  b[10] ^= 1;
  b[11] ^= 1;
  b[400'000] ^= 0x55;
  b += "tail";
  hvtest::write_file(t / L"a.bin", a);
  hvtest::write_file(t / L"b.bin", b);
  const auto d = hv::compare_bytes(t / L"a.bin", t / L"b.bin", nullptr, nullptr);
  EXPECT_EQ(d.size_a, a.size());
  EXPECT_EQ(d.size_b, b.size());
  EXPECT_EQ(d.compared, a.size());
  EXPECT_EQ(d.differing_bytes, 3u);
  ASSERT_TRUE(d.first_difference.has_value());
  EXPECT_EQ(*d.first_difference, 10u);
  ASSERT_EQ(d.ranges.size(), 2u);
  EXPECT_EQ(d.ranges[0].offset, 10u);
  EXPECT_EQ(d.ranges[0].length, 2u);
  EXPECT_EQ(d.ranges[1].offset, 400'000u);

  hvtest::write_file(t / L"c.bin", a);
  const auto same = hv::compare_bytes(t / L"a.bin", t / L"c.bin", nullptr, nullptr);
  EXPECT_EQ(same.differing_bytes, 0u);
  EXPECT_FALSE(same.first_difference.has_value());
}

TEST(Files, ArchiveEntries) {
  TempDir t;
  const auto p = t / L"bundle.zip";
  hvtest::write_file(p, hvtest::make_stored_zip({{"hello.txt", "hello"}, {"dir/नमस्ते.txt", "namaste"}, {"empty", ""}}));
  ASSERT_TRUE(hv::is_archive_path(p));
  const auto r = hv::hash_archive_entries(p, {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
  EXPECT_TRUE(r.error.empty()) << r.error;
  ASSERT_EQ(r.entries.size(), 3u);
  EXPECT_EQ(r.entries[0].path, "hello.txt");
  EXPECT_EQ(r.entries[0].digests.at(0).second, sha256_hex("hello"));
  EXPECT_EQ(r.entries[1].path, "dir/\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87.txt");
  EXPECT_EQ(r.entries[1].digests.at(0).second, sha256_hex("namaste"));
  EXPECT_EQ(r.entries[2].size, 0u);
  EXPECT_EQ(hv::count_archive_entries(p, 1000), 3u);
}

TEST(Files, CorruptArchiveReportsErrorNotCrash) {
  TempDir t;
  const auto p = t / L"broken.zip";
  hvtest::write_file(p, "PK\x03\x04 this is not really a zip file");
  const auto r = hv::hash_archive_entries(p, {{Algo::SHA256}, {}, 0}, nullptr, nullptr);
  EXPECT_FALSE(r.error.empty());
}
