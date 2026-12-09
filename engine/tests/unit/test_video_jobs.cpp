// Video jobs and video RPCs end to end: real files, real engine service, real database.
#include <gtest/gtest.h>

#include <set>

#include "hashvault/rpc.h"
#include "hashvault/service.h"
#include "hashvault/text.h"
#include "test_util.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path vfile(const char* n) { return fs::path(HV_TEST_DATA_DIR) / "video" / n; }

class VideoJobs : public ::testing::Test {
 protected:
  VideoJobs() : svc(hv::ServiceConfig{t / L"data", "test"}, rpc) {}

  json call(const std::string& method, const json& params) {
    bool n = false;
    return rpc.handle_line(json{{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}, {"params", params}}.dump(), &n);
  }
  json ok(const std::string& method, const json& params) {
    const auto r = call(method, params);
    EXPECT_FALSE(r.contains("error")) << method << ": " << r.dump();
    return r.value("result", json());
  }
  json run(const std::string& kind, const json& params) {
    const auto started = ok("job.start", {{"kind", kind}, {"params", params}});
    const int64_t job = started.at("id").get<int64_t>();
    EXPECT_TRUE(hvtest::wait_until([&] {
      const auto s = ok("job.get", {{"jobId", job}}).at("state").get<std::string>();
      return s == "completed" || s == "failed" || s == "cancelled";
    }));
    return ok("job.get", {{"jobId", job}});
  }
  json items(int64_t job) { return ok("job.results", {{"jobId", job}, {"offset", 0}, {"limit", 1000}}).at("items"); }
  json item_by_name(const json& its, const std::string& name) {
    for (const auto& it : its)
      if (it.at("path").get<std::string>().ends_with(name)) return it;
    ADD_FAILURE() << "no item " << name;
    return json();
  }
  void copy(const char* name, const fs::path& to) {
    fs::create_directories(to.parent_path());
    fs::copy_file(vfile(name), to, fs::copy_options::overwrite_existing);
  }
  std::string u8(const fs::path& p) { return hv::path_to_utf8(p); }

  // A folder of copies, re-encodes and unrelated or broken files; returns the scan job.
  json scan_library() {
    lib = t / L"library";
    copy("src_h264.mp4", lib / L"src.mp4");
    copy("src_h264.mkv", lib / L"copies/remux.mkv");
    copy("resized.mp4", lib / L"copies/small.mp4");
    copy("trimmed.mp4", lib / L"trimmed.mp4");
    copy("av1.mkv", lib / L"copies/वीडियो.mkv");  // Unicode name
    copy("unrelated.mp4", lib / L"other.mp4");
    copy("no_index.mp4", lib / L"broken.mp4");
    hvtest::write_file(lib / L"script.ts", "export const x: number = 1;\n");  // TypeScript, not MPEG-TS
    hvtest::write_file(lib / L"notes.txt", "not a video");
    return run("video_scan", {{"inputs", {u8(lib)}}});
  }

  hvtest::TempDir t;
  hv::RpcServer rpc;
  hv::Service svc;
  fs::path lib;
  int id = 0;
};

}  // namespace

TEST_F(VideoJobs, VideoScanGroupsCopiesAndListsFrames) {
  const auto job = scan_library();
  ASSERT_EQ(job.at("state"), "completed") << job.dump();
  const auto its = items(job.at("id"));
  ASSERT_EQ(its.size(), 7u);  // script.ts is not a video, notes.txt is skipped by extension
  const auto s = job.at("summary").at("videos");
  EXPECT_EQ(s.at("analysed"), 6);
  EXPECT_EQ(s.at("nonVideos"), 1);
  EXPECT_EQ(s.at("skippedByExtension"), 1);
  EXPECT_EQ(s.at("mode"), "scene");
  EXPECT_EQ(s.at("groups"), 1);
  EXPECT_EQ(s.at("groupedFiles"), 5);

  const auto bad = item_by_name(its, "broken.mp4");
  EXPECT_EQ(bad.at("status"), "error");
  const auto src = ok("job.item", {{"itemId", item_by_name(its, "src.mp4").at("id")}});
  const auto& v = src.at("detail").at("video");
  EXPECT_EQ(v.at("mode"), "scene");
  EXPECT_EQ(v.at("scenes"), 5);
  EXPECT_EQ(v.at("framesSampled"), 5);
  EXPECT_EQ(v.at("framesDecoded"), 250);
  EXPECT_EQ(v.at("fingerprintSeconds"), 10);
  ASSERT_EQ(v.at("streams").size(), 2u);
  EXPECT_EQ(v.at("streams")[0].at("packets"), 250);
  EXPECT_EQ(v.at("streams")[0].at("sha256").get<std::string>().size(), 64u);
  ASSERT_TRUE(v.at("thumb").is_string());
  const std::string thumb = v.at("thumb");
  EXPECT_TRUE(fs::exists(t / L"data" / L"thumbs" / hv::utf8_to_wide(thumb.substr(0, 2)) / hv::utf8_to_wide(thumb + ".webp")));
  EXPECT_FALSE(src.at("digests").at("sha256").get<std::string>().empty());

  // Stream hashes are unchanged by the remux.
  const auto mkv = ok("job.item", {{"itemId", item_by_name(its, "remux.mkv").at("id")}});
  EXPECT_EQ(mkv.at("detail").at("video").at("streams")[0].at("sha256"), v.at("streams")[0].at("sha256"));

  // Frames, paged.
  const auto fr = ok("video.frames", {{"itemId", item_by_name(its, "src.mp4").at("id")}, {"offset", 1}, {"limit", 2}});
  EXPECT_EQ(fr.at("total"), 5);
  ASSERT_EQ(fr.at("frames").size(), 2u);
  EXPECT_EQ(fr.at("frames")[0].at("ptsMs"), 2000);
  EXPECT_EQ(fr.at("frames")[1].at("ptsMs"), 4000);
  EXPECT_TRUE(fr.at("frames")[0].at("scene").get<bool>());
  EXPECT_TRUE(call("video.frames", {{"itemId", item_by_name(its, "broken.mp4").at("id")}}).contains("error"));

  // Groups through the RPC: the five copies, each positioned against the first.
  const auto g = ok("video.groups", {{"scope", {{"jobId", job.at("id")}}}});
  ASSERT_EQ(g.at("totalGroups"), 1);
  // The first member is the reference (offset 0); which file that is depends on the order the
  // parallel job finished them, so compare the trimmed copy with the source, not the reference.
  std::set<std::string> names;
  std::map<std::string, int64_t> offset;
  const auto& members = g.at("groups")[0].at("members");
  for (size_t k = 0; k < members.size(); ++k) {
    const auto& m = members[k];
    const std::string p = m.at("path");
    const std::string name = p.substr(p.find_last_of('\\') + 1);
    names.insert(name);
    if (k == 0) offset[name] = 0;
    else if (m.contains("alignment") && m.at("alignment").is_object()) offset[name] = m.at("alignment").at("offsetSec");
  }
  EXPECT_EQ(names, (std::set<std::string>{"src.mp4", "remux.mkv", "small.mp4", "trimmed.mp4", "वीडियो.mkv"}));
  ASSERT_TRUE(offset.contains("trimmed.mp4") && offset.contains("src.mp4"));
  EXPECT_EQ(offset["trimmed.mp4"] - offset["src.mp4"], -3);  // the trimmed copy starts 3 s into the source
  // A zero threshold still links the remux (identical decoded pictures).
  const auto strict = ok("video.groups", {{"scope", {{"jobId", job.at("id")}}}, {"maxDistance", 0}});
  EXPECT_GE(strict.at("totalFiles").get<int>(), 2);
  EXPECT_TRUE(call("video.groups", {{"maxDistance", 33}}).contains("error"));
}

TEST_F(VideoJobs, LocateImageAndClip) {
  const auto job = scan_library();
  ASSERT_EQ(job.at("state"), "completed");
  const json scope = {{"jobId", job.at("id")}};

  // A still frame: found in the source at the time it was taken from (5.0 s; the scene runs 4-6 s).
  auto q = ok("video.locate", {{"path", u8(vfile("still_125.png"))}, {"scope", scope}});
  EXPECT_EQ(q.at("query").at("kind"), "image");
  bool found_src = false;
  for (const auto& h : q.at("hits")) {
    if (!h.at("path").get<std::string>().ends_with("src.mp4")) continue;
    found_src = true;
    EXPECT_GE(h.at("atMs").get<int64_t>(), 4000);
    EXPECT_LT(h.at("atMs").get<int64_t>(), 6000);
    EXPECT_LE(h.at("distance").get<int>(), 10);
  }
  EXPECT_TRUE(found_src) << q.dump();
  for (const auto& h : q.at("hits")) EXPECT_FALSE(h.at("path").get<std::string>().ends_with("other.mp4"));

  // A 2-second clip cut from 4 s.
  q = ok("video.locate", {{"path", u8(vfile("clip.mp4"))}, {"scope", scope}});
  EXPECT_EQ(q.at("query").at("kind"), "video");
  found_src = false;
  for (const auto& h : q.at("hits")) {
    if (!h.at("path").get<std::string>().ends_with("src.mp4")) continue;
    found_src = true;
    EXPECT_EQ(h.at("atMs"), 4000);
  }
  EXPECT_TRUE(found_src) << q.dump();
  for (const auto& h : q.at("hits")) EXPECT_FALSE(h.at("path").get<std::string>().ends_with("other.mp4"));

  EXPECT_TRUE(call("video.locate", {{"hash", "xyz"}}).contains("error"));
  EXPECT_TRUE(call("video.locate", json::object()).contains("error"));
}

TEST_F(VideoJobs, TimelineCompare) {
  const auto job = scan_library();
  ASSERT_EQ(job.at("state"), "completed");
  const auto its = items(job.at("id"));
  auto t1 = ok("video.compareTimeline", {{"a", {{"itemId", item_by_name(its, "src.mp4").at("id")}}},
                                         {"b", {{"itemId", item_by_name(its, "trimmed.mp4").at("id")}}}});
  EXPECT_EQ(t1.at("offsetSec"), -3);
  EXPECT_EQ(t1.at("verdict"), "overlapping");
  EXPECT_EQ(t1.at("cells").size(), 10u);
  EXPECT_EQ(t1.at("cells")[0][3], "missing");
  EXPECT_EQ(t1.at("cells")[3][1], 0);

  auto t2 = ok("video.compareTimeline", {{"a", {{"path", u8(vfile("src_h264.mp4"))}}}, {"b", {{"path", u8(vfile("hevc.mp4"))}}}});
  EXPECT_EQ(t2.at("verdict"), "same_content");
  EXPECT_EQ(t2.at("offsetSec"), 0);

  auto t3 = ok("video.compareTimeline", {{"a", {{"path", u8(vfile("src_h264.mp4"))}}}, {"b", {{"path", u8(vfile("unrelated.mp4"))}}}});
  EXPECT_EQ(t3.at("verdict"), "different");
  EXPECT_TRUE(call("video.compareTimeline", {{"a", {{"itemId", 999999}}}, {"b", {{"itemId", 1}}}}).contains("error"));
}

TEST_F(VideoJobs, CompareJobFileHashOptionProbeAndInfo) {
  // Two-file compare: a remux has different bytes but identical streams and frames.
  auto job = run("compare", {{"a", u8(vfile("src_h264.mp4"))}, {"b", u8(vfile("src_h264.mkv"))}, {"byteDiff", false}});
  ASSERT_EQ(job.at("state"), "completed") << job.dump();
  auto it = ok("job.item", {{"itemId", items(job.at("id"))[0].at("id")}});
  EXPECT_EQ(it.at("status"), "mismatch");
  const auto& v = it.at("detail").at("video");
  ASSERT_TRUE(v.contains("frames")) << v.dump();
  EXPECT_TRUE(v.at("frames").at("allIdentical").get<bool>());
  EXPECT_EQ(v.at("frames").at("identical"), 250);
  for (const auto& s : v.at("streams")) EXPECT_TRUE(s.at("equal").get<bool>()) << s.dump();
  EXPECT_EQ(v.at("timeline").at("verdict"), "same_content");

  // A re-encode: frames differ, the content is the same.
  job = run("compare", {{"a", u8(vfile("src_h264.mp4"))}, {"b", u8(vfile("hevc.mp4"))}, {"byteDiff", false}});
  it = ok("job.item", {{"itemId", items(job.at("id"))[0].at("id")}});
  const auto& w = it.at("detail").at("video");
  EXPECT_FALSE(w.at("frames").at("allIdentical").get<bool>());
  EXPECT_FALSE(w.at("streams")[0].at("equal").get<bool>());
  EXPECT_EQ(w.at("timeline").at("verdict"), "same_content");

  // file_hash with the video option: key frames only, no fingerprint.
  const auto dir = t / L"mixed";
  copy("src_h264.mp4", dir / L"clip.mp4");
  hvtest::write_file(dir / L"readme.txt", "text");
  job = run("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"sha256"}},
                          {"video", {{"streams", true}, {"frames", true}, {"mode", "keyframes"}}}});
  ASSERT_EQ(job.at("state"), "completed") << job.dump();
  EXPECT_EQ(job.at("summary").at("videos").at("analysed"), 1);
  const auto its = items(job.at("id"));
  const auto mp4 = ok("job.item", {{"itemId", item_by_name(its, "clip.mp4").at("id")}});
  EXPECT_EQ(mp4.at("detail").at("video").at("framesSampled"), 10);
  EXPECT_EQ(mp4.at("detail").at("video").at("framesDecoded"), 10);
  EXPECT_FALSE(mp4.at("detail").at("video").contains("fingerprintSeconds"));
  const auto txt = ok("job.item", {{"itemId", item_by_name(its, "readme.txt").at("id")}});
  EXPECT_FALSE(txt.at("detail").is_object() && txt.at("detail").contains("video"));

  // Validation.
  auto invalid = [&](const json& video) {
    return call("job.validate", {{"kind", "file_hash"}, {"params", {{"inputs", {"C:\\x"}}, {"video", video}}}}).contains("error");
  };
  EXPECT_TRUE(invalid({{"frames", true}, {"mode", "bogus"}}));
  EXPECT_TRUE(invalid({{"frames", true}, {"mode", "interval"}, {"intervalSec", 0}}));
  EXPECT_TRUE(invalid({{"frames", true}, {"sceneThreshold", 300}}));
  EXPECT_TRUE(invalid("yes"));
  EXPECT_FALSE(invalid({{"frames", true}, {"mode", "interval"}, {"intervalSec", 2.5}}));
  EXPECT_FALSE(call("job.validate", {{"kind", "video_scan"}, {"params", {{"inputs", {"C:\\x"}}}}}).contains("error"));

  // fs.probe describes videos from their headers; engine.info lists FFmpeg.
  const auto pr = ok("fs.probe", {{"paths", {u8(vfile("src_h264.mp4")), u8(vfile("vp9.webm"))}}});
  EXPECT_EQ(pr[0].at("label"), "MP4 Video (H.264 + AAC)");
  EXPECT_EQ(pr[0].at("category"), "video");
  EXPECT_EQ(pr[0].at("media").at("width"), 192);
  EXPECT_EQ(pr[1].at("label"), "WEBM Video (VP9)");
  const auto info = ok("engine.info", json::object());
  bool ffmpeg = false;
  for (const auto& l : info.at("libraries"))
    if (l.at("name") == "FFmpeg license") ffmpeg = l.at("version").get<std::string>().starts_with("LGPL");
  EXPECT_TRUE(ffmpeg) << info.dump();
}
