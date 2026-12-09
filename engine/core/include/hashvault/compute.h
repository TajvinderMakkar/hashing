#pragma once
// Compute routing: CPU, or the optional CUDA backend in hashvault_cuda.dll (ARCHITECTURE.md §8).
//
// The engine never links CUDA. At startup the router loads hashvault_cuda.dll from the engine's
// own folder (LoadLibraryExW, no PATH search), checks the ABI, probes the driver and devices,
// selects the best usable GPU and runs a CPU/GPU parity smoke test before enabling it. Every
// GPU operation that fails is redone on the CPU; errors that corrupt the CUDA context disable
// the GPU for the rest of the session after one reset attempt. Results never depend on which
// device computed them.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "hashvault/job_control.h"
#include "hv_cuda_api.h"

namespace hv {

class HammingIndex;

namespace compute {

using json = nlohmann::json;

// Tiles of n images, laid out as hv_cuda_api.h's perceptual_tiles expects.
struct TileBatch {
  const uint8_t* t8 = nullptr;   // n * 64
  const uint8_t* t98 = nullptr;  // n * 72
  const uint8_t* t32 = nullptr;  // n * 1024
  const uint8_t* t64 = nullptr;  // n * 4096
  size_t n = 0;
};

// CPU reference: out[i*4 + 0..3] = aHash, dHash, pHash, wHash of image i.
void perceptual_tiles_cpu(const TileBatch& b, uint64_t* out);

// A C++ view of the DLL's function table. Tests substitute a fault-injecting implementation.
class GpuApi {
 public:
  virtual ~GpuApi() = default;
  virtual std::string build() const = 0;
  virtual int probe(hv_cuda_probe& out) = 0;
  virtual int select_device(int index) = 0;
  virtual int reset() = 0;
  virtual std::string last_error() = 0;
  virtual int perceptual_tiles(const TileBatch& b, uint64_t* out) = 0;
  virtual int upload_set(const uint64_t* hashes, size_t n, int words) = 0;
  virtual int pairs_block(size_t row_begin, size_t row_end, int max_dist, hv_cuda_pair* out, size_t capacity,
                          size_t* count) = 0;
  virtual int release_set() = 0;
};

// Result codes beyond CUDA's.
inline constexpr int kSehFault = 100100;  // an access violation inside the DLL was caught
bool is_out_of_memory(int code);
bool is_sticky(int code);  // the CUDA context is unusable after this error

enum class Mode { Auto, Cpu };
const char* mode_name(Mode m);

struct Loaded {
  std::unique_ptr<GpuApi> api;  // null when unavailable
  bool included = false;        // this build has GPU support
  std::string reason;           // why api is null
};
// Loads hashvault_cuda.dll from `dir` (the engine's folder by default).
Loaded load_cuda_dll(const std::filesystem::path& dir = {});

class Router {
 public:
  // api may be null (with `reason` saying why: not in this build, DLL missing, ...).
  Router(std::unique_ptr<GpuApi> api, bool included, std::string reason, Mode mode = Mode::Auto);
  ~Router();
  Router(const Router&) = delete;
  Router& operator=(const Router&) = delete;

  // The process-wide router used by the engine (loads the DLL on first use).
  static Router& global();
  // Replaces the global router (tests).
  static void set_global(std::unique_ptr<Router> r);

  json status() const;
  bool gpu_active() const;
  std::string device_label() const;  // "NVIDIA GeForce RTX 4070" or "CPU"
  void set_mode(Mode m);
  Mode mode() const;
  // Selects device `index` (or the best usable one, index < 0). Returns false with a reason.
  bool select_device(int index, std::string* reason = nullptr);

  // ---- operations (always succeed: the CPU redoes anything the GPU could not) ----
  void perceptual_tiles(const TileBatch& b, uint64_t* out);
  // Calls fn(i, j, d) for every pair i < j of `idx` within max_dist. Returns true when the GPU
  // did the work. fn may be called from several threads.
  bool pairs(const HammingIndex& idx, int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl);

  // Routing thresholds (initial values from ARCHITECTURE.md §8.4; replaced by self-test
  // calibration for the active device when one is stored).
  struct Thresholds {
    // GPU brute force (n(n-1)/2 comparisons) only above this size...
    double pairs_min_comparisons = 2e8;
    // ...and only when n(n-1)/2 / speedup is less than the CPU's estimated work
    // (HammingIndex::cpu_pair_work). speedup = GPU comparisons per second / CPU linear-scan
    // comparisons per second; the self-test measures it.
    double pairs_gpu_speedup = 20.0;
    size_t tiles_min_batch = 256;  // perceptual batches smaller than this stay on the CPU
  };
  Thresholds thresholds() const;
  void set_thresholds(const Thresholds& t);
  // Decides without running anything (exposed for tests and the UI).
  bool would_use_gpu_for_pairs(size_t n, double cpu_work) const;
  bool would_use_gpu_for_tiles(size_t n) const;

  // Parity, timing and calibration on the active device; also reports why no GPU is used.
  // progress(text) is called between steps.
  json selftest(const std::function<void(const std::string&)>& progress = {});

  // Counters for job summaries: operations run on the GPU, and batches redone on the CPU.
  struct Counters {
    uint64_t gpu_ops = 0;
    uint64_t fallbacks = 0;
    std::string last_fallback;
  };
  Counters counters() const;

 private:
  void activate_locked();
  void record_fallback_locked(int code, const std::string& what);
  bool run_pairs_gpu(const HammingIndex& idx, int max_dist, const std::function<void(size_t, size_t, int)>& fn,
                     JobControl* ctl, size_t& done_rows);
  bool parity_smoke_locked(std::string& why);

  std::mutex gpu_m_;    // serialises GPU work (the DLL holds one device context)
  mutable std::mutex m_;  // state below; taken after gpu_m_ when both are needed
  std::unique_ptr<GpuApi> api_;
  bool included_ = false;
  std::string unavailable_;  // reason when no API
  Mode mode_ = Mode::Auto;
  hv_cuda_probe probe_{};
  bool probed_ = false;
  int device_ = -1;          // active device, -1 = CPU
  std::string reason_;       // why the CPU is used
  bool disabled_for_session_ = false;
  bool reset_tried_ = false;
  Thresholds thr_;
  Counters cnt_;
};

// Plain-language reason for a probe result with no usable device.
std::string probe_reason(const hv_cuda_probe& p, bool nvidia_adapter_present);
// True when Windows lists an NVIDIA display adapter (any driver state).
bool nvidia_adapter_present();

}  // namespace compute
}  // namespace hv
