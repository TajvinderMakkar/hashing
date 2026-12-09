// Image format detection, canonical form, pixel / metadata / perceptual hashes, thumbnails.
#include "hashvault/image.h"

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#include <pdq/cpp/common/pdqhashtypes.h>
#include <pdq/cpp/downscaling/downscaling.h>
#include <pdq/cpp/hashing/pdqhashing.h>
#include <webp/encode.h>

#include "hashvault/algorithms.h"
#include "hashvault/error.h"
#include "hashvault/file_reader.h"
#include "hashvault/hv_kernels_math.h"
#include "hashvault/text.h"
#include "image_internal.h"

namespace hv {

namespace k = kernels;

const char* image_format_name(ImageFormat f) {
  switch (f) {
    case ImageFormat::Jpeg: return "JPEG";
    case ImageFormat::Png: return "PNG";
    case ImageFormat::WebP: return "WebP";
    case ImageFormat::Bmp: return "BMP";
    case ImageFormat::Tiff: return "TIFF";
    case ImageFormat::Gif: return "GIF";
    case ImageFormat::Heif: return "HEIF";
    case ImageFormat::Avif: return "AVIF";
    default: return "Unknown";
  }
}

ImageFormat sniff_image_format(std::span<const uint8_t> h) {
  auto at = [&](size_t off, const char* lit, size_t n) { return h.size() >= off + n && std::memcmp(h.data() + off, lit, n) == 0; };
  if (h.size() >= 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF) return ImageFormat::Jpeg;
  if (at(0, "\x89PNG\r\n\x1a\n", 8)) return ImageFormat::Png;
  if (at(0, "GIF87a", 6) || at(0, "GIF89a", 6)) return ImageFormat::Gif;
  if (at(0, "RIFF", 4) && at(8, "WEBP", 4)) return ImageFormat::WebP;
  if (at(0, "II*\0", 4) || at(0, "MM\0*", 4) || at(0, "II+\0", 4) || at(0, "MM\0+", 4)) return ImageFormat::Tiff;
  if (at(0, "BM", 2) && h.size() >= 26) return ImageFormat::Bmp;
  if (at(4, "ftyp", 4) && h.size() >= 12) {
    // Major brand, then compatible brands up to the end of the ftyp box.
    const uint32_t box = (uint32_t{h[0]} << 24) | (uint32_t{h[1]} << 16) | (uint32_t{h[2]} << 8) | h[3];
    const size_t end = std::min<size_t>(h.size(), box);
    bool heif = false, avif = false;
    for (size_t off = 8; off + 4 <= end; off += 4) {
      if (off == 12) continue;  // minor version
      const std::string b(reinterpret_cast<const char*>(h.data() + off), 4);
      if (b == "avif" || b == "avis") avif = true;
      if (b == "heic" || b == "heix" || b == "hevc" || b == "hevx" || b == "heim" || b == "heis" || b == "mif1" ||
          b == "msf1")
        heif = true;
    }
    if (avif) return ImageFormat::Avif;
    if (heif) return ImageFormat::Heif;
  }
  return ImageFormat::Unknown;
}

bool is_image_extension(const std::filesystem::path& p) {
  static const wchar_t* kExt[] = {L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".apng", L".gif", L".webp", L".bmp",
                                  L".dib",  L".tif",  L".tiff", L".heic", L".heif", L".hif", L".avif"};
  std::wstring e = p.extension().wstring();
  for (auto& c : e) c = static_cast<wchar_t>(::towlower(c));
  return std::any_of(std::begin(kExt), std::end(kExt), [&](const wchar_t* x) { return e == x; });
}

// --------------------------------------------------------------------------------------
void apply_orientation(DecodedImage& img, int o) {
  if (o < 2 || o > 8 || img.pixels.empty()) return;
  const uint32_t W = img.width, H = img.height;
  const size_t ps = static_cast<size_t>(img.channels) * (img.bit_depth / 8);
  const bool swap = o >= 5;
  const uint32_t OW = swap ? H : W, OH = swap ? W : H;
  std::vector<uint8_t> out(img.pixels.size());
  for (uint32_t y = 0; y < OH; ++y)
    for (uint32_t x = 0; x < OW; ++x) {
      uint32_t sx = x, sy = y;
      switch (o) {
        case 2: sx = W - 1 - x; break;
        case 3: sx = W - 1 - x; sy = H - 1 - y; break;
        case 4: sy = H - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = H - 1 - x; break;
        case 7: sx = W - 1 - y; sy = H - 1 - x; break;
        case 8: sx = W - 1 - y; sy = x; break;
      }
      std::memcpy(out.data() + (static_cast<size_t>(y) * OW + x) * ps, img.pixels.data() + (static_cast<size_t>(sy) * W + sx) * ps, ps);
    }
  img.pixels.swap(out);
  img.width = OW;
  img.height = OH;
}

void canonicalize_alpha(DecodedImage& img) {
  if (img.channels != 4) return;
  const size_t n = static_cast<size_t>(img.width) * img.height;
  const size_t bps = img.bit_depth / 8, ps = 4 * bps;
  bool opaque = true;
  for (size_t i = 0; i < n && opaque; ++i) {
    const uint8_t* a = img.pixels.data() + i * ps + 3 * bps;
    opaque = bps == 1 ? a[0] == 0xFF : (a[0] == 0xFF && a[1] == 0xFF);
  }
  if (!opaque) return;
  std::vector<uint8_t> rgb(n * 3 * bps);
  for (size_t i = 0; i < n; ++i) std::memcpy(rgb.data() + i * 3 * bps, img.pixels.data() + i * ps, 3 * bps);
  img.pixels.swap(rgb);
  img.channels = 3;
}

DecodedImage decode_image(std::span<const uint8_t> file) {
  DecodedImage img;
  img.format = sniff_image_format(file.subspan(0, std::min<size_t>(file.size(), 4096)));
  switch (img.format) {
    case ImageFormat::Jpeg: detail::decode_jpeg(file, img); break;
    case ImageFormat::Png: detail::decode_png(file, img); break;
    case ImageFormat::Gif: detail::decode_gif(file, img); break;
    case ImageFormat::WebP: detail::decode_webp(file, img); break;
    case ImageFormat::Tiff: detail::decode_tiff(file, img); break;
    case ImageFormat::Bmp: detail::decode_bmp(file, img); break;
    case ImageFormat::Heif:
    case ImageFormat::Avif: detail::decode_heif(file, img); break;
    default: throw Error(ErrorCode::Unsupported, "This file is not an image format HashVault can decode.");
  }
  // EXIF orientation (TIFF applies its own tag; HEIF/AVIF use container transforms).
  if (img.exif && (img.format == ImageFormat::Jpeg || img.format == ImageFormat::Png || img.format == ImageFormat::WebP) &&
      img.exif->orientation != 1) {
    apply_orientation(img, img.exif->orientation);
    img.orientation = img.exif->orientation;
  }
  canonicalize_alpha(img);
  return img;
}

DecodedImage decode_image_file(const std::filesystem::path& p, JobControl* ctl) {
  InputFile f = InputFile::open(p);
  if (f.identity().size > kMaxImageFileBytes)
    throw Error(ErrorCode::Unsupported, "The file is larger than 1 GiB, the limit for decoding an image.");
  std::vector<uint8_t> data;
  data.reserve(static_cast<size_t>(f.identity().size));
  f.read_all(kDefaultChunkSize, ctl, [&](std::span<const uint8_t> c) {
    if (data.size() + c.size() > kMaxImageFileBytes) throw Error(ErrorCode::Unsupported, "The file is larger than 1 GiB, the limit for decoding an image.");
    data.insert(data.end(), c.begin(), c.end());
  });
  return decode_image(data);
}

// --------------------------------------------------------------------------------------
namespace {

void put_u32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
void put_u64(std::vector<uint8_t>& v, uint64_t x) {
  for (int i = 0; i < 8; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
Hash256 to_hash256(const std::vector<uint8_t>& d) {
  Hash256 h{};
  std::copy_n(d.begin(), std::min<size_t>(32, d.size()), h.begin());
  return h;
}

}  // namespace

// Pixel hash = SHA-256("HVPX1" || u32le width || u32le height || u8 channels || u8 bit depth || pixels)
Hash256 pixel_hash(const DecodedImage& img) {
  auto h = make_hasher(Algo::SHA256);
  std::vector<uint8_t> head = {'H', 'V', 'P', 'X', '1'};
  put_u32(head, img.width);
  put_u32(head, img.height);
  head.push_back(img.channels);
  head.push_back(img.bit_depth);
  h->update(head.data(), head.size());
  h->update(img.pixels.data(), img.pixels.size());
  return to_hash256(h->finish());
}

// Metadata hash = SHA-256("HVMD1" || for each block: u32le len(kind) || kind || u64le len || bytes)
std::optional<Hash256> metadata_hash(const DecodedImage& img) {
  if (img.metadata.empty()) return std::nullopt;
  auto h = make_hasher(Algo::SHA256);
  const uint8_t magic[] = {'H', 'V', 'M', 'D', '1'};
  h->update(magic, sizeof magic);
  for (const auto& b : img.metadata) {
    std::vector<uint8_t> head;
    put_u32(head, static_cast<uint32_t>(b.kind.size()));
    head.insert(head.end(), b.kind.begin(), b.kind.end());
    put_u64(head, b.bytes.size());
    h->update(head.data(), head.size());
    h->update(b.bytes.data(), b.bytes.size());
  }
  return to_hash256(h->finish());
}

// --------------------------------------------------------------------------------------
namespace detail {

bool cpu_has_avx2() {
  static const bool has = [] {
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const bool osxsave = (r[2] >> 27) & 1, avx = (r[2] >> 28) & 1;
    if (!osxsave || !avx) return false;
    if ((_xgetbv(0) & 0x6) != 0x6) return false;  // OS saves XMM and YMM state
    __cpuidex(r, 7, 0);
    return ((r[1] >> 5) & 1) != 0;
  }();
  return has;
}

}  // namespace detail

namespace {

std::atomic<int> g_simd{-1};  // -1 = auto

void luma_rgb8_scalar(const uint8_t* rgb, uint8_t* y, size_t n) {
  for (size_t i = 0; i < n; ++i) y[i] = static_cast<uint8_t>(k::luma(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]));
}

void add_row_u8_scalar(const uint8_t* row, uint32_t* acc, size_t n) {
  for (size_t i = 0; i < n; ++i) acc[i] += row[i];
}

// Converts one row of the canonical image to 8-bit RGB (alpha over white, 16-bit reduced).
void row_to_rgb8(const DecodedImage& img, uint32_t y, uint8_t* out) {
  const uint8_t* s = img.pixels.data() + static_cast<size_t>(y) * img.row_bytes();
  const uint32_t w = img.width;
  const bool wide = img.bit_depth == 16;
  auto sample = [&](size_t i) -> uint32_t { return wide ? k::u16_to_u8(uint32_t{s[i * 2]} | (uint32_t{s[i * 2 + 1]} << 8)) : s[i]; };
  for (uint32_t x = 0; x < w; ++x) {
    if (img.channels == 4) {
      const uint32_t a = sample(size_t{x} * 4 + 3);
      for (int c = 0; c < 3; ++c) out[x * 3 + c] = static_cast<uint8_t>(k::over_white(sample(size_t{x} * 4 + c), a));
    } else {
      for (int c = 0; c < 3; ++c) out[x * 3 + c] = static_cast<uint8_t>(sample(size_t{x} * 3 + c));
    }
  }
}

}  // namespace

SimdLevel active_simd_level() {
  const int f = g_simd.load();
  if (f == 0) return SimdLevel::Scalar;
  return detail::cpu_has_avx2() ? SimdLevel::Avx2 : SimdLevel::Scalar;
}

void force_simd_level(SimdLevel l) { g_simd = l == SimdLevel::Scalar ? 0 : 1; }

LumaPlane luma_plane_with(const DecodedImage& img, SimdLevel lvl) {
  const bool avx2 = lvl == SimdLevel::Avx2 && detail::cpu_has_avx2();
  LumaPlane l;
  l.width = img.width;
  l.height = img.height;
  l.y.resize(static_cast<size_t>(img.width) * img.height);
  const bool direct = img.channels == 3 && img.bit_depth == 8;
  std::vector<uint8_t> tmp(direct ? 0 : static_cast<size_t>(img.width) * 3);
  for (uint32_t y = 0; y < img.height; ++y) {
    const uint8_t* rgb;
    if (direct) {
      rgb = img.pixels.data() + static_cast<size_t>(y) * img.row_bytes();
    } else {
      row_to_rgb8(img, y, tmp.data());
      rgb = tmp.data();
    }
    uint8_t* dst = l.y.data() + static_cast<size_t>(y) * img.width;
    if (avx2) detail::luma_rgb8_avx2(rgb, dst, img.width);
    else luma_rgb8_scalar(rgb, dst, img.width);
  }
  return l;
}

LumaPlane luma_plane(const DecodedImage& img) { return luma_plane_with(img, active_simd_level()); }

std::vector<uint8_t> area_tile_with(const LumaPlane& l, uint32_t w, uint32_t h, SimdLevel lvl) {
  const bool avx2 = lvl == SimdLevel::Avx2 && detail::cpu_has_avx2();
  std::vector<uint8_t> out(static_cast<size_t>(w) * h);
  std::vector<uint32_t> acc(l.width);
  std::vector<uint64_t> acc64;
  for (uint32_t i = 0; i < h; ++i) {
    uint32_t lo, hi;
    k::area_span(i, h, l.height, lo, hi);
    const uint64_t rows = hi - lo;
    // 32-bit column sums are exact up to 16,843,009 rows of 255; taller spans use 64 bits.
    const bool wide = rows > 16'000'000;
    if (wide) {
      acc64.assign(l.width, 0);
      for (uint32_t y = lo; y < hi; ++y)
        for (uint32_t x = 0; x < l.width; ++x) acc64[x] += l.y[static_cast<size_t>(y) * l.width + x];
    } else {
      std::fill(acc.begin(), acc.end(), 0u);
      for (uint32_t y = lo; y < hi; ++y) {
        const uint8_t* row = l.y.data() + static_cast<size_t>(y) * l.width;
        if (avx2) detail::add_row_u8_avx2(row, acc.data(), l.width);
        else add_row_u8_scalar(row, acc.data(), l.width);
      }
    }
    for (uint32_t j = 0; j < w; ++j) {
      uint32_t clo, chi;
      k::area_span(j, w, l.width, clo, chi);
      uint64_t sum = 0;
      for (uint32_t x = clo; x < chi; ++x) sum += wide ? acc64[x] : acc[x];
      out[static_cast<size_t>(i) * w + j] = k::rounded_mean(sum, rows * (chi - clo));
    }
  }
  return out;
}

std::vector<uint8_t> area_tile(const LumaPlane& l, uint32_t w, uint32_t h) { return area_tile_with(l, w, h, active_simd_level()); }

// --------------------------------------------------------------------------------------
namespace {

// PDQ as computed by Meta's reference tool: images larger than 512 in either dimension are
// first resized to 512x512 with nearest-neighbour sampling (CImg's default), then hashed.
void pdq_hash(const DecodedImage& img, Hash256& out, int& quality) {
  constexpr uint32_t kDown = 512;
  const bool down = img.width > kDown || img.height > kDown;
  const uint32_t W = down ? kDown : img.width, H = down ? kDown : img.height;
  std::vector<uint8_t> rgb(static_cast<size_t>(W) * H * 3);
  std::vector<uint8_t> row(static_cast<size_t>(img.width) * 3);
  uint32_t cached_row = UINT32_MAX;
  for (uint32_t y = 0; y < H; ++y) {
    const uint32_t sy = down ? static_cast<uint32_t>(static_cast<uint64_t>(y) * img.height / H) : y;
    if (sy != cached_row) {
      row_to_rgb8(img, sy, row.data());
      cached_row = sy;
    }
    for (uint32_t x = 0; x < W; ++x) {
      const uint32_t sx = down ? static_cast<uint32_t>(static_cast<uint64_t>(x) * img.width / W) : x;
      std::memcpy(&rgb[(static_cast<size_t>(y) * W + x) * 3], &row[static_cast<size_t>(sx) * 3], 3);
    }
  }
  const int rows = static_cast<int>(H), cols = static_cast<int>(W);
  std::vector<float> b1(static_cast<size_t>(W) * H), b2(b1.size());
  facebook::pdq::downscaling::fillFloatLumaFromRGB(rgb.data(), rgb.data() + 1, rgb.data() + 2, rows, cols, cols * 3, 3, b1.data());
  static thread_local float b64[64][64], b16x64[16][64], b16[16][16];
  facebook::pdq::hashing::Hash256 h;
  facebook::pdq::hashing::pdqHash256FromFloatLuma(b1.data(), b2.data(), rows, cols, b64, b16x64, b16, h, quality);
  // Same byte order as the reference hex form (word 15 first, big-endian words).
  for (int i = 15, o = 0; i >= 0; --i, o += 2) {
    out[static_cast<size_t>(o)] = static_cast<uint8_t>(h.w[i] >> 8);
    out[static_cast<size_t>(o) + 1] = static_cast<uint8_t>(h.w[i] & 0xFF);
  }
}

}  // namespace

PerceptualHashes perceptual_hashes(const LumaPlane& l, const DecodedImage& img) {
  PerceptualHashes p;
  const auto t8 = area_tile(l, 8, 8);
  const auto t98 = area_tile(l, 9, 8);
  const auto t32 = area_tile(l, 32, 32);
  const auto t64 = area_tile(l, 64, 64);
  p.ahash = k::ahash_8x8(t8.data());
  p.dhash = k::dhash_9x8(t98.data());
  p.phash = k::phash_32x32(t32.data());
  p.whash = k::whash_64x64(t64.data());
  pdq_hash(img, p.pdq, p.pdq_quality);
  return p;
}

PerceptualHashes perceptual_hashes(const DecodedImage& img) { return perceptual_hashes(luma_plane(img), img); }

ImageHashes image_hashes(const DecodedImage& img) {
  ImageHashes h;
  h.pixel_sha256 = pixel_hash(img);
  h.metadata_sha256 = metadata_hash(img);
  h.perceptual = perceptual_hashes(img);
  return h;
}

// --------------------------------------------------------------------------------------
std::vector<uint8_t> make_thumbnail_webp(const DecodedImage& img, uint32_t max_side) {
  const uint32_t longest = std::max(img.width, img.height);
  const double s = longest > max_side ? static_cast<double>(max_side) / longest : 1.0;
  const uint32_t tw = std::max<uint32_t>(1, static_cast<uint32_t>(img.width * s + 0.5));
  const uint32_t th = std::max<uint32_t>(1, static_cast<uint32_t>(img.height * s + 0.5));
  const bool alpha = img.channels == 4;
  const uint32_t ch = alpha ? 4 : 3;
  const bool wide = img.bit_depth == 16;
  auto sample = [&](const uint8_t* p, uint32_t c) -> uint32_t {
    return wide ? k::u16_to_u8(uint32_t{p[c * 2]} | (uint32_t{p[c * 2 + 1]} << 8)) : p[c];
  };
  const size_t ps = static_cast<size_t>(img.channels) * (img.bit_depth / 8);
  std::vector<uint8_t> out(static_cast<size_t>(tw) * th * ch);
  for (uint32_t i = 0; i < th; ++i) {
    uint32_t lo, hi;
    k::area_span(i, th, img.height, lo, hi);
    for (uint32_t j = 0; j < tw; ++j) {
      uint32_t clo, chi;
      k::area_span(j, tw, img.width, clo, chi);
      uint64_t sum[4] = {0, 0, 0, 0};
      for (uint32_t y = lo; y < hi; ++y) {
        const uint8_t* r = img.pixels.data() + static_cast<size_t>(y) * img.row_bytes();
        for (uint32_t x = clo; x < chi; ++x)
          for (uint32_t c = 0; c < ch; ++c) sum[c] += sample(r + x * ps, c);
      }
      const uint64_t n = uint64_t{hi - lo} * (chi - clo);
      for (uint32_t c = 0; c < ch; ++c) out[(static_cast<size_t>(i) * tw + j) * ch + c] = k::rounded_mean(sum[c], n);
    }
  }
  uint8_t* enc = nullptr;
  const size_t n = alpha ? WebPEncodeRGBA(out.data(), static_cast<int>(tw), static_cast<int>(th), static_cast<int>(tw * 4), 80.0f, &enc)
                         : WebPEncodeRGB(out.data(), static_cast<int>(tw), static_cast<int>(th), static_cast<int>(tw * 3), 80.0f, &enc);
  if (n == 0 || !enc) throw Error(ErrorCode::Internal, "The thumbnail could not be encoded.");
  std::vector<uint8_t> bytes(enc, enc + n);
  WebPFree(enc);
  return bytes;
}

// --------------------------------------------------------------------------------------
std::string hex64(uint64_t v) {
  static const char* d = "0123456789abcdef";
  std::string s(16, '0');
  for (int i = 15; i >= 0; --i, v >>= 4) s[static_cast<size_t>(i)] = d[v & 0xF];
  return s;
}

std::optional<uint64_t> parse_hex64(std::string_view s) {
  if (s.size() != 16) return std::nullopt;
  uint64_t v = 0;
  for (char c : s) {
    int x;
    if (c >= '0' && c <= '9') x = c - '0';
    else if (c >= 'a' && c <= 'f') x = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') x = c - 'A' + 10;
    else return std::nullopt;
    v = (v << 4) | static_cast<uint64_t>(x);
  }
  return v;
}

int hamming256(const Hash256& a, const Hash256& b) {
  int d = 0;
  for (size_t i = 0; i < 32; ++i) d += std::popcount(static_cast<unsigned>(a[i] ^ b[i]));
  return d;
}

}  // namespace hv
