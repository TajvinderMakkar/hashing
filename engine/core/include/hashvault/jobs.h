#pragma once
// Job queue and execution. Jobs run one at a time by default (setting "maxConcurrentJobs");
// inside a job, files are processed in parallel with per-drive I/O concurrency
// (1 reader on a spinning disk, several on SSD/NVMe and network shares) and the
// hashing itself runs on the oneTBB work-stealing pool.
//
// Job kinds and their params (JSON):
//   file_hash       { inputs:[path], algorithms:[key], piecewiseBlockSize?, useCache?, archiveEntries?,
//                     compareWithHistory?, walk:{recursive, include[], exclude[], includeHidden, includeSystem},
//                     image?:{pixel, metadata, perceptual, thumbnail},    (image hashes for image files)
//                     video?:{streams, frames, mode, intervalSec, sceneThreshold, fingerprint, thumbnail,
//                             hwDecode} }                                 (video analysis for video files)
//   image_scan      { inputs:[path], algorithms?:[key] (default sha256), walk?, thumbnails? (default true),
//                     detectByContent? (default false: pick images by extension) }
//   video_scan      { inputs:[path], algorithms?:[key] (default sha256), walk?, detectByContent?,
//                     video?:{...as above; defaults: everything, mode scene, thumbnails} }
//   verify_expected { path, expected, algorithm? }   (algorithm auto-detected from digest length)
//   verify_manifest { manifest, baseDir?, algorithm?, detectNew? }
//   compare         { a, b, algorithms?, imageCompare?, videoCompare? } (two files or two folders; two
//                     images are also compared by pixels, metadata and perceptual hashes, two videos by
//                     stream hashes, every decoded frame and a per-second timeline)
//   library_import  { path, name, classification: known_good|known_bad|unknown, format?: auto|nsrl|list }
// The HMAC key is passed separately and is never stored, logged or echoed back.
#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "hashvault/job_control.h"
#include "hashvault/store.h"

namespace hv {

using Notify = std::function<void(const std::string& method, const json& params)>;

class JobManager {
 public:
  // thumbs_dir: where image thumbnails are written (empty = no thumbnails).
  JobManager(Store& store, Notify notify, std::filesystem::path thumbs_dir = {});
  ~JobManager();
  JobManager(const JobManager&) = delete;
  JobManager& operator=(const JobManager&) = delete;

  // Validates params and queues the job. Throws Error(InvalidArgument) for bad params.
  JobRow submit(const std::string& kind, const json& params, std::vector<uint8_t> hmac_key,
                std::optional<int64_t> case_id, const std::string& actor);
  // Re-queues an interrupted job; files already finished are skipped.
  JobRow resume_interrupted(int64_t job_id, std::vector<uint8_t> hmac_key, const std::string& actor);

  bool pause(int64_t job_id);
  bool resume(int64_t job_id);
  bool cancel(int64_t job_id);
  void cancel_all();

  json live(int64_t job_id);   // live progress snapshot (or null if not active)
  json active_jobs();          // running + queued, with progress
  size_t queue_length();

  // Validation without queueing (used by submit and by tests).
  static void validate(const std::string& kind, const json& params, bool has_hmac_key);

  struct Active;

 private:
  void runner_loop();
  void ticker_loop();
  void run(Active& job);
  void emit_progress(Active& job, bool force);

  Store& store_;
  Notify notify_;
  std::filesystem::path thumbs_dir_;
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<Active>> queue_;
  std::map<int64_t, std::shared_ptr<Active>> active_;   // queued + running, by job id
  bool stop_ = false;
  std::thread runner_;
  std::thread ticker_;
};

}  // namespace hv
