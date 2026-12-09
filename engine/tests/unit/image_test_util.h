#pragma once
// Image helpers for tests and benchmarks: fixture loading, procedural images and the
// edits used by the perceptual robustness suite (resize, crop, brightness, JPEG re-encode).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "hashvault/image.h"

namespace hvtest {

std::filesystem::path image_fixture(const std::string& name);    // tests/data/images/<name>
std::filesystem::path pdq_fixture(const std::string& name);      // tests/data/pdq/<name>
std::vector<uint8_t> load_bytes(const std::filesystem::path& p);
hv::DecodedImage decode_fixture(const std::filesystem::path& p);

// 8-bit RGB image.
hv::DecodedImage make_rgb(uint32_t w, uint32_t h);
// Deterministic "unrelated" picture: gradient background plus random shapes and texture.
hv::DecodedImage procedural_image(uint32_t seed, uint32_t w, uint32_t h);

hv::DecodedImage resize_bilinear(const hv::DecodedImage& img, uint32_t w, uint32_t h);
hv::DecodedImage crop(const hv::DecodedImage& img, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
hv::DecodedImage scale_brightness(const hv::DecodedImage& img, int percent);  // 120 = +20%
std::vector<uint8_t> encode_jpeg(const hv::DecodedImage& img, int quality);

}  // namespace hvtest
