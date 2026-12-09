#pragma once
// Hash library (known-file set) import.
//   NSRL RDS v3   : the SQLite database NIST publishes (table FILE with sha256/sha1/md5/file_name)
//   Hash lists    : streamed line by line, any mix of
//                     plain "<hex>" lines, GNU "<hex>  name", BSD "SHA256 (name) = <hex>",
//                     hashdeep (%%%% header), CSV with a header row naming the digest columns
//                     (HashVault CSV export, NSRL RDS 2.x NSRLFile.txt, …)
// Only cryptographic digests are imported (MD5, SHA-1, SHA-2, SHA-3, BLAKE3).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "hashvault/algorithms.h"
#include "hashvault/job_control.h"

namespace hv {

class Store;
struct KnownHash;

struct LibraryImportResult {
  std::string format;               // "nsrl" or "list"
  int64_t entries = 0;              // (digest, algorithm) pairs added
  int64_t records = 0;              // source rows / lines that held at least one digest
  int64_t skipped = 0;              // lines that held no recognizable digest
  std::vector<Algo> algos;          // algorithms present
  std::vector<std::string> warnings;
};

// bytes_done / bytes_total describe how far through the source file the import is.
using LibraryProgress = std::function<void(uint64_t bytes_done, uint64_t bytes_total)>;
// Receives batches of parsed entries; returns how many were new.
using KnownSink = std::function<int64_t(const std::vector<KnownHash>&)>;

// "nsrl" when the file is an SQLite database, otherwise "list".
std::string detect_library_format(const std::filesystem::path& p);

LibraryImportResult import_library(const std::filesystem::path& source, const std::string& format,
                                   const KnownSink& sink, JobControl* ctl, const LibraryProgress& progress);

// Parses one line of a hash list (exposed for tests). `columns` holds the state of a CSV /
// hashdeep header seen earlier in the same file and is updated when `line` is a header.
struct ListColumns {
  std::vector<std::pair<size_t, Algo>> digests;  // column index -> algorithm
  long name_column = -1;
  bool hashdeep = false;                         // file name is the last column and may hold commas
  size_t count = 0;
  bool active() const { return !digests.empty(); }
};
// Returns false if the line holds no digest (blank, comment, header or unrecognized).
bool parse_list_line(std::string_view line, ListColumns& columns, std::vector<KnownHash>& out, bool& was_header);

}  // namespace hv
