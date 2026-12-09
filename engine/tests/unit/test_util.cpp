#include "test_util.h"

#include <atomic>
#include <random>
#include <thread>

#include "hashvault/algorithms.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hvtest {

TempDir::TempDir() {
  static std::atomic<int> counter{0};
  // "परीक्षण" (Hindi: "test") + emoji.
  p_ = std::filesystem::temp_directory_path() /
       (L"hv-परीक्षण-\U0001F4C1-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(counter++));
  std::filesystem::create_directories(p_);
}

TempDir::~TempDir() {
  // Remove with \\?\ so long-path test trees can be deleted too.
  std::error_code ec;
  std::filesystem::remove_all(std::filesystem::path(hv::to_extended_path(p_)), ec);
}

void write_file(const std::filesystem::path& p, std::string_view bytes) {
  const std::wstring ext = hv::to_extended_path(p);
  HANDLE h = ::CreateFileW(ext.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(h, INVALID_HANDLE_VALUE) << "create " << hv::path_to_utf8(p);
  DWORD n = 0;
  if (!bytes.empty()) ::WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr);
  ::CloseHandle(h);
}

std::string read_file(const std::filesystem::path& p) {
  const std::wstring ext = hv::to_extended_path(p);
  HANDLE h = ::CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return {};
  std::string out;
  char buf[65536];
  DWORD n = 0;
  while (::ReadFile(h, buf, sizeof buf, &n, nullptr) && n > 0) out.append(buf, n);
  ::CloseHandle(h);
  return out;
}

std::vector<uint8_t> bytes_of(std::string_view s) { return {s.begin(), s.end()}; }
std::string hex_of(const std::vector<uint8_t>& b) { return hv::to_hex(b); }

std::string repeat(std::string_view s, size_t n) {
  std::string out;
  out.reserve(s.size() * n);
  for (size_t i = 0; i < n; ++i) out.append(s);
  return out;
}

std::string random_bytes(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::string s(n, '\0');
  for (auto& c : s) c = static_cast<char>(rng() & 0xFF);
  return s;
}

void set_mtime(const std::filesystem::path& p, int64_t ticks) {
  const std::wstring ext = hv::to_extended_path(p);
  HANDLE h = ::CreateFileW(ext.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(h, INVALID_HANDLE_VALUE);
  FILETIME ft{static_cast<DWORD>(ticks & 0xFFFFFFFF), static_cast<DWORD>(static_cast<uint64_t>(ticks) >> 32)};
  ::SetFileTime(h, nullptr, nullptr, &ft);
  ::CloseHandle(h);
}

int64_t get_mtime(const std::filesystem::path& p) {
  WIN32_FILE_ATTRIBUTE_DATA ad{};
  ::GetFileAttributesExW(hv::to_extended_path(p).c_str(), GetFileExInfoStandard, &ad);
  return hv::filetime_to_int64(ad.ftLastWriteTime);
}

namespace {
void put16(std::string& s, uint16_t v) {
  s.push_back(static_cast<char>(v & 0xFF));
  s.push_back(static_cast<char>(v >> 8));
}
void put32(std::string& s, uint32_t v) {
  put16(s, static_cast<uint16_t>(v & 0xFFFF));
  put16(s, static_cast<uint16_t>(v >> 16));
}
uint32_t crc32_of(std::string_view d) {
  const auto b = hv::hash_bytes(hv::Algo::CRC32, {reinterpret_cast<const uint8_t*>(d.data()), d.size()});
  return (uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3];
}
}  // namespace

std::string make_stored_zip(const std::vector<std::pair<std::string, std::string>>& entries) {
  std::string out, central;
  for (const auto& [name, data] : entries) {
    const uint32_t offset = static_cast<uint32_t>(out.size());
    const uint32_t crc = crc32_of(data);
    const uint16_t flags = 0x0800;  // UTF-8 names
    put32(out, 0x04034b50);
    put16(out, 20);
    put16(out, flags);
    put16(out, 0);  // stored
    put16(out, 0);
    put16(out, 0x21);
    put32(out, crc);
    put32(out, static_cast<uint32_t>(data.size()));
    put32(out, static_cast<uint32_t>(data.size()));
    put16(out, static_cast<uint16_t>(name.size()));
    put16(out, 0);
    out += name;
    out += data;
    put32(central, 0x02014b50);
    put16(central, 20);
    put16(central, 20);
    put16(central, flags);
    put16(central, 0);
    put16(central, 0);
    put16(central, 0x21);
    put32(central, crc);
    put32(central, static_cast<uint32_t>(data.size()));
    put32(central, static_cast<uint32_t>(data.size()));
    put16(central, static_cast<uint16_t>(name.size()));
    put16(central, 0);
    put16(central, 0);
    put16(central, 0);
    put16(central, 0);
    put32(central, 0);
    put32(central, offset);
    central += name;
  }
  const uint32_t cd_off = static_cast<uint32_t>(out.size());
  out += central;
  put32(out, 0x06054b50);
  put16(out, 0);
  put16(out, 0);
  put16(out, static_cast<uint16_t>(entries.size()));
  put16(out, static_cast<uint16_t>(entries.size()));
  put32(out, static_cast<uint32_t>(central.size()));
  put32(out, cd_off);
  put16(out, 0);
  return out;
}

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

}  // namespace hvtest
