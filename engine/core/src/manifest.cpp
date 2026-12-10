#include "hashvault/manifest.h"

#include <algorithm>
#include <fstream>

#include "hashvault/error.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {
namespace {

bool is_hex(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  });
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
  return s;
}

std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  size_t start = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i == text.size() || text[i] == '\n') {
      std::string_view l = text.substr(start, i - start);
      if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
      lines.push_back(l);
      start = i + 1;
    }
  }
  return lines;
}

// coreutils escaping: names containing '\' or '\n' are written with a leading '\'
// on the line and the characters escaped as "\\" and "\n".
std::optional<std::string> unescape_gnu(std::string_view s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\') {
      out.push_back(s[i]);
      continue;
    }
    if (++i >= s.size()) return std::nullopt;
    if (s[i] == '\\') out.push_back('\\');
    else if (s[i] == 'n') out.push_back('\n');
    else if (s[i] == 'r') out.push_back('\r');
    else return std::nullopt;
  }
  return out;
}

// Algorithms a checksum file can verify. Similarity hashes (TLSH) are not proof of
// identity, so a TLSH column or tag is ignored like any unknown one.
std::optional<Algo> parse_exact_algo(std::string_view key) {
  const auto a = parse_algo(key);
  if (a && algo_info(*a).family == AlgoFamily::Fuzzy) return std::nullopt;
  return a;
}

std::optional<Algo> bsd_tag_algo(std::string_view tag) {
  std::string t = ascii_lower(tag);
  if (t == "sha3-256" || t == "sha3_256") return Algo::SHA3_256;
  if (t == "sha3-512" || t == "sha3_512") return Algo::SHA3_512;
  if (t == "xxh128") return Algo::XXH3_128;
  if (t == "xxh3" || t == "xxh3_64") return Algo::XXH3_64;
  return parse_exact_algo(t);
}

Algo pick_by_length(size_t len, std::optional<Algo> hint, Manifest& m, bool& warned) {
  if (hint && algo_info(*hint).bits / 4 == static_cast<int>(len)) return *hint;
  const auto cands = algos_for_hex_length(len);
  if (cands.empty()) throw Error(ErrorCode::Corrupt, "unrecognized digest length");
  if (cands.size() > 1 && !warned) {
    m.warnings.push_back("Digest length " + std::to_string(len) + " fits several algorithms; assumed " +
                         std::string(algo_info(cands.front()).name) +
                         ". Choose the algorithm explicitly if this is wrong.");
    warned = true;
  }
  return cands.front();
}

Manifest parse_hashdeep(const std::vector<std::string_view>& lines) {
  Manifest m;
  m.format = "hashdeep";
  std::vector<std::string> cols;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string_view l = trim(lines[i]);
    if (l.empty() || l.front() == '#') continue;
    if (l.rfind("%%%%", 0) == 0) {
      std::string_view rest = trim(l.substr(4));
      if (rest.rfind("HASHDEEP", 0) == 0) continue;
      cols.clear();
      for (auto& c : csv_split_line(rest)) cols.push_back(ascii_lower(c));
      continue;
    }
    if (cols.empty()) {
      m.warnings.push_back("Line " + std::to_string(i + 1) + ": data before column header");
      continue;
    }
    const auto f = csv_split_line(l);
    if (f.size() != cols.size()) {
      m.warnings.push_back("Line " + std::to_string(i + 1) + ": wrong number of columns");
      continue;
    }
    ManifestEntry e;
    e.line = i + 1;
    for (size_t c = 0; c < cols.size(); ++c) {
      if (cols[c] == "filename") {
        e.path = f[c];
      } else if (cols[c] == "size") {
        try {
          e.size = std::stoull(f[c]);
        } catch (const std::exception&) {
          m.warnings.push_back("Line " + std::to_string(i + 1) + ": invalid size");
        }
      } else if (auto a = parse_exact_algo(cols[c]); a && is_hex(f[c])) {
        e.expected.emplace_back(*a, ascii_lower(f[c]));
      }
    }
    if (!e.path.empty() && !e.expected.empty()) m.entries.push_back(std::move(e));
  }
  return m;
}

Manifest parse_csv(const std::vector<std::string_view>& lines) {
  Manifest m;
  m.format = "csv";
  const auto header = csv_split_line(lines.front());
  std::vector<std::optional<Algo>> algo_cols;
  int path_col = -1, size_col = -1;
  for (size_t c = 0; c < header.size(); ++c) {
    const std::string h = ascii_lower(header[c]);
    if (h == "path") path_col = static_cast<int>(c);
    if (h == "size") size_col = static_cast<int>(c);
    algo_cols.push_back((h == "path" || h == "size") ? std::nullopt : parse_exact_algo(h));
  }
  for (size_t i = 1; i < lines.size(); ++i) {
    if (trim(lines[i]).empty()) continue;
    const auto f = csv_split_line(lines[i]);
    if (f.size() != header.size()) {
      m.warnings.push_back("Line " + std::to_string(i + 1) + ": wrong number of columns");
      continue;
    }
    ManifestEntry e;
    e.line = i + 1;
    if (path_col < 0) {
      m.warnings.push_back("The CSV file has no \"path\" column.");
      break;
    }
    e.path = f[static_cast<size_t>(path_col)];
    // Undo csv_escape()'s formula guard ("'=x" was written for a path starting with '=').
    if (e.path.size() >= 2 && e.path[0] == '\'' &&
        (e.path[1] == '=' || e.path[1] == '+' || e.path[1] == '-' || e.path[1] == '@'))
      e.path.erase(0, 1);
    if (size_col >= 0 && !f[static_cast<size_t>(size_col)].empty()) {
      try {
        e.size = std::stoull(f[static_cast<size_t>(size_col)]);
      } catch (const std::exception&) {
        m.warnings.push_back("Line " + std::to_string(i + 1) + ": invalid size");
      }
    }
    for (size_t c = 0; c < f.size(); ++c)
      if (algo_cols[c] && is_hex(f[c])) e.expected.emplace_back(*algo_cols[c], ascii_lower(f[c]));
    if (!e.path.empty() && !e.expected.empty()) m.entries.push_back(std::move(e));
  }
  return m;
}

}  // namespace

std::optional<Algo> algo_from_extension(const std::filesystem::path& p) {
  std::string ext = ascii_lower(path_to_utf8(p.extension()));
  if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
  if (ext == "md5") return Algo::MD5;
  if (ext == "sha1") return Algo::SHA1;
  if (ext == "sha256") return Algo::SHA256;
  if (ext == "sha512") return Algo::SHA512;
  if (ext == "sha3-256" || ext == "sha3") return Algo::SHA3_256;
  if (ext == "sha3-512") return Algo::SHA3_512;
  if (ext == "b3" || ext == "blake3") return Algo::BLAKE3;
  if (ext == "xxh3" || ext == "xxh64") return Algo::XXH3_64;
  if (ext == "xxh128") return Algo::XXH3_128;
  if (ext == "sfv" || ext == "crc32") return Algo::CRC32;
  return std::nullopt;
}

std::vector<Algo> algos_for_hex_length(size_t n) {
  switch (n) {
    case 8: return {Algo::CRC32, Algo::CRC32C};
    case 16: return {Algo::XXH3_64};
    case 32: return {Algo::MD5, Algo::XXH3_128};
    case 40: return {Algo::SHA1};
    case 64: return {Algo::SHA256, Algo::SHA3_256, Algo::BLAKE3};
    case 128: return {Algo::SHA512, Algo::SHA3_512};
    default: return {};
  }
}

std::string decode_text_file(std::string_view raw) {
  auto from_utf16 = [](std::string_view b, bool big_endian) {
    std::wstring w;
    w.reserve(b.size() / 2);
    for (size_t i = 0; i + 1 < b.size(); i += 2) {
      const auto lo = static_cast<uint8_t>(b[i]), hi = static_cast<uint8_t>(b[i + 1]);
      w.push_back(static_cast<wchar_t>(big_endian ? (lo << 8 | hi) : (hi << 8 | lo)));
    }
    return wide_to_utf8(w);
  };
  if (raw.size() >= 3 && raw.substr(0, 3) == "\xEF\xBB\xBF") return std::string(raw.substr(3));
  if (raw.size() >= 2 && raw.substr(0, 2) == "\xFF\xFE") return from_utf16(raw.substr(2), false);
  if (raw.size() >= 2 && raw.substr(0, 2) == "\xFE\xFF") return from_utf16(raw.substr(2), true);
  if (is_valid_utf8(raw)) return std::string(raw);
  return ansi_to_utf8(raw);
}

Manifest parse_manifest(std::string_view text, std::optional<Algo> hint) {
  const auto lines = split_lines(text);
  size_t first = 0;
  while (first < lines.size() && trim(lines[first]).empty()) ++first;
  if (first == lines.size()) throw Error(ErrorCode::Corrupt, "The checksum file is empty.");
  const std::string_view head = trim(lines[first]);
  if (head.rfind("%%%% HASHDEEP", 0) == 0) return parse_hashdeep(lines);
  if (ascii_lower(head).rfind("path,", 0) == 0 || ascii_lower(head).rfind("\"path\",", 0) == 0) {
    std::vector<std::string_view> rest(lines.begin() + static_cast<std::ptrdiff_t>(first), lines.end());
    return parse_csv(rest);
  }

  Manifest m;
  bool warned = false;
  const bool sfv = hint == Algo::CRC32;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string_view l = lines[i];
    std::string_view t = trim(l);
    if (t.empty() || t.front() == '#' || t.front() == ';') continue;
    const std::string where = "Line " + std::to_string(i + 1) + ": ";
    try {
      // BSD tag style: ALGO (name) = hex
      if (const auto paren = t.find(" ("); paren != std::string_view::npos && t.rfind(") = ") != std::string_view::npos &&
                                         paren < t.rfind(") = ")) {
        const auto close = t.rfind(") = ");
        const auto a = bsd_tag_algo(t.substr(0, paren));
        const std::string_view name = t.substr(paren + 2, close - paren - 2);
        const std::string_view hex = trim(t.substr(close + 4));
        if (!a) throw Error(ErrorCode::Unsupported, "unsupported algorithm \"" + std::string(t.substr(0, paren)) + "\"");
        if (!is_hex(hex) || hex.size() != static_cast<size_t>(algo_info(*a).bits / 4))
          throw Error(ErrorCode::Corrupt, "digest does not match the algorithm length");
        m.format = "bsd";
        m.entries.push_back({std::string(name), {{*a, ascii_lower(hex)}}, std::nullopt, i + 1});
        continue;
      }
      if (sfv) {
        const auto sp = t.find_last_of(" \t");
        if (sp == std::string_view::npos) throw Error(ErrorCode::Corrupt, "expected \"name crc32\"");
        const std::string_view hex = t.substr(sp + 1);
        if (!is_hex(hex) || hex.size() != 8) throw Error(ErrorCode::Corrupt, "expected an 8-digit CRC32");
        m.format = "sfv";
        m.entries.push_back({std::string(trim(t.substr(0, sp))), {{Algo::CRC32, ascii_lower(hex)}}, std::nullopt, i + 1});
        continue;
      }
      // GNU: [\]hex<space>(' '|'*')name   -- the name keeps its own leading/trailing spaces.
      bool escaped = false;
      std::string_view g = l;
      if (!g.empty() && g.back() == '\r') g.remove_suffix(1);
      if (!g.empty() && g.front() == '\\') {
        escaped = true;
        g.remove_prefix(1);
      }
      const auto sp = g.find(' ');
      if (sp == std::string_view::npos || sp + 2 > g.size()) throw Error(ErrorCode::Corrupt, "expected \"<hash>  <file name>\"");
      const std::string_view hex = g.substr(0, sp);
      if (!is_hex(hex)) throw Error(ErrorCode::Corrupt, "hash is not hexadecimal");
      std::string_view name = g.substr(sp + 1);
      if (!name.empty() && (name.front() == ' ' || name.front() == '*')) name.remove_prefix(1);
      if (name.empty()) throw Error(ErrorCode::Corrupt, "missing file name");
      std::string nm(name);
      if (escaped) {
        auto u = unescape_gnu(name);
        if (!u) throw Error(ErrorCode::Corrupt, "invalid escape sequence in file name");
        nm = *u;
      }
      const Algo a = pick_by_length(hex.size(), hint, m, warned);
      m.format = "gnu";
      m.entries.push_back({std::move(nm), {{a, ascii_lower(hex)}}, std::nullopt, i + 1});
    } catch (const Error& e) {
      m.warnings.push_back(where + e.what());
    }
  }
  if (m.entries.empty())
    throw Error(ErrorCode::Corrupt, "No checksum entries were recognized in the file" +
                                        (m.warnings.empty() ? std::string(".") : " (" + m.warnings.front() + ")."));
  return m;
}

Manifest load_manifest(const std::filesystem::path& p, std::optional<Algo> override_algo) {
  const std::wstring ext = to_extended_path(p);
  UniqueHandle h(::CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!h.valid()) throw win32_error(::GetLastError(), "open", path_to_utf8(p));
  LARGE_INTEGER sz{};
  ::GetFileSizeEx(h.get(), &sz);
  if (sz.QuadPart > (512ll << 20))
    throw Error(ErrorCode::Unsupported, "The checksum file is larger than 512 MB; split it into smaller files.");
  std::string raw(static_cast<size_t>(sz.QuadPart), '\0');
  DWORD got = 0;
  size_t off = 0;
  while (off < raw.size()) {
    const DWORD want = static_cast<DWORD>(std::min<size_t>(raw.size() - off, 1u << 30));
    if (!::ReadFile(h.get(), raw.data() + off, want, &got, nullptr)) throw win32_error(::GetLastError(), "read", path_to_utf8(p));
    if (got == 0) break;
    off += got;
  }
  raw.resize(off);
  return parse_manifest(decode_text_file(raw), override_algo ? override_algo : algo_from_extension(p));
}

std::filesystem::path resolve_manifest_path(const std::filesystem::path& base_dir, std::string_view entry_path) {
  std::wstring w = utf8_to_wide(entry_path);
  std::replace(w.begin(), w.end(), L'/', L'\\');
  std::filesystem::path p(w);
  if (p.is_absolute() || p.has_root_name()) return p;
  while (w.rfind(L".\\", 0) == 0) w.erase(0, 2);
  return base_dir / std::filesystem::path(w);
}

std::vector<std::string> csv_split_line(std::string_view line) {
  std::vector<std::string> out;
  std::string cur;
  bool q = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (q) {
      if (c == '"') {
        if (i + 1 < line.size() && line[i + 1] == '"') {
          cur.push_back('"');
          ++i;
        } else {
          q = false;
        }
      } else {
        cur.push_back(c);
      }
    } else if (c == '"') {
      q = true;
    } else if (c == ',') {
      out.push_back(std::move(cur));
      cur.clear();
    } else if (c != '\r') {
      cur.push_back(c);
    }
  }
  out.push_back(std::move(cur));
  return out;
}

std::string csv_escape(std::string_view f) {
  // Also neutralize spreadsheet formula injection (=, +, -, @ at the start).
  const bool formula = !f.empty() && (f.front() == '=' || f.front() == '+' || f.front() == '-' || f.front() == '@');
  if (!formula && f.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(f);
  std::string out = "\"";
  if (formula) out.push_back('\'');
  for (char c : f) {
    if (c == '"') out.push_back('"');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

}  // namespace hv
