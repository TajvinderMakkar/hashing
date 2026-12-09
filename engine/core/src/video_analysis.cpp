#include "hashvault/video_analysis.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <unordered_set>

#include "hashvault/error.h"
#include "hashvault/image.h"
#include "hashvault/similarity.h"
#include "hashvault/text.h"

namespace hv {

using json = nlohmann::json;

namespace {

void read_video_object(const json& o, VideoOptions& v) {
  if (!o.is_object()) throw Error(ErrorCode::InvalidArgument, "\"video\" must be an object.");
  auto flag = [&](const char* k, bool& out) {
    if (!o.contains(k)) return;
    if (!o[k].is_boolean()) throw Error(ErrorCode::InvalidArgument, std::string("\"video.") + k + "\" must be true or false.");
    out = o[k].get<bool>();
  };
  flag("streams", v.streams);
  flag("frames", v.frames);
  flag("fingerprint", v.fingerprint);
  flag("thumbnail", v.thumbnail);
  flag("hwDecode", v.hw_decode);
  if (o.contains("mode")) {
    const auto m = o["mode"].is_string() ? parse_sample_mode(o["mode"].get<std::string>()) : std::nullopt;
    if (!m) throw Error(ErrorCode::InvalidArgument, "\"video.mode\" must be all, keyframes, interval or scene.");
    v.mode = *m;
  }
  if (o.contains("intervalSec")) {
    if (!o["intervalSec"].is_number()) throw Error(ErrorCode::InvalidArgument, "\"video.intervalSec\" must be a number.");
    const double s = o["intervalSec"].get<double>();
    if (!(s >= 0.04 && s <= 3600)) throw Error(ErrorCode::InvalidArgument, "The sampling interval must be between 0.04 and 3600 seconds.");
    v.interval_ms = static_cast<int64_t>(std::llround(s * 1000));
  }
  if (o.contains("sceneThreshold")) {
    if (!o["sceneThreshold"].is_number_integer()) throw Error(ErrorCode::InvalidArgument, "\"video.sceneThreshold\" must be a whole number.");
    const int t = o["sceneThreshold"].get<int>();
    if (t < 1 || t > 255) throw Error(ErrorCode::InvalidArgument, "The scene threshold must be between 1 and 255.");
    v.scene_threshold = t;
  }
}

std::string hexh(const Hash256& h) { return to_hex(h); }

}  // namespace

std::optional<VideoOptions> parse_video_options(const json& p) {
  if (!p.contains("video") || p["video"].is_null()) return std::nullopt;
  VideoOptions v;
  v.streams = v.frames = v.fingerprint = v.thumbnail = false;
  read_video_object(p["video"], v);
  if (!v.any()) return std::nullopt;
  return v;
}

VideoOptions video_scan_options(const json& p) {
  VideoOptions v;
  v.streams = v.frames = v.fingerprint = v.thumbnail = true;
  v.mode = SampleMode::Scene;
  if (p.contains("video") && !p["video"].is_null()) read_video_object(p["video"], v);
  // Duplicate detection needs the fingerprint; a scan without it would group nothing.
  v.fingerprint = true;
  return v;
}

bool video_candidate(const std::filesystem::path& p, bool by_content) {
  const std::string ext = ascii_lower(path_to_utf8(p.extension()));
  if (ext == ".ts") return looks_like_video(p);
  if (is_video_extension(p)) return true;
  if (by_content && !is_image_extension(p)) return looks_like_video(p);
  return false;
}

json frame_json(const FrameRecord& f) {
  return {{"index", f.index}, {"ptsMs", f.pts_ms}, {"key", f.key},          {"scene", f.scene},
          {"sha256", hexh(f.sha256)}, {"phash", hex64(f.phash)}, {"dhash", hex64(f.dhash)}};
}

json video_detail_json(const VideoAnalysis& va) {
  const VideoProbe& p = va.probe;
  json streams = json::array();
  for (const auto& s : p.streams) {
    json j = {{"index", s.index}, {"type", s.type}, {"codec", s.codec}, {"codecLong", s.codec_long}};
    if (!s.profile.empty()) j["profile"] = s.profile;
    if (s.type == "video") {
      j["width"] = s.width;
      j["height"] = s.height;
      j["pixFmt"] = s.pix_fmt;
      j["bitDepth"] = s.bit_depth;
      j["fps"] = std::round(s.fps * 1000) / 1000;
      if (s.attached_pic) j["coverArt"] = true;
    } else if (s.type == "audio") {
      j["sampleRate"] = s.sample_rate;
      j["channels"] = s.channels;
    }
    if (!s.language.empty()) j["language"] = s.language;
    if (s.frames > 0) j["frames"] = s.frames;
    if (s.bitrate > 0) j["bitrate"] = s.bitrate;
    if (s.duration_ms > 0) j["durationMs"] = s.duration_ms;
    for (const auto& h : va.streams)
      if (h.index == s.index) {
        j["packets"] = h.packets;
        j["bytes"] = h.bytes;
        j["sha256"] = hexh(h.sha256);
      }
    streams.push_back(std::move(j));
  }
  json tags = json::object();
  for (const auto& [k, v] : p.tags) tags[k] = is_valid_utf8(v) ? v : ansi_to_utf8(v);
  json d = {{"container", p.container},
            {"containerLong", p.container_long},
            {"durationMs", p.duration_ms},
            {"bitrate", p.bitrate},
            {"tags", tags},
            {"videoStream", p.video_stream},
            {"streams", streams},
            {"notes", va.notes}};
  if (!va.decoder.empty()) {
    d["decoder"] = va.decoder;
    d["frameFormat"] = va.frame_format;
    d["framesDecoded"] = va.frames_decoded;
    d["keyframes"] = va.keyframes;
    d["decodeErrors"] = va.decode_errors;
  }
  if (!va.frames.empty() || va.frames_truncated) {
    d["mode"] = sample_mode_name(va.mode);
    if (va.mode == SampleMode::Interval) d["intervalMs"] = va.interval_ms;
    if (va.mode == SampleMode::Scene) {
      d["sceneThreshold"] = va.scene_threshold;
      d["scenes"] = va.scenes;
    }
    d["framesSampled"] = va.frames.size();
    d["framesTruncated"] = va.frames_truncated;
    // The first sampled frames; every frame is listed by video.frames.
    json first = json::array();
    for (size_t i = 0; i < va.frames.size() && i < 5; ++i) first.push_back(frame_json(va.frames[i]));
    d["firstFrames"] = first;
  }
  if (!va.fingerprint.empty()) {
    d["fingerprintSeconds"] = va.fingerprint.size();
    d["usableSeconds"] = usable_seconds(va.fingerprint);
  }
  if (va.thumbnail) d["thumb"] = hexh(*va.thumbnail);
  return d;
}

VideoRecord to_video_record(const VideoAnalysis& va) {
  VideoRecord r;
  const VideoProbe& p = va.probe;
  r.container = p.container;
  r.duration_ms = p.duration_ms;
  if (p.video_stream >= 0) {
    const auto& s = p.streams[static_cast<size_t>(p.video_stream)];
    r.codec = s.codec;
    r.width = s.width;
    r.height = s.height;
    r.fps = s.fps;
  }
  r.frames_decoded = va.frames_decoded;
  if (!va.frames.empty()) {
    r.mode = sample_mode_name(va.mode);
    r.interval_ms = va.mode == SampleMode::Interval ? va.interval_ms : 0;
  }
  r.frames = va.frames;
  r.frame_count = static_cast<int64_t>(va.frames.size());
  r.fingerprint = va.fingerprint;
  r.thumb = va.thumbnail;
  return r;
}

json timeline_json(const Timeline& t, int usable_a, int usable_b, int max_dist) {
  json j = {{"maxDistance", max_dist}, {"same", t.same},       {"different", t.different},
            {"missing", t.missing},    {"flat", t.flat},       {"usableA", usable_a},
            {"usableB", usable_b}};
  std::string verdict = "different";
  if (t.alignment) {
    const Alignment& al = *t.alignment;
    j["aligned"] = true;
    j["offsetSec"] = al.offset;
    j["matchedSeconds"] = al.matched;
    j["comparedSeconds"] = al.compared;
    j["meanDistance"] = std::round(al.mean_distance * 100) / 100;
    const bool dup = is_duplicate_alignment(al, usable_a, usable_b);
    if (dup && t.missing <= 1 && t.different == 0) verdict = "same_content";
    else if (dup || is_clip_alignment(al, std::min(usable_a, usable_b))) verdict = "overlapping";
  } else {
    j["aligned"] = false;
  }
  j["verdict"] = verdict;
  json cells = json::array();
  for (const auto& c : t.cells)
    cells.push_back({c.a_second, c.b_second, c.distance, timeline_state_name(c.state)});
  j["cells"] = std::move(cells);  // [aSecond, bSecond, distance, state]
  return j;
}

json video_compare_json(const VideoAnalysis& a, const VideoAnalysis& b, int max_dist) {
  json j = {{"a", video_detail_json(a)}, {"b", video_detail_json(b)}};
  // Stream hashes: the n-th stream of each type is compared with the n-th of the other file.
  json streams = json::array();
  std::map<std::string, std::vector<const StreamHash*>> by_a, by_b;
  for (const auto& s : a.streams) by_a[s.type].push_back(&s);
  for (const auto& s : b.streams) by_b[s.type].push_back(&s);
  for (const auto& [type, list] : by_a)
    for (size_t k = 0; k < list.size(); ++k) {
      const auto it = by_b.find(type);
      const StreamHash* other = it != by_b.end() && k < it->second.size() ? it->second[k] : nullptr;
      streams.push_back({{"type", type},
                         {"a", list[k]->index},
                         {"b", other ? json(other->index) : json()},
                         {"equal", other && other->sha256 == list[k]->sha256}});
    }
  j["streams"] = streams;
  // Decoded frames that are bit-identical (when both files were sampled the same way).
  if (!a.frames.empty() && !b.frames.empty()) {
    std::set<Hash256> hb;
    for (const auto& f : b.frames) hb.insert(f.sha256);
    size_t same = 0;
    for (const auto& f : a.frames) same += hb.count(f.sha256);
    j["frames"] = {{"mode", sample_mode_name(a.mode)},
                   {"sameMode", a.mode == b.mode && a.interval_ms == b.interval_ms},
                   {"sampledA", a.frames.size()},
                   {"sampledB", b.frames.size()},
                   {"identical", same},
                   {"allIdentical", a.frames.size() == b.frames.size() && same == a.frames.size() &&
                                        std::equal(a.frames.begin(), a.frames.end(), b.frames.begin(),
                                                   [](const FrameRecord& x, const FrameRecord& y) { return x.sha256 == y.sha256; })}};
  }
  if (!a.fingerprint.empty() && !b.fingerprint.empty())
    j["timeline"] = timeline_json(compare_timeline(a.fingerprint, b.fingerprint, max_dist), usable_seconds(a.fingerprint),
                                  usable_seconds(b.fingerprint), max_dist);
  return j;
}

VideoGrouping group_videos(const std::vector<VideoRecord>& recs, int max_dist, JobControl* ctl) {
  VideoGrouping g;
  if (max_dist < 0 || max_dist > 32) throw Error(ErrorCode::InvalidArgument, "The distance threshold must be between 0 and 32.");
  std::vector<std::span<const FingerprintEntry>> fps;
  std::vector<size_t> map;
  for (size_t i = 0; i < recs.size(); ++i)
    if (usable_seconds(recs[i].fingerprint) > 0) {
      fps.emplace_back(recs[i].fingerprint);
      map.push_back(i);
    }
  g.considered = map.size();
  auto pairs = match_videos(fps, max_dist, ctl);
  UnionFind uf(map.size());
  for (auto& pm : pairs) {
    uf.unite(pm.a, pm.b);
    pm.a = map[pm.a];
    pm.b = map[pm.b];
  }
  std::map<size_t, std::vector<size_t>> comps;
  for (size_t i = 0; i < map.size(); ++i) comps[uf.find(i)].push_back(map[i]);
  for (auto& [root, v] : comps)
    if (v.size() > 1) g.groups.push_back(std::move(v));
  std::sort(g.groups.begin(), g.groups.end(), [](const auto& x, const auto& y) {
    return x.size() != y.size() ? x.size() > y.size() : x.front() < y.front();
  });
  g.pairs = std::move(pairs);
  return g;
}

}  // namespace hv
