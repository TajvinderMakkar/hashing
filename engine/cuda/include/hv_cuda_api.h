#pragma once
/* HashVault CUDA backend: the C ABI between hashvault_core (loader) and hashvault_cuda.dll.
 *
 * Only C types cross this boundary, so the DLL and the engine never share CRT or STL state
 * (ARCHITECTURE.md §7.1, §8.2). The engine never links this DLL: it loads it with
 * LoadLibraryExW and asks for the function table through hv_cuda_get_api().
 *
 * Every function returns 0 on success or a CUDA runtime error code (cudaError_t value), or one
 * of the HV_CUDA_E_* codes below. After a failure, last_error() describes it in plain text.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HV_CUDA_ABI_VERSION 1u
#define HV_CUDA_MAX_DEVICES 8

/* Codes beyond the CUDA runtime's range. */
#define HV_CUDA_E_NOT_SELECTED 100001 /* no device selected */
#define HV_CUDA_E_OVERFLOW 100002     /* the result buffer is too small; call again with a smaller block */
#define HV_CUDA_E_ARGUMENT 100003     /* invalid argument */

typedef struct hv_cuda_device {
  char name[256];
  int index;
  int cc_major, cc_minor;
  uint64_t vram_bytes;
  int sm_count;
  int clock_khz;
  int integrated;      /* shares memory with the CPU */
  int display_timeout; /* kernelExecTimeoutEnabled: drives a display, Windows TDR watchdog applies */
  int usable;          /* the fat binary has code for this compute capability */
  char reason[256];    /* why it is not usable, when usable == 0 */
} hv_cuda_device;

typedef struct hv_cuda_probe {
  int driver_version;  /* cudaDriverGetVersion: 13020 = 13.2; 0 = no driver */
  int runtime_version; /* cudaRuntimeGetVersion */
  int status;          /* cudaGetDeviceCount result */
  int device_count;
  hv_cuda_device devices[HV_CUDA_MAX_DEVICES];
} hv_cuda_probe;

/* One pair within the distance limit, i < j. */
typedef struct hv_cuda_pair {
  uint32_t i, j;
  int32_t distance;
} hv_cuda_pair;

typedef struct hv_cuda_api {
  uint32_t abi_version;
  const char* build; /* "CUDA 13.5, sm_75 sm_80 ..." */

  int (*probe)(hv_cuda_probe* out);
  int (*select_device)(int index);
  /* Releases all device memory and resets the device (after a sticky error). */
  int (*reset)(void);
  /* Plain-text description of the last failure on the calling thread. */
  const char* (*last_error)(void);

  /* Perceptual hashes of n images from their pre-computed tiles (hv_kernels_math.h):
   * t8 n*64, t98 n*72, t32 n*1024, t64 n*4096 bytes. out: n*4 values, ahash dhash phash whash. */
  int (*perceptual_tiles)(const uint8_t* t8, const uint8_t* t98, const uint8_t* t32, const uint8_t* t64, size_t n,
                          uint64_t* out);

  /* All pairs (i, j), i in [row_begin, row_end), i < j < n, with Hamming distance <= max_dist.
   * hashes: n*words values (words = 1 or 4), uploaded once with upload_set. Writes at most
   * capacity pairs to out and the number found to *count; HV_CUDA_E_OVERFLOW when more were found. */
  int (*upload_set)(const uint64_t* hashes, size_t n, int words);
  int (*pairs_block)(size_t row_begin, size_t row_end, int max_dist, hv_cuda_pair* out, size_t capacity,
                     size_t* count);
  int (*release_set)(void);
} hv_cuda_api;

typedef const hv_cuda_api* (*hv_cuda_get_api_fn)(uint32_t abi_version);

#ifdef __cplusplus
}
#endif
