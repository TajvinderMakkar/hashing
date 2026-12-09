#pragma once
// Hamming-distance search over perceptual hashes (64-bit aHash/dHash/pHash/wHash and
// 256-bit PDQ) with multi-index hashing (Norouzi et al., "Fast Search in Hamming Space with
// Multi-Index Hashing", CVPR 2012):
//
//   Each hash is split into 16-bit substrings. If two hashes differ in at most r bits and
//   there are m substrings, at least one substring differs in at most floor(r / m) bits, so
//   probing every substring table with all values within that radius finds every match.
//   Candidates are then checked with a full popcount. When the probe count would exceed a
//   linear scan, the index scans linearly instead; both give exactly the same results.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hashvault/job_control.h"

namespace hv {

enum class PerceptualAlgo { AHash, DHash, PHash, WHash, Pdq };
std::optional<PerceptualAlgo> parse_perceptual(std::string_view key);  // "ahash", "dhash", "phash", "whash", "pdq"
const char* perceptual_key(PerceptualAlgo a);
int perceptual_bits(PerceptualAlgo a);  // 64 or 256
// Default "similar" threshold (maximum Hamming distance), chosen with the robustness suite
// in tests/unit/test_image.cpp: edits within it, unrelated pictures above it.
int default_threshold(PerceptualAlgo a);

class HammingIndex {
 public:
  struct Hit {
    size_t index;
    int distance;
  };

  // words: 64-bit words per hash (1 or 4). data: n * words values, hash i at [i*words, (i+1)*words).
  HammingIndex(int words, std::vector<uint64_t> data);

  size_t size() const { return n_; }
  int words() const { return words_; }
  const uint64_t* hash(size_t i) const { return data_.data() + i * static_cast<size_t>(words_); }
  int distance(size_t i, const uint64_t* q) const;

  // Every stored hash within max_dist of q, nearest first (ties by index).
  std::vector<Hit> query(const uint64_t* q, int max_dist) const;
  // Calls fn(i, j, d) for every pair i < j within max_dist. Runs in parallel; fn must be thread-safe.
  // Routed through compute::Router: large brute-force searches may run on the GPU.
  void pairs(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl = nullptr) const;
  // CPU only, for rows i >= row_begin (multi-index or linear scan, whichever is cheaper).
  void pairs_cpu(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl = nullptr,
                 size_t row_begin = 0) const;
  // CPU linear scan, for rows i >= row_begin (benchmarks and calibration).
  void pairs_linear(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl,
                    size_t row_begin) const;
  // Estimated hash comparisons pairs_cpu needs (for routing).
  double cpu_pair_work(int max_dist) const;
  // Connected components of the "within max_dist" graph (single linkage), each sorted, size >= 2.
  std::vector<std::vector<size_t>> clusters(int max_dist, JobControl* ctl = nullptr) const;

  // True when a query at this radius uses the substring tables rather than a linear scan.
  bool uses_index(int max_dist) const;

 private:
  void pairs_impl(int max_dist, bool indexed, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl,
                  size_t row_begin) const;
  uint64_t probes_per_query(int max_dist) const;
  template <class Fn>
  void candidates(const uint64_t* q, int max_dist, std::vector<uint32_t>& stamp, uint32_t epoch, Fn&& fn) const;
  uint16_t chunk(const uint64_t* h, int c) const { return static_cast<uint16_t>(h[c / 4] >> (16 * (3 - c % 4))); }

  int words_;
  int chunks_;
  size_t n_;
  std::vector<uint64_t> data_;
  std::vector<uint32_t> offsets_;   // chunks * 65537
  std::vector<uint32_t> postings_;  // chunks * n
};

// Disjoint-set forest with path halving and union by size.
class UnionFind {
 public:
  explicit UnionFind(size_t n);
  size_t find(size_t x);
  void unite(size_t a, size_t b);

 private:
  std::vector<size_t> parent_, size_;
};

}  // namespace hv
