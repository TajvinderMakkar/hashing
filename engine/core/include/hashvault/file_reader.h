#pragma once
// Sequential file reading for hashing: overlapped I/O with two buffers in flight,
// long-path and Unicode safe, opened with full sharing so files in use by other
// programs can still be read when Windows allows it. Buffered reads are used
// instead of memory mapping because an I/O error on a mapped view (network drop,
// bad sector) surfaces as an access violation inside the hashing code.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>

#include "hashvault/job_control.h"
#include "hashvault/win.h"

namespace hv {

struct FileIdentity {
  std::filesystem::path path;   // final, normalized path (no \\?\ prefix)
  uint64_t size = 0;
  int64_t mtime = 0;            // last-write time, FILETIME ticks (UTC)
  uint32_t volume_serial = 0;
  uint64_t file_index = 0;      // NTFS file ID
  uint32_t attributes = 0;
};

class InputFile {
 public:
  // Throws hv::Error with a plain-language message on failure.
  static InputFile open(const std::filesystem::path& p);

  const FileIdentity& identity() const { return id_; }

  using Sink = std::function<void(std::span<const uint8_t>)>;
  // Reads from the start to EOF, delivering chunks in order. `ctl` (optional) is
  // checked between chunks. Returns the number of bytes read.
  uint64_t read_all(size_t chunk_size, JobControl* ctl, const Sink& sink);

  // True if size or last-write time differ from the values captured at open().
  bool changed_since_open() const;

 private:
  UniqueHandle h_;
  FileIdentity id_;
};

constexpr size_t kDefaultChunkSize = 4u << 20;  // 4 MiB

}  // namespace hv
