// Video analysis and fingerprint-matching benchmarks (Google Benchmark).
//   hashvault_bench.exe --benchmark_filter=Video
#include <benchmark/benchmark.h>

#include <random>

#include "hashvault/video.h"

using namespace hv;

namespace {

std::filesystem::path vfile(const char* n) { return std::filesystem::path(HV_TEST_DATA_DIR) / "video" / n; }

// Decode + hash throughput on the 10 s test clip (250 frames, 192x144), by sampling mode.
void BM_VideoAnalyze(benchmark::State& st, const char* file, SampleMode mode, bool fingerprint) {
  VideoOptions o;
  o.mode = mode;
  o.fingerprint = fingerprint;
  int64_t frames = 0;
  for (auto _ : st) {
    const auto va = analyze_video_file(vfile(file), o, nullptr, {});
    frames += va.frames_decoded;
    benchmark::DoNotOptimize(va.frames.data());
  }
  st.counters["decoded_fps"] = benchmark::Counter(static_cast<double>(frames), benchmark::Counter::kIsRate);
}
BENCHMARK_CAPTURE(BM_VideoAnalyze, h264_all, "src_h264.mp4", SampleMode::All, true)->Unit(benchmark::kMillisecond)->UseRealTime();
BENCHMARK_CAPTURE(BM_VideoAnalyze, h264_keyframes_only, "src_h264.mp4", SampleMode::Keyframes, false)->Unit(benchmark::kMillisecond)->UseRealTime();
BENCHMARK_CAPTURE(BM_VideoAnalyze, h264_scene_fingerprint, "src_h264.mp4", SampleMode::Scene, true)->Unit(benchmark::kMillisecond)->UseRealTime();
BENCHMARK_CAPTURE(BM_VideoAnalyze, hevc10_all, "hevc10.mkv", SampleMode::All, true)->Unit(benchmark::kMillisecond)->UseRealTime();
BENCHMARK_CAPTURE(BM_VideoAnalyze, av1_all, "av1.mkv", SampleMode::All, true)->Unit(benchmark::kMillisecond)->UseRealTime();

// Synthetic library: `videos` fingerprints of `seconds` each; one in ten is a trimmed,
// slightly noisy copy of an earlier one.
std::vector<std::vector<FingerprintEntry>> library(size_t videos, size_t seconds, uint32_t seed) {
  std::mt19937_64 rng(seed);
  std::vector<std::vector<FingerprintEntry>> out(videos);
  for (size_t v = 0; v < videos; ++v) {
    if (v > 0 && v % 10 == 0) {
      const auto& src = out[rng() % v];
      const size_t start = rng() % (seconds / 4);
      for (size_t s = start; s < src.size(); ++s) {
        FingerprintEntry e = src[s];
        e.phash ^= uint64_t{1} << (rng() % 64);
        out[v].push_back(e);
      }
    } else {
      out[v].resize(seconds);
      for (auto& e : out[v]) e.phash = rng();
    }
  }
  return out;
}

// Duplicate detection over a library (the Video Analysis "groups" view).
void BM_VideoMatchLibrary(benchmark::State& st) {
  const auto lib = library(static_cast<size_t>(st.range(0)), 600, 7);
  std::vector<std::span<const FingerprintEntry>> spans(lib.begin(), lib.end());
  size_t pairs = 0;
  for (auto _ : st) pairs = match_videos(spans, kVideoDefaultMaxDistance).size();
  st.counters["pairs"] = static_cast<double>(pairs);
  st.counters["video_hours"] = static_cast<double>(st.range(0)) * 600 / 3600;
}
BENCHMARK(BM_VideoMatchLibrary)->Arg(100)->Arg(1000)->Unit(benchmark::kMillisecond)->UseRealTime();

// Aligning two 2-hour fingerprints (timeline compare): voted offsets above 50M cell pairs.
void BM_VideoAlignLong(benchmark::State& st) {
  const auto lib = library(11, 7200, 9);  // video 10 is a trimmed copy of an earlier one
  for (auto _ : st) benchmark::DoNotOptimize(align_fingerprints(lib[0], lib[10], kVideoDefaultMaxDistance));
}
BENCHMARK(BM_VideoAlignLong)->Unit(benchmark::kMillisecond)->UseRealTime();

}  // namespace
