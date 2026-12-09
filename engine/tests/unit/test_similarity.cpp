// Multi-index Hamming search and clustering, checked against brute force.
#include <gtest/gtest.h>

#include <bit>
#include <mutex>
#include <random>
#include <set>

#include "hashvault/similarity.h"

using namespace hv;

namespace {

// Random hashes with planted near-duplicates (flip a few bits of an earlier hash).
std::vector<uint64_t> make_hashes(size_t n, int words, uint32_t seed) {
  std::mt19937_64 rng(seed);
  std::vector<uint64_t> v(n * static_cast<size_t>(words));
  for (size_t i = 0; i < n; ++i) {
    if (i > 10 && rng() % 4 == 0) {
      const size_t src = rng() % i;
      for (int w = 0; w < words; ++w) v[i * words + w] = v[src * words + w];
      const int flips = static_cast<int>(rng() % (words * 12));
      for (int f = 0; f < flips; ++f) v[i * words + rng() % words] ^= uint64_t{1} << (rng() % 64);
    } else {
      for (int w = 0; w < words; ++w) v[i * words + w] = rng();
    }
  }
  return v;
}

int brute(const std::vector<uint64_t>& v, int words, size_t i, const uint64_t* q) {
  int d = 0;
  for (int w = 0; w < words; ++w) d += std::popcount(v[i * words + w] ^ q[w]);
  return d;
}

}  // namespace

TEST(HammingIndex, QueryMatchesBruteForce) {
  for (int words : {1, 4}) {
    for (size_t n : {size_t{50}, size_t{5000}}) {
      const auto data = make_hashes(n, words, 42u + static_cast<uint32_t>(n) + words);
      HammingIndex idx(words, data);
      for (int r : {0, 1, 3, 8, 15, 31, 47, 70}) {
        if (words == 1 && r > 64) continue;
        for (size_t qi = 0; qi < n; qi += n / 25) {
          const uint64_t* q = data.data() + qi * words;
          std::set<size_t> want;
          for (size_t i = 0; i < n; ++i)
            if (brute(data, words, i, q) <= r) want.insert(i);
          std::set<size_t> got;
          int last = -1;
          for (const auto& h : idx.query(q, r)) {
            EXPECT_GE(h.distance, last);  // nearest first
            last = h.distance;
            EXPECT_EQ(h.distance, brute(data, words, h.index, q));
            got.insert(h.index);
          }
          ASSERT_EQ(got, want) << "words=" << words << " n=" << n << " r=" << r;
        }
      }
    }
  }
}

TEST(HammingIndex, UsesTheIndexForTypicalThresholds) {
  HammingIndex idx64(1, make_hashes(100000, 1, 1));
  EXPECT_TRUE(idx64.uses_index(10));
  HammingIndex pdq(4, make_hashes(100000, 4, 2));
  EXPECT_TRUE(pdq.uses_index(31));
  HammingIndex tiny(1, make_hashes(20, 1, 3));
  EXPECT_FALSE(tiny.uses_index(10));  // a linear scan is cheaper
}

TEST(HammingIndex, PairsAndClustersMatchBruteForce) {
  for (int words : {1, 4}) {
    const size_t n = 3000;
    auto data = make_hashes(n, words, 7u + words);
    for (size_t k = 0; k < 20; ++k)  // exact duplicates
      for (int w = 0; w < words; ++w) data[(n - 1 - k) * words + w] = data[k * words + w];
    HammingIndex idx(words, data);
    const int r = words == 1 ? 6 : 24;
    std::set<std::pair<size_t, size_t>> want, got;
    UnionFind uf(n);
    for (size_t i = 0; i < n; ++i)
      for (size_t j = i + 1; j < n; ++j)
        if (brute(data, words, i, data.data() + j * words) <= r) {
          want.insert({i, j});
          uf.unite(i, j);
        }
    std::mutex m;
    idx.pairs(r, [&](size_t i, size_t j, int d) {
      EXPECT_LE(d, r);
      std::lock_guard lk(m);
      got.insert({i, j});
    });
    EXPECT_EQ(got, want);
    std::set<std::vector<size_t>> want_clusters;
    std::map<size_t, std::vector<size_t>> g;
    for (size_t i = 0; i < n; ++i) g[uf.find(i)].push_back(i);
    for (auto& [root, v] : g)
      if (v.size() > 1) want_clusters.insert(v);
    const auto cl = idx.clusters(r);
    EXPECT_EQ(std::set<std::vector<size_t>>(cl.begin(), cl.end()), want_clusters);
    EXPECT_FALSE(cl.empty());
  }
}

TEST(HammingIndex, ZeroThresholdGroupsIdenticalHashesOnly) {
  std::vector<uint64_t> v = {1, 1, 2, 3, 3, 3, 0xFFFF};
  HammingIndex idx(1, v);
  const auto cl = idx.clusters(0);
  ASSERT_EQ(cl.size(), 2u);
  EXPECT_EQ(cl[0], (std::vector<size_t>{0, 1}));
  EXPECT_EQ(cl[1], (std::vector<size_t>{3, 4, 5}));
}

TEST(HammingIndex, RejectsBadInput) {
  EXPECT_THROW(HammingIndex(2, {1, 2}), std::exception);
  EXPECT_THROW(HammingIndex(4, {1, 2, 3}), std::exception);
  HammingIndex empty(1, {});
  uint64_t q = 0;
  EXPECT_TRUE(empty.query(&q, 5).empty());
  EXPECT_TRUE(empty.clusters(5).empty());
}

TEST(Perceptual, Names) {
  for (const char* k : {"ahash", "dhash", "phash", "whash", "pdq"}) {
    auto a = parse_perceptual(k);
    ASSERT_TRUE(a);
    EXPECT_STREQ(perceptual_key(*a), k);
  }
  EXPECT_FALSE(parse_perceptual("md5"));
  EXPECT_EQ(perceptual_bits(PerceptualAlgo::Pdq), 256);
}
