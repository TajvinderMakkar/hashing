#include "hashvault/library.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>

#include "hashvault/error.h"
#include "hashvault/manifest.h"
#include "hashvault/sqlite.h"
#include "hashvault/store.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {
namespace {

constexpr size_t kBatch = 50'000;
constexpr size_t kMaxWarnings = 20;

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
  return s;
}

std::string_view unquote(std::string_view s) {
  s = trim(s);
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
  return trim(s);
}

bool library_algo(Algo a) {
  const auto& i = algo_info(a);
  return i.family == AlgoFamily::Cryptographic && !i.keyed;
}

std::optional<Algo> algo_for_hex(size_t hex_chars) {
  for (Algo a : algos_for_hex_length(hex_chars))
    if (library_algo(a)) return a;
  return std::nullopt;
}

bool is_hex(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  });
}

bool push(Algo a, std::string_view hex, std::string_view name, std::vector<KnownHash>& out) {
  if (hex.size() != static_cast<size_t>(algo_info(a).bits / 4) || !is_hex(hex)) return false;
  auto raw = from_hex(ascii_lower(hex));
  if (!raw) return false;
  out.push_back({a, std::move(*raw), std::string(name)});
  return true;
}

std::string_view base_name(std::string_view p) {
  const size_t k = p.find_last_of("/\\");
  return k == std::string_view::npos ? p : p.substr(k + 1);
}

// Splits a hashdeep data line: the file name is the last column and may contain commas.
std::vector<std::string> split_hashdeep(std::string_view line, size_t columns) {
  std::vector<std::string> f;
  size_t start = 0;
  while (f.size() + 1 < columns) {
    const size_t c = line.find(',', start);
    if (c == std::string_view::npos) break;
    f.emplace_back(line.substr(start, c - start));
    start = c + 1;
  }
  f.emplace_back(line.substr(start));
  return f;
}

bool try_header(std::string_view line, ListColumns& cols) {
  std::string_view body = line;
  bool hashdeep = false;
  if (body.rfind("%%%%", 0) == 0) {
    body = trim(body.substr(4));
    if (ascii_lower(body).rfind("hashdeep", 0) == 0) return true;  // version line
    hashdeep = true;
  }
  if (body.find(',') == std::string_view::npos) return false;
  const auto fields = csv_split_line(body);
  ListColumns c;
  c.hashdeep = hashdeep;
  c.count = fields.size();
  for (size_t i = 0; i < fields.size(); ++i) {
    const std::string_view f = unquote(fields[i]);
    if (is_hex(f) && f.size() >= 32) return false;  // a data row, not a header
    const std::string low = ascii_lower(f);
    if (low == "filename" || low == "file_name" || low == "file name" || low == "name" || low == "path")
      c.name_column = static_cast<long>(i);
    else if (auto a = parse_algo(f); a && library_algo(*a))
      c.digests.emplace_back(i, *a);
  }
  if (!c.active()) return false;
  cols = std::move(c);
  return true;
}

}  // namespace

bool parse_list_line(std::string_view raw, ListColumns& cols, std::vector<KnownHash>& out, bool& was_header) {
  was_header = false;
  std::string_view line = trim(raw);
  if (line.size() >= 3 && line.substr(0, 3) == "\xEF\xBB\xBF") line = trim(line.substr(3));
  if (line.empty() || line.front() == '#' || line.front() == ';' || line.rfind("//", 0) == 0) return false;
  if (line.rfind("%%%%", 0) == 0 || (!cols.active() && line.find(',') != std::string_view::npos)) {
    if (try_header(line, cols)) {
      was_header = true;
      return false;
    }
    if (line.rfind("%%%%", 0) == 0) return false;
  }
  const size_t before = out.size();

  if (cols.active()) {
    const auto fields = cols.hashdeep ? split_hashdeep(line, cols.count) : csv_split_line(line);
    std::string name;
    if (cols.name_column >= 0 && static_cast<size_t>(cols.name_column) < fields.size())
      name = std::string(base_name(unquote(fields[static_cast<size_t>(cols.name_column)])));
    for (const auto& [i, a] : cols.digests)
      if (i < fields.size()) push(a, unquote(fields[i]), name, out);
    return out.size() > before;
  }

  // BSD / --tag style: "SHA256 (name) = hex"
  if (const size_t open = line.find(" ("); open != std::string_view::npos) {
    const size_t eq = line.rfind(") = ");
    if (eq != std::string_view::npos && eq > open) {
      if (auto a = parse_algo(line.substr(0, open)); a && library_algo(*a))
        return push(*a, trim(line.substr(eq + 4)), base_name(line.substr(open + 2, eq - open - 2)), out);
    }
  }

  // GNU coreutils "hex  name" / "hex *name" / "\hex  escaped", or a bare digest.
  std::string_view s = line;
  if (!s.empty() && s.front() == '\\') s.remove_prefix(1);
  const size_t sp = s.find_first_of(" \t,");
  const std::string_view hex = sp == std::string_view::npos ? s : s.substr(0, sp);
  if (!is_hex(hex)) return false;
  const auto a = algo_for_hex(hex.size());
  if (!a) return false;
  std::string_view name = sp == std::string_view::npos ? std::string_view{} : trim(s.substr(sp + 1));
  if (!name.empty() && (name.front() == '*' || name.front() == ',')) name.remove_prefix(1);
  return push(*a, hex, base_name(unquote(name)), out);
}

std::string detect_library_format(const std::filesystem::path& p) {
  std::ifstream f(to_extended_path(p), std::ios::binary);
  if (!f) throw Error(ErrorCode::NotFound, "The file \"" + path_to_utf8(p) + "\" could not be opened.");
  char head[16] = {};
  f.read(head, sizeof head);
  return f.gcount() == 16 && std::string_view(head, 16) == std::string_view("SQLite format 3\0", 16) ? "nsrl" : "list";
}

namespace {

struct Collector {
  const KnownSink& sink;
  LibraryImportResult& r;
  std::set<Algo> algos;
  std::vector<KnownHash> batch;

  void add_from(std::vector<KnownHash>& rows) {
    for (auto& k : rows) {
      algos.insert(k.algo);
      batch.push_back(std::move(k));
    }
    rows.clear();
    if (batch.size() >= kBatch) flush();
  }
  void flush() {
    if (batch.empty()) return;
    r.entries += sink(batch);
    batch.clear();
  }
  void finish() {
    flush();
    r.algos.assign(algos.begin(), algos.end());
  }
};

LibraryImportResult import_list(const std::filesystem::path& src, const KnownSink& sink, JobControl* ctl,
                                const LibraryProgress& progress) {
  LibraryImportResult r;
  r.format = "list";
  const std::wstring ext = to_extended_path(src);
  std::ifstream f(ext, std::ios::binary);
  if (!f) throw Error(ErrorCode::NotFound, "The file \"" + path_to_utf8(src) + "\" could not be opened.");
  f.seekg(0, std::ios::end);
  const uint64_t total = static_cast<uint64_t>(f.tellg());
  f.seekg(0);

  // UTF-16 lists (Windows tools such as PowerShell write these) are decoded whole.
  char bom[2] = {};
  f.read(bom, 2);
  const bool utf16 = f.gcount() == 2 && ((bom[0] == '\xFF' && bom[1] == '\xFE') || (bom[0] == '\xFE' && bom[1] == '\xFF'));
  f.seekg(0);
  std::istringstream mem;
  std::istream* in = &f;
  uint64_t decoded_size = total;
  if (utf16) {
    if (total > (1ull << 30)) throw Error(ErrorCode::Unsupported, "UTF-16 hash lists larger than 1 GB are not supported. Save the list as UTF-8.");
    std::string raw(static_cast<size_t>(total), '\0');
    f.read(raw.data(), static_cast<std::streamsize>(total));
    std::string text = decode_text_file(raw);
    decoded_size = std::max<uint64_t>(1, text.size());
    mem.str(std::move(text));
    in = &mem;
  }

  Collector c{sink, r, {}, {}};
  ListColumns cols;
  std::vector<KnownHash> rows;
  std::string line;
  uint64_t done = 0;
  size_t n = 0;
  while (std::getline(*in, line)) {
    done += line.size() + 1;
    ++n;
    bool header = false;
    if (parse_list_line(line, cols, rows, header)) {
      ++r.records;
      c.add_from(rows);
    } else if (!header) {
      const auto t = trim(line);
      if (!t.empty() && t.front() != '#' && t.front() != ';' && t.rfind("%%%%", 0) != 0 && t.rfind("//", 0) != 0) {
        ++r.skipped;
        if (r.warnings.size() < kMaxWarnings)
          r.warnings.push_back("Line " + std::to_string(n) + ": no recognizable hash.");
      }
    }
    if ((n & 0x3FFF) == 0) {
      if (ctl) ctl->checkpoint();
      if (progress) progress(std::min(total, utf16 ? static_cast<uint64_t>(static_cast<double>(total) * static_cast<double>(done) / static_cast<double>(decoded_size)) : done), total);
    }
  }
  c.finish();
  if (progress) progress(total, total);
  return r;
}

LibraryImportResult import_nsrl(const std::filesystem::path& src, const KnownSink& sink, JobControl* ctl,
                                const LibraryProgress& progress) {
  LibraryImportResult r;
  r.format = "nsrl";
  std::error_code ec;
  const uint64_t total = std::filesystem::file_size(std::filesystem::path(to_extended_path(src)), ec);
  std::unique_ptr<sql::Db> db;
  try {
    db = std::make_unique<sql::Db>(src, true);
  } catch (const Error&) {
    throw Error(ErrorCode::Corrupt, "\"" + path_to_utf8(src) + "\" is not a readable SQLite database.");
  }
  std::string table;
  {
    sql::Stmt t(*db, "SELECT name FROM sqlite_master WHERE type IN ('table','view') AND lower(name)='file'");
    if (t.step()) table = t.text(0);
  }
  if (table.empty())
    throw Error(ErrorCode::Unsupported,
                "This SQLite database has no FILE table, so it is not an NSRL RDS v3 database. Hash lists in text or "
                "CSV form can be imported with the format \"Hash list\".");
  std::vector<std::pair<std::string, Algo>> digest_cols;
  std::string name_col;
  {
    sql::Stmt c(*db, "PRAGMA table_info(\"" + table + "\")");
    while (c.step()) {
      const std::string col = c.text(1);
      const std::string low = ascii_lower(col);
      if (low == "file_name" || low == "filename") name_col = col;
      else if (auto a = parse_algo(col); a && library_algo(*a)) digest_cols.emplace_back(col, *a);
    }
  }
  if (digest_cols.empty()) throw Error(ErrorCode::Unsupported, "The NSRL FILE table has no SHA-256, SHA-1 or MD5 column.");

  int64_t max_rowid = 0;
  try {
    sql::Stmt m(*db, "SELECT MAX(rowid) FROM \"" + table + "\"");
    if (m.step()) max_rowid = m.i64(0);
  } catch (const Error&) {
    max_rowid = 0;  // a view or WITHOUT ROWID table: progress is reported at the end only
  }
  std::string q = std::string("SELECT ") + (max_rowid > 0 ? "rowid" : "0");
  for (const auto& [col, a] : digest_cols) q += ", \"" + col + "\"";
  q += name_col.empty() ? ", ''" : ", \"" + name_col + "\"";
  q += " FROM \"" + table + "\"";

  Collector c{sink, r, {}, {}};
  std::vector<KnownHash> rows;
  sql::Stmt s(*db, q);
  int64_t n = 0;
  const int name_idx = static_cast<int>(digest_cols.size()) + 1;
  while (s.step()) {
    const std::string name = s.text(name_idx);
    bool any = false;
    for (size_t i = 0; i < digest_cols.size(); ++i) {
      const std::string v = s.text(static_cast<int>(i) + 1);
      if (!v.empty()) any |= push(digest_cols[i].second, trim(v), name, rows);
    }
    if (any) {
      ++r.records;
      c.add_from(rows);
    } else {
      ++r.skipped;
    }
    if ((++n & 0x3FFF) == 0) {
      if (ctl) ctl->checkpoint();
      if (progress && max_rowid > 0)
        progress(static_cast<uint64_t>(static_cast<double>(total) * static_cast<double>(s.i64(0)) / static_cast<double>(max_rowid)), total);
    }
  }
  c.finish();
  if (progress) progress(total, total);
  return r;
}

}  // namespace

LibraryImportResult import_library(const std::filesystem::path& source, const std::string& format,
                                   const KnownSink& sink, JobControl* ctl, const LibraryProgress& progress) {
  const std::string fmt = format.empty() || format == "auto" ? detect_library_format(source) : format;
  if (fmt == "nsrl") return import_nsrl(source, sink, ctl, progress);
  if (fmt == "list") return import_list(source, sink, ctl, progress);
  throw Error(ErrorCode::InvalidArgument, "Unknown library format \"" + format + "\".");
}

}  // namespace hv
