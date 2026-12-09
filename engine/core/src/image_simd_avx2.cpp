// AVX2 versions of the luma and row-accumulation kernels. This file is compiled with
// /arch:AVX2 and is only called after cpu_has_avx2() returned true. Results are identical
// to the scalar code (integer arithmetic, same formulas as hv_kernels_math.h).
#include <immintrin.h>

#include <cstring>

#include "hashvault/hv_kernels_math.h"
#include "image_internal.h"

namespace hv::detail {

// Y = (77 R + 150 G + 29 B + 128) >> 8, eight pixels per iteration.
void luma_rgb8_avx2(const uint8_t* rgb, uint8_t* y, size_t n) {
  // Per 128-bit lane: 4 pixels (12 bytes). RG pairs and B as 16-bit values, then multiply-add.
  const __m256i rg_shuf = _mm256_setr_epi8(0, -1, 1, -1, 3, -1, 4, -1, 6, -1, 7, -1, 9, -1, 10, -1,  //
                                           0, -1, 1, -1, 3, -1, 4, -1, 6, -1, 7, -1, 9, -1, 10, -1);
  const __m256i b_shuf = _mm256_setr_epi8(2, -1, -1, -1, 5, -1, -1, -1, 8, -1, -1, -1, 11, -1, -1, -1,  //
                                          2, -1, -1, -1, 5, -1, -1, -1, 8, -1, -1, -1, 11, -1, -1, -1);
  const __m256i w_rg = _mm256_set1_epi32((150 << 16) | 77);
  const __m256i w_b = _mm256_set1_epi32(29);
  const __m256i round = _mm256_set1_epi32(128);
  size_t i = 0;
  // The second lane loads 16 bytes starting at pixel i+4, i.e. up to byte 3i+27: keep it in bounds.
  for (; i + 10 <= n; i += 8) {
    const __m128i lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgb + i * 3));
    const __m128i hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgb + i * 3 + 12));
    const __m256i px = _mm256_set_m128i(hi, lo);
    const __m256i rg = _mm256_shuffle_epi8(px, rg_shuf);
    const __m256i b = _mm256_shuffle_epi8(px, b_shuf);
    __m256i sum = _mm256_add_epi32(_mm256_madd_epi16(rg, w_rg), _mm256_madd_epi16(b, w_b));
    sum = _mm256_srli_epi32(_mm256_add_epi32(sum, round), 8);
    const __m256i p16 = _mm256_packus_epi32(sum, sum);
    const __m256i p8 = _mm256_packus_epi16(p16, p16);
    const int a = _mm256_cvtsi256_si32(p8);
    const int c = _mm256_extract_epi32(p8, 4);
    std::memcpy(y + i, &a, 4);
    std::memcpy(y + i + 4, &c, 4);
  }
  for (; i < n; ++i) y[i] = static_cast<uint8_t>(kernels::luma(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]));
}

// acc[i] += row[i], 32 columns per iteration.
void add_row_u8_avx2(const uint8_t* row, uint32_t* acc, size_t n) {
  size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    for (int part = 0; part < 4; ++part) {
      const __m128i b = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(row + i + part * 8));
      __m256i* a = reinterpret_cast<__m256i*>(acc + i + part * 8);
      _mm256_storeu_si256(a, _mm256_add_epi32(_mm256_loadu_si256(a), _mm256_cvtepu8_epi32(b)));
    }
  }
  for (; i < n; ++i) acc[i] += row[i];
}

}  // namespace hv::detail
