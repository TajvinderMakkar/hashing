#pragma once
// HashVault perceptual-hash math (ARCHITECTURE.md §8.5).
//
// Every function here is integer-only and self-contained so that the CPU backend (MSVC)
// and the CUDA kernels (nvcc, Phase 5) compile *the same source* and produce bit-identical
// hashes. Do not use floating point, library calls or global state in this header.
//
// Specification (also in docs/IMAGE_HASHING.md):
//   luma      Y = (77 R + 150 G + 29 B + 128) >> 8                       (BT.601 weights, 8-bit)
//   16-bit    v8 = (v16 * 255 + 32767) / 65535
//   alpha     composited over white: c' = (c a + 255 (255 - a) + 127) / 255
//   tiles     area average over integer source spans: cell i of n covers source rows
//             [i*H/n, (i+1)*H/n) (at least one row), value = (sum + count/2) / count
//   aHash     8x8 tile, bit = 64 p > sum(p)                               (mean threshold)
//   dHash     9 wide x 8 high tile, bit = p[r][c+1] > p[r][c]
//   pHash     32x32 tile -> 2-D DCT-II with a Q14 cosine table (int32 rows, int64 columns),
//             keep the 8x8 lowest frequencies, bit = 2 d > (m31 + m32)     (median threshold)
//   wHash     64x64 tile -> 3 levels of the integer Haar (S-transform) approximation band,
//             each level ll = (((a + b) >> 1) + ((c + d) >> 1)) >> 1 with a,b the upper and
//             c,d the lower pixel pair; 8x8 band, median threshold as pHash
//   bit order bit i (row-major, i = 0..63) is stored at 1 << (63 - i): the hex form reads
//             left to right, top to bottom.
#include <cstdint>

#if defined(__CUDACC__)
#define HV_HD __host__ __device__ __forceinline__
#else
#define HV_HD inline
#endif

namespace hv::kernels {

// round(16384 * cos(pi * (2n + 1) * k / 64)), k = 0..7, n = 0..31 (DCT-II basis, Q14).
#define HV_DCT32_Q14_INIT \
{ \
    {16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, \
     16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384}, \
    {16364, 16207, 15893, 15426, 14811, 14053, 13160, 12140, 11003, 9760, 8423, 7005, 5520, 3981, 2404, 804, \
     -804, -2404, -3981, -5520, -7005, -8423, -9760, -11003, -12140, -13160, -14053, -14811, -15426, -15893, -16207, -16364}, \
    {16305, 15679, 14449, 12665, 10394, 7723, 4756, 1606, -1606, -4756, -7723, -10394, -12665, -14449, -15679, -16305, \
     -16305, -15679, -14449, -12665, -10394, -7723, -4756, -1606, 1606, 4756, 7723, 10394, 12665, 14449, 15679, 16305}, \
    {16207, 14811, 12140, 8423, 3981, -804, -5520, -9760, -13160, -15426, -16364, -15893, -14053, -11003, -7005, -2404, \
     2404, 7005, 11003, 14053, 15893, 16364, 15426, 13160, 9760, 5520, 804, -3981, -8423, -12140, -14811, -16207}, \
    {16069, 13623, 9102, 3196, -3196, -9102, -13623, -16069, -16069, -13623, -9102, -3196, 3196, 9102, 13623, 16069, \
     16069, 13623, 9102, 3196, -3196, -9102, -13623, -16069, -16069, -13623, -9102, -3196, 3196, 9102, 13623, 16069}, \
    {15893, 12140, 5520, -2404, -9760, -14811, -16364, -14053, -8423, -804, 7005, 13160, 16207, 15426, 11003, 3981, \
     -3981, -11003, -15426, -16207, -13160, -7005, 804, 8423, 14053, 16364, 14811, 9760, 2404, -5520, -12140, -15893}, \
    {15679, 10394, 1606, -7723, -14449, -16305, -12665, -4756, 4756, 12665, 16305, 14449, 7723, -1606, -10394, -15679, \
     -15679, -10394, -1606, 7723, 14449, 16305, 12665, 4756, -4756, -12665, -16305, -14449, -7723, 1606, 10394, 15679}, \
    {15426, 8423, -2404, -12140, -16364, -13160, -3981, 7005, 14811, 15893, 9760, -804, -11003, -16207, -14053, -5520, \
     5520, 14053, 16207, 11003, 804, -9760, -15893, -14811, -7005, 3981, 13160, 16364, 12140, 2404, -8423, -15426}, \
}

// One table text, two copies: device code reads the __constant__ copy, host code the constexpr one.
inline constexpr int32_t kDct32Q14[8][32] = HV_DCT32_Q14_INIT;
#if defined(__CUDACC__)
__constant__ const int32_t kDct32Q14Dev[8][32] = HV_DCT32_Q14_INIT;
#endif

HV_HD int32_t dct_q14(int k, int n) {
#if defined(__CUDA_ARCH__)
  return kDct32Q14Dev[k][n];
#else
  return kDct32Q14[k][n];
#endif
}

HV_HD uint32_t luma(uint32_t r, uint32_t g, uint32_t b) { return (77u * r + 150u * g + 29u * b + 128u) >> 8; }

HV_HD uint32_t u16_to_u8(uint32_t v) { return (v * 255u + 32767u) / 65535u; }

HV_HD uint32_t over_white(uint32_t c, uint32_t a) { return (c * a + 255u * (255u - a) + 127u) / 255u; }

// Source span [lo, hi) of output cell i when n cells cover `src` source pixels.
HV_HD void area_span(uint32_t i, uint32_t n, uint32_t src, uint32_t& lo, uint32_t& hi) {
  lo = static_cast<uint32_t>((static_cast<uint64_t>(i) * src) / n);
  hi = static_cast<uint32_t>((static_cast<uint64_t>(i + 1) * src) / n);
  if (hi <= lo) hi = lo + 1;  // upscaling: each cell takes its nearest source row/column
  if (hi > src) {
    hi = src;
    lo = src - 1;
  }
}

HV_HD uint8_t rounded_mean(uint64_t sum, uint64_t count) { return static_cast<uint8_t>((sum + count / 2) / count); }

HV_HD uint64_t bit_at(int i) { return uint64_t{1} << (63 - i); }

HV_HD int popcount64(uint64_t x) {
#if defined(__CUDA_ARCH__)
  return __popcll(x);
#else
  x = x - ((x >> 1) & 0x5555555555555555ull);
  x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
  x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0Full;
  return static_cast<int>((x * 0x0101010101010101ull) >> 56);
#endif
}

// Bits set where 2 v > (31st + 32nd smallest of v) — "greater than the median" in exact integers.
HV_HD uint64_t median_bits64(const int64_t v[64]) {
  int64_t s[64];
  for (int i = 0; i < 64; ++i) {
    int64_t x = v[i];
    int j = i;
    while (j > 0 && s[j - 1] > x) {
      s[j] = s[j - 1];
      --j;
    }
    s[j] = x;
  }
  const int64_t med2 = s[31] + s[32];
  uint64_t h = 0;
  for (int i = 0; i < 64; ++i)
    if (2 * v[i] > med2) h |= bit_at(i);
  return h;
}

HV_HD uint64_t ahash_8x8(const uint8_t t[64]) {
  uint32_t sum = 0;
  for (int i = 0; i < 64; ++i) sum += t[i];
  uint64_t h = 0;
  for (int i = 0; i < 64; ++i)
    if (64u * t[i] > sum) h |= bit_at(i);
  return h;
}

// t: 8 rows of 9 pixels.
HV_HD uint64_t dhash_9x8(const uint8_t t[72]) {
  uint64_t h = 0;
  for (int r = 0; r < 8; ++r)
    for (int c = 0; c < 8; ++c)
      if (t[r * 9 + c + 1] > t[r * 9 + c]) h |= bit_at(r * 8 + c);
  return h;
}

HV_HD uint64_t phash_32x32(const uint8_t t[1024]) {
  // Row pass: rows[j][k] = sum_n C[k][n] * t[j][n]   (|value| < 2^28, fits int32)
  int32_t rows[32][8];
  for (int j = 0; j < 32; ++j)
    for (int k = 0; k < 8; ++k) {
      int32_t acc = 0;
      for (int n = 0; n < 32; ++n) acc += dct_q14(k, n) * static_cast<int32_t>(t[j * 32 + n]);
      rows[j][k] = acc;
    }
  // Column pass: d[u][v] = sum_j C[u][j] * rows[j][v]   (64-bit accumulation)
  int64_t d[64];
  for (int u = 0; u < 8; ++u)
    for (int v = 0; v < 8; ++v) {
      int64_t acc = 0;
      for (int j = 0; j < 32; ++j) acc += static_cast<int64_t>(dct_q14(u, j)) * rows[j][v];
      d[u * 8 + v] = acc;
    }
  return median_bits64(d);
}

HV_HD int32_t haar_ll(int32_t p, int32_t q, int32_t s, int32_t u) { return (((p + q) >> 1) + ((s + u) >> 1)) >> 1; }

// Three Haar levels reduce each 8x8 block of the 64x64 tile to one approximation value, so the
// band is computed block by block (small enough for one GPU thread's registers/local memory).
HV_HD uint64_t whash_64x64(const uint8_t t[4096]) {
  int64_t v[64];
  for (int br = 0; br < 8; ++br)
    for (int bc = 0; bc < 8; ++bc) {
      int32_t l1[16];
      for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
          const uint8_t* p = t + (br * 8 + 2 * r) * 64 + bc * 8 + 2 * c;
          l1[r * 4 + c] = haar_ll(p[0], p[1], p[64], p[65]);
        }
      int32_t l2[4];
      for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 2; ++c) {
          const int32_t* p = l1 + (2 * r) * 4 + 2 * c;
          l2[r * 2 + c] = haar_ll(p[0], p[1], p[4], p[5]);
        }
      v[br * 8 + bc] = haar_ll(l2[0], l2[1], l2[2], l2[3]);
    }
  return median_bits64(v);
}

}  // namespace hv::kernels
