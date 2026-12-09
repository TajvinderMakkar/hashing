#pragma once
// Per-file image analysis shared by jobs (file_hash image option, image_scan, compare) and
// the similarity RPCs: decode, requested hashes, thumbnail, JSON detail.
#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>

#include "hashvault/image.h"
#include "hashvault/job_control.h"
#include "hashvault/similarity.h"
#include "hashvault/store.h"

namespace hv {

struct ImageOptions {
  bool pixel = true;
  bool metadata = true;
  bool perceptual = true;
  bool thumbnail = false;
  bool any() const { return pixel || metadata || perceptual; }
};

// Job params "image": { pixel, metadata, perceptual, thumbnail } (all booleans). Absent/null
// means no image analysis. Throws Error(InvalidArgument) for a malformed value.
std::optional<ImageOptions> parse_image_options(const nlohmann::json& p);

struct ImageAnalysis {
  nlohmann::json detail;   // shown in results, reports and exports
  ImageRecord record;      // stored in image_hashes (path/item/job ids filled in by the caller)
};

// Reads the first bytes of a file and identifies an image format by content.
ImageFormat sniff_image_file(const std::filesystem::path& p);
// True if the file should be treated as an image (extension or content).
bool looks_like_image(const std::filesystem::path& p);

// Decodes and hashes. Throws hv::Error (Corrupt / Unsupported / I/O) on failure.
ImageAnalysis analyze_image_file(const std::filesystem::path& p, const ImageOptions& opt, JobControl* ctl,
                                 const std::filesystem::path& thumbs_dir);
ImageAnalysis analyze_decoded(const DecodedImage& img, const ImageOptions& opt, const std::filesystem::path& thumbs_dir);

// <thumbs>/<first two hex digits>/<pixel sha256 hex>.webp
std::filesystem::path thumbnail_path(const std::filesystem::path& thumbs_dir, const Hash256& pixel);
// Writes the WebP thumbnail of `img` under the name `key` once, atomically. False on failure.
bool ensure_thumbnail(const DecodedImage& img, const Hash256& key, const std::filesystem::path& thumbs_dir);

// Side-by-side comparison of two analysed images (pixel/metadata equality, Hamming distances).
nlohmann::json image_compare_json(const ImageAnalysis& a, const ImageAnalysis& b);

nlohmann::json perceptual_json(const PerceptualHashes& p);

// The hash of `rec` for a perceptual algorithm as 64-bit words (1 or 4). False if absent or,
// for PDQ, below min_pdq_quality.
bool perceptual_words(const ImageRecord& rec, PerceptualAlgo a, int min_pdq_quality, uint64_t out[4]);

// Groups of records (indexes into recs, ascending) that are duplicates: identical pixel hash
// when algorithm == "pixel", otherwise connected within max_dist of the perceptual hash.
// considered = number of records that had the hash.
struct ImageGrouping {
  std::vector<std::vector<size_t>> groups;
  size_t considered = 0;
};
ImageGrouping group_images(const std::vector<ImageRecord>& recs, const std::string& algorithm, int max_dist,
                           int min_pdq_quality, JobControl* ctl);

}  // namespace hv
