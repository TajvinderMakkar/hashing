#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "hashvault/file_reader.h"
#include "hashvault/job_control.h"
#include "hashvault/multi_hasher.h"

namespace hv {

using ProgressFn = std::function<void(uint64_t bytes_delta)>;

struct FileHashResult {
  FileIdentity id;
  DigestList digests;
  std::optional<PiecewiseResult> piecewise;
  uint64_t bytes_read = 0;
  bool changed_during_read = false;   // size or modified time changed while reading
  double seconds = 0;
};

// Hashes one file with every requested algorithm in a single read pass.
FileHashResult hash_file(const std::filesystem::path& p, const HashRequest& req, JobControl* ctl,
                         const ProgressFn& progress, size_t chunk_size = kDefaultChunkSize);
// Same, for a file that is already open (e.g. after a cache lookup used its identity).
FileHashResult hash_open_file(InputFile& f, const HashRequest& req, JobControl* ctl, const ProgressFn& progress,
                              size_t chunk_size = kDefaultChunkSize);

// --- Byte-level comparison of two files ---
struct ByteRange {
  uint64_t offset = 0;
  uint64_t length = 0;
};
struct ByteDiff {
  uint64_t size_a = 0, size_b = 0;
  uint64_t compared = 0;                    // bytes compared (min of sizes)
  uint64_t differing_bytes = 0;             // within the compared region
  std::optional<uint64_t> first_difference; // offset of the first differing byte
  std::vector<ByteRange> ranges;            // merged differing ranges (at most kMaxRanges)
  bool ranges_truncated = false;
  static constexpr size_t kMaxRanges = 200;
};
ByteDiff compare_bytes(const std::filesystem::path& a, const std::filesystem::path& b, JobControl* ctl,
                       const ProgressFn& progress);

// --- Archive entries (ZIP, ISO 9660, TAR, 7z, CAB...) via libarchive, no extraction to disk ---
struct ArchiveEntryResult {
  std::string path;      // entry path inside the archive (UTF-8)
  uint64_t size = 0;
  DigestList digests;
  std::string error;     // non-empty if this entry could not be read (e.g. encrypted)
};

struct ArchiveResult {
  std::string format;    // e.g. "ZIP 2.0 (deflation)"
  std::vector<ArchiveEntryResult> entries;
  std::string error;     // non-empty if the archive as a whole could not be read
};

// True for file types libarchive can list (by extension).
bool is_archive_path(const std::filesystem::path& p);
ArchiveResult hash_archive_entries(const std::filesystem::path& p, const HashRequest& req, JobControl* ctl,
                                   const ProgressFn& progress);
// Counts entries without hashing (used by the queue's "Detected Type" column).
std::optional<uint64_t> count_archive_entries(const std::filesystem::path& p, uint64_t limit);

}  // namespace hv
