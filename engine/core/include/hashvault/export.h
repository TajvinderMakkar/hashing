#pragma once
// Exports a job's results. Formats:
//   csv      : one row per item; columns path, relative_path, size, modified_utc, status, cached, error, <algorithms>,
//              and for jobs that analyse images: image_format, image_width, image_height, pixel_sha256,
//              metadata_sha256, ahash, dhash, phash, whash, pdq, pdq_quality, image_error.
//              TLSH is written in its display form ("T1" + upper-case hex); empty when the file had none.
//   json     : { hashvault, job, items[] }
//   checksum : GNU coreutils format ("<hex>  <path>") for one exact algorithm (never TLSH), readable by sha256sum -c,
//              HashVault and most Windows checksum tools. Paths inside the output folder are
//              written relative to it; others are absolute. '/' is used as separator.
//   dfxml    : Digital Forensics XML, one <fileobject> with <hashdigest> elements per hashed file
#include <filesystem>
#include <optional>
#include <string>

#include "hashvault/algorithms.h"
#include "hashvault/store.h"

namespace hv {

struct ExportRequest {
  int64_t job_id = 0;
  std::string format;            // csv | json | checksum | dfxml
  std::optional<Algo> algorithm; // checksum only; default = first exact algorithm of the job
  std::filesystem::path output;
};

// Returns { path, items, format, algorithm? }.
json export_job(Store& store, const ExportRequest& req, const std::string& engine_version);

std::string iso_utc(int64_t unix_ms);   // "2026-12-07T19:08:14Z"
std::string xml_escape(std::string_view s);

// Writes a file atomically (temp file + rename). The callback receives a writer.
class AtomicFileWriter {
 public:
  explicit AtomicFileWriter(const std::filesystem::path& target);
  ~AtomicFileWriter();
  void write(std::string_view s);
  void commit();

 private:
  void flush_buffer();
  std::filesystem::path target_;
  std::wstring temp_;
  void* h_ = nullptr;
  std::string buf_;
  bool committed_ = false;
};

}  // namespace hv
