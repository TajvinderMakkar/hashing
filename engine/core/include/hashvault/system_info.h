#pragma once
#include <cstdint>
#include <string>

namespace hv {

struct CpuInfo {
  std::string brand;      // e.g. "13th Gen Intel(R) Core(TM) i5-1335U"
  unsigned logical_threads = 1;
  bool sse42 = false;
  bool avx2 = false;
  bool avx512f = false;
  bool sha_ni = false;    // SHA extensions (used by OpenSSL for SHA-1/SHA-256)
};

const CpuInfo& cpu_info();
std::string simd_level_name();                 // "AVX-512", "AVX2", "SSE4.2" or "scalar"
std::string cpu_device_label();                // "CPU · AVX2 · 12 threads"
std::string windows_version();                 // "Windows 11 Home Single Language 25H2 (build 26200)"

// CPU time used by this process as a percentage of total machine capacity since the
// previous call (0..100).
double process_cpu_percent();

}  // namespace hv
