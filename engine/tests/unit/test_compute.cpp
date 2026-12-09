// Compute routing and CPU fallback (ARCHITECTURE.md §8.3). A fault-injecting GpuApi stands in
// for hashvault_cuda.dll: it computes on the CPU (so a "GPU" result is checkable) and fails on
// command. The real DLL is also loaded when this build includes it; on a machine without an
// NVIDIA GPU it must report why and leave everything on the CPU.
#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <mutex>
#include <random>
#include <set>
#include <tuple>

#include "hashvault/compute.h"
#include "hashvault/hv_kernels_math.h"
#include "hashvault/similarity.h"
#include "hashvault/video.h"
#include "hashvault/win.h"

#ifndef HV_CUDA_BUILT
#define HV_CUDA_BUILT 0
#endif

namespace {

using namespace hv;
using namespace hv::compute;

struct Faults {
  int devices = 1;
  int cc_major = 8;
  bool usable = true;
  int driver = 13020;
  int probe_status = 0;
  int select_rc = 0;
  bool corrupt = false;          // perceptual results wrong (parity must catch it)
  size_t oom_above = SIZE_MAX;   // perceptual batches larger than this fail with out-of-memory
  int fail_perceptual_call = -1; // 1-based call number that fails
  int fail_code = 719;           // cudaErrorLaunchFailure (sticky)
  int fail_pairs_block = -1;     // 1-based block number that fails
  size_t pairs_capacity = SIZE_MAX;
  int reset_rc = 0;
};

class FakeGpu final : public GpuApi {
 public:
  explicit FakeGpu(Faults f) : f_(f) {}
  Faults& faults() { return f_; }
  int perceptual_calls = 0, pairs_blocks = 0, resets = 0, uploads = 0;

  std::string build() const override { return "fake"; }
  int probe(hv_cuda_probe& p) override {
    std::memset(&p, 0, sizeof p);
    p.driver_version = f_.driver;
    p.runtime_version = 13050;
    p.status = f_.probe_status;
    p.device_count = f_.probe_status ? 0 : f_.devices;
    for (int d = 0; d < p.device_count; ++d) {
      auto& x = p.devices[d];
      std::snprintf(x.name, sizeof x.name, "Fake GPU %d", d);
      x.index = d;
      x.cc_major = f_.cc_major;
      x.sm_count = 10 * (d + 1);  // the last device is the most capable
      x.clock_khz = 1500000;
      x.vram_bytes = 8ull << 30;
      x.usable = f_.usable;
      if (!f_.usable) std::snprintf(x.reason, sizeof x.reason, "GPU not supported (compute capability 6.1); HashVault's GPU acceleration needs 7.5 or newer.");
    }
    return 0;
  }
  int select_device(int index) override {
    selected = index;
    return f_.select_rc;
  }
  int reset() override {
    ++resets;
    return f_.reset_rc;
  }
  std::string last_error() override { return "injected failure"; }
  int perceptual_tiles(const TileBatch& b, uint64_t* out) override {
    ++perceptual_calls;
    if (perceptual_calls == f_.fail_perceptual_call) return f_.fail_code;
    if (b.n > f_.oom_above) return 2;
    perceptual_tiles_cpu(b, out);
    if (f_.corrupt) out[0] ^= 1;
    return 0;
  }
  int upload_set(const uint64_t* h, size_t n, int words) override {
    ++uploads;
    set_.assign(h, h + n * words);
    n_ = n;
    words_ = words;
    return 0;
  }
  int pairs_block(size_t rb, size_t re, int maxd, hv_cuda_pair* out, size_t cap, size_t* count) override {
    ++pairs_blocks;
    if (pairs_blocks == f_.fail_pairs_block) return f_.fail_code;
    cap = std::min(cap, f_.pairs_capacity);
    size_t c = 0;
    for (size_t i = rb; i < re; ++i)
      for (size_t j = i + 1; j < n_; ++j) {
        int d = 0;
        for (int w = 0; w < words_; ++w) d += std::popcount(set_[i * words_ + w] ^ set_[j * words_ + w]);
        if (d <= maxd) {
          if (c < cap) out[c] = {static_cast<uint32_t>(i), static_cast<uint32_t>(j), d};
          ++c;
        }
      }
    *count = c;
    return c > cap ? HV_CUDA_E_OVERFLOW : 0;
  }
  int release_set() override {
    set_.clear();
    return 0;
  }
  int selected = -1;

 private:
  Faults f_;
  std::vector<uint64_t> set_;
  size_t n_ = 0;
  int words_ = 1;
};

struct Fixture {
  FakeGpu* gpu;
  std::unique_ptr<Router> router;
};

Fixture make(Faults f = {}, Mode m = Mode::Auto) {
  auto g = std::make_unique<FakeGpu>(f);
  FakeGpu* raw = g.get();
  return {raw, std::make_unique<Router>(std::move(g), true, "", m)};
}

struct Tiles {
  std::vector<uint8_t> t8, t98, t32, t64;
  size_t n;
  TileBatch batch() const { return {t8.data(), t98.data(), t32.data(), t64.data(), n}; }
};

Tiles random_tiles(size_t n, unsigned seed) {
  std::mt19937 rng(seed);
  Tiles t{std::vector<uint8_t>(n * 64), std::vector<uint8_t>(n * 72), std::vector<uint8_t>(n * 1024),
          std::vector<uint8_t>(n * 4096), n};
  for (auto* v : {&t.t8, &t.t98, &t.t32, &t.t64})
    for (auto& b : *v) b = static_cast<uint8_t>(rng());
  return t;
}

std::vector<uint64_t> cpu_hashes(const Tiles& t) {
  std::vector<uint64_t> out(t.n * 4);
  perceptual_tiles_cpu(t.batch(), out.data());
  return out;
}

using PairSet = std::vector<std::tuple<size_t, size_t, int>>;

PairSet collect(const std::function<void(const std::function<void(size_t, size_t, int)>&)>& run) {
  PairSet out;
  std::mutex m;
  run([&](size_t i, size_t j, int d) {
    std::lock_guard lk(m);
    out.emplace_back(i, j, d);
  });
  std::sort(out.begin(), out.end());
  return out;
}

HammingIndex random_index(size_t n, unsigned seed) {
  std::mt19937_64 rng(seed);
  std::vector<uint64_t> v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = (i > 0 && rng() % 3 == 0) ? v[rng() % i] ^ (uint64_t{1} << (rng() % 64)) ^ (uint64_t{1} << (rng() % 64)) : rng();
  }
  return HammingIndex(1, std::move(v));
}

// The original (unblocked) wHash: the blocked form in hv_kernels_math.h must equal it.
uint64_t whash_reference(const uint8_t t[4096]) {
  std::vector<int32_t> a(t, t + 4096);
  int n = 64;
  for (int level = 0; level < 3; ++level) {
    const int m = n / 2;
    for (int r = 0; r < m; ++r)
      for (int c = 0; c < m; ++c) {
        const int32_t p = a[(2 * r) * 64 + 2 * c], q = a[(2 * r) * 64 + 2 * c + 1];
        const int32_t s = a[(2 * r + 1) * 64 + 2 * c], u = a[(2 * r + 1) * 64 + 2 * c + 1];
        a[r * 64 + c] = (((p + q) >> 1) + ((s + u) >> 1)) >> 1;
      }
    n = m;
  }
  int64_t v[64];
  for (int r = 0; r < 8; ++r)
    for (int c = 0; c < 8; ++c) v[r * 8 + c] = a[r * 64 + c];
  return hv::kernels::median_bits64(v);
}

}  // namespace

TEST(Compute, BlockedWHashEqualsReference) {
  const Tiles t = random_tiles(300, 7);
  for (size_t i = 0; i < t.n; ++i)
    ASSERT_EQ(hv::kernels::whash_64x64(t.t64.data() + i * 4096), whash_reference(t.t64.data() + i * 4096)) << i;
  std::vector<uint8_t> flat(4096, 200), grad(4096);
  for (int i = 0; i < 4096; ++i) grad[i] = static_cast<uint8_t>(i % 64 * 4);
  EXPECT_EQ(hv::kernels::whash_64x64(flat.data()), whash_reference(flat.data()));
  EXPECT_EQ(hv::kernels::whash_64x64(grad.data()), whash_reference(grad.data()));
}

TEST(Compute, ProbeReasonsArePlain) {
  hv_cuda_probe p{};
  EXPECT_EQ(probe_reason(p, false), "No NVIDIA GPU found.");
  EXPECT_EQ(probe_reason(p, true), "NVIDIA driver not installed.");
  p.driver_version = 12080;
  p.status = 35;
  EXPECT_NE(probe_reason(p, true).find("580 or newer"), std::string::npos);
  p.driver_version = 13020;
  p.status = 100;
  EXPECT_EQ(probe_reason(p, true), "No NVIDIA GPU found.");
}

TEST(Compute, NoBackendRunsOnCpu) {
  Router r(nullptr, false, "GPU acceleration is not included in this build.");
  const auto s = r.status();
  EXPECT_FALSE(s["active"].get<bool>());
  EXPECT_EQ(s["device"], "CPU");
  EXPECT_EQ(s["reason"], "GPU acceleration is not included in this build.");
  const Tiles t = random_tiles(300, 1);
  std::vector<uint64_t> out(t.n * 4);
  r.perceptual_tiles(t.batch(), out.data());
  EXPECT_EQ(out, cpu_hashes(t));
  const auto st = r.selftest();
  EXPECT_FALSE(st["gpuTested"].get<bool>());
  EXPECT_NE(st["summary"].get<std::string>().find("not included"), std::string::npos);
}

TEST(Compute, PicksMostCapableUsableDevice) {
  Faults f;
  f.devices = 3;
  auto fx = make(f);
  EXPECT_TRUE(fx.router->gpu_active());
  EXPECT_EQ(fx.gpu->selected, 2);
  EXPECT_EQ(fx.router->device_label(), "Fake GPU 2");
}

TEST(Compute, UnsupportedGpuIsExplained) {
  Faults f;
  f.usable = false;
  auto fx = make(f);
  EXPECT_FALSE(fx.router->gpu_active());
  EXPECT_NE(fx.router->status()["reason"].get<std::string>().find("compute capability 6.1"), std::string::npos);
}

TEST(Compute, ParityMismatchKeepsGpuOff) {
  Faults f;
  f.corrupt = true;
  auto fx = make(f);
  EXPECT_FALSE(fx.router->gpu_active());
  EXPECT_NE(fx.router->status()["reason"].get<std::string>().find("differ"), std::string::npos);
}

TEST(Compute, SettingsModeCpu) {
  auto fx = make({}, Mode::Cpu);
  EXPECT_FALSE(fx.router->gpu_active());
  EXPECT_EQ(fx.router->status()["reason"], "GPU disabled in Settings.");
  fx.router->set_mode(Mode::Auto);
  EXPECT_TRUE(fx.router->gpu_active());
  fx.router->set_mode(Mode::Cpu);
  EXPECT_FALSE(fx.router->gpu_active());
}

TEST(Compute, OutOfMemoryHalvesBatch) {
  Faults f;
  f.oom_above = 100;
  auto fx = make(f);
  ASSERT_TRUE(fx.router->gpu_active());
  const Tiles t = random_tiles(1000, 2);
  std::vector<uint64_t> out(t.n * 4);
  fx.router->perceptual_tiles(t.batch(), out.data());
  EXPECT_EQ(out, cpu_hashes(t));
  EXPECT_EQ(fx.router->counters().fallbacks, 0u);
  EXPECT_GT(fx.router->counters().gpu_ops, 1u);
  EXPECT_TRUE(fx.router->gpu_active());
}

TEST(Compute, NonStickyFailureFallsBackForThatBatch) {
  Faults f;
  f.fail_perceptual_call = 2;  // call 1 is the startup check
  f.fail_code = 1;             // cudaErrorInvalidValue: not sticky
  auto fx = make(f);
  const Tiles t = random_tiles(400, 3);
  std::vector<uint64_t> out(t.n * 4);
  fx.router->perceptual_tiles(t.batch(), out.data());
  EXPECT_EQ(out, cpu_hashes(t));
  EXPECT_EQ(fx.router->counters().fallbacks, 1u);
  EXPECT_TRUE(fx.router->gpu_active());
  EXPECT_EQ(fx.gpu->resets, 0);
}

TEST(Compute, StickyFailureResetsOnceThenDisables) {
  Faults f;
  f.fail_perceptual_call = 2;
  auto fx = make(f);
  const Tiles t = random_tiles(400, 4);
  std::vector<uint64_t> out(t.n * 4);
  fx.router->perceptual_tiles(t.batch(), out.data());
  EXPECT_EQ(out, cpu_hashes(t));
  EXPECT_EQ(fx.gpu->resets, 1);
  EXPECT_TRUE(fx.router->gpu_active()) << "recovered after one reset";

  // A second sticky error in the same session disables the GPU.
  fx.gpu->faults().fail_perceptual_call = fx.gpu->perceptual_calls + 1;
  std::fill(out.begin(), out.end(), 0);
  fx.router->perceptual_tiles(t.batch(), out.data());
  EXPECT_EQ(out, cpu_hashes(t));
  EXPECT_FALSE(fx.router->gpu_active());
  EXPECT_NE(fx.router->status()["reason"].get<std::string>().find("driver error"), std::string::npos);
  std::string why;
  EXPECT_FALSE(fx.router->select_device(-1, &why));
  EXPECT_FALSE(why.empty());
}

TEST(Compute, PairsRoutingThresholds) {
  auto fx = make();
  Router::Thresholds th;
  th.pairs_min_comparisons = 1e6;
  th.pairs_gpu_speedup = 10;
  fx.router->set_thresholds(th);
  EXPECT_FALSE(fx.router->would_use_gpu_for_pairs(1000, 1e9));    // 499,500 comparisons: too small
  EXPECT_TRUE(fx.router->would_use_gpu_for_pairs(5000, 1e8));     // 12.5M / 10 < 100M
  EXPECT_FALSE(fx.router->would_use_gpu_for_pairs(5000, 1e5));    // the CPU index is cheaper
  Router cpu(nullptr, false, "x");
  EXPECT_FALSE(cpu.would_use_gpu_for_pairs(1000000, 1e18));
}

TEST(Compute, GpuPairsEqualCpuPairs) {
  const HammingIndex idx = random_index(3000, 5);
  const PairSet want = collect([&](auto fn) { idx.pairs_cpu(12, fn); });
  ASSERT_FALSE(want.empty());
  Faults f;
  f.pairs_capacity = 50;  // forces overflow handling: rows are halved
  auto fx = make(f);
  Router::Thresholds th;
  th.pairs_min_comparisons = 1;
  th.pairs_gpu_speedup = 1e9;
  fx.router->set_thresholds(th);
  bool on_gpu = false;
  const PairSet got = collect([&](auto fn) { on_gpu = fx.router->pairs(idx, 12, fn, nullptr); });
  EXPECT_TRUE(on_gpu);
  EXPECT_EQ(got, want);
  EXPECT_GT(fx.gpu->pairs_blocks, 1);
}

TEST(Compute, GpuPairsFailureResumesOnCpuWithoutDuplicates) {
  const HammingIndex idx = random_index(30000, 6);  // 2^28 / 30000 = 8947 rows per block: 4 blocks
  const PairSet want = collect([&](auto fn) { idx.pairs_cpu(6, fn); });
  Faults f;
  f.fail_pairs_block = 3;
  auto fx = make(f);
  Router::Thresholds th;
  th.pairs_min_comparisons = 1;
  th.pairs_gpu_speedup = 1e9;
  fx.router->set_thresholds(th);
  const PairSet got = collect([&](auto fn) { fx.router->pairs(idx, 6, fn, nullptr); });
  EXPECT_EQ(got, want);
  EXPECT_EQ(fx.router->counters().fallbacks, 1u);
}

TEST(Compute, GlobalRouterRoutesHammingIndex) {
  auto g = std::make_unique<FakeGpu>(Faults{});
  FakeGpu* raw = g.get();
  auto r = std::make_unique<Router>(std::move(g), true, "");
  Router::Thresholds th;
  th.pairs_min_comparisons = 1;
  th.pairs_gpu_speedup = 1e9;
  r->set_thresholds(th);
  Router::set_global(std::move(r));
  const HammingIndex idx = random_index(2000, 8);
  const PairSet got = collect([&](auto fn) { idx.pairs(10, fn); });
  const PairSet want = collect([&](auto fn) { idx.pairs_cpu(10, fn); });
  EXPECT_EQ(got, want);
  EXPECT_GE(raw->uploads, 1);
  // Clusters (duplicate groups) give the same result either way.
  const auto cl_gpu = idx.clusters(10);
  Router::set_global(std::make_unique<Router>(nullptr, false, "off"));
  EXPECT_EQ(idx.clusters(10), cl_gpu);
  Router::set_global(nullptr);  // back to the real DLL on next use
}

TEST(Compute, SelftestWithWorkingGpu) {
  auto fx = make();
  std::vector<std::string> steps;
  const auto rep = fx.router->selftest([&](const std::string& s) { steps.push_back(s); });
  EXPECT_TRUE(rep["gpuTested"].get<bool>());
  EXPECT_TRUE(rep["passed"].get<bool>()) << rep.dump(2);
  EXPECT_GE(rep["checks"].size(), 4u);
  EXPECT_FALSE(rep["timings"].empty());
  EXPECT_TRUE(rep["calibration"].contains("pairsGpuSpeedup"));
  EXPECT_FALSE(steps.empty());
  EXPECT_TRUE(fx.router->gpu_active());
}

TEST(Compute, SelftestFailureDisablesGpu) {
  auto fx = make();
  ASSERT_TRUE(fx.router->gpu_active());
  fx.gpu->faults().corrupt = true;  // starts returning wrong hashes after activation
  const auto rep = fx.router->selftest();
  EXPECT_FALSE(rep["passed"].get<bool>());
  EXPECT_FALSE(fx.router->gpu_active());
}

TEST(Compute, NvdecIsBuiltIntoFfmpeg) {
  // The NVDEC path is compiled in; it is only used when an NVIDIA GPU is active.
  EXPECT_TRUE(hv::nvdec_built_in());
  const auto in_use = hv::hw_decoders_in_use();
  if (!hv::compute::Router::global().gpu_active())
    EXPECT_TRUE(std::find(in_use.begin(), in_use.end(), "NVDEC") == in_use.end());
}

TEST(Compute, RealDllOnThisMachine) {
  wchar_t buf[MAX_PATH];
  const DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
  const auto dir = std::filesystem::path(std::wstring(buf, n)).parent_path();
  auto L = load_cuda_dll(dir);
  EXPECT_EQ(L.included, HV_CUDA_BUILT != 0);
  if (!HV_CUDA_BUILT) {
    EXPECT_EQ(L.api, nullptr);
    EXPECT_EQ(L.reason, "GPU acceleration is not included in this build.");
    return;
  }
  ASSERT_NE(L.api, nullptr) << L.reason;
  EXPECT_NE(L.api->build().find("CUDA 13"), std::string::npos) << L.api->build();
  Router r(std::move(L.api), true, "");
  const auto s = r.status();
  if (s["active"].get<bool>()) {
    // A real NVIDIA GPU: it passed the parity check; the full self-test must pass too.
    const auto rep = r.selftest();
    EXPECT_TRUE(rep["passed"].get<bool>()) << rep.dump(2);
  } else {
    // No usable GPU (this development machine has an Intel GPU only): a plain reason.
    const std::string reason = s["reason"];
    EXPECT_FALSE(reason.empty());
    std::printf("hashvault_cuda.dll loaded (%s); GPU not used: %s\n", s["build"].get<std::string>().c_str(), reason.c_str());
    if (!nvidia_adapter_present()) {
      EXPECT_EQ(reason, "No NVIDIA GPU found.");
    }
    const Tiles t = random_tiles(500, 9);
    std::vector<uint64_t> out(t.n * 4);
    r.perceptual_tiles(t.batch(), out.data());
    EXPECT_EQ(out, cpu_hashes(t));
  }
}
