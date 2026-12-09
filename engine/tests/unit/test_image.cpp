// Image decoding, canonical pixel hash, metadata hash, perceptual hashes, PDQ and the
// perceptual robustness suite (ARCHITECTURE.md §7 "Image tests").
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <map>
#include <random>

#include "hashvault/error.h"
#include "hashvault/hv_kernels_math.h"
#include "hashvault/image.h"
#include "hashvault/similarity.h"
#include "hashvault/text.h"
#include "image_test_util.h"

using namespace hv;
using namespace hvtest;

namespace {

std::string hex(const Hash256& h) { return to_hex(h); }

nlohmann::json expected() {
  std::ifstream f(image_fixture("expected.json"));
  return nlohmann::json::parse(f);
}

struct Hashed {
  DecodedImage img;
  ImageHashes h;
};

Hashed load(const std::string& name) {
  Hashed r{decode_fixture(image_fixture(name)), {}};
  r.h = image_hashes(r.img);
  return r;
}

int dist(PerceptualAlgo a, const PerceptualHashes& x, const PerceptualHashes& y) {
  switch (a) {
    case PerceptualAlgo::AHash: return hamming64(x.ahash, y.ahash);
    case PerceptualAlgo::DHash: return hamming64(x.dhash, y.dhash);
    case PerceptualAlgo::PHash: return hamming64(x.phash, y.phash);
    case PerceptualAlgo::WHash: return hamming64(x.whash, y.whash);
    case PerceptualAlgo::Pdq: return hamming256(x.pdq, y.pdq);
  }
  return -1;
}

const PerceptualAlgo kAlgos[] = {PerceptualAlgo::AHash, PerceptualAlgo::DHash, PerceptualAlgo::PHash, PerceptualAlgo::WHash,
                                 PerceptualAlgo::Pdq};

}  // namespace

// ---------------- the specification, checked against an independent implementation ----------------
TEST(ImageSpec, MatchesReferenceImplementation) {
  const auto exp = expected();
  for (const auto& [key, file] : std::map<std::string, std::string>{{"base", "base.png"}, {"pal", "pal.png"}, {"gray", "gray.png"}, {"alpha", "alpha.png"}}) {
    SCOPED_TRACE(file);
    const auto r = load(file);
    const auto& e = exp[key];
    EXPECT_EQ(r.img.width, e["width"].get<uint32_t>());
    EXPECT_EQ(r.img.height, e["height"].get<uint32_t>());
    EXPECT_EQ(r.img.channels, e["channels"].get<int>());
    EXPECT_EQ(hex(r.h.pixel_sha256), e["pixelSha256"].get<std::string>());
    EXPECT_EQ(hex64(r.h.perceptual.ahash), e["ahash"].get<std::string>());
    EXPECT_EQ(hex64(r.h.perceptual.dhash), e["dhash"].get<std::string>());
    EXPECT_EQ(hex64(r.h.perceptual.phash), e["phash"].get<std::string>());
    EXPECT_EQ(hex64(r.h.perceptual.whash), e["whash"].get<std::string>());
  }
}

TEST(ImageSpec, KernelEdgeCases) {
  uint8_t flat[4096];
  std::fill(std::begin(flat), std::end(flat), uint8_t{77});
  EXPECT_EQ(kernels::ahash_8x8(flat), 0u);   // nothing is above the mean
  EXPECT_EQ(kernels::dhash_9x8(flat), 0u);
  EXPECT_EQ(kernels::whash_64x64(flat), 0u);
  EXPECT_EQ(kernels::luma(255, 255, 255), 255u);
  EXPECT_EQ(kernels::luma(0, 0, 0), 0u);
  EXPECT_EQ(kernels::u16_to_u8(65535), 255u);
  EXPECT_EQ(kernels::over_white(0, 0), 255u);
  EXPECT_EQ(kernels::over_white(10, 255), 10u);
  uint32_t lo, hi;
  kernels::area_span(3, 8, 3, lo, hi);  // upscaling a 3-pixel source to 8 cells
  EXPECT_EQ(hi - lo, 1u);
  EXPECT_LT(lo, 3u);
  EXPECT_EQ(hex64(0x0123456789abcdefull), "0123456789abcdef");
  EXPECT_EQ(parse_hex64("0123456789ABCDEF"), 0x0123456789abcdefull);
  EXPECT_FALSE(parse_hex64("xyz"));
}

// ---------------- canonical pixel hash ----------------
TEST(ImagePixelHash, SamePixelsAcrossLosslessFormatsAndMetadata) {
  const std::string want = expected()["base"]["pixelSha256"];
  for (const char* f : {"base.png", "base_text.png", "base_exif.png", "base.bmp", "base.tif", "base_lzw.tif", "base_lossless.webp", "opaque_rgba.png"}) {
    SCOPED_TRACE(f);
    const auto r = load(f);
    EXPECT_EQ(hex(r.h.pixel_sha256), want);
    EXPECT_EQ(r.img.channels, 3);  // opaque alpha is dropped
  }
}

TEST(ImagePixelHash, PaletteGrayAndAlpha) {
  const auto exp = expected();
  for (const char* f : {"pal.png", "pal.gif", "pal8.bmp"}) {
    SCOPED_TRACE(f);
    EXPECT_EQ(hex(load(f).h.pixel_sha256), exp["pal"]["pixelSha256"].get<std::string>());
  }
  for (const char* f : {"gray.png", "gray_rgb.png"}) {
    SCOPED_TRACE(f);
    EXPECT_EQ(hex(load(f).h.pixel_sha256), exp["gray"]["pixelSha256"].get<std::string>());
  }
  for (const char* f : {"alpha.png", "alpha_lossless.webp"}) {
    SCOPED_TRACE(f);
    const auto r = load(f);
    EXPECT_EQ(r.img.channels, 4);
    EXPECT_EQ(hex(r.h.pixel_sha256), exp["alpha"]["pixelSha256"].get<std::string>());
  }
}

TEST(ImagePixelHash, AnimatedGifUsesFirstFrame) {
  const auto r = load("anim.gif");
  EXPECT_EQ(r.img.frames, 2u);
  EXPECT_EQ(hex(r.h.pixel_sha256), expected()["pal"]["pixelSha256"].get<std::string>());
  EXPECT_FALSE(r.img.notes.empty());
}

TEST(ImagePixelHash, SixteenBitStaysSixteenBit) {
  const auto r = load("gray16.png");
  EXPECT_EQ(r.img.bit_depth, 16);
  EXPECT_EQ(r.img.channels, 3);
  EXPECT_EQ(r.img.pixels.size(), size_t{70} * 45 * 3 * 2);
}

TEST(ImageOrientation, AllEightExifOrientations) {
  const std::string want = expected()["base"]["pixelSha256"];
  for (int o = 1; o <= 8; ++o) {
    std::vector<std::string> files = {"orient_" + std::to_string(o) + ".png"};
    if (o >= 5) {
      files.push_back("orient_" + std::to_string(o) + ".tif");
      files.push_back("orient_" + std::to_string(o) + ".webp");
    }
    for (const auto& f : files) {
      SCOPED_TRACE(f);
      const auto r = load(f);
      EXPECT_EQ(r.img.width, 70u);
      EXPECT_EQ(r.img.height, 45u);
      EXPECT_EQ(r.img.orientation, o);
      EXPECT_EQ(hex(r.h.pixel_sha256), want);
    }
  }
}

// ---------------- metadata ----------------
TEST(ImageMetadata, HashReflectsMetadataOnly) {
  const auto plain = load("base.png"), text = load("base_text.png"), exif = load("base_exif.png");
  EXPECT_FALSE(plain.h.metadata_sha256.has_value());
  ASSERT_TRUE(text.h.metadata_sha256.has_value());
  ASSERT_TRUE(exif.h.metadata_sha256.has_value());
  EXPECT_NE(*text.h.metadata_sha256, *exif.h.metadata_sha256);
  ASSERT_EQ(text.img.metadata.size(), 1u);
  EXPECT_EQ(text.img.metadata[0].kind, "Text:Comment");
  ASSERT_TRUE(exif.img.exif.has_value());
  EXPECT_EQ(exif.img.exif->make, "HashVault");
  EXPECT_EQ(exif.img.exif->model, "Fixture Cam");
  EXPECT_EQ(exif.img.exif->date_time_original, "2026:12:09 10:11:12");
}

TEST(ImageMetadata, JpegExif) {
  const auto r = load("base_q95.jpg");
  ASSERT_TRUE(r.img.exif.has_value());
  EXPECT_EQ(r.img.exif->model, "Fixture Cam");
  bool has_exif_block = false;
  for (const auto& b : r.img.metadata) has_exif_block |= b.kind == "EXIF";
  EXPECT_TRUE(has_exif_block);
}

// ---------------- lossy formats ----------------
TEST(ImageDecode, LossyFormatsDecodeCloseToTheOriginal) {
  const auto base = load("base.png");
  for (const char* f : {"base_q95.jpg", "base_progressive.jpg", "base_cmyk.jpg", "base.avif", "base.heic"}) {
    SCOPED_TRACE(f);
    const auto r = load(f);
    EXPECT_EQ(r.img.width, 70u);
    EXPECT_EQ(r.img.height, 45u);
    EXPECT_LE(dist(PerceptualAlgo::PHash, r.h.perceptual, base.h.perceptual), 6);
  }
  EXPECT_EQ(load("base.heic").img.format, ImageFormat::Heif);
  EXPECT_EQ(load("base.avif").img.format, ImageFormat::Avif);
  const auto cmyk = load("base_cmyk.jpg");
  EXPECT_FALSE(cmyk.img.notes.empty());
}

TEST(ImageDecode, RleBmp) {
  // 4 x 2, 8-bit RLE: bottom row = run of 4 x index 1; top row = absolute run 0,1,0,1.
  std::vector<uint8_t> f = {'B', 'M', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) f.push_back(uint8_t(v >> (8 * i))); };
  auto u16 = [&](uint16_t v) { f.push_back(uint8_t(v)); f.push_back(uint8_t(v >> 8)); };
  u32(40); u32(4); u32(2); u16(1); u16(8); u32(1); u32(0); u32(0); u32(0); u32(2); u32(0);
  f.insert(f.end(), {0, 0, 0, 0, 255, 255, 255, 0});  // palette: black, white (BGRx)
  const uint32_t off = static_cast<uint32_t>(f.size());
  f.insert(f.end(), {4, 1, 0, 0, 0, 4, 0, 1, 0, 1, 0, 0, 0, 1});
  for (int i = 0; i < 4; ++i) f[10 + i] = uint8_t(off >> (8 * i));
  const auto img = decode_image(f);
  EXPECT_EQ(img.width, 4u);
  EXPECT_EQ(img.height, 2u);
  ASSERT_EQ(img.channels, 3);
  const uint8_t top[] = {0, 0, 0, 255, 255, 255, 0, 0, 0, 255, 255, 255};
  EXPECT_TRUE(std::equal(std::begin(top), std::end(top), img.pixels.begin()));
  EXPECT_TRUE(std::all_of(img.pixels.begin() + 12, img.pixels.end(), [](uint8_t v) { return v == 255; }));
}

TEST(ImageDecode, TruncatedAndCorruptFilesAreReported) {
  for (const char* f : {"base.png", "base_q95.jpg", "base_lossless.webp", "base.tif", "pal.gif", "base.bmp", "base.heic", "base.avif"}) {
    SCOPED_TRACE(f);
    auto bytes = load_bytes(image_fixture(f));
    bytes.resize(bytes.size() * 6 / 10);
    try {
      (void)decode_image(bytes);
      ADD_FAILURE() << "a truncated file decoded without an error";
    } catch (const Error& e) {
      EXPECT_EQ(e.code(), ErrorCode::Corrupt) << e.what();
    }
  }
  const std::vector<uint8_t> text = {'h', 'e', 'l', 'l', 'o'};
  EXPECT_THROW((void)decode_image(text), Error);
  EXPECT_THROW((void)decode_image(std::vector<uint8_t>{}), Error);
  auto png = load_bytes(image_fixture("base.png"));
  for (size_t i = 40; i < png.size() - 20; ++i) png[i] ^= 0x5A;  // scramble everything after IHDR
  EXPECT_THROW((void)decode_image(png), Error);
}

TEST(ImageDecode, SniffsByContent) {
  EXPECT_EQ(sniff_image_format(load_bytes(image_fixture("base_q95.jpg"))), ImageFormat::Jpeg);
  EXPECT_EQ(sniff_image_format(load_bytes(image_fixture("base.heic"))), ImageFormat::Heif);
  EXPECT_EQ(sniff_image_format(load_bytes(image_fixture("base.avif"))), ImageFormat::Avif);
  EXPECT_TRUE(is_image_extension("C:/x/Photo.JPG"));
  EXPECT_FALSE(is_image_extension("C:/x/notes.txt"));
}

TEST(ImageThumbnail, WebpWithinBounds) {
  const auto img = decode_fixture(pdq_fixture("bridge-1-original.jpg"));
  const auto webp = make_thumbnail_webp(img, 256);
  const auto t = decode_image(webp);
  EXPECT_EQ(t.width, 256u);
  EXPECT_EQ(t.height, 161u);  // 1004 * 256 / 1600 = 160.6
  EXPECT_LE(hamming64(perceptual_hashes(t).phash, perceptual_hashes(img).phash), 6);
}

// ---------------- SIMD parity ----------------
TEST(ImageSimd, Avx2MatchesScalar) {
  if (active_simd_level() != SimdLevel::Avx2) GTEST_SKIP() << "AVX2 not available on this CPU";
  std::mt19937 rng(7);
  for (uint32_t w : {1u, 2u, 7u, 9u, 10u, 11u, 31u, 32u, 33u, 64u, 97u, 1000u}) {
    for (uint32_t h : {1u, 3u, 17u}) {
      DecodedImage img = make_rgb(w, h);
      for (auto& p : img.pixels) p = static_cast<uint8_t>(rng());
      const auto a = luma_plane_with(img, SimdLevel::Scalar), b = luma_plane_with(img, SimdLevel::Avx2);
      ASSERT_EQ(a.y, b.y) << w << "x" << h;
      for (auto [tw, th] : {std::pair{8u, 8u}, {9u, 8u}, {32u, 32u}, {64u, 64u}})
        ASSERT_EQ(area_tile_with(a, tw, th, SimdLevel::Scalar), area_tile_with(a, tw, th, SimdLevel::Avx2)) << w << "x" << h;
    }
  }
}

// ---------------- PDQ ----------------
TEST(ImagePdq, MatchesMetaReferenceHashes) {
  std::ifstream f(pdq_fixture("expected.txt"));
  std::string line;
  int n = 0;
  while (std::getline(f, line)) {
    const auto c1 = line.find(','), c2 = line.find(',', c1 + 1);
    const std::string want = line.substr(0, c1);
    const std::string file = line.substr(line.rfind('/') + 1);
    SCOPED_TRACE(file);
    const auto img = decode_fixture(pdq_fixture(file));
    const auto p = perceptual_hashes(img);
    const auto want_bytes = from_hex(want);
    ASSERT_TRUE(want_bytes);
    Hash256 w{};
    std::copy(want_bytes->begin(), want_bytes->end(), w.begin());
    const int d = hamming256(p.pdq, w);
    // Exact equality needs the same JPEG decoder output as the reference build (CImg + libjpeg);
    // libjpeg-turbo's default IDCT may differ by one level in a few pixels.
    EXPECT_LE(d, 4) << "ours " << to_hex(p.pdq) << " reference " << want;
    if (d) std::printf("  PDQ %s: distance %d from the reference value\n", file.c_str(), d);
    EXPECT_EQ(p.pdq_quality, std::stoi(line.substr(c1 + 1, c2 - c1 - 1)));
    ++n;
  }
  EXPECT_EQ(n, 8);
}

// ---------------- robustness suite ----------------
namespace {

struct Edit {
  std::string name;
  DecodedImage img;
};

std::vector<Edit> robustness_edits(const DecodedImage& o) {
  std::vector<Edit> e;
  e.push_back({"resize 0.5x", resize_bilinear(o, o.width / 2, o.height / 2)});
  e.push_back({"resize 0.75x", resize_bilinear(o, o.width * 3 / 4, o.height * 3 / 4)});
  e.push_back({"resize 1.5x", resize_bilinear(o, o.width * 3 / 2, o.height * 3 / 2)});
  e.push_back({"resize 2x", resize_bilinear(o, o.width * 2, o.height * 2)});
  for (int q : {50, 65, 80, 95}) e.push_back({"jpeg q" + std::to_string(q), decode_image(encode_jpeg(o, q))});
  const uint32_t cx = o.width / 40, cy = o.height / 40;  // 2.5% from each side = 5% per dimension
  e.push_back({"crop 5%", crop(o, cx, cy, o.width - 2 * cx, o.height - 2 * cy)});
  e.push_back({"brightness +20%", scale_brightness(o, 120)});
  e.push_back({"brightness -20%", scale_brightness(o, 80)});
  return e;
}

}  // namespace

// Prints the distance distributions the default thresholds are based on (no assertions).
TEST(ImageRobustness, Report) {
  std::vector<DecodedImage> originals = {decode_fixture(pdq_fixture("bridge-1-original.jpg"))};
  for (uint32_t seed = 1000; seed < 1010; ++seed) originals.push_back(procedural_image(seed, 400, 300));
  std::map<std::string, std::array<int, 5>> worst;
  std::vector<std::string> order;
  for (const auto& o : originals) {
    const auto ho = perceptual_hashes(o);
    for (const auto& e : robustness_edits(o)) {
      if (!worst.count(e.name)) {
        order.push_back(e.name);
        worst[e.name].fill(0);
      }
      const auto he = perceptual_hashes(e.img);
      for (size_t a = 0; a < 5; ++a) worst[e.name][a] = std::max(worst[e.name][a], dist(kAlgos[a], ho, he));
    }
  }
  std::printf("  worst distance per edit (1 photo + 10 procedural images):\n  %-16s %6s %6s %6s %6s %6s\n", "edit", "ahash",
              "dhash", "phash", "whash", "pdq");
  for (const auto& n : order)
    std::printf("  %-16s %6d %6d %6d %6d %6d\n", n.c_str(), worst[n][0], worst[n][1], worst[n][2], worst[n][3], worst[n][4]);
  std::vector<PerceptualHashes> hs;
  for (uint32_t seed = 0; seed < 200; ++seed) hs.push_back(perceptual_hashes(procedural_image(seed, 160, 120)));
  std::printf("  unrelated pairs (200 procedural images, 19900 pairs): min / 0.1%% / 1%% / median\n");
  for (size_t a = 0; a < 5; ++a) {
    std::vector<int> d;
    for (size_t i = 0; i < hs.size(); ++i)
      for (size_t j = i + 1; j < hs.size(); ++j) d.push_back(dist(kAlgos[a], hs[i], hs[j]));
    std::sort(d.begin(), d.end());
    std::printf("  %-6s %4d %4d %4d %4d\n", perceptual_key(kAlgos[a]), d[0], d[d.size() / 1000], d[d.size() / 100], d[d.size() / 2]);
  }
}

TEST(ImageRobustness, EditsStayWithinThresholds) {
  // Real photographs: the PDQ reference set (original orientation of each).
  for (const char* f : {"bridge-1-original.jpg"}) {
    const auto orig = decode_fixture(pdq_fixture(f));
    const auto ho = perceptual_hashes(orig);
    for (const auto& e : robustness_edits(orig)) {
      const auto he = perceptual_hashes(e.img);
      for (auto a : kAlgos) {
        const int d = dist(a, ho, he);
        if (a == PerceptualAlgo::Pdq && e.name == "crop 5%") continue;  // PDQ is not designed for crops (documented)
        EXPECT_LE(d, default_threshold(a)) << e.name << " " << perceptual_key(a);
      }
    }
  }
}

TEST(ImageRobustness, ProceduralImagesSurviveEdits) {
  for (uint32_t seed = 1000; seed < 1010; ++seed) {
    const auto orig = procedural_image(seed, 400, 300);
    const auto ho = perceptual_hashes(orig);
    for (const auto& e : robustness_edits(orig)) {
      const auto he = perceptual_hashes(e.img);
      for (auto a : kAlgos) {
        if (a == PerceptualAlgo::Pdq && e.name == "crop 5%") continue;  // see above
        EXPECT_LE(dist(a, ho, he), default_threshold(a)) << "seed " << seed << " " << e.name << " " << perceptual_key(a);
      }
    }
  }
}

TEST(ImageRobustness, TwoHundredUnrelatedImagesExceedThresholds) {
  std::vector<PerceptualHashes> hs;
  for (uint32_t seed = 0; seed < 200; ++seed) hs.push_back(perceptual_hashes(procedural_image(seed, 160, 120)));
  for (auto a : kAlgos) {
    int below = 0, min_d = 1 << 30;
    for (size_t i = 0; i < hs.size(); ++i)
      for (size_t j = i + 1; j < hs.size(); ++j) {
        const int d = dist(a, hs[i], hs[j]);
        min_d = std::min(min_d, d);
        if (d <= default_threshold(a)) ++below;
      }
    std::printf("  %-6s closest unrelated pair: distance %d (threshold %d), pairs within threshold: %d of 19900\n",
                perceptual_key(a), min_d, default_threshold(a), below);
    if (a == PerceptualAlgo::AHash || a == PerceptualAlgo::WHash) {
      // Coarse layout hashes: no threshold separates all edits from all unrelated pictures.
      // Guard the documented false-match rate (measured: aHash 1 pair, wHash 22 pairs = 0.11%).
      EXPECT_LE(below, 19900 / 500) << perceptual_key(a);
    } else {
      EXPECT_EQ(below, 0) << perceptual_key(a);
    }
  }
}
