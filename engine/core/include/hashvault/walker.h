#pragma once
// Expands user inputs (files and folders) into the list of files to process.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "hashvault/job_control.h"

namespace hv {

struct WalkOptions {
  bool recursive = true;
  std::vector<std::string> include;   // glob patterns (UTF-8); empty = everything
  std::vector<std::string> exclude;   // glob patterns; matching folders are not entered
  bool include_hidden = false;
  bool include_system = false;
  bool follow_links = false;          // symbolic links / junctions to folders and files
};

struct WalkEntry {
  std::filesystem::path path;         // absolute, no \\?\ prefix
  std::filesystem::path root;         // the input folder it was found under (or its parent for a file input)
  std::string relative;               // UTF-8, '/' separated, relative to root
  uint64_t size = 0;
  int64_t mtime = 0;
};

struct WalkProblem {
  std::filesystem::path path;
  std::string message;
};

// Glob match, case-insensitive. '*' and '?' do not cross '/', '**' matches any depth.
// A pattern without '/' is matched against the file or folder name only.
bool glob_match(std::string_view pattern, std::string_view relative_path);

void walk(const std::vector<std::filesystem::path>& inputs, const WalkOptions& opt, JobControl* ctl,
          const std::function<void(WalkEntry&&)>& on_file, const std::function<void(WalkProblem&&)>& on_problem);

// --- Storage classification for I/O concurrency ---
enum class StorageKind { SolidState, Rotational, Network, Removable, Unknown };
StorageKind classify_storage(const std::filesystem::path& p);
std::wstring volume_root(const std::filesystem::path& p);   // e.g. L"C:\\" or L"\\\\server\\share\\"
unsigned file_concurrency_for(StorageKind k);
const char* storage_kind_name(StorageKind k);

}  // namespace hv
