#pragma once
// Video analysis glue shared by jobs (file_hash video option, video_scan, compare) and the
// video.* RPCs: options from job parameters, result JSON, stored records, comparisons.
#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>

#include "hashvault/job_control.h"
#include "hashvault/store.h"
#include "hashvault/video.h"

namespace hv {

// Job params "video": { streams, frames, mode, intervalSec, sceneThreshold, fingerprint,
// thumbnail, hwDecode }. Absent/null means no video analysis (file_hash) or the video_scan
// defaults. Throws Error(InvalidArgument) for a malformed value.
std::optional<VideoOptions> parse_video_options(const nlohmann::json& p);
VideoOptions video_scan_options(const nlohmann::json& p);  // defaults: everything, scene sampling, thumbnails

// Whether a file found by a job should get video analysis: a video extension (".ts" is also
// TypeScript, so it is checked by content), or any non-image file when by_content is set.
bool video_candidate(const std::filesystem::path& p, bool by_content);

nlohmann::json video_detail_json(const VideoAnalysis& va);   // shown in results, reports, exports
VideoRecord to_video_record(const VideoAnalysis& va);        // stored in video_files
nlohmann::json frame_json(const FrameRecord& f);

nlohmann::json timeline_json(const Timeline& t, int usable_a, int usable_b, int max_dist);

// Two analysed videos side by side: stream hashes, identical frames, per-second timeline.
nlohmann::json video_compare_json(const VideoAnalysis& a, const VideoAnalysis& b, int max_dist);

// Groups of records (indexes into recs, ascending) that show the same content; `pairs` are
// the matches that linked them (indexes into recs).
struct VideoGrouping {
  std::vector<std::vector<size_t>> groups;
  std::vector<VideoPairMatch> pairs;
  size_t considered = 0;  // records with a usable fingerprint
};
VideoGrouping group_videos(const std::vector<VideoRecord>& recs, int max_dist, JobControl* ctl);

}  // namespace hv
