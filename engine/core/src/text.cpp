#include "hashvault/text.h"

#include "hashvault/error.h"
#include "hashvault/win.h"

namespace hv {

bool is_valid_utf8(std::string_view s) {
  if (s.empty()) return true;
  return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0;
}

std::wstring utf8_to_wide(std::string_view s) {
  if (s.empty()) return {};
  if (s.size() > static_cast<size_t>(INT_MAX)) throw Error(ErrorCode::InvalidArgument, "Text too long");
  const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) throw Error(ErrorCode::InvalidArgument, "Text is not valid UTF-8");
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  // Without WC_ERR_INVALID_CHARS, unpaired surrogates become U+FFFD instead of failing,
  // so an odd NTFS file name can still be displayed.
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::string ansi_to_utf8(std::string_view s) {
  if (s.empty()) return {};
  const int n = ::MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return wide_to_utf8(w);
}

std::filesystem::path path_from_utf8(std::string_view s) { return std::filesystem::path(utf8_to_wide(s)); }

std::string path_to_utf8(const std::filesystem::path& p) { return wide_to_utf8(p.native()); }

std::wstring to_extended_path(const std::filesystem::path& p) {
  const std::wstring& in = p.native();
  if (in.rfind(LR"(\\?\)", 0) == 0) return in;
  // GetFullPathNameW resolves relative paths, '.' and '..', and normalizes separators.
  // It is not limited by MAX_PATH for its output.
  DWORD need = ::GetFullPathNameW(in.c_str(), 0, nullptr, nullptr);
  if (need == 0) throw win32_error(::GetLastError(), "resolve path", path_to_utf8(p));
  std::wstring full(need, L'\0');
  DWORD got = ::GetFullPathNameW(in.c_str(), need, full.data(), nullptr);
  if (got == 0 || got >= need) throw win32_error(::GetLastError(), "resolve path", path_to_utf8(p));
  full.resize(got);
  if (full.rfind(LR"(\\.\)", 0) == 0) return full;                 // device path, leave alone
  if (full.rfind(LR"(\\)", 0) == 0) return LR"(\\?\UNC\)" + full.substr(2);  // \\server\share
  return LR"(\\?\)" + full;
}

std::filesystem::path strip_extended_prefix(const std::filesystem::path& p) {
  const std::wstring& s = p.native();
  if (s.rfind(LR"(\\?\UNC\)", 0) == 0) return std::filesystem::path(LR"(\\)" + s.substr(8));
  if (s.rfind(LR"(\\?\)", 0) == 0) return std::filesystem::path(s.substr(4));
  return p;
}

std::string to_hex(std::span<const uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(bytes.size() * 2, '\0');
  for (size_t i = 0; i < bytes.size(); ++i) {
    out[2 * i] = kHex[bytes[i] >> 4];
    out[2 * i + 1] = kHex[bytes[i] & 0xF];
  }
  return out;
}

std::optional<std::vector<uint8_t>> from_hex(std::string_view hex) {
  if (hex.size() % 2 != 0) return std::nullopt;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::vector<uint8_t> out(hex.size() / 2);
  for (size_t i = 0; i < out.size(); ++i) {
    const int hi = nib(hex[2 * i]), lo = nib(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return std::nullopt;
    out[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  return out;
}

std::string normalize_hex(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ':' || c == '-') continue;
    out.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c));
  }
  return out;
}

std::string ascii_lower(std::string_view s) {
  std::string out(s);
  for (auto& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

bool iequals_ascii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return true;
}

}  // namespace hv
