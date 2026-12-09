#pragma once
// UTF-8 <-> UTF-16 conversion, path helpers and hex encoding.
// Rule: paths are std::filesystem::path (UTF-16) inside the engine and UTF-8 on the wire.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hv {

std::wstring utf8_to_wide(std::string_view s);          // throws Error(InvalidArgument) on invalid UTF-8
std::string wide_to_utf8(std::wstring_view s);          // lone surrogates are replaced by U+FFFD
bool is_valid_utf8(std::string_view s);
std::string ansi_to_utf8(std::string_view s);           // system ANSI code page -> UTF-8

std::filesystem::path path_from_utf8(std::string_view s);
std::string path_to_utf8(const std::filesystem::path& p);

// Absolute, normalized path with the \\?\ (or \\?\UNC\) prefix so Win32 calls
// accept paths longer than MAX_PATH. Input may be relative (resolved against cwd).
std::wstring to_extended_path(const std::filesystem::path& p);
// Removes a \\?\ or \\?\UNC\ prefix (for display and storage).
std::filesystem::path strip_extended_prefix(const std::filesystem::path& p);

std::string to_hex(std::span<const uint8_t> bytes);
std::optional<std::vector<uint8_t>> from_hex(std::string_view hex);
// Lower-cases and removes whitespace / ':' / '-' separators (users paste "A3F1 C09E ...").
std::string normalize_hex(std::string_view s);

std::string ascii_lower(std::string_view s);
bool iequals_ascii(std::string_view a, std::string_view b);

}  // namespace hv
