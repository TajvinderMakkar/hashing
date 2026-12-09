#include "hashvault/image_analysis.h"

#include <algorithm>
#include <atomic>
#include <map>

#include "hashvault/error.h"
#include "hashvault/log.h"
#include "hashvault/similarity.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {

using json = nlohmann::json;

std::optional<ImageOptions> parse_image_options(const json& p) {
  if (!p.contains("image") || p["image"].is_null()) return std::nullopt;
  const auto& o = p["image"];
  if (!o.is_object()) throw Error(ErrorCode::InvalidArgument, "\"image\" must be an object.");
  auto flag = [&](const char* k, bool def) {
    if (!o.contains(k)) return def;
    if (!o[k].is_boolean()) throw Error(ErrorCode::InvalidArgument, std::string("\"image.") + k + "\" must be true or false.");
    return o[k].get<bool>();
  };
  ImageOptions io;
  io.pixel = flag("pixel", false);
  io.metadata = flag("metadata", false);
  io.perceptual = flag("perceptual", false);
  io.thumbnail = flag("thumbnail", io.pixel || io.perceptual);
  if (!io.any()) return std::nullopt;
  return io;
}

ImageFormat sniff_image_file(const std::filesystem::path& p) {
  std::wstring ext;
  try {
    ext = to_extended_path(p);
  } catch (const Error&) {
    return ImageFormat::Unknown;
  }
  UniqueHandle h(::CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!h.valid()) return ImageFormat::Unknown;
  uint8_t buf[64];
  DWORD n = 0;
  if (!::ReadFile(h.get(), buf, sizeof buf, &n, nullptr)) return ImageFormat::Unknown;
  return sniff_image_format({buf, n});
}

bool looks_like_image(const std::filesystem::path& p) { return is_image_extension(p) || sniff_image_file(p) != ImageFormat::Unknown; }

std::filesystem::path thumbnail_path(const std::filesystem::path& dir, const Hash256& pixel) {
  const std::string hex = to_hex(pixel);
  return dir / utf8_to_wide(hex.substr(0, 2)) / utf8_to_wide(hex + ".webp");
}

namespace {

// Writes the thumbnail once per distinct picture (named by pixel hash), atomically.
bool ensure_thumbnail(const DecodedImage& img, const Hash256& pixel, const std::filesystem::path& dir) {
  const auto target = thumbnail_path(dir, pixel);
  std::error_code ec;
  if (std::filesystem::exists(target, ec)) return true;
  try {
    const auto webp = make_thumbnail_webp(img, 256);
    std::filesystem::create_directories(target.parent_path(), ec);
    static std::atomic<uint64_t> counter{0};
    auto tmp = target;
    tmp += L".tmp" + std::to_wstring(::GetCurrentThreadId()) + L"-" + std::to_wstring(counter++);
    {
      UniqueHandle h(::CreateFileW(to_extended_path(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!h.valid()) return false;
      DWORD w = 0;
      if (!::WriteFile(h.get(), webp.data(), static_cast<DWORD>(webp.size()), &w, nullptr) || w != webp.size()) {
        h.reset();
        ::DeleteFileW(to_extended_path(tmp).c_str());
        return false;
      }
    }
    if (!::MoveFileExW(to_extended_path(tmp).c_str(), to_extended_path(target).c_str(), MOVEFILE_REPLACE_EXISTING)) {
      ::DeleteFileW(to_extended_path(tmp).c_str());
      return std::filesystem::exists(target, ec);  // another thread wrote the same picture first
    }
    return true;
  } catch (const std::exception& e) {
    log::warn("image.thumbnail_failed", {{"error", e.what()}});
    return false;
  }
}

}  // namespace

json perceptual_json(const PerceptualHashes& p) {
  return {{"ahash", hex64(p.ahash)}, {"dhash", hex64(p.dhash)}, {"phash", hex64(p.phash)},
          {"whash", hex64(p.whash)}, {"pdq", to_hex(p.pdq)},     {"pdqQuality", p.pdq_quality}};
}

ImageAnalysis analyze_decoded(const DecodedImage& img, const ImageOptions& opt, const std::filesystem::path& thumbs_dir) {
  ImageAnalysis a;
  ImageRecord& r = a.record;
  r.format = image_format_name(img.format);
  r.width = img.width;
  r.height = img.height;
  r.frames = img.frames;
  json d = {{"format", r.format}, {"width", img.width},         {"height", img.height},          {"frames", img.frames},
            {"bitDepth", img.bit_depth}, {"channels", img.channels}, {"orientation", img.orientation}, {"notes", img.notes}};
  const bool want_thumb = opt.thumbnail && !thumbs_dir.empty();
  if (opt.pixel || want_thumb) r.pixel = pixel_hash(img);
  if (opt.pixel) d["pixelSha256"] = to_hex(*r.pixel);
  if (opt.metadata) {
    r.meta = metadata_hash(img);
    d["metadataSha256"] = r.meta ? json(to_hex(*r.meta)) : json(nullptr);
    json blocks = json::array();
    for (const auto& b : img.metadata) blocks.push_back({{"kind", b.kind}, {"size", b.bytes.size()}});
    d["metadata"] = blocks;
    if (img.exif) {
      d["exif"] = {{"make", img.exif->make},
                   {"model", img.exif->model},
                   {"software", img.exif->software},
                   {"dateTimeOriginal", img.exif->date_time_original},
                   {"dateTime", img.exif->date_time}};
    } else {
      d["exif"] = nullptr;
    }
  }
  if (opt.perceptual) {
    r.perceptual = perceptual_hashes(img);
    d["perceptual"] = perceptual_json(*r.perceptual);
  }
  if (want_thumb && r.pixel) r.thumb = ensure_thumbnail(img, *r.pixel, thumbs_dir);
  d["thumbnail"] = r.thumb ? json(to_hex(*r.pixel)) : json(nullptr);
  if (!opt.pixel && !r.thumb) r.pixel.reset();  // computed only to name a thumbnail that was not written
  a.detail = std::move(d);
  return a;
}

ImageAnalysis analyze_image_file(const std::filesystem::path& p, const ImageOptions& opt, JobControl* ctl,
                                 const std::filesystem::path& thumbs_dir) {
  const DecodedImage img = decode_image_file(p, ctl);
  if (ctl) ctl->checkpoint();
  return analyze_decoded(img, opt, thumbs_dir);
}

bool perceptual_words(const ImageRecord& r, PerceptualAlgo a, int min_pdq_quality, uint64_t out[4]) {
  if (!r.perceptual) return false;
  const auto& p = *r.perceptual;
  switch (a) {
    case PerceptualAlgo::AHash: out[0] = p.ahash; return true;
    case PerceptualAlgo::DHash: out[0] = p.dhash; return true;
    case PerceptualAlgo::PHash: out[0] = p.phash; return true;
    case PerceptualAlgo::WHash: out[0] = p.whash; return true;
    case PerceptualAlgo::Pdq:
      if (p.pdq_quality < min_pdq_quality) return false;
      for (int w = 0; w < 4; ++w) {
        uint64_t v = 0;
        for (int b = 0; b < 8; ++b) v = (v << 8) | p.pdq[static_cast<size_t>(w * 8 + b)];
        out[w] = v;
      }
      return true;
  }
  return false;
}

ImageGrouping group_images(const std::vector<ImageRecord>& recs, const std::string& algorithm, int max_dist,
                           int min_pdq_quality, JobControl* ctl) {
  ImageGrouping g;
  if (algorithm == "pixel") {
    std::map<Hash256, std::vector<size_t>> by;
    for (size_t i = 0; i < recs.size(); ++i)
      if (recs[i].pixel) by[*recs[i].pixel].push_back(i);
    for (auto& [h, v] : by) {
      g.considered += v.size();
      if (v.size() > 1) g.groups.push_back(std::move(v));
    }
  } else {
    const auto a = parse_perceptual(algorithm);
    if (!a) throw Error(ErrorCode::InvalidArgument, "Unknown similarity algorithm \"" + algorithm + "\".");
    const int words = perceptual_bits(*a) / 64;
    if (max_dist < 0 || max_dist > perceptual_bits(*a)) throw Error(ErrorCode::InvalidArgument, "The distance threshold is out of range.");
    std::vector<uint64_t> data;
    std::vector<size_t> map;
    uint64_t w[4];
    for (size_t i = 0; i < recs.size(); ++i)
      if (perceptual_words(recs[i], *a, min_pdq_quality, w)) {
        data.insert(data.end(), w, w + words);
        map.push_back(i);
      }
    g.considered = map.size();
    HammingIndex idx(words, std::move(data));
    for (auto& c : idx.clusters(max_dist, ctl)) {
      for (auto& x : c) x = map[x];
      g.groups.push_back(std::move(c));
    }
  }
  std::stable_sort(g.groups.begin(), g.groups.end(), [](const auto& x, const auto& y) { return x.size() > y.size(); });
  return g;
}

json image_compare_json(const ImageAnalysis& a, const ImageAnalysis& b) {
  json out = {{"a", a.detail}, {"b", b.detail}};
  const auto& ra = a.record;
  const auto& rb = b.record;
  out["sameDimensions"] = ra.width == rb.width && ra.height == rb.height;
  out["pixelEqual"] = (ra.pixel && rb.pixel) ? json(*ra.pixel == *rb.pixel) : json(nullptr);
  out["metadataEqual"] = a.detail.contains("metadataSha256") && b.detail.contains("metadataSha256")
                             ? json(a.detail["metadataSha256"] == b.detail["metadataSha256"])
                             : json(nullptr);
  if (ra.perceptual && rb.perceptual) {
    const auto& x = *ra.perceptual;
    const auto& y = *rb.perceptual;
    json dist = {{"ahash", hamming64(x.ahash, y.ahash)}, {"dhash", hamming64(x.dhash, y.dhash)},
                 {"phash", hamming64(x.phash, y.phash)}, {"whash", hamming64(x.whash, y.whash)},
                 {"pdq", hamming256(x.pdq, y.pdq)}};
    json thr = json::object(), bits = json::object();
    for (auto al : {PerceptualAlgo::AHash, PerceptualAlgo::DHash, PerceptualAlgo::PHash, PerceptualAlgo::WHash, PerceptualAlgo::Pdq}) {
      thr[perceptual_key(al)] = default_threshold(al);
      bits[perceptual_key(al)] = perceptual_bits(al);
    }
    out["distances"] = dist;
    out["thresholds"] = thr;
    out["bits"] = bits;
  }
  return out;
}

}  // namespace hv
