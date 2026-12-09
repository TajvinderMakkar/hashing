#include <gtest/gtest.h>

#include "hashvault/error.h"
#include "hashvault/multi_hasher.h"
#include "hashvault/text.h"
#include "test_util.h"

using hv::Algo;

namespace {

std::vector<uint8_t> sha256(std::span<const uint8_t> d) { return hv::hash_bytes(Algo::SHA256, d); }

// Straightforward recursive RFC 6962 reference, independent of the engine's streaming implementation.
std::vector<uint8_t> merkle_ref(const std::vector<std::vector<uint8_t>>& block_hashes, size_t lo, size_t hi) {
  if (hi - lo == 1) {
    std::vector<uint8_t> in{0x00};
    in.insert(in.end(), block_hashes[lo].begin(), block_hashes[lo].end());
    return sha256(in);
  }
  size_t k = 1;
  while (k * 2 < hi - lo) k *= 2;
  const auto l = merkle_ref(block_hashes, lo, lo + k);
  const auto r = merkle_ref(block_hashes, lo + k, hi);
  std::vector<uint8_t> in{0x01};
  in.insert(in.end(), l.begin(), l.end());
  in.insert(in.end(), r.begin(), r.end());
  return sha256(in);
}

std::string merkle_root_ref(std::string_view data, size_t block) {
  if (data.empty()) return hv::to_hex(sha256({}));
  std::vector<std::vector<uint8_t>> leaves;
  for (size_t off = 0; off < data.size(); off += block) {
    const auto piece = data.substr(off, block);
    leaves.push_back(sha256({reinterpret_cast<const uint8_t*>(piece.data()), piece.size()}));
  }
  return hv::to_hex(merkle_ref(leaves, 0, leaves.size()));
}

hv::DigestList run(const hv::HashRequest& req, std::string_view data, size_t step,
                   std::optional<hv::PiecewiseResult>* pw = nullptr) {
  hv::MultiHasher mh(req);
  for (size_t off = 0; off < data.size(); off += step) {
    const auto piece = data.substr(off, step);
    mh.update({reinterpret_cast<const uint8_t*>(piece.data()), piece.size()});
  }
  auto d = mh.finish();
  if (pw) *pw = mh.piecewise();
  return d;
}

}  // namespace

TEST(MultiHasher, AllAlgorithmsMatchIndividualHashing) {
  const std::string data = hvtest::random_bytes(5'000'000, 1);
  hv::HashRequest req;
  for (const auto& info : hv::all_algorithms()) req.algos.push_back(info.id);
  req.hmac_key = hvtest::bytes_of("key");
  const auto digests = run(req, data, 1 << 20);
  ASSERT_EQ(digests.size(), req.algos.size());
  for (size_t i = 0; i < digests.size(); ++i) {
    EXPECT_EQ(digests[i].first, req.algos[i]);  // request order is preserved
    const auto key = hv::algo_info(req.algos[i]).keyed ? req.hmac_key : std::vector<uint8_t>{};
    EXPECT_EQ(digests[i].second, hv::to_hex(hv::hash_bytes(req.algos[i], hvtest::bytes_of(data), key)))
        << hv::algo_info(req.algos[i]).name;
  }
}

TEST(MultiHasher, ChunkingDoesNotChangeResults) {
  const std::string data = hvtest::random_bytes(777'777, 2);
  hv::HashRequest req{{Algo::SHA256, Algo::BLAKE3, Algo::XXH3_128, Algo::CRC32}, {}, 0};
  const auto a = run(req, data, 1);
  const auto b = run(req, data, 4093);
  const auto c = run(req, data, data.size());
  EXPECT_EQ(a, b);
  EXPECT_EQ(b, c);
}

TEST(MultiHasher, ValidateRequest) {
  EXPECT_THROW(hv::validate_request({{}, {}, 0}), hv::Error);                          // nothing to do
  EXPECT_THROW(hv::validate_request({{Algo::HMAC_SHA256}, {}, 0}), hv::Error);         // missing key
  EXPECT_THROW(hv::validate_request({{Algo::SHA256, Algo::SHA256}, {}, 0}), hv::Error);  // duplicate
  EXPECT_THROW(hv::validate_request({{Algo::SHA256}, {}, 100}), hv::Error);            // block size below 512 bytes
  EXPECT_NO_THROW(hv::validate_request({{Algo::SHA256}, {}, 1 << 20}));
  EXPECT_NO_THROW(hv::validate_request({{}, {}, 1 << 20}));                            // piecewise only
}

class Piecewise : public ::testing::TestWithParam<size_t> {};

TEST_P(Piecewise, MerkleRootMatchesReference) {
  constexpr size_t kBlock = 64 * 1024;
  const size_t len = GetParam();
  const std::string data = hvtest::random_bytes(len, static_cast<uint32_t>(len));
  std::optional<hv::PiecewiseResult> pw;
  run({{Algo::SHA256}, {}, kBlock}, data, 10'000, &pw);
  ASSERT_TRUE(pw.has_value());
  EXPECT_EQ(pw->block_size, kBlock);
  EXPECT_EQ(pw->block_count, (len + kBlock - 1) / kBlock);
  EXPECT_EQ(pw->merkle_root, merkle_root_ref(data, kBlock)) << "len " << len;
  ASSERT_EQ(pw->block_sha256.size(), pw->block_count);
  for (size_t i = 0; i < pw->block_sha256.size(); ++i) {
    const auto piece = std::string_view(data).substr(i * kBlock, kBlock);
    EXPECT_EQ(pw->block_sha256[i], hv::to_hex(sha256({reinterpret_cast<const uint8_t*>(piece.data()), piece.size()})));
  }
}

INSTANTIATE_TEST_SUITE_P(Lengths, Piecewise,
                         ::testing::Values(0, 1, 65535, 65536, 65537, 2 * 65536, 3 * 65536 + 5, 7 * 65536, 13 * 65536 + 1));

TEST(PiecewiseKnown, SingleBlockIsRfc6962Leaf) {
  // One block "abc": root = SHA256(0x00 || SHA256("abc")).
  std::optional<hv::PiecewiseResult> pw;
  run({{}, {}, 1 << 20}, "abc", 3, &pw);
  std::vector<uint8_t> leaf{0x00};
  const auto inner = sha256(hvtest::bytes_of("abc"));
  leaf.insert(leaf.end(), inner.begin(), inner.end());
  EXPECT_EQ(pw->merkle_root, hv::to_hex(sha256(leaf)));
}
