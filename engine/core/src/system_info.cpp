#include "hashvault/system_info.h"

#include <intrin.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {

const CpuInfo& cpu_info() {
  static const CpuInfo info = [] {
    CpuInfo c;
    c.logical_threads = std::max(1u, std::thread::hardware_concurrency());
    int r[4] = {};
    __cpuid(r, 0);
    const int max_leaf = r[0];
    __cpuid(r, 1);
    c.sse42 = (r[2] >> 20) & 1;
    const bool osxsave = (r[2] >> 27) & 1;
    const bool avx = (r[2] >> 28) & 1;
    // The OS must save YMM/ZMM state for AVX to be usable.
    const unsigned long long xcr0 = osxsave ? _xgetbv(0) : 0;
    const bool ymm_ok = (xcr0 & 0x6) == 0x6;
    const bool zmm_ok = (xcr0 & 0xE6) == 0xE6;
    if (max_leaf >= 7) {
      __cpuidex(r, 7, 0);
      c.avx2 = avx && ymm_ok && ((r[1] >> 5) & 1);
      c.avx512f = zmm_ok && ((r[1] >> 16) & 1);
      c.sha_ni = (r[1] >> 29) & 1;
    }
    char brand[49] = {};
    __cpuid(r, static_cast<int>(0x80000000));
    if (static_cast<unsigned>(r[0]) >= 0x80000004) {
      for (int i = 0; i < 3; ++i) {
        __cpuid(r, static_cast<int>(0x80000002 + i));
        std::memcpy(brand + 16 * i, r, 16);
      }
    }
    std::string b(brand);
    const auto first = b.find_first_not_of(' ');
    c.brand = first == std::string::npos ? "Unknown CPU" : b.substr(first);
    while (!c.brand.empty() && c.brand.back() == ' ') c.brand.pop_back();
    return c;
  }();
  return info;
}

std::string simd_level_name() {
  const auto& c = cpu_info();
  if (c.avx512f) return "AVX-512";
  if (c.avx2) return "AVX2";
  if (c.sse42) return "SSE4.2";
  return "scalar";
}

std::string windows_version() {
  auto reg = [](const wchar_t* name) -> std::wstring {
    wchar_t buf[256];
    DWORD size = sizeof buf;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ, nullptr,
                       buf, &size) != ERROR_SUCCESS)
      return {};
    return buf;
  };
  std::wstring product = reg(L"ProductName");
  const std::wstring display = reg(L"DisplayVersion"), build = reg(L"CurrentBuild");
  // Windows 11 still reports "Windows 10" in ProductName; the build number tells them apart.
  if (!build.empty() && std::stoul(build) >= 22000 && product.rfind(L"Windows 10", 0) == 0) product.replace(8, 2, L"11");
  std::wstring s = product.empty() ? L"Windows" : product;
  if (!display.empty()) s += L" " + display;
  if (!build.empty()) s += L" (build " + build + L")";
  return wide_to_utf8(s);
}

std::string cpu_device_label() {
  return "CPU \xC2\xB7 " + simd_level_name() + " \xC2\xB7 " + std::to_string(cpu_info().logical_threads) + " threads";
}

double process_cpu_percent() {
  static std::mutex m;
  static int64_t last_cpu = 0;
  static auto last_wall = std::chrono::steady_clock::now();
  std::lock_guard lk(m);
  FILETIME create, exit, kernel, user;
  if (!::GetProcessTimes(::GetCurrentProcess(), &create, &exit, &kernel, &user)) return 0;
  const int64_t cpu = filetime_to_int64(kernel) + filetime_to_int64(user);  // 100 ns units
  const auto now = std::chrono::steady_clock::now();
  const double wall_100ns = std::chrono::duration<double, std::ratio<1, 10'000'000>>(now - last_wall).count();
  double pct = 0;
  if (wall_100ns > 0 && last_cpu != 0)
    pct = 100.0 * static_cast<double>(cpu - last_cpu) / (wall_100ns * cpu_info().logical_threads);
  last_cpu = cpu;
  last_wall = now;
  return std::clamp(pct, 0.0, 100.0);
}

}  // namespace hv
