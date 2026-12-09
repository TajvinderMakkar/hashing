#pragma once
// Internal helpers of the image module (not part of the public API).
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "hashvault/image.h"

namespace hv::detail {

// ---- TIFF structure (EXIF blocks and TIFF files) ----
struct TiffView {
  std::span<const uint8_t> d;
  bool le = true;
  bool big = false;      // BigTIFF
  uint64_t first_ifd = 0;
  uint16_t u16(size_t off) const;
  uint32_t u32(size_t off) const;
  uint64_t u64(size_t off) const;
};

struct IfdEntry {
  uint16_t tag = 0, type = 0;
  uint64_t count = 0;
  size_t entry_off = 0;
  size_t value_off = 0, value_len = 0;  // validated to lie inside the data
};

std::optional<TiffView> open_tiff(std::span<const uint8_t> d);
bool read_ifd(const TiffView& t, uint64_t off, std::vector<IfdEntry>& out, uint64_t* next);
uint64_t entry_uint(const TiffView& t, const IfdEntry& e);
std::string entry_ascii(const TiffView& t, const IfdEntry& e);
std::span<const uint8_t> strip_exif_header(std::span<const uint8_t> d);
std::vector<MetadataBlock> tiff_metadata_blocks(std::span<const uint8_t> file);

// ---- decoders (image_decode.cpp) ----
void decode_jpeg(std::span<const uint8_t> f, DecodedImage& out);
void decode_png(std::span<const uint8_t> f, DecodedImage& out);
void decode_gif(std::span<const uint8_t> f, DecodedImage& out);
void decode_webp(std::span<const uint8_t> f, DecodedImage& out);
void decode_tiff(std::span<const uint8_t> f, DecodedImage& out);
void decode_bmp(std::span<const uint8_t> f, DecodedImage& out);
void decode_heif(std::span<const uint8_t> f, DecodedImage& out);

// Throws Error(Unsupported) if w x h is zero or larger than kMaxImagePixels.
void check_dimensions(uint64_t w, uint64_t h, const char* format);

// ---- SIMD kernels (image_simd_avx2.cpp); same results as the scalar versions ----
bool cpu_has_avx2();
void luma_rgb8_avx2(const uint8_t* rgb, uint8_t* y, size_t n);
void add_row_u8_avx2(const uint8_t* row, uint32_t* acc, size_t n);

}  // namespace hv::detail
