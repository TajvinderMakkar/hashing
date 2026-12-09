#include "hashvault/similarity.h"

#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <bit>
#include <map>
#include <mutex>
#include <numeric>

#include "hashvault/compute.h"
#include "hashvault/error.h"

namespace hv {

std::optional<PerceptualAlgo> parse_perceptual(std::string_view k) {
  if (k == "ahash") return PerceptualAlgo::AHash;
  if (k == "dhash") return PerceptualAlgo::DHash;
  if (k == "phash") return PerceptualAlgo::PHash;
  if (k == "whash") return PerceptualAlgo::WHash;
  if (k == "pdq") return PerceptualAlgo::Pdq;
  return std::nullopt;
}

const char* perceptual_key(PerceptualAlgo a) {
  switch (a) {
    case PerceptualAlgo::AHash: return "ahash";
    case PerceptualAlgo::DHash: return "dhash";
    case PerceptualAlgo::PHash: return "phash";
    case PerceptualAlgo::WHash: return "whash";
    case PerceptualAlgo::Pdq: return "pdq";
  }
  return "";
}

int perceptual_bits(PerceptualAlgo a) { return a == PerceptualAlgo::Pdq ? 256 : 64; }

int default_threshold(PerceptualAlgo a) {
  switch (a) {
    // Measured with tests/unit/test_image.cpp (ImageRobustness.Report). pHash and dHash separate
    // every edit from every unrelated image; aHash and wHash cannot (coarse 8x8 layout hashes),
    // so their thresholds tolerate the edits and accept a small false-match rate.
    case PerceptualAlgo::AHash: return 5;
    case PerceptualAlgo::DHash: return 8;
    case PerceptualAlgo::PHash: return 10;
    case PerceptualAlgo::WHash: return 9;
    case PerceptualAlgo::Pdq: return 31;  // the PDQ authors' recommended match threshold (PDQ is not crop-tolerant)
  }
  return 10;
}

// --------------------------------------------------------------------------------------
namespace {

constexpr uint32_t kBuckets = 65536;

uint64_t binom16(int k) {
  uint64_t r = 1;
  for (int i = 0; i < k; ++i) r = r * static_cast<uint64_t>(16 - i) / static_cast<uint64_t>(i + 1);
  return r;
}

// Calls fn(v) for every 16-bit value within Hamming radius `radius` of `center`.
template <class Fn>
void for_ball16(uint16_t center, int radius, Fn&& fn) {
  fn(center);
  if (radius <= 0) return;
  int pos[16];
  for (int r = 1; r <= std::min(radius, 16); ++r) {
    for (int i = 0; i < r; ++i) pos[i] = i;  // first combination of r bit positions
    for (;;) {
      uint16_t m = 0;
      for (int i = 0; i < r; ++i) m = static_cast<uint16_t>(m | (1u << pos[i]));
      fn(static_cast<uint16_t>(center ^ m));
      int i = r - 1;
      while (i >= 0 && pos[i] == 16 - r + i) --i;
      if (i < 0) break;
      ++pos[i];
      for (int j = i + 1; j < r; ++j) pos[j] = pos[j - 1] + 1;
    }
  }
}

}  // namespace

HammingIndex::HammingIndex(int words, std::vector<uint64_t> data)
    : words_(words), chunks_(words * 4), n_(0), data_(std::move(data)) {
  if (words != 1 && words != 4) throw Error(ErrorCode::InvalidArgument, "Hamming index: hashes must be 64 or 256 bits.");
  if (data_.size() % static_cast<size_t>(words)) throw Error(ErrorCode::InvalidArgument, "Hamming index: incomplete hash.");
  n_ = data_.size() / static_cast<size_t>(words);
  if (n_ > UINT32_MAX - 1) throw Error(ErrorCode::Unsupported, "Hamming index: too many hashes.");
  offsets_.assign(static_cast<size_t>(chunks_) * (kBuckets + 1), 0);
  postings_.resize(static_cast<size_t>(chunks_) * n_);
  for (int c = 0; c < chunks_; ++c) {
    uint32_t* off = offsets_.data() + static_cast<size_t>(c) * (kBuckets + 1);
    for (size_t i = 0; i < n_; ++i) ++off[chunk(hash(i), c) + 1];
    for (uint32_t b = 0; b < kBuckets; ++b) off[b + 1] += off[b];
    std::vector<uint32_t> fill(off, off + kBuckets);
    uint32_t* post = postings_.data() + static_cast<size_t>(c) * n_;
    for (size_t i = 0; i < n_; ++i) post[fill[chunk(hash(i), c)]++] = static_cast<uint32_t>(i);
  }
}

int HammingIndex::distance(size_t i, const uint64_t* q) const {
  const uint64_t* h = hash(i);
  int d = 0;
  for (int w = 0; w < words_; ++w) d += std::popcount(h[w] ^ q[w]);
  return d;
}

uint64_t HammingIndex::probes_per_query(int max_dist) const {
  const int s = max_dist / chunks_;
  if (s >= 16) return UINT64_MAX;
  uint64_t probes = 0;
  for (int k = 0; k <= s; ++k) probes += binom16(k);
  return probes * static_cast<uint64_t>(chunks_);
}

bool HammingIndex::uses_index(int max_dist) const {
  const uint64_t probes = probes_per_query(max_dist);
  return probes != UINT64_MAX && probes * 4 < n_;
}

double HammingIndex::cpu_pair_work(int max_dist) const {
  const double n = static_cast<double>(n_);
  if (!uses_index(max_dist)) return n * (n - 1) / 2.0;
  // Each probe visits one bucket holding about n / 65536 entries.
  return n * static_cast<double>(probes_per_query(max_dist)) * (1.0 + n / 65536.0);
}

template <class Fn>
void HammingIndex::candidates(const uint64_t* q, int max_dist, std::vector<uint32_t>& stamp, uint32_t epoch, Fn&& fn) const {
  const int s = max_dist / chunks_;
  for (int c = 0; c < chunks_; ++c) {
    const uint32_t* off = offsets_.data() + static_cast<size_t>(c) * (kBuckets + 1);
    const uint32_t* post = postings_.data() + static_cast<size_t>(c) * n_;
    for_ball16(chunk(q, c), s, [&](uint16_t v) {
      for (uint32_t p = off[v]; p < off[v + 1]; ++p) {
        const uint32_t id = post[p];
        if (stamp[id] == epoch) continue;
        stamp[id] = epoch;
        fn(id);
      }
    });
  }
}

std::vector<HammingIndex::Hit> HammingIndex::query(const uint64_t* q, int max_dist) const {
  std::vector<Hit> out;
  if (max_dist < 0) return out;
  if (!uses_index(max_dist)) {
    for (size_t i = 0; i < n_; ++i)
      if (const int d = distance(i, q); d <= max_dist) out.push_back({i, d});
  } else {
    std::vector<uint32_t> stamp(n_, 0);
    candidates(q, max_dist, stamp, 1, [&](uint32_t id) {
      if (const int d = distance(id, q); d <= max_dist) out.push_back({id, d});
    });
  }
  std::sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) { return a.distance != b.distance ? a.distance < b.distance : a.index < b.index; });
  return out;
}

void HammingIndex::pairs(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl) const {
  if (max_dist < 0 || n_ < 2) return;
  compute::Router::global().pairs(*this, max_dist, fn, ctl);
}

void HammingIndex::pairs_cpu(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl,
                             size_t row_begin) const {
  pairs_impl(max_dist, uses_index(max_dist), fn, ctl, row_begin);
}

void HammingIndex::pairs_linear(int max_dist, const std::function<void(size_t, size_t, int)>& fn, JobControl* ctl,
                                size_t row_begin) const {
  pairs_impl(max_dist, false, fn, ctl, row_begin);
}

void HammingIndex::pairs_impl(int max_dist, bool indexed, const std::function<void(size_t, size_t, int)>& fn,
                              JobControl* ctl, size_t row_begin) const {
  if (max_dist < 0 || n_ < 2 || row_begin >= n_) return;
  struct Local {
    std::vector<uint32_t> stamp;
    uint32_t epoch = 0;
  };
  tbb::enumerable_thread_specific<Local> locals([&] { return Local{std::vector<uint32_t>(indexed ? n_ : 0, 0), 0}; });
  tbb::parallel_for(tbb::blocked_range<size_t>(row_begin, n_, 256), [&](const tbb::blocked_range<size_t>& r) {
    if (ctl) ctl->checkpoint();
    Local& L = locals.local();
    for (size_t i = r.begin(); i < r.end(); ++i) {
      const uint64_t* q = hash(i);
      if (!indexed) {
        for (size_t j = i + 1; j < n_; ++j)
          if (const int d = distance(j, q); d <= max_dist) fn(i, j, d);
        continue;
      }
      if (++L.epoch == 0) {  // wrapped: reset stamps
        std::fill(L.stamp.begin(), L.stamp.end(), 0u);
        L.epoch = 1;
      }
      candidates(q, max_dist, L.stamp, L.epoch, [&](uint32_t j) {
        if (j <= i) return;
        if (const int d = distance(j, q); d <= max_dist) fn(i, j, d);
      });
    }
  });
}

std::vector<std::vector<size_t>> HammingIndex::clusters(int max_dist, JobControl* ctl) const {
  UnionFind uf(n_);
  // Identical hashes are joined directly; the search then runs on distinct hashes only, so a
  // folder holding many copies of one picture does not produce a quadratic number of pairs.
  std::vector<size_t> order(n_);
  std::iota(order.begin(), order.end(), size_t{0});
  auto less = [&](size_t a, size_t b) { return std::lexicographical_compare(hash(a), hash(a) + words_, hash(b), hash(b) + words_); };
  std::sort(order.begin(), order.end(), less);
  std::vector<uint64_t> distinct;
  std::vector<size_t> rep;  // distinct index -> one original index
  for (size_t k = 0; k < order.size(); ++k) {
    if (k > 0 && std::equal(hash(order[k]), hash(order[k]) + words_, hash(order[k - 1]))) {
      uf.unite(order[k], order[k - 1]);
      continue;
    }
    distinct.insert(distinct.end(), hash(order[k]), hash(order[k]) + words_);
    rep.push_back(order[k]);
  }
  if (max_dist > 0 && rep.size() > 1) {
    HammingIndex sub(words_, std::move(distinct));
    std::mutex m;
    sub.pairs(max_dist, [&](size_t a, size_t b, int) {
      std::lock_guard lk(m);
      uf.unite(rep[a], rep[b]);
    }, ctl);
  }
  std::map<size_t, std::vector<size_t>> groups;
  for (size_t i = 0; i < n_; ++i) groups[uf.find(i)].push_back(i);
  std::vector<std::vector<size_t>> out;
  for (auto& [root, members] : groups)
    if (members.size() >= 2) out.push_back(std::move(members));
  // Roots depend on the order unions ran in (parallel, CPU or GPU): order groups by their
  // smallest member so the result is deterministic.
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.front() < b.front(); });
  return out;
}

// --------------------------------------------------------------------------------------
UnionFind::UnionFind(size_t n) : parent_(n), size_(n, 1) { std::iota(parent_.begin(), parent_.end(), size_t{0}); }

size_t UnionFind::find(size_t x) {
  while (parent_[x] != x) {
    parent_[x] = parent_[parent_[x]];
    x = parent_[x];
  }
  return x;
}

void UnionFind::unite(size_t a, size_t b) {
  a = find(a);
  b = find(b);
  if (a == b) return;
  if (size_[a] < size_[b]) std::swap(a, b);
  parent_[b] = a;
  size_[a] += size_[b];
}

}  // namespace hv
