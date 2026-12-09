// Image hashing and similarity-search benchmarks (Google Benchmark).
//   hashvault_bench.exe --benchmark_filter=Hamming   (100,000-hash search: Phase 3 acceptance)
#include <benchmark/benchmark.h>

#include <random>

#include "hashvault/compute.h"
#include "hashvault/image.h"
#include "hashvault/similarity.h"
#include "image_test_util.h"

using namespace hv;

namespace {

// 100,000 hashes: 75% random, 25% near-duplicates of earlier ones (1-12 bits flipped per word).
std::vector<uint64_t> corpus(size_t n, int words, uint32_t seed) {
  std::mt19937_64 rng(seed);
  std::vector<uint64_t> v(n * static_cast<size_t>(words));
  for (size_t i = 0; i < n; ++i) {
    if (i > 0 && rng() % 4 == 0) {
      const size_t src = rng() % i;
      for (int w = 0; w < words; ++w) {
        v[i * words + w] = v[src * words + w];
        const int flips = 1 + static_cast<int>(rng() % 3);
        for (int f = 0; f < flips; ++f) v[i * words + w] ^= uint64_t{1} << (rng() % 64);
      }
    } else {
      for (int w = 0; w < words; ++w) v[i * words + w] = rng();
    }
  }
  return v;
}

constexpr size_t kN = 100'000;

void BM_HammingIndexBuild(benchmark::State& st) {
  const int words = static_cast<int>(st.range(0));
  const auto data = corpus(kN, words, 1);
  for (auto _ : st) {
    HammingIndex idx(words, data);
    benchmark::DoNotOptimize(idx.size());
  }
  st.SetLabel(words == 1 ? "64-bit, 100k" : "256-bit (PDQ), 100k");
}
BENCHMARK(BM_HammingIndexBuild)->Arg(1)->Arg(4)->Unit(benchmark::kMillisecond);

// One query against 100,000 hashes (multi-index), radius = default threshold.
void BM_HammingQuery(benchmark::State& st) {
  const int words = static_cast<int>(st.range(0)), r = static_cast<int>(st.range(1));
  const auto data = corpus(kN, words, 2);
  HammingIndex idx(words, data);
  size_t qi = 0, hits = 0;
  for (auto _ : st) {
    const auto h = idx.query(data.data() + (qi++ % kN) * words, r);
    hits += h.size();
  }
  st.counters["hits/query"] = static_cast<double>(hits) / static_cast<double>(st.iterations());
  st.counters["queries/s"] = benchmark::Counter(static_cast<double>(st.iterations()), benchmark::Counter::kIsRate);
  st.SetLabel(idx.uses_index(r) ? "multi-index" : "linear scan");
}
BENCHMARK(BM_HammingQuery)->Args({1, 10})->Args({1, 8})->Args({1, 5})->Args({4, 31})->Unit(benchmark::kMicrosecond);

// Linear scan baseline for the same query.
void BM_HammingLinear(benchmark::State& st) {
  const int words = static_cast<int>(st.range(0)), r = static_cast<int>(st.range(1));
  const auto data = corpus(kN, words, 2);
  size_t qi = 0, hits = 0;
  for (auto _ : st) {
    const uint64_t* q = data.data() + (qi++ % kN) * words;
    for (size_t i = 0; i < kN; ++i) {
      int d = 0;
      for (int w = 0; w < words; ++w) d += std::popcount(data[i * words + w] ^ q[w]);
      hits += d <= r;
    }
  }
  benchmark::DoNotOptimize(hits);
  st.counters["queries/s"] = benchmark::Counter(static_cast<double>(st.iterations()), benchmark::Counter::kIsRate);
}
BENCHMARK(BM_HammingLinear)->Args({1, 10})->Args({4, 31})->Unit(benchmark::kMicrosecond);

// All near-duplicate groups among 100,000 hashes (what the Image Analysis screen runs).
void BM_HammingClusters(benchmark::State& st) {
  const int words = static_cast<int>(st.range(0)), r = static_cast<int>(st.range(1));
  const auto data = corpus(kN, words, 3);
  HammingIndex idx(words, data);
  size_t groups = 0;
  for (auto _ : st) groups = idx.clusters(r).size();
  st.counters["groups"] = static_cast<double>(groups);
}
BENCHMARK(BM_HammingClusters)->Args({1, 10})->Args({4, 31})->Unit(benchmark::kMillisecond);

// ---- hashing pipeline ----
const DecodedImage& photo_12mp() {
  static const DecodedImage img = hvtest::resize_bilinear(hvtest::decode_fixture(hvtest::pdq_fixture("bridge-1-original.jpg")), 4000, 3000);
  return img;
}

void BM_Luma12MP(benchmark::State& st) {
  const auto lvl = st.range(0) ? SimdLevel::Avx2 : SimdLevel::Scalar;
  if (lvl == SimdLevel::Avx2 && active_simd_level() != SimdLevel::Avx2) {
    st.SkipWithError("AVX2 not available");
    return;
  }
  const auto& img = photo_12mp();
  for (auto _ : st) benchmark::DoNotOptimize(luma_plane_with(img, lvl).y.data());
  st.SetLabel(lvl == SimdLevel::Avx2 ? "AVX2" : "scalar");
  st.SetBytesProcessed(static_cast<int64_t>(st.iterations()) * static_cast<int64_t>(img.pixels.size()));
}
BENCHMARK(BM_Luma12MP)->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond);

void BM_Tiles12MP(benchmark::State& st) {
  const auto lvl = st.range(0) ? SimdLevel::Avx2 : SimdLevel::Scalar;
  if (lvl == SimdLevel::Avx2 && active_simd_level() != SimdLevel::Avx2) {
    st.SkipWithError("AVX2 not available");
    return;
  }
  const auto l = luma_plane(photo_12mp());
  for (auto _ : st)
    for (auto [w, h] : {std::pair{8u, 8u}, {9u, 8u}, {32u, 32u}, {64u, 64u}}) benchmark::DoNotOptimize(area_tile_with(l, w, h, lvl).data());
  st.SetLabel(lvl == SimdLevel::Avx2 ? "AVX2" : "scalar");
}
BENCHMARK(BM_Tiles12MP)->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond);

void BM_AllHashes12MP(benchmark::State& st) {
  const auto& img = photo_12mp();
  for (auto _ : st) benchmark::DoNotOptimize(image_hashes(img).perceptual.phash);
  st.SetLabel("pixel SHA-256 + metadata + aHash/dHash/pHash/wHash + PDQ");
}
BENCHMARK(BM_AllHashes12MP)->Unit(benchmark::kMillisecond);

void BM_DecodeJpeg1600(benchmark::State& st) {
  const auto bytes = hvtest::load_bytes(hvtest::pdq_fixture("bridge-1-original.jpg"));
  for (auto _ : st) benchmark::DoNotOptimize(decode_image(bytes).pixels.data());
  st.SetLabel("1600 x 1004 JPEG");
}
BENCHMARK(BM_DecodeJpeg1600)->Unit(benchmark::kMillisecond);

}  // namespace

// The hash stage alone (aHash, dHash, pHash, wHash from ready tiles), one image, one thread:
// compared with decoding, this decides whether image hashing is worth sending to a GPU.
void BM_TileHashesOneImage(benchmark::State& st) {
  std::mt19937 rng(3);
  std::vector<uint8_t> t8(64), t98(72), t32(1024), t64(4096);
  for (auto* v : {&t8, &t98, &t32, &t64})
    for (auto& b : *v) b = static_cast<uint8_t>(rng());
  uint64_t out[4];
  const hv::compute::TileBatch b{t8.data(), t98.data(), t32.data(), t64.data(), 1};
  for (auto _ : st) {
    hv::compute::perceptual_tiles_cpu(b, out);
    benchmark::DoNotOptimize(out);
  }
}
BENCHMARK(BM_TileHashesOneImage)->Unit(benchmark::kMicrosecond);
