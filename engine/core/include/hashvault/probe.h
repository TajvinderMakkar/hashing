#pragma once
// Quick inspection of user inputs for the job queue: existence, size, and a detected
// type from magic bytes (not just the extension).
#include <nlohmann/json.hpp>

#include <filesystem>

namespace hv {

// Returns { path, exists, isDir, size, mtimeUtc, type, label, category, entries?, entriesCapped?, error? }
//   category: "image" | "video" | "audio" | "archive" | "disk" | "document" | "other" | "folder"
nlohmann::json probe_path(const std::filesystem::path& p);

}  // namespace hv
