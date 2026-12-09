#pragma once
// Video analysis (docs/VIDEO_HASHING.md): container probe, per-stream packet hashes, decoded
// frame hashes with four sampling modes, scene detection and a one-hash-per-second
// perceptual fingerprint used for duplicate detection, clip location and timeline compare.
//
// Decoding uses FFmpeg (LGPL build, shared DLLs). All file access goes through the engine's
// own Windows handle (long paths, shared read); the demuxer is never allowed to open other
// files or URLs.
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "hashvault/image.h"
#include "hashvault/job_control.h"

namespace hv {

struct VideoStreamInfo {
  int index = 0;
  std::string type;          // video, audio, subtitle, data, attachment
  std::string codec;         // short name, e.g. "h264"
  std::string codec_long;    // e.g. "H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10"
  std::string profile;
  int width = 0, height = 0;
  std::string pix_fmt;
  int bit_depth = 0;
  double fps = 0;            // average frame rate (0 if unknown)
  int64_t frames = 0;        // from the container (0 if unknown)
  int64_t bitrate = 0;
  int sample_rate = 0, channels = 0;
  std::string language;
  int64_t duration_ms = 0;
  bool attached_pic = false; // cover art, not a video track
};

struct VideoProbe {
  std::string container;     // demuxer short name(s), e.g. "mov,mp4,m4a,3gp,3g2,mj2"
  std::string container_long;
  int64_t duration_ms = 0;
  int64_t bitrate = 0;
  std::vector<VideoStreamInfo> streams;
  std::map<std::string, std::string> tags;  // container metadata (creation_time, encoder, ...)
  int video_stream = -1;     // the stream that is decoded (-1: no video)
};

// Short label for the New Job queue, e.g. "MP4 Video (H.264 + AAC)".
std::string describe_video(const VideoProbe& p, const std::filesystem::path& file);

enum class SampleMode { All, Keyframes, Interval, Scene };
const char* sample_mode_name(SampleMode m);
std::optional<SampleMode> parse_sample_mode(std::string_view s);

struct VideoOptions {
  bool streams = true;         // SHA-256 of each stream's packet payloads
  bool frames = true;          // frame hashes for the sampled frames
  SampleMode mode = SampleMode::Keyframes;
  int64_t interval_ms = 1000;  // SampleMode::Interval
  int scene_threshold = 24;    // SampleMode::Scene: mean absolute 32x32 luma change, 1..255
  bool fingerprint = true;     // pHash once per second (needs every frame decoded)
  bool thumbnail = false;
  bool hw_decode = false;      // D3D11VA when available; software otherwise
  int threads = 0;             // decoder threads, 0 = automatic
  bool any() const { return streams || frames || fingerprint; }
};

constexpr int64_t kFingerprintStepMs = 1000;
constexpr size_t kMaxStoredFrames = 2'000'000;

struct FrameRecord {
  int64_t index = 0;           // decode order index of the displayed frame (0-based)
  int64_t pts_ms = 0;          // presentation time
  bool key = false;            // key frame
  bool scene = false;          // first frame of a detected scene
  Hash256 sha256{};            // frame hash (canonical planes, see docs)
  uint64_t phash = 0, dhash = 0;
};

// One fingerprint entry per second of video: the pHash of the first frame shown at or after
// that second. `flat` marks near-uniform frames (black, fades), which are not used to match.
struct FingerprintEntry {
  uint64_t phash = 0;
  bool flat = false;
};

struct StreamHash {
  int index = 0;
  std::string type, codec;
  int64_t packets = 0, bytes = 0;
  Hash256 sha256{};
};

struct VideoAnalysis {
  VideoProbe probe;
  std::vector<StreamHash> streams;
  std::vector<FrameRecord> frames;          // sampled frames, presentation order
  std::vector<FingerprintEntry> fingerprint;
  SampleMode mode = SampleMode::Keyframes;
  int64_t interval_ms = 0;
  int scene_threshold = 0;
  int64_t frames_decoded = 0, keyframes = 0, scenes = 0, decode_errors = 0;
  bool frames_truncated = false;            // more than kMaxStoredFrames sampled
  std::string decoder;                      // e.g. "h264 (software)", "hevc (D3D11VA)"
  std::string frame_format;                 // canonical layout, e.g. "4:2:0 8-bit limited range"
  std::optional<Hash256> thumbnail;         // key of the thumbnail written (frame hash)
  std::vector<std::string> notes;
};

// Probe only (container + streams). Throws Error(Corrupt / Unsupported / I/O).
VideoProbe probe_video_file(const std::filesystem::path& p);

// Probe, hash and decode. `on_bytes(n)` reports file bytes consumed (progress). Throws
// Error(Cancelled) via ctl, Error(Corrupt) when nothing could be decoded.
VideoAnalysis analyze_video_file(const std::filesystem::path& p, const VideoOptions& opt, JobControl* ctl,
                                 const std::filesystem::path& thumbs_dir,
                                 const std::function<void(uint64_t)>& on_bytes = {});

// Common video container extensions (for the queue and job defaults; content decides).
bool is_video_extension(const std::filesystem::path& p);
// True if FFmpeg recognises the file as a container with a video stream (reads the header).
bool looks_like_video(const std::filesystem::path& p);

// FFmpeg library versions ("libavcodec 62.x.y" ...) and whether D3D11VA decoding is available.
std::vector<std::pair<std::string, std::string>> ffmpeg_versions();
bool hw_decode_available();  // D3D11VA device can be created
// FFmpeg's H.264/HEVC/AV1 decoders offer the CUDA (NVDEC) hwaccel in this build. Whether it
// runs depends on an NVIDIA GPU at run time.
bool nvdec_built_in();
// Hardware decoders the engine would use now, best first ("NVDEC", "D3D11VA").
std::vector<std::string> hw_decoders_in_use();

// ---- comparison over fingerprints (video_compare.cpp) ----

// Best alignment of b against a: b[t + offset] ~ a[t]. matched = seconds within max_dist.
struct Alignment {
  int64_t offset = 0;          // seconds; b time = a time + offset
  int matched = 0;             // aligned seconds within max_dist (both not flat)
  int compared = 0;            // aligned seconds where both entries are usable
  double mean_distance = 0;
};
std::optional<Alignment> align_fingerprints(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b,
                                            int max_dist);
// Score of one given offset (b second = a second + offset).
Alignment alignment_at(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b, int64_t offset,
                       int max_dist);
int usable_seconds(std::span<const FingerprintEntry> fp);

constexpr int kVideoDefaultMaxDistance = 10;  // pHash bits per fingerprint second

// Same content: matched seconds >= max(3, half of the shorter video's usable seconds).
bool is_duplicate_alignment(const Alignment& al, int usable_a, int usable_b);
// A clip found inside a longer video: matched >= max(2, 60% of the clip's usable seconds).
bool is_clip_alignment(const Alignment& al, int usable_clip);

// Every pair of videos whose fingerprints are duplicates (is_duplicate_alignment). Candidate
// offsets come from votes of near-identical fingerprint seconds found with a HammingIndex;
// the best voted offsets are then scored over the whole overlap.
struct VideoPairMatch {
  size_t a = 0, b = 0;  // indexes into the input, a < b
  Alignment alignment;
};
std::vector<VideoPairMatch> match_videos(const std::vector<std::span<const FingerprintEntry>>& fps, int max_dist,
                                         JobControl* ctl = nullptr);

// Second-by-second comparison of b against a at the best alignment.
enum class TimelineState : uint8_t { Same, Different, Missing, Flat };
struct TimelineCell {
  int64_t a_second = 0;   // second in a (or -1 for a cell only b has)
  int64_t b_second = 0;   // second in b (or -1)
  int distance = -1;      // pHash distance, -1 when one side is missing
  TimelineState state = TimelineState::Missing;
};
struct Timeline {
  std::optional<Alignment> alignment;  // nullopt: no usable overlap; cells then pair second t with t
  std::vector<TimelineCell> cells;     // along a's time axis, including seconds only one side has
  int same = 0, different = 0, missing = 0, flat = 0;
};
Timeline compare_timeline(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b, int max_dist);
const char* timeline_state_name(TimelineState s);

}  // namespace hv
