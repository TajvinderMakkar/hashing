#pragma once
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace hvtest {

// Unique temporary folder (deleted on destruction). Its name contains Hindi and an emoji
// so every test that uses it exercises Unicode paths.
class TempDir {
 public:
  TempDir();
  ~TempDir();
  const std::filesystem::path& path() const { return p_; }
  std::filesystem::path operator/(const std::wstring& rel) const { return p_ / rel; }

 private:
  std::filesystem::path p_;
};

void write_file(const std::filesystem::path& p, std::string_view bytes);
std::string read_file(const std::filesystem::path& p);
std::vector<uint8_t> bytes_of(std::string_view s);
std::string hex_of(const std::vector<uint8_t>& b);
std::string repeat(std::string_view s, size_t n);
// Deterministic pseudo-random bytes.
std::string random_bytes(size_t n, uint32_t seed);
// Sets a file's last-write time (FILETIME ticks).
void set_mtime(const std::filesystem::path& p, int64_t ticks);
int64_t get_mtime(const std::filesystem::path& p);
// Builds a ZIP archive with "stored" (uncompressed) entries.
std::string make_stored_zip(const std::vector<std::pair<std::string, std::string>>& entries);
// Polls until pred() is true or the timeout expires.
bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = std::chrono::seconds(60));

}  // namespace hvtest
