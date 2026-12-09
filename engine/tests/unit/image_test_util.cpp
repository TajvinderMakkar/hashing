#include "image_test_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>

#include <jpeglib.h>

namespace hvtest {

std::filesystem::path image_fixture(const std::string& name) { return std::filesystem::path(HV_TEST_DATA_DIR) / "images" / name; }
std::filesystem::path pdq_fixture(const std::string& name) { return std::filesystem::path(HV_TEST_DATA_DIR) / "pdq" / name; }

std::vector<uint8_t> load_bytes(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("cannot open fixture " + p.string());
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

hv::DecodedImage decode_fixture(const std::filesystem::path& p) { return hv::decode_image(load_bytes(p)); }

hv::DecodedImage make_rgb(uint32_t w, uint32_t h) {
  hv::DecodedImage img;
  img.format = hv::ImageFormat::Png;
  img.width = w;
  img.height = h;
  img.channels = 3;
  img.bit_depth = 8;
  img.pixels.assign(static_cast<size_t>(w) * h * 3, 0);
  return img;
}

hv::DecodedImage procedural_image(uint32_t seed, uint32_t w, uint32_t h) {
  std::mt19937 rng(seed * 2654435761u + 12345u);
  auto rnd = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
  hv::DecodedImage img = make_rgb(w, h);
  // Background: a two-colour gradient in a random direction.
  const int c0[3] = {rnd(0, 255), rnd(0, 255), rnd(0, 255)}, c1[3] = {rnd(0, 255), rnd(0, 255), rnd(0, 255)};
  const double ang = rnd(0, 359) * 3.14159265358979 / 180.0;
  const double dx = std::cos(ang), dy = std::sin(ang);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      double t = ((x / double(w) - 0.5) * dx + (y / double(h) - 0.5) * dy) + 0.5;
      t = std::clamp(t, 0.0, 1.0);
      for (int c = 0; c < 3; ++c) img.pixels[(size_t(y) * w + x) * 3 + c] = static_cast<uint8_t>(c0[c] + (c1[c] - c0[c]) * t);
    }
  // Random filled rectangles and ellipses.
  const int shapes = rnd(6, 14);
  for (int s = 0; s < shapes; ++s) {
    const int cx = rnd(0, int(w) - 1), cy = rnd(0, int(h) - 1), rx = rnd(int(w) / 16 + 1, int(w) / 3), ry = rnd(int(h) / 16 + 1, int(h) / 3);
    const uint8_t col[3] = {uint8_t(rnd(0, 255)), uint8_t(rnd(0, 255)), uint8_t(rnd(0, 255))};
    const bool ellipse = rnd(0, 1) == 1;
    for (int y = std::max(0, cy - ry); y < std::min(int(h), cy + ry); ++y)
      for (int x = std::max(0, cx - rx); x < std::min(int(w), cx + rx); ++x) {
        if (ellipse) {
          const double u = (x - cx) / double(rx), v = (y - cy) / double(ry);
          if (u * u + v * v > 1.0) continue;
        }
        for (int c = 0; c < 3; ++c) img.pixels[(size_t(y) * w + x) * 3 + c] = col[c];
      }
  }
  // Mild texture so flat regions are not perfectly flat.
  for (auto& p : img.pixels) p = static_cast<uint8_t>(std::clamp(int(p) + rnd(-6, 6), 0, 255));
  return img;
}

hv::DecodedImage resize_bilinear(const hv::DecodedImage& img, uint32_t w, uint32_t h) {
  hv::DecodedImage out = make_rgb(w, h);
  const uint32_t ch = img.channels;
  out.channels = static_cast<uint8_t>(ch);
  out.pixels.assign(size_t(w) * h * ch, 0);
  // Downscaling by more than 2x first box-filters (like any decent resampler) to avoid aliasing.
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const double sx0 = x * double(img.width) / w, sx1 = (x + 1) * double(img.width) / w;
      const double sy0 = y * double(img.height) / h, sy1 = (y + 1) * double(img.height) / h;
      if (sx1 - sx0 > 1.0 || sy1 - sy0 > 1.0) {
        double sum[4] = {0, 0, 0, 0};
        int n = 0;
        for (uint32_t yy = uint32_t(sy0); yy < std::min<uint32_t>(img.height, uint32_t(std::ceil(sy1))); ++yy)
          for (uint32_t xx = uint32_t(sx0); xx < std::min<uint32_t>(img.width, uint32_t(std::ceil(sx1))); ++xx, ++n)
            for (uint32_t c = 0; c < ch; ++c) sum[c] += img.pixels[(size_t(yy) * img.width + xx) * ch + c];
        for (uint32_t c = 0; c < ch; ++c) out.pixels[(size_t(y) * w + x) * ch + c] = uint8_t(sum[c] / n + 0.5);
        continue;
      }
      const double fx = std::clamp((x + 0.5) * img.width / w - 0.5, 0.0, img.width - 1.0);
      const double fy = std::clamp((y + 0.5) * img.height / h - 0.5, 0.0, img.height - 1.0);
      const uint32_t x0 = uint32_t(fx), y0 = uint32_t(fy), x1 = std::min(x0 + 1, img.width - 1), y1 = std::min(y0 + 1, img.height - 1);
      const double ax = fx - x0, ay = fy - y0;
      for (uint32_t c = 0; c < ch; ++c) {
        auto p = [&](uint32_t xx, uint32_t yy) { return double(img.pixels[(size_t(yy) * img.width + xx) * ch + c]); };
        const double v = (p(x0, y0) * (1 - ax) + p(x1, y0) * ax) * (1 - ay) + (p(x0, y1) * (1 - ax) + p(x1, y1) * ax) * ay;
        out.pixels[(size_t(y) * w + x) * ch + c] = uint8_t(std::clamp(v + 0.5, 0.0, 255.0));
      }
    }
  return out;
}

hv::DecodedImage crop(const hv::DecodedImage& img, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  hv::DecodedImage out = make_rgb(w, h);
  const size_t ps = img.channels;
  out.channels = img.channels;
  out.pixels.resize(size_t(w) * h * ps);
  for (uint32_t r = 0; r < h; ++r)
    std::memcpy(out.pixels.data() + size_t(r) * w * ps, img.pixels.data() + (size_t(y + r) * img.width + x) * ps, w * ps);
  return out;
}

hv::DecodedImage scale_brightness(const hv::DecodedImage& img, int percent) {
  hv::DecodedImage out = img;
  for (auto& p : out.pixels) p = static_cast<uint8_t>(std::min(255, (p * percent + 50) / 100));
  return out;
}

std::vector<uint8_t> encode_jpeg(const hv::DecodedImage& img, int quality) {
  jpeg_compress_struct c{};
  jpeg_error_mgr e{};
  c.err = jpeg_std_error(&e);
  jpeg_create_compress(&c);
  unsigned char* buf = nullptr;
  unsigned long size = 0;
  jpeg_mem_dest(&c, &buf, &size);
  c.image_width = img.width;
  c.image_height = img.height;
  c.input_components = 3;
  c.in_color_space = JCS_RGB;
  jpeg_set_defaults(&c);
  jpeg_set_quality(&c, quality, TRUE);
  jpeg_start_compress(&c, TRUE);
  while (c.next_scanline < c.image_height) {
    JSAMPROW row = const_cast<uint8_t*>(img.pixels.data() + size_t(c.next_scanline) * img.width * 3);
    jpeg_write_scanlines(&c, &row, 1);
  }
  jpeg_finish_compress(&c);
  std::vector<uint8_t> out(buf, buf + size);
  jpeg_destroy_compress(&c);
  std::free(buf);
  return out;
}

}  // namespace hvtest
