#include "hashvault/compute.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

#include "hashvault/hv_kernels_math.h"
#include "hashvault/log.h"
#include "hashvault/similarity.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

#ifndef HV_CUDA_BUILT
#define HV_CUDA_BUILT 0
#endif

namespace hv::compute {

namespace k = hv::kernels;

// ---------------------------------------------------------------------------------------
// CPU reference

void perceptual_tiles_cpu(const TileBatch& b, uint64_t* out) {
  tbb::parallel_for(tbb::blocked_range<size_t>(0, b.n, 64), [&](const tbb::blocked_range<size_t>& r) {
    for (size_t i = r.begin(); i < r.end(); ++i) {
      out[i * 4 + 0] = k::ahash_8x8(b.t8 + i * 64);
      out[i * 4 + 1] = k::dhash_9x8(b.t98 + i * 72);
      out[i * 4 + 2] = k::phash_32x32(b.t32 + i * 1024);
      out[i * 4 + 3] = k::whash_64x64(b.t64 + i * 4096);
    }
  });
}

bool is_out_of_memory(int code) { return code == 2; /* cudaErrorMemoryAllocation */ }

bool is_sticky(int code) {
  switch (code) {
    case 214:  // cudaErrorECCUncorrectable
    case 700:  // cudaErrorIllegalAddress
    case 702:  // cudaErrorLaunchTimeout (Windows TDR)
    case 714:  // cudaErrorHardwareStackError
    case 715:  // cudaErrorIllegalInstruction
    case 716:  // cudaErrorMisalignedAddress
    case 717:  // cudaErrorInvalidAddressSpace
    case 718:  // cudaErrorInvalidPc
    case 719:  // cudaErrorLaunchFailure
    case 999:  // cudaErrorUnknown
    case kSehFault: return true;
    default: return false;
  }
}

const char* mode_name(Mode m) { return m == Mode::Cpu ? "cpu" : "auto"; }

// ---------------------------------------------------------------------------------------
// DLL loading

namespace {

// Calls into the DLL go through here: an access violation inside it becomes a failed call.
// (No objects with destructors may live in a function that uses __try.)
template <class F>
int seh_call(F& f) {
  __try {
    return f();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return kSehFault;
  }
}

class DllApi final : public GpuApi {
 public:
  explicit DllApi(const hv_cuda_api* t) : t_(t) {}
  std::string build() const override { return t_->build ? t_->build : ""; }
  int probe(hv_cuda_probe& out) override {
    auto f = [&] { return t_->probe(&out); };
    return seh_call(f);
  }
  int select_device(int index) override {
    auto f = [&] { return t_->select_device(index); };
    return seh_call(f);
  }
  int reset() override {
    auto f = [&] { return t_->reset(); };
    return seh_call(f);
  }
  std::string last_error() override {
    const char* s = nullptr;
    auto f = [&] {
      s = t_->last_error();
      return 0;
    };
    if (seh_call(f) != 0 || !s) return "The GPU component failed unexpectedly.";
    return s;
  }
  int perceptual_tiles(const TileBatch& b, uint64_t* out) override {
    auto f = [&] { return t_->perceptual_tiles(b.t8, b.t98, b.t32, b.t64, b.n, out); };
    return seh_call(f);
  }
  int upload_set(const uint64_t* hashes, size_t n, int words) override {
    auto f = [&] { return t_->upload_set(hashes, n, words); };
    return seh_call(f);
  }
  int pairs_block(size_t rb, size_t re, int maxd, hv_cuda_pair* out, size_t cap, size_t* count) override {
    auto f = [&] { return t_->pairs_block(rb, re, maxd, out, cap, count); };
    return seh_call(f);
  }
  int release_set() override {
    auto f = [&] { return t_->release_set(); };
    return seh_call(f);
  }

 private:
  const hv_cuda_api* t_;
};

std::filesystem::path module_dir() {
  wchar_t buf[32768];
  const DWORD n = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

}  // namespace

Loaded load_cuda_dll(const std::filesystem::path& dir_in) {
  Loaded L;
#if !HV_CUDA_BUILT
  (void)dir_in;
  L.reason = "GPU acceleration is not included in this build.";
  return L;
#else
  L.included = true;
  const auto dir = dir_in.empty() ? module_dir() : dir_in;
  const auto dll = dir / L"hashvault_cuda.dll";
  std::error_code ec;
  if (!std::filesystem::exists(dll, ec)) {
    L.reason = "GPU component missing (hashvault_cuda.dll). Reinstall HashVault to enable GPU acceleration.";
    return L;
  }
  // Only the DLL's own folder and System32 are searched for its dependencies (no PATH, no
  // current directory), so a planted DLL elsewhere cannot be loaded.
  HMODULE h = ::LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!h) {
    const DWORD e = ::GetLastError();
    L.reason = e == ERROR_MOD_NOT_FOUND
                   ? "GPU component incomplete: the CUDA runtime (cudart64_13.dll) is missing. Reinstall HashVault to enable GPU acceleration."
                   : "The GPU component could not be loaded (Windows error " + std::to_string(e) + ").";
    return L;
  }
  // Never unloaded: the CUDA runtime does not support being unloaded while the process runs.
  auto get = reinterpret_cast<hv_cuda_get_api_fn>(reinterpret_cast<void*>(::GetProcAddress(h, "hv_cuda_get_api")));
  const hv_cuda_api* t = get ? get(HV_CUDA_ABI_VERSION) : nullptr;
  if (!t) {
    L.reason = "The GPU component (hashvault_cuda.dll) belongs to a different HashVault version. Reinstall HashVault.";
    return L;
  }
  L.api = std::make_unique<DllApi>(t);
  return L;
#endif
}

bool nvidia_adapter_present() {
  DISPLAY_DEVICEW dd{};
  dd.cb = sizeof dd;
  for (DWORD i = 0; ::EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
    std::wstring s(dd.DeviceString);
    std::transform(s.begin(), s.end(), s.begin(), ::towupper);
    if (s.find(L"NVIDIA") != std::wstring::npos) return true;
    dd = DISPLAY_DEVICEW{};
    dd.cb = sizeof dd;
  }
  return false;
}

std::string probe_reason(const hv_cuda_probe& p, bool adapter) {
  if (p.driver_version == 0) return adapter ? "NVIDIA driver not installed." : "No NVIDIA GPU found.";
  if (p.driver_version < 13000 || p.status == 35 /* cudaErrorInsufficientDriver */)
    return "NVIDIA driver too old: update the NVIDIA driver to version 580 or newer.";
  if (p.status == 100 /* cudaErrorNoDevice */ || p.device_count == 0) return "No NVIDIA GPU found.";
  if (p.status != 0) return "The NVIDIA driver reported an error (CUDA error " + std::to_string(p.status) + ").";
  for (int d = 0; d < p.device_count; ++d)
    if (!p.devices[d].usable && p.devices[d].reason[0]) return p.devices[d].reason;
  return "No usable NVIDIA GPU found.";
}

// ---------------------------------------------------------------------------------------
// Router

namespace {

std::unique_ptr<Router>& global_slot() {
  static std::unique_ptr<Router> r;
  return r;
}
std::mutex g_global_m;

// Deterministic tiles for parity tests: noise, flats, gradients, extremes and sparse dots.
struct TileSet {
  std::vector<uint8_t> t8, t98, t32, t64;
  size_t n = 0;
  TileBatch batch() const { return {t8.data(), t98.data(), t32.data(), t64.data(), n}; }
};

TileSet make_tiles(size_t n, uint64_t seed) {
  TileSet s;
  s.n = n;
  s.t8.resize(n * 64);
  s.t98.resize(n * 72);
  s.t32.resize(n * 1024);
  s.t64.resize(n * 4096);
  uint64_t x = seed | 1;
  auto rnd = [&] {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
  };
  auto fill = [&](uint8_t* p, int w, int h, size_t i) {
    const int kind = static_cast<int>(i % 6);
    const uint8_t base = static_cast<uint8_t>(rnd());
    for (int r = 0; r < h; ++r)
      for (int c = 0; c < w; ++c) {
        uint8_t v;
        switch (kind) {
          case 0: v = static_cast<uint8_t>(rnd()); break;                                   // noise
          case 1: v = base; break;                                                          // flat (median ties)
          case 2: v = static_cast<uint8_t>((c * 255) / (w - 1)); break;                     // horizontal gradient
          case 3: v = ((r + c) & 1) ? 255 : 0; break;                                       // checkerboard extremes
          case 4: v = static_cast<uint8_t>((r * 7 + c * 13 + base) & 0xFF); break;          // diagonal bands
          default: v = (rnd() % 97 == 0) ? 255 : static_cast<uint8_t>(base / 4); break;     // sparse dots
        }
        p[r * w + c] = v;
      }
  };
  for (size_t i = 0; i < n; ++i) {
    fill(s.t8.data() + i * 64, 8, 8, i);
    fill(s.t98.data() + i * 72, 9, 8, i);
    fill(s.t32.data() + i * 1024, 32, 32, i);
    fill(s.t64.data() + i * 4096, 64, 64, i);
  }
  return s;
}

// Random 64-bit (words = 1) or 256-bit (words = 4) hashes with planted near-duplicates.
std::vector<uint64_t> make_hash_set(size_t n, int words, int flip_max, uint64_t seed) {
  std::vector<uint64_t> v(n * words);
  uint64_t x = seed | 1;
  auto rnd = [&] {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
  };
  for (size_t i = 0; i < n; ++i) {
    if (i > 0 && rnd() % 4 == 0) {  // near copy of an earlier hash
      const size_t src = rnd() % i;
      for (int w = 0; w < words; ++w) v[i * words + w] = v[src * words + w];
      const int flips = static_cast<int>(rnd() % (flip_max + 1));
      for (int f = 0; f < flips; ++f) {
        const int bit = static_cast<int>(rnd() % (64 * words));
        v[i * words + bit / 64] ^= uint64_t{1} << (bit % 64);
      }
    } else {
      for (int w = 0; w < words; ++w) v[i * words + w] = rnd();
    }
  }
  return v;
}

double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string version_string(int v) {
  if (v <= 0) return "none";
  return std::to_string(v / 1000) + "." + std::to_string((v % 1000) / 10);
}

}  // namespace

Router::Router(std::unique_ptr<GpuApi> api, bool included, std::string reason, Mode mode)
    : api_(std::move(api)), included_(included), unavailable_(std::move(reason)), mode_(mode) {
  std::lock_guard lk(m_);
  activate_locked();
}

Router::~Router() = default;

Router& Router::global() {
  std::lock_guard lk(g_global_m);
  auto& r = global_slot();
  if (!r) {
    auto L = load_cuda_dll();
    r = std::make_unique<Router>(std::move(L.api), L.included, L.reason, Mode::Auto);
  }
  return *r;
}

void Router::set_global(std::unique_ptr<Router> r) {
  std::lock_guard lk(g_global_m);
  global_slot() = std::move(r);
}

void Router::activate_locked() {
  device_ = -1;
  if (!api_) {
    reason_ = unavailable_;
    return;
  }
  if (!probed_) {
    const int rc = api_->probe(probe_);
    probed_ = true;
    if (rc != 0) {
      std::memset(&probe_, 0, sizeof probe_);
      probe_.status = rc;
      reason_ = "The GPU check failed: " + api_->last_error();
      log::warn("compute.probe_failed", {{"code", rc}, {"error", reason_}});
      return;
    }
    log::info("compute.probe", {{"driver", version_string(probe_.driver_version)},
                                {"runtime", version_string(probe_.runtime_version)},
                                {"status", probe_.status},
                                {"devices", probe_.device_count}});
  }
  if (disabled_for_session_) return;  // reason_ already says why
  if (mode_ == Mode::Cpu) {
    reason_ = "GPU disabled in Settings.";
    return;
  }
  std::string why;
  // Best usable device: highest SM count x clock, then VRAM; GPUs without a display watchdog first.
  int best = -1;
  auto score = [&](const hv_cuda_device& d) {
    return std::make_tuple(d.display_timeout ? 0 : 1, static_cast<uint64_t>(d.sm_count) * static_cast<uint64_t>(d.clock_khz),
                           d.vram_bytes);
  };
  if (probe_.status == 0)
    for (int d = 0; d < probe_.device_count; ++d)
      if (probe_.devices[d].usable && (best < 0 || score(probe_.devices[d]) > score(probe_.devices[best]))) best = d;
  if (best < 0) {
    reason_ = probe_reason(probe_, nvidia_adapter_present());
    return;
  }
  if (const int rc = api_->select_device(best); rc != 0) {
    reason_ = "The GPU could not be initialised: " + api_->last_error();
    return;
  }
  if (!parity_smoke_locked(why)) {
    reason_ = why;
    return;
  }
  device_ = best;
  reason_.clear();
  log::info("compute.gpu_active", {{"device", probe_.devices[best].name}});
}

bool Router::parity_smoke_locked(std::string& why) {
  const TileSet s = make_tiles(8, 0x5EED);
  std::vector<uint64_t> cpu(8 * 4), gpu(8 * 4);
  perceptual_tiles_cpu(s.batch(), cpu.data());
  if (const int rc = api_->perceptual_tiles(s.batch(), gpu.data()); rc != 0) {
    why = "The GPU failed its startup check: " + api_->last_error();
    return false;
  }
  if (cpu != gpu) {
    why = "The GPU's results differ from the CPU's in the startup check, so the GPU is not used.";
    log::error("compute.parity_mismatch", {});
    return false;
  }
  return true;
}

json Router::status() const {
  std::lock_guard lk(m_);
  json devices = json::array();
  for (int d = 0; d < probe_.device_count; ++d) {
    const auto& x = probe_.devices[d];
    devices.push_back({{"index", x.index},
                       {"name", x.name},
                       {"computeCapability", std::to_string(x.cc_major) + "." + std::to_string(x.cc_minor)},
                       {"memoryBytes", x.vram_bytes},
                       {"multiprocessors", x.sm_count},
                       {"clockMHz", x.clock_khz / 1000},
                       {"integrated", x.integrated != 0},
                       {"display", x.display_timeout != 0},
                       {"usable", x.usable != 0},
                       {"reason", x.reason},
                       {"active", d == device_}});
  }
  json s = {{"included", included_},
            {"loaded", api_ != nullptr},
            {"mode", mode_name(mode_)},
            {"active", device_ >= 0},
            {"device", device_ >= 0 ? std::string(probe_.devices[device_].name) : std::string("CPU")},
            {"reason", device_ >= 0 ? std::string() : reason_},
            {"driverVersion", version_string(probe_.driver_version)},
            {"runtimeVersion", version_string(probe_.runtime_version)},
            {"build", api_ ? api_->build() : std::string()},
            {"devices", devices},
            {"thresholds", {{"pairsMinComparisons", thr_.pairs_min_comparisons}, {"pairsGpuSpeedup", thr_.pairs_gpu_speedup},
                            {"tilesMinBatch", thr_.tiles_min_batch}}},
            {"counters", {{"gpuOperations", cnt_.gpu_ops}, {"cpuFallbacks", cnt_.fallbacks}, {"lastFallback", cnt_.last_fallback}}}};
  return s;
}

bool Router::gpu_active() const {
  std::lock_guard lk(m_);
  return device_ >= 0;
}

std::string Router::device_label() const {
  std::lock_guard lk(m_);
  return device_ >= 0 ? std::string(probe_.devices[device_].name) : std::string("CPU");
}

void Router::set_mode(Mode m) {
  std::lock_guard g(gpu_m_);
  std::lock_guard lk(m_);
  if (m == mode_) return;
  mode_ = m;
  activate_locked();
}

Mode Router::mode() const {
  std::lock_guard lk(m_);
  return mode_;
}

bool Router::select_device(int index, std::string* reason) {
  std::lock_guard g(gpu_m_);
  std::lock_guard lk(m_);
  auto fail = [&](std::string r) {
    if (reason) *reason = std::move(r);
    return false;
  };
  if (!api_) return fail(unavailable_);
  if (disabled_for_session_) return fail(reason_);
  if (mode_ == Mode::Cpu) return fail("GPU disabled in Settings.");
  if (index < 0) {
    activate_locked();
    return device_ >= 0 ? true : fail(reason_);
  }
  if (index >= probe_.device_count) return fail("There is no GPU number " + std::to_string(index) + ".");
  if (!probe_.devices[index].usable) return fail(probe_.devices[index].reason);
  if (api_->select_device(index) != 0) return fail("The GPU could not be initialised: " + api_->last_error());
  std::string why;
  if (!parity_smoke_locked(why)) {
    device_ = -1;
    reason_ = why;
    return fail(why);
  }
  device_ = index;
  reason_.clear();
  return true;
}

Router::Thresholds Router::thresholds() const {
  std::lock_guard lk(m_);
  return thr_;
}

void Router::set_thresholds(const Thresholds& t) {
  std::lock_guard lk(m_);
  thr_ = t;
}

Router::Counters Router::counters() const {
  std::lock_guard lk(m_);
  return cnt_;
}

bool Router::would_use_gpu_for_pairs(size_t n, double cpu_work) const {
  std::lock_guard lk(m_);
  if (device_ < 0 || n < 2) return false;
  const double gpu_work = static_cast<double>(n) * static_cast<double>(n - 1) / 2.0;
  if (gpu_work < thr_.pairs_min_comparisons) return false;
  if (!(thr_.pairs_gpu_speedup > 0)) return false;
  return gpu_work / thr_.pairs_gpu_speedup < cpu_work;
}

bool Router::would_use_gpu_for_tiles(size_t n) const {
  std::lock_guard lk(m_);
  return device_ >= 0 && thr_.tiles_min_batch > 0 && n >= thr_.tiles_min_batch;
}

void Router::record_fallback_locked(int code, const std::string& what) {
  ++cnt_.fallbacks;
  cnt_.last_fallback = what;
  log::warn("compute.fallback", {{"code", code}, {"error", what}});
  if (!is_sticky(code)) return;
  // The CUDA context is unusable: reset once, otherwise disable the GPU for this session.
  const int dev = device_;
  device_ = -1;
  if (!reset_tried_ && dev >= 0) {
    reset_tried_ = true;
    std::string why;
    if (api_->reset() == 0 && api_->select_device(dev) == 0 && parity_smoke_locked(why)) {
      device_ = dev;
      log::warn("compute.gpu_reset_recovered", {});
      return;
    }
  }
  disabled_for_session_ = true;
  reason_ = "GPU disabled after a driver error during this session (" + what + ").";
  log::error("compute.gpu_disabled", {{"reason", reason_}});
}

void Router::perceptual_tiles(const TileBatch& b, uint64_t* out) {
  if (!would_use_gpu_for_tiles(b.n)) {
    perceptual_tiles_cpu(b, out);
    return;
  }
  std::lock_guard g(gpu_m_);
  size_t done = 0, chunk = b.n;
  while (done < b.n) {
    {
      std::lock_guard lk(m_);
      if (device_ < 0) break;
    }
    const size_t c = std::min(chunk, b.n - done);
    const TileBatch part{b.t8 + done * 64, b.t98 + done * 72, b.t32 + done * 1024, b.t64 + done * 4096, c};
    const int rc = api_->perceptual_tiles(part, out + done * 4);
    if (rc == 0) {
      done += c;
      std::lock_guard lk(m_);
      ++cnt_.gpu_ops;
      continue;
    }
    if (is_out_of_memory(rc) && c > 16) {  // halve the batch and retry on the GPU
      chunk = c / 2;
      continue;
    }
    std::lock_guard lk(m_);
    record_fallback_locked(rc, api_->last_error());
    break;
  }
  if (done < b.n) {
    const TileBatch rest{b.t8 + done * 64, b.t98 + done * 72, b.t32 + done * 1024, b.t64 + done * 4096, b.n - done};
    perceptual_tiles_cpu(rest, out + done * 4);
  }
}

bool Router::run_pairs_gpu(const HammingIndex& idx, int max_dist, const std::function<void(size_t, size_t, int)>& fn,
                           JobControl* ctl, size_t& done_rows) {
  const size_t n = idx.size();
  done_rows = 0;
  int rc = api_->upload_set(idx.hash(0), n, idx.words());
  if (rc != 0) {
    std::lock_guard lk(m_);
    record_fallback_locked(rc, api_->last_error());
    api_->release_set();
    return false;
  }
  struct Release {
    GpuApi* a;
    ~Release() { a->release_set(); }
  } release{api_.get()};
  constexpr size_t kCapacity = size_t{1} << 22;
  std::vector<hv_cuda_pair> buf(kCapacity);
  // About 2^28 comparisons per launch keeps each kernel far below the Windows TDR limit.
  size_t rows = std::clamp<size_t>((size_t{1} << 28) / n, 1, 65535);
  while (done_rows < n) {
    if (ctl) ctl->checkpoint();
    const size_t end = std::min(n, done_rows + rows);
    size_t count = 0;
    rc = api_->pairs_block(done_rows, end, max_dist, buf.data(), buf.size(), &count);
    if (rc == HV_CUDA_E_OVERFLOW && rows > 1) {
      rows = std::max<size_t>(1, rows / 2);
      continue;
    }
    if (rc != 0) {
      std::lock_guard lk(m_);
      record_fallback_locked(rc, api_->last_error());
      return false;
    }
    for (size_t p = 0; p < count; ++p) fn(buf[p].i, buf[p].j, buf[p].distance);
    done_rows = end;
    std::lock_guard lk(m_);
    ++cnt_.gpu_ops;
  }
  return true;
}

bool Router::pairs(const HammingIndex& idx, int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl) {
  const size_t n = idx.size();
  if (max_dist < 0 || n < 2) return false;
  if (!would_use_gpu_for_pairs(n, idx.cpu_pair_work(max_dist))) {
    idx.pairs_cpu(max_dist, fn, ctl);
    return false;
  }
  size_t done_rows = 0;
  bool ok;
  {
    std::lock_guard g(gpu_m_);
    ok = run_pairs_gpu(idx, max_dist, fn, ctl, done_rows);
  }
  if (!ok) idx.pairs_cpu(max_dist, fn, ctl, done_rows);  // the rows already reported are not repeated
  return ok;
}

// ---------------------------------------------------------------------------------------
// Self-test

json Router::selftest(const std::function<void(const std::string&)>& progress) {
  auto step = [&](const std::string& s) {
    if (progress) progress(s);
  };
  json checks = json::array(), timings = json::array();
  bool all_ok = true;
  auto check = [&](const std::string& name, bool ok, const std::string& detail) {
    checks.push_back({{"name", name}, {"passed", ok}, {"detail", detail}});
    if (!ok) all_ok = false;
  };

  step("Checking the GPU");
  json st = status();
  const bool active = st["active"].get<bool>();
  json report = {{"status", st}};
  if (!active) {
    report["checks"] = checks;
    report["timings"] = timings;
    report["passed"] = true;
    report["gpuTested"] = false;
    report["summary"] = "No GPU test was run: " + st["reason"].get<std::string>();
    return report;
  }

  // 1. Perceptual hash parity.
  step("Comparing perceptual hashes (GPU and CPU)");
  {
    const TileSet s = make_tiles(4096, 0xC0FFEE);
    std::vector<uint64_t> cpu(s.n * 4), gpu(s.n * 4);
    perceptual_tiles_cpu(s.batch(), cpu.data());
    int rc;
    {
      std::lock_guard g(gpu_m_);
      rc = api_->perceptual_tiles(s.batch(), gpu.data());
    }
    size_t diff = 0;
    for (size_t i = 0; i < s.n; ++i)
      if (!std::equal(cpu.begin() + i * 4, cpu.begin() + i * 4 + 4, gpu.begin() + i * 4)) ++diff;
    check("Perceptual hashes of 4,096 test images (aHash, dHash, pHash, wHash)", rc == 0 && diff == 0,
          rc != 0 ? "GPU error: " + api_->last_error()
                  : (diff == 0 ? "All 16,384 hashes are identical." : std::to_string(diff) + " images differ."));
  }

  // 2. Hamming pair parity (64-bit and 256-bit).
  auto pair_parity = [&](size_t n, int words, int maxd, const char* label) {
    HammingIndex idx(words, make_hash_set(n, words, maxd + 4, 0xABCDEF + n));
    std::vector<std::tuple<size_t, size_t, int>> a, b;
    std::mutex mu;
    idx.pairs_cpu(maxd, [&](size_t i, size_t j, int d) {
      std::lock_guard lk(mu);
      a.emplace_back(i, j, d);
    });
    size_t done = 0;
    bool ok;
    {
      std::lock_guard g(gpu_m_);
      ok = run_pairs_gpu(idx, maxd, [&](size_t i, size_t j, int d) { b.emplace_back(i, j, d); }, nullptr, done);
    }
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    check(label, ok && a == b,
          !ok ? "GPU error: " + api_->last_error()
              : (a == b ? std::to_string(a.size()) + " pairs, identical on GPU and CPU."
                        : "CPU found " + std::to_string(a.size()) + " pairs, GPU " + std::to_string(b.size()) + "."));
  };
  step("Comparing similarity search (GPU and CPU)");
  pair_parity(20000, 1, 10, "Similarity pairs, 20,000 64-bit hashes within 10 bits");
  pair_parity(4000, 4, 31, "Similarity pairs, 4,000 PDQ (256-bit) hashes within 31 bits");

  // 3. Recovery after a device reset.
  step("Resetting the GPU");
  {
    std::lock_guard g(gpu_m_);
    std::lock_guard lk(m_);
    std::string why;
    const bool ok = api_->reset() == 0 && api_->select_device(device_) == 0 && parity_smoke_locked(why);
    check("GPU reset and recovery", ok, ok ? "The GPU recovered and passed the startup check again." : (why.empty() ? api_->last_error() : why));
  }

  // 4. Timings and calibration (only meaningful when the GPU is correct).
  Thresholds cal = thresholds();
  if (all_ok) {
    step("Measuring speed");
    for (size_t n : {256u, 4096u, 32768u}) {
      const TileSet s = make_tiles(n, 0x1234 + n);
      std::vector<uint64_t> out(n * 4);
      auto t0 = std::chrono::steady_clock::now();
      perceptual_tiles_cpu(s.batch(), out.data());
      const double cpu_ms = ms_since(t0);
      t0 = std::chrono::steady_clock::now();
      int rc;
      {
        std::lock_guard g(gpu_m_);
        rc = api_->perceptual_tiles(s.batch(), out.data());
      }
      const double gpu_ms = ms_since(t0);
      timings.push_back({{"operation", "perceptual"}, {"size", n}, {"cpuMs", cpu_ms}, {"gpuMs", rc == 0 ? json(gpu_ms) : json(nullptr)}});
    }
    double cpu_rate = 0, gpu_rate = 0;  // comparisons per ms (linear scan)
    double crossover = std::numeric_limits<double>::infinity();
    // Brute-force rates at a tight radius (few results, so the scan itself is measured).
    for (size_t n : {5000u, 20000u, 60000u}) {
      HammingIndex idx(1, make_hash_set(n, 1, 6, 0x77 + n));
      const double comps = static_cast<double>(n) * static_cast<double>(n - 1) / 2.0;
      std::atomic<size_t> found{0};
      auto t0 = std::chrono::steady_clock::now();
      idx.pairs_linear(8, [&](size_t, size_t, int) { ++found; }, nullptr, 0);
      const double cpu_ms = ms_since(t0);
      size_t done = 0;
      t0 = std::chrono::steady_clock::now();
      bool ok;
      {
        std::lock_guard g(gpu_m_);
        ok = run_pairs_gpu(idx, 8, [&](size_t, size_t, int) {}, nullptr, done);
      }
      const double gpu_ms = ms_since(t0);
      timings.push_back({{"operation", "pairs"}, {"size", n}, {"comparisons", comps}, {"cpuMs", cpu_ms},
                         {"gpuMs", ok ? json(gpu_ms) : json(nullptr)}});
      if (ok && gpu_ms < cpu_ms && comps < crossover) crossover = comps;
      cpu_rate = comps / std::max(cpu_ms, 1e-3);
      if (ok) gpu_rate = comps / std::max(gpu_ms, 1e-3);
    }
    if (gpu_rate > 0) cal.pairs_gpu_speedup = gpu_rate / cpu_rate;
    cal.pairs_min_comparisons = std::isfinite(crossover) ? crossover : 1e18;
    // Perceptual batches: smallest measured size where the GPU (with transfers) was faster.
    size_t tiles_min = 0;
    for (const auto& t : timings)
      if (t["operation"] == "perceptual" && !t["gpuMs"].is_null() && t["gpuMs"].get<double>() < t["cpuMs"].get<double>()) {
        tiles_min = t["size"].get<size_t>();
        break;
      }
    cal.tiles_min_batch = tiles_min ? tiles_min : std::numeric_limits<size_t>::max();
    set_thresholds(cal);
  }

  report["checks"] = checks;
  report["timings"] = timings;
  report["calibration"] = {{"device", st["device"]},
                           {"pairsMinComparisons", cal.pairs_min_comparisons},
                           {"pairsGpuSpeedup", cal.pairs_gpu_speedup},
                           {"tilesMinBatch", cal.tiles_min_batch == std::numeric_limits<size_t>::max() ? json(nullptr) : json(cal.tiles_min_batch)}};
  report["status"] = status();
  report["passed"] = all_ok;
  report["gpuTested"] = true;
  report["summary"] = all_ok ? "All GPU checks passed. GPU and CPU results are identical."
                             : "Some GPU checks failed. HashVault keeps the GPU's work only when it matches the CPU; send this report to support.";
  if (!all_ok) {
    std::lock_guard lk(m_);
    device_ = -1;
    disabled_for_session_ = true;
    reason_ = "GPU disabled: it failed the self-test.";
  }
  return report;
}

}  // namespace hv::compute
