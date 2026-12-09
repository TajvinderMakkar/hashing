// hashvault_cuda.dll: CUDA kernels and device management behind the C ABI in hv_cuda_api.h.
//
// The perceptual kernels call the same __host__ __device__ functions as the CPU backend
// (hashvault/hv_kernels_math.h), so GPU and CPU hashes are bit-identical by construction; the
// self-test checks it on real hardware. The DLL imports only cudart64_13.dll, which loads the
// NVIDIA driver (nvcuda.dll) lazily: on a machine without a driver every call fails cleanly.
#include <cuda_runtime.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "hashvault/hv_kernels_math.h"
#include "hv_cuda_api.h"

#ifndef HV_CUDA_ARCH_LIST
#define HV_CUDA_ARCH_LIST "unknown"
#endif

namespace {

namespace k = hv::kernels;

thread_local char g_error[512] = "";
int g_device = -1;

struct DeviceSet {
  uint64_t* hashes = nullptr;
  size_t n = 0;
  int words = 0;
  hv_cuda_pair* pairs = nullptr;
  size_t capacity = 0;
  unsigned long long* counter = nullptr;
} g_set;

int fail(int code, const char* what) {
  if (code > 0 && code < 100000)
    std::snprintf(g_error, sizeof g_error, "%s: %s (%s, code %d)", what, cudaGetErrorString(static_cast<cudaError_t>(code)),
                  cudaGetErrorName(static_cast<cudaError_t>(code)), code);
  else
    std::snprintf(g_error, sizeof g_error, "%s", what);
  return code;
}

#define HV_CHECK(expr, what)                                \
  do {                                                      \
    const cudaError_t e_ = (expr);                          \
    if (e_ != cudaSuccess) return fail(static_cast<int>(e_), what); \
  } while (0)

// ---------------------------------------------------------------------------------------
// Kernels

__global__ void probe_kernel(int* out) {
  if (out) *out = 1;
}

// One image per thread: the shared header functions run unchanged.
__global__ void perceptual_kernel(const uint8_t* t8, const uint8_t* t98, const uint8_t* t32, const uint8_t* t64,
                                  size_t n, uint64_t* out) {
  const size_t i = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (i >= n) return;
  out[i * 4 + 0] = k::ahash_8x8(t8 + i * 64);
  out[i * 4 + 1] = k::dhash_9x8(t98 + i * 72);
  out[i * 4 + 2] = k::phash_32x32(t32 + i * 1024);
  out[i * 4 + 3] = k::whash_64x64(t64 + i * 4096);
}

// x: column j, y: row i (offset by row_begin). Pairs with j > i only.
template <int W>
__global__ void pairs_kernel(const uint64_t* __restrict__ h, size_t n, size_t row_begin, int max_dist,
                             hv_cuda_pair* out, size_t capacity, unsigned long long* counter) {
  const size_t j = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  const size_t i = row_begin + blockIdx.y;
  if (j >= n || j <= i) return;
  int d = 0;
#pragma unroll
  for (int w = 0; w < W; ++w) d += __popcll(h[i * W + w] ^ h[j * W + w]);
  if (d > max_dist) return;
  const unsigned long long slot = atomicAdd(counter, 1ull);
  if (slot < capacity) out[slot] = hv_cuda_pair{static_cast<uint32_t>(i), static_cast<uint32_t>(j), d};
}

// ---------------------------------------------------------------------------------------
// API

int api_probe(hv_cuda_probe* p) {
  if (!p) return fail(HV_CUDA_E_ARGUMENT, "probe: null argument");
  std::memset(p, 0, sizeof *p);
  cudaDriverGetVersion(&p->driver_version);  // 0 when no driver is installed
  // Without a driver the runtime cannot report itself: fall back to the version built against.
  if (cudaRuntimeGetVersion(&p->runtime_version) != cudaSuccess || p->runtime_version == 0) p->runtime_version = CUDART_VERSION;
  int count = 0;
  const cudaError_t e = cudaGetDeviceCount(&count);
  p->status = static_cast<int>(e);
  if (e != cudaSuccess) {
    fail(static_cast<int>(e), "cudaGetDeviceCount");
    cudaGetLastError();  // clear
    return 0;            // probing succeeded; the status says why there is no device
  }
  p->device_count = count < HV_CUDA_MAX_DEVICES ? count : HV_CUDA_MAX_DEVICES;
  for (int d = 0; d < p->device_count; ++d) {
    hv_cuda_device& o = p->devices[d];
    o.index = d;
    cudaDeviceProp prop{};
    if (cudaGetDeviceProperties(&prop, d) != cudaSuccess) {
      std::snprintf(o.reason, sizeof o.reason, "Could not read the GPU's properties.");
      cudaGetLastError();
      continue;
    }
    std::snprintf(o.name, sizeof o.name, "%s", prop.name);
    o.cc_major = prop.major;
    o.cc_minor = prop.minor;
    o.vram_bytes = prop.totalGlobalMem;
    o.sm_count = prop.multiProcessorCount;
    int clock = 0;
    cudaDeviceGetAttribute(&clock, cudaDevAttrClockRate, d);
    o.clock_khz = clock;
    o.integrated = prop.integrated;
    int timeout = 0;
    cudaDeviceGetAttribute(&timeout, cudaDevAttrKernelExecTimeout, d);
    o.display_timeout = timeout;
    // Does the fat binary contain code this GPU can run?
    cudaFuncAttributes attr{};
    if (cudaSetDevice(d) == cudaSuccess && cudaFuncGetAttributes(&attr, probe_kernel) == cudaSuccess) {
      o.usable = 1;
    } else {
      std::snprintf(o.reason, sizeof o.reason,
                    "GPU not supported (compute capability %d.%d); HashVault's GPU acceleration needs 7.5 or newer.",
                    prop.major, prop.minor);
      cudaGetLastError();
    }
  }
  if (g_device >= 0) cudaSetDevice(g_device);
  return 0;
}

int api_select(int index) {
  HV_CHECK(cudaSetDevice(index), "cudaSetDevice");
  int* flag = nullptr;
  HV_CHECK(cudaMalloc(&flag, sizeof(int)), "cudaMalloc");
  probe_kernel<<<1, 1>>>(flag);
  cudaError_t e = cudaGetLastError();
  if (e == cudaSuccess) e = cudaDeviceSynchronize();
  int host = 0;
  if (e == cudaSuccess) e = cudaMemcpy(&host, flag, sizeof host, cudaMemcpyDeviceToHost);
  cudaFree(flag);
  if (e != cudaSuccess) return fail(static_cast<int>(e), "probe kernel");
  if (host != 1) return fail(HV_CUDA_E_ARGUMENT, "probe kernel returned a wrong value");
  g_device = index;
  return 0;
}

void free_set() {
  if (g_set.hashes) cudaFree(g_set.hashes);
  if (g_set.pairs) cudaFree(g_set.pairs);
  if (g_set.counter) cudaFree(g_set.counter);
  g_set = DeviceSet{};
}

int api_reset() {
  free_set();
  if (g_device < 0) return 0;
  HV_CHECK(cudaDeviceReset(), "cudaDeviceReset");
  return 0;
}

const char* api_last_error() { return g_error; }

// RAII for temporary device buffers.
struct DevBuf {
  void* p = nullptr;
  ~DevBuf() {
    if (p) cudaFree(p);
  }
};

int api_perceptual(const uint8_t* t8, const uint8_t* t98, const uint8_t* t32, const uint8_t* t64, size_t n,
                   uint64_t* out) {
  if (g_device < 0) return fail(HV_CUDA_E_NOT_SELECTED, "No GPU is selected.");
  if (n == 0) return 0;
  if (!t8 || !t98 || !t32 || !t64 || !out) return fail(HV_CUDA_E_ARGUMENT, "perceptual_tiles: null argument");
  constexpr size_t per = 64 + 72 + 1024 + 4096;
  DevBuf in, res;
  HV_CHECK(cudaMalloc(&in.p, n * per), "cudaMalloc (tiles)");
  HV_CHECK(cudaMalloc(&res.p, n * 4 * sizeof(uint64_t)), "cudaMalloc (hashes)");
  uint8_t* d = static_cast<uint8_t*>(in.p);
  uint8_t *d8 = d, *d98 = d + n * 64, *d32 = d98 + n * 72, *d64 = d32 + n * 1024;
  HV_CHECK(cudaMemcpy(d8, t8, n * 64, cudaMemcpyHostToDevice), "upload tiles");
  HV_CHECK(cudaMemcpy(d98, t98, n * 72, cudaMemcpyHostToDevice), "upload tiles");
  HV_CHECK(cudaMemcpy(d32, t32, n * 1024, cudaMemcpyHostToDevice), "upload tiles");
  HV_CHECK(cudaMemcpy(d64, t64, n * 4096, cudaMemcpyHostToDevice), "upload tiles");
  const unsigned threads = 64;
  const unsigned blocks = static_cast<unsigned>((n + threads - 1) / threads);
  perceptual_kernel<<<blocks, threads>>>(d8, d98, d32, d64, n, static_cast<uint64_t*>(res.p));
  HV_CHECK(cudaGetLastError(), "perceptual kernel launch");
  HV_CHECK(cudaDeviceSynchronize(), "perceptual kernel");
  HV_CHECK(cudaMemcpy(out, res.p, n * 4 * sizeof(uint64_t), cudaMemcpyDeviceToHost), "download hashes");
  return 0;
}

int api_upload_set(const uint64_t* hashes, size_t n, int words) {
  if (g_device < 0) return fail(HV_CUDA_E_NOT_SELECTED, "No GPU is selected.");
  if ((words != 1 && words != 4) || (n && !hashes) || n > 0xFFFFFFFFull)
    return fail(HV_CUDA_E_ARGUMENT, "upload_set: invalid argument");
  free_set();
  g_set.n = n;
  g_set.words = words;
  g_set.capacity = size_t{1} << 22;  // 4M pairs (48 MiB) per block
  if (n) {
    HV_CHECK(cudaMalloc(reinterpret_cast<void**>(&g_set.hashes), n * words * sizeof(uint64_t)), "cudaMalloc (hash set)");
    HV_CHECK(cudaMemcpy(g_set.hashes, hashes, n * words * sizeof(uint64_t), cudaMemcpyHostToDevice), "upload hash set");
  }
  HV_CHECK(cudaMalloc(reinterpret_cast<void**>(&g_set.pairs), g_set.capacity * sizeof(hv_cuda_pair)), "cudaMalloc (pairs)");
  HV_CHECK(cudaMalloc(reinterpret_cast<void**>(&g_set.counter), sizeof(unsigned long long)), "cudaMalloc (counter)");
  return 0;
}

int api_pairs_block(size_t row_begin, size_t row_end, int max_dist, hv_cuda_pair* out, size_t capacity, size_t* count) {
  if (g_device < 0) return fail(HV_CUDA_E_NOT_SELECTED, "No GPU is selected.");
  if (!g_set.pairs || !count || row_end < row_begin || row_end > g_set.n || (capacity && !out))
    return fail(HV_CUDA_E_ARGUMENT, "pairs_block: invalid argument");
  *count = 0;
  if (row_end == row_begin || g_set.n < 2) return 0;
  if (row_end - row_begin > 65535) return fail(HV_CUDA_E_ARGUMENT, "pairs_block: at most 65535 rows per block");
  const size_t cap = capacity < g_set.capacity ? capacity : g_set.capacity;
  HV_CHECK(cudaMemset(g_set.counter, 0, sizeof(unsigned long long)), "cudaMemset");
  const unsigned threads = 256;
  const dim3 grid(static_cast<unsigned>((g_set.n + threads - 1) / threads), static_cast<unsigned>(row_end - row_begin));
  if (g_set.words == 1)
    pairs_kernel<1><<<grid, threads>>>(g_set.hashes, g_set.n, row_begin, max_dist, g_set.pairs, cap, g_set.counter);
  else
    pairs_kernel<4><<<grid, threads>>>(g_set.hashes, g_set.n, row_begin, max_dist, g_set.pairs, cap, g_set.counter);
  HV_CHECK(cudaGetLastError(), "pairs kernel launch");
  HV_CHECK(cudaDeviceSynchronize(), "pairs kernel");
  unsigned long long found = 0;
  HV_CHECK(cudaMemcpy(&found, g_set.counter, sizeof found, cudaMemcpyDeviceToHost), "download count");
  *count = static_cast<size_t>(found);
  if (found > cap) return fail(HV_CUDA_E_OVERFLOW, "More pairs than the result buffer holds.");
  if (found)
    HV_CHECK(cudaMemcpy(out, g_set.pairs, static_cast<size_t>(found) * sizeof(hv_cuda_pair), cudaMemcpyDeviceToHost),
             "download pairs");
  return 0;
}

int api_release_set() {
  free_set();
  return 0;
}

const std::string& build_string() {
  static const std::string s = "CUDA " + std::to_string(__CUDACC_VER_MAJOR__) + "." + std::to_string(__CUDACC_VER_MINOR__) +
                               ", architectures " + HV_CUDA_ARCH_LIST;
  return s;
}

}  // namespace

extern "C" __declspec(dllexport) const hv_cuda_api* hv_cuda_get_api(uint32_t abi_version) {
  if (abi_version != HV_CUDA_ABI_VERSION) return nullptr;
  static const hv_cuda_api api = {HV_CUDA_ABI_VERSION, build_string().c_str(), api_probe, api_select, api_reset,
                                  api_last_error, api_perceptual, api_upload_set, api_pairs_block, api_release_set};
  return &api;
}
