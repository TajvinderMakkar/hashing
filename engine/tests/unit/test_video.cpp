// Video analysis against reference frame hashes computed independently (tests/data/video/
// make_videos.py decodes with the ffmpeg CLI to raw planes and hashes them in Python).
#include <gtest/gtest.h>

#include <fstream>
#include <nlohmann/json.hpp>
#include <set>

#include "hashvault/error.h"
#include "hashvault/image.h"
#include "hashvault/text.h"
#include "hashvault/video.h"
#include "test_util.h"

namespace fs = std::filesystem;
using namespace hv;

namespace {

fs::path vdir() { return fs::path(HV_TEST_DATA_DIR) / "video"; }
fs::path vfile(const char* n) { return vdir() / n; }

const nlohmann::json& expected() {
  static const nlohmann::json j = [] {
    std::ifstream f(vfile("expected.json"));
    return nlohmann::json::parse(f);
  }();
  return j;
}

VideoOptions all_frames() {
  VideoOptions o;
  o.streams = false;
  o.frames = true;
  o.mode = SampleMode::All;
  o.fingerprint = false;
  return o;
}

VideoOptions fingerprint_only() {
  VideoOptions o;
  o.streams = false;
  o.frames = false;
  o.fingerprint = true;
  return o;
}

VideoAnalysis analyze(const fs::path& p, const VideoOptions& o, const fs::path& thumbs = {}) {
  return analyze_video_file(p, o, nullptr, thumbs);
}

std::string hex(const Hash256& h) { return to_hex(h); }

}  // namespace

TEST(Video, FfmpegIsAnLgplBuild) {
  bool found = false;
  for (const auto& [k, v] : ffmpeg_versions())
    if (k == "FFmpeg license") {
      found = true;
      // "LGPL version 2.1 or later" (a GPL build reports "GPL version ...", a nonfree one "nonfree ...").
      EXPECT_EQ(v.rfind("LGPL", 0), 0u) << v;
    }
  EXPECT_TRUE(found);
}

// Every frame of every reference file: count, order, timestamps, key flags and hashes.
TEST(Video, FrameHashesMatchReference) {
  for (const auto& [name, exp] : expected().items()) {
    SCOPED_TRACE(name);
    const VideoAnalysis va = analyze(vfile(name.c_str()), all_frames());
    const auto& ef = exp["frames"];
    ASSERT_EQ(va.frames.size(), ef.size());
    EXPECT_EQ(va.frames_decoded, static_cast<int64_t>(ef.size()));
    EXPECT_EQ(va.decode_errors, 0);
    for (size_t i = 0; i < ef.size(); ++i) {
      SCOPED_TRACE(i);
      EXPECT_EQ(hex(va.frames[i].sha256), ef[i]["sha256"].get<std::string>());
      EXPECT_NEAR(static_cast<double>(va.frames[i].pts_ms), ef[i]["ptsMs"].get<double>(), 1.0);
      EXPECT_EQ(va.frames[i].key, ef[i]["key"].get<bool>());
      EXPECT_EQ(va.frames[i].index, static_cast<int64_t>(i));
    }
    const auto& vs = va.probe.streams.at(static_cast<size_t>(va.probe.video_stream));
    EXPECT_EQ(vs.width, exp["width"].get<int>());
    EXPECT_EQ(vs.height, exp["height"].get<int>());
  }
}

TEST(Video, FrameFormatDescriptions) {
  EXPECT_EQ(analyze(vfile("src_h264.mp4"), all_frames()).frame_format, "4:2:0 8-bit limited range");
  EXPECT_EQ(analyze(vfile("hevc10.mkv"), all_frames()).frame_format, "4:2:0 10-bit limited range");
  EXPECT_EQ(analyze(vfile("ffv1_gbrp.mkv"), all_frames()).frame_format, "RGB 8-bit");
  EXPECT_EQ(analyze(vfile("ffv1_yuv422p.mkv"), all_frames()).frame_format, "4:2:2 8-bit limited range");
}

TEST(Video, ProbeAndDescription) {
  const VideoProbe p = probe_video_file(vfile("src_h264.mp4"));
  EXPECT_NE(p.container.find("mp4"), std::string::npos);
  EXPECT_NEAR(static_cast<double>(p.duration_ms), 10000.0, 50.0);
  ASSERT_GE(p.video_stream, 0);
  const auto& v = p.streams[static_cast<size_t>(p.video_stream)];
  EXPECT_EQ(v.codec, "h264");
  EXPECT_EQ(v.width, 192);
  EXPECT_EQ(v.height, 144);
  EXPECT_NEAR(v.fps, 25.0, 0.01);
  EXPECT_EQ(describe_video(p, vfile("src_h264.mp4")), "MP4 Video (H.264 + AAC)");
  EXPECT_EQ(describe_video(probe_video_file(vfile("vp9.webm")), vfile("vp9.webm")), "WEBM Video (VP9)");
  EXPECT_TRUE(p.tags.count("creation_time"));
  EXPECT_TRUE(looks_like_video(vfile("av1.mkv")));
  EXPECT_FALSE(looks_like_video(vfile("still_125.png")));
  EXPECT_FALSE(looks_like_video(vfile("expected.json")));
  EXPECT_TRUE(is_video_extension(vfile("x.MKV")));
  EXPECT_FALSE(is_video_extension(vfile("x.png")));
}

TEST(Video, KeyframeModeDecodesOnlyKeyframes) {
  VideoOptions o = all_frames();
  o.mode = SampleMode::Keyframes;
  const VideoAnalysis va = analyze(vfile("src_h264.mp4"), o);
  const auto& ef = expected()["src_h264.mp4"]["frames"];
  std::vector<std::string> keys;
  for (const auto& f : ef)
    if (f["key"].get<bool>()) keys.push_back(f["sha256"].get<std::string>());
  ASSERT_EQ(keys.size(), 10u);
  ASSERT_EQ(va.frames.size(), keys.size());
  for (size_t i = 0; i < keys.size(); ++i) EXPECT_EQ(hex(va.frames[i].sha256), keys[i]);
  EXPECT_EQ(va.frames_decoded, 10);  // non-key packets were skipped
  EXPECT_EQ(va.keyframes, 10);
}

TEST(Video, IntervalMode) {
  VideoOptions o = all_frames();
  o.mode = SampleMode::Interval;
  o.interval_ms = 2500;
  const VideoAnalysis va = analyze(vfile("src_h264.mp4"), o);
  // The first frame shown at or after each 2.5 s mark (frames are 40 ms apart).
  std::vector<int64_t> at;
  for (const auto& f : va.frames) at.push_back(f.pts_ms);
  EXPECT_EQ(at, (std::vector<int64_t>{0, 2520, 5000, 7520}));
  EXPECT_EQ(va.frames_decoded, 250);
}

// The source is five 2-second scenes; the cuts are the only large picture changes.
TEST(Video, SceneDetectionFindsTheCuts) {
  VideoOptions o = all_frames();
  o.mode = SampleMode::Scene;
  const VideoAnalysis va = analyze(vfile("src_h264.mp4"), o);
  std::vector<int64_t> at;
  for (const auto& f : va.frames) at.push_back(f.pts_ms);
  EXPECT_EQ(at, (std::vector<int64_t>{0, 2000, 4000, 6000, 8000}));
  EXPECT_EQ(va.scenes, 5);
  for (const auto& f : va.frames) EXPECT_TRUE(f.scene);
}

TEST(Video, StreamHashesSurviveRemux) {
  VideoOptions o;
  o.frames = false;
  o.fingerprint = false;
  const VideoAnalysis mp4 = analyze(vfile("src_h264.mp4"), o);
  const VideoAnalysis mkv = analyze(vfile("src_h264.mkv"), o);
  ASSERT_EQ(mp4.streams.size(), 2u);
  ASSERT_EQ(mkv.streams.size(), 2u);
  EXPECT_EQ(mp4.frames_decoded, 0);  // nothing decoded when only stream hashes are asked for
  for (size_t i = 0; i < 2; ++i) {
    SCOPED_TRACE(mp4.streams[i].type);
    EXPECT_EQ(mp4.streams[i].type, mkv.streams[i].type);
    EXPECT_EQ(mp4.streams[i].packets, mkv.streams[i].packets);
    EXPECT_EQ(mp4.streams[i].bytes, mkv.streams[i].bytes);
    EXPECT_EQ(hex(mp4.streams[i].sha256), hex(mkv.streams[i].sha256));
  }
  EXPECT_EQ(mp4.streams[0].packets, 250);
  // A different encode of the same pictures has different stream hashes.
  const VideoAnalysis hevc = analyze(vfile("hevc.mp4"), o);
  EXPECT_NE(hex(hevc.streams[0].sha256), hex(mp4.streams[0].sha256));
}

TEST(Video, LosslessCopyHasTheSourceFrames) {
  const VideoAnalysis a = analyze(vfile("src_h264.mp4"), all_frames());
  const VideoAnalysis b = analyze(vfile("lossless_ffv1.mkv"), all_frames());
  ASSERT_EQ(b.frames.size(), 25u);
  for (size_t i = 0; i < 25; ++i) EXPECT_EQ(b.frames[i].sha256, a.frames[i].sha256) << i;
  // And the remux decodes to exactly the same frames.
  const VideoAnalysis m = analyze(vfile("src_h264.mkv"), all_frames());
  ASSERT_EQ(m.frames.size(), a.frames.size());
  for (size_t i = 0; i < a.frames.size(); ++i) EXPECT_EQ(m.frames[i].sha256, a.frames[i].sha256) << i;
}

TEST(Video, FingerprintAlignsCopies) {
  const auto src = analyze(vfile("src_h264.mp4"), fingerprint_only()).fingerprint;
  ASSERT_EQ(src.size(), 10u);
  EXPECT_EQ(usable_seconds(src), 10);
  struct Case {
    const char* file;
    int64_t offset;
    int min_matched;
  };
  for (const Case& c : {Case{"src_h264.mkv", 0, 10}, Case{"resized.mp4", 0, 9}, Case{"hevc.mp4", 0, 9},
                        Case{"hevc10.mkv", 0, 9}, Case{"vp9.webm", 0, 9}, Case{"av1.mkv", 0, 9},
                        Case{"vfr.mkv", 0, 8}, Case{"trimmed.mp4", -3, 4}}) {
    SCOPED_TRACE(c.file);
    const auto fp = analyze(vfile(c.file), fingerprint_only()).fingerprint;
    const auto al = align_fingerprints(src, fp, kVideoDefaultMaxDistance);
    ASSERT_TRUE(al.has_value());
    EXPECT_EQ(al->offset, c.offset);
    EXPECT_GE(al->matched, c.min_matched);
    EXPECT_TRUE(is_duplicate_alignment(*al, usable_seconds(src), usable_seconds(fp)));
    // Library matching seeds offsets with seconds within 3 bits (video_compare.cpp): every
    // copy must have several of them at its true offset.
    EXPECT_GE(alignment_at(src, fp, c.offset, 3).matched, 3);
  }
  const auto other = analyze(vfile("unrelated.mp4"), fingerprint_only()).fingerprint;
  const auto al = align_fingerprints(src, other, kVideoDefaultMaxDistance);
  EXPECT_FALSE(al && is_duplicate_alignment(*al, usable_seconds(src), usable_seconds(other)));
}

TEST(Video, ClipIsLocatedInsideTheSource) {
  const auto src = analyze(vfile("src_h264.mp4"), fingerprint_only()).fingerprint;
  const auto clip = analyze(vfile("clip.mp4"), fingerprint_only()).fingerprint;
  ASSERT_EQ(clip.size(), 2u);
  const auto al = align_fingerprints(src, clip, kVideoDefaultMaxDistance);
  ASSERT_TRUE(al.has_value());
  EXPECT_EQ(al->offset, -4);  // clip second 0 = source second 4
  EXPECT_TRUE(is_clip_alignment(*al, usable_seconds(clip)));
  const auto other = analyze(vfile("unrelated.mp4"), fingerprint_only()).fingerprint;
  const auto none = align_fingerprints(other, clip, kVideoDefaultMaxDistance);
  EXPECT_FALSE(none && is_clip_alignment(*none, usable_seconds(clip)));
}

TEST(Video, MatchVideosGroupsCopiesOnly) {
  const char* files[] = {"src_h264.mp4", "unrelated.mp4", "resized.mp4", "trimmed.mp4", "av1.mkv"};
  std::vector<std::vector<FingerprintEntry>> fps;
  for (const char* f : files) fps.push_back(analyze(vfile(f), fingerprint_only()).fingerprint);
  std::vector<std::span<const FingerprintEntry>> spans(fps.begin(), fps.end());
  const auto pairs = match_videos(spans, kVideoDefaultMaxDistance);
  std::set<std::pair<size_t, size_t>> got;
  for (const auto& p : pairs) {
    got.insert({p.a, p.b});
    if (p.a == 0 && p.b == 3) EXPECT_EQ(p.alignment.offset, -3);
  }
  const std::set<std::pair<size_t, size_t>> want = {{0, 2}, {0, 3}, {0, 4}, {2, 3}, {2, 4}, {3, 4}};
  EXPECT_EQ(got, want);
}

TEST(Video, TimelineCompare) {
  const auto src = analyze(vfile("src_h264.mp4"), fingerprint_only()).fingerprint;
  const auto tr = analyze(vfile("trimmed.mp4"), fingerprint_only()).fingerprint;
  const Timeline t = compare_timeline(src, tr, kVideoDefaultMaxDistance);
  ASSERT_TRUE(t.alignment.has_value());
  EXPECT_EQ(t.alignment->offset, -3);
  ASSERT_EQ(t.cells.size(), 10u);
  EXPECT_EQ(t.missing, 10 - static_cast<int>(tr.size()));
  EXPECT_EQ(t.same + t.different + t.flat, static_cast<int>(tr.size()));
  EXPECT_GE(t.same, 4);
  EXPECT_EQ(t.cells[0].state, TimelineState::Missing);
  EXPECT_EQ(t.cells[3].b_second, 0);
  EXPECT_EQ(t.cells[3].state, TimelineState::Same);

  const auto other = analyze(vfile("unrelated.mp4"), fingerprint_only()).fingerprint;
  const Timeline u = compare_timeline(src, other, kVideoDefaultMaxDistance);
  EXPECT_LE(u.same, 1);
}

TEST(Video, StillImageIsLocatedAtItsTime) {
  const DecodedImage img = decode_image_file(vfile("still_125.png"), nullptr);
  const uint64_t q = perceptual_hashes(img).phash;
  const VideoAnalysis va = analyze(vfile("src_h264.mp4"), all_frames());
  int best = 65;
  int64_t at = -1;
  for (const auto& f : va.frames) {
    const int d = hamming64(f.phash, q);
    if (d < best) {
      best = d;
      at = f.pts_ms;
    }
  }
  EXPECT_LE(best, 4);
  EXPECT_GE(at, 4000);  // within the third scene (4-6 s)
  EXPECT_LT(at, 6000);
}

TEST(Video, TruncatedFileDecodesWhatIsThere) {
  const VideoAnalysis va = analyze(vfile("truncated.mp4"), all_frames());
  EXPECT_GT(va.frames_decoded, 0);
  EXPECT_LT(va.frames_decoded, 250);
  bool says_truncated = false;
  for (const auto& n : va.notes) says_truncated |= n.find("truncated") != std::string::npos;
  EXPECT_TRUE(says_truncated);
  // The frames it has are the source's frames.
  const auto& ef = expected()["src_h264.mp4"]["frames"];
  for (size_t i = 0; i < 10 && i < va.frames.size(); ++i) EXPECT_EQ(hex(va.frames[i].sha256), ef[i]["sha256"].get<std::string>()) << i;
}

TEST(Video, MissingIndexIsCorrupt) {
  try {
    analyze(vfile("no_index.mp4"), all_frames());
    FAIL() << "expected an error";
  } catch (const Error& e) {
    EXPECT_EQ(e.code(), ErrorCode::Corrupt) << e.what();
  }
  try {
    analyze(vfile("expected.json"), all_frames());
    FAIL() << "expected an error";
  } catch (const Error& e) {
    EXPECT_EQ(e.code(), ErrorCode::Corrupt) << e.what();
  }
}

TEST(Video, UnicodePathThumbnailAndCancel) {
  hvtest::TempDir t;
  const fs::path copy = t / L"वीडियो 🎬.mp4";
  fs::copy_file(vfile("src_h264.mp4"), copy);
  VideoOptions o = all_frames();
  o.thumbnail = true;
  const fs::path thumbs = t / L"thumbs";
  uint64_t bytes = 0;
  const VideoAnalysis va = analyze_video_file(copy, o, nullptr, thumbs, [&](uint64_t n) { bytes += n; });
  EXPECT_EQ(va.frames.size(), 250u);
  EXPECT_GE(bytes, fs::file_size(copy));
  ASSERT_TRUE(va.thumbnail.has_value());
  // The thumbnail is the frame at 10% of the duration (frame 25), keyed by its frame hash.
  EXPECT_EQ(*va.thumbnail, va.frames[25].sha256);
  const std::string h = hex(*va.thumbnail);
  EXPECT_TRUE(fs::exists(thumbs / h.substr(0, 2) / (h + ".webp")));

  JobControl ctl;
  ctl.cancel();
  try {
    analyze_video_file(copy, o, &ctl, {});
    FAIL() << "expected cancellation";
  } catch (const Error& e) {
    EXPECT_EQ(e.code(), ErrorCode::Cancelled);
  }
}

TEST(Video, HardwareDecodeMatchesSoftware) {
  if (!hw_decode_available()) GTEST_SKIP() << "D3D11VA is not available on this machine";
  for (const char* name : {"src_h264.mp4", "hevc.mp4"}) {
    SCOPED_TRACE(name);
    VideoOptions o = all_frames();
    const VideoAnalysis sw = analyze(vfile(name), o);
    o.hw_decode = true;
    const VideoAnalysis hw = analyze(vfile(name), o);
    std::cout << name << ": " << hw.decoder << "\n";
    ASSERT_EQ(hw.frames.size(), sw.frames.size());
    size_t same = 0;
    for (size_t i = 0; i < sw.frames.size(); ++i) same += hw.frames[i].sha256 == sw.frames[i].sha256;
    EXPECT_EQ(same, sw.frames.size());
  }
}
