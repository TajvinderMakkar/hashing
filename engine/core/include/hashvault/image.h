#pragma once
// Image decoding and image hashes (ARCHITECTURE.md §2, §8.5; docs/IMAGE_HASHING.md).
//
//   pixel hash     SHA-256 over a canonical pixel buffer: the first frame, EXIF/TIFF
//                  orientation applied, palette and gray expanded to RGB, alpha kept only
//                  when some pixel is not fully opaque, 8 or 16 bits per sample. Two files
//                  with the same picture hash the same regardless of format or metadata
//                  (lossless formats only: re-encoding a JPEG changes its pixels).
//   metadata hash  SHA-256 over the raw metadata blocks (EXIF, XMP, ICC, IPTC, text and
//                  comment chunks) in file order. Null when the file has no metadata.
//   perceptual     aHash, dHash, pHash, wHash (64-bit, integer-only, hv_kernels_math.h) and
//                  PDQ (256-bit, Meta's reference implementation).
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "hashvault/job_control.h"

namespace hv {

enum class ImageFormat { Unknown, Jpeg, Png, WebP, Bmp, Tiff, Gif, Heif, Avif };
const char* image_format_name(ImageFormat f);  // "JPEG", "PNG", ...

// Format from the first bytes of a file (magic numbers, not the extension).
ImageFormat sniff_image_format(std::span<const uint8_t> head);
// Cheap check used to pick image files out of a folder (by extension).
bool is_image_extension(const std::filesystem::path& p);

struct MetadataBlock {
  std::string kind;            // "EXIF", "XMP", "ICC", "IPTC", "Comment", "Text:<keyword>", "Tag:<id>"...
  std::vector<uint8_t> bytes;  // raw block content as stored in the file
};

struct ExifSummary {
  int orientation = 1;         // 1..8
  std::string make, model, software, date_time_original, date_time;
};

struct DecodedImage {
  ImageFormat format = ImageFormat::Unknown;
  uint32_t width = 0, height = 0;   // after orientation
  uint8_t channels = 3;             // 3 = RGB, 4 = RGBA (canonical form)
  uint8_t bit_depth = 8;            // 8 or 16 (16-bit samples are little-endian uint16)
  std::vector<uint8_t> pixels;      // row-major, interleaved, no padding
  int orientation = 1;              // EXIF / TIFF orientation that was applied, 1 = none
                                    // (HEIF/AVIF rotation and mirroring live in the container and
                                    // are always applied by libheif; EXIF orientation is ignored there)
  uint32_t frames = 1;              // >1 for animations / multi-page files (only the first is used)
  std::vector<MetadataBlock> metadata;
  std::optional<ExifSummary> exif;
  std::vector<std::string> notes;   // plain-language notes (e.g. "CMYK converted to RGB")
  size_t row_bytes() const { return static_cast<size_t>(width) * channels * (bit_depth / 8); }
};

constexpr uint64_t kMaxImagePixels = 250'000'000;      // 250 megapixels
constexpr uint64_t kMaxImageFileBytes = 1ull << 30;    // 1 GiB

// Decodes the first frame. Throws Error(Corrupt / Unsupported) with a plain-language message.
DecodedImage decode_image(std::span<const uint8_t> file);
// Reads the file (up to kMaxImageFileBytes) and decodes it.
DecodedImage decode_image_file(const std::filesystem::path& p, JobControl* ctl);

// EXIF (TIFF-structured) parsing; returns nullopt when the block is not valid EXIF.
std::optional<ExifSummary> parse_exif(std::span<const uint8_t> tiff_or_exif);
// Applies an EXIF orientation (1..8) in place.
void apply_orientation(DecodedImage& img, int orientation);
// Drops an alpha channel that is fully opaque (canonical form).
void canonicalize_alpha(DecodedImage& img);

using Hash256 = std::array<uint8_t, 32>;

struct PerceptualHashes {
  uint64_t ahash = 0, dhash = 0, phash = 0, whash = 0;
  Hash256 pdq{};
  int pdq_quality = 0;   // 0..100; PDQ authors suggest ignoring hashes with quality < 50
};

struct ImageHashes {
  Hash256 pixel_sha256{};
  std::optional<Hash256> metadata_sha256;
  PerceptualHashes perceptual;
};

Hash256 pixel_hash(const DecodedImage& img);
std::optional<Hash256> metadata_hash(const DecodedImage& img);

// 8-bit luma plane (alpha composited over white, 16-bit reduced to 8-bit).
struct LumaPlane {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y;
};
LumaPlane luma_plane(const DecodedImage& img);
// Area-average downscale of a luma plane to w x h (integer, see hv_kernels_math.h).
std::vector<uint8_t> area_tile(const LumaPlane& l, uint32_t w, uint32_t h);
PerceptualHashes perceptual_hashes(const DecodedImage& img);
PerceptualHashes perceptual_hashes(const LumaPlane& l, const DecodedImage& img);

ImageHashes image_hashes(const DecodedImage& img);

// SIMD selection for the luma and tile kernels. Both paths produce identical output.
enum class SimdLevel { Scalar, Avx2 };
SimdLevel active_simd_level();
void force_simd_level(SimdLevel l);  // tests and benchmarks; clamps to what the CPU supports
LumaPlane luma_plane_with(const DecodedImage& img, SimdLevel l);
std::vector<uint8_t> area_tile_with(const LumaPlane& l, uint32_t w, uint32_t h, SimdLevel s);

// Thumbnail: longest side <= max_side (never upscaled), WebP (lossy, quality 80) bytes.
std::vector<uint8_t> make_thumbnail_webp(const DecodedImage& img, uint32_t max_side);

std::string hex64(uint64_t v);                                // 16 lowercase hex digits
std::optional<uint64_t> parse_hex64(std::string_view s);
inline int hamming64(uint64_t a, uint64_t b);
int hamming256(const Hash256& a, const Hash256& b);

}  // namespace hv

#include <bit>
inline int hv::hamming64(uint64_t a, uint64_t b) { return std::popcount(a ^ b); }
