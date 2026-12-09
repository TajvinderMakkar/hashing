#pragma once
// Checksum-file ("manifest") parsing.
// Supported formats:
//   GNU coreutils  : "<hex>  name" / "<hex> *name", and "\<hex>  esc\\aped\nname"
//   BSD / --tag    : "SHA256 (name) = <hex>"
//   SFV            : "name <crc32>"            (.sfv files, ';' comments)
//   hashdeep       : "%%%% HASHDEEP-1.0" header + "%%%% size,md5,sha256,filename" columns
//   HashVault CSV  : header "path,size,...,<algorithm keys>"
// Text encodings: UTF-8 (with/without BOM), UTF-16 LE/BE with BOM, ANSI code page fallback.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hashvault/algorithms.h"

namespace hv {

struct ManifestEntry {
  std::string path;                                   // UTF-8 as written ('/' or '\' separators)
  std::vector<std::pair<Algo, std::string>> expected; // lowercase hex
  std::optional<uint64_t> size;                       // hashdeep / CSV only
  size_t line = 0;
};

struct Manifest {
  std::string format;                                 // "gnu", "bsd", "sfv", "hashdeep", "csv"
  std::vector<ManifestEntry> entries;
  std::vector<std::string> warnings;                  // unparsable lines, assumptions made
};

std::optional<Algo> algo_from_extension(const std::filesystem::path& p);
// Algorithms whose digest has this many hex characters, most common first.
std::vector<Algo> algos_for_hex_length(size_t hex_chars);

std::string decode_text_file(std::string_view raw);  // any supported encoding -> UTF-8
Manifest parse_manifest(std::string_view utf8_text, std::optional<Algo> algo_hint);
// Reads and parses; the algorithm hint comes from `override`, else the file extension.
Manifest load_manifest(const std::filesystem::path& p, std::optional<Algo> override_algo = std::nullopt);

// Resolves an entry path against the folder the manifest applies to.
std::filesystem::path resolve_manifest_path(const std::filesystem::path& base_dir, std::string_view entry_path);

// Minimal RFC 4180 CSV helpers (shared with export).
std::vector<std::string> csv_split_line(std::string_view line);
std::string csv_escape(std::string_view field);

}  // namespace hv
