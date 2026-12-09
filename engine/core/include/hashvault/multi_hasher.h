#pragma once
// Computes several algorithms over one stream in a single pass. Each chunk is handed
// to every hasher in parallel, so the cost of hashing with N algorithms is roughly
// the cost of the slowest one rather than the sum.
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "hashvault/algorithms.h"

namespace hv {

struct HashRequest {
  std::vector<Algo> algos;
  std::vector<uint8_t> hmac_key;        // required if a keyed algorithm is selected; never logged or stored
  uint64_t piecewise_block_size = 0;    // 0 = disabled
};

// Piecewise hashing: SHA-256 of each fixed-size block, plus a Merkle root.
// Merkle tree follows RFC 6962 structure: leaf = SHA-256(0x00 || SHA-256(block)),
// node = SHA-256(0x01 || left || right), split at the largest power of two < n.
// An empty input has root SHA-256("").
struct PiecewiseResult {
  uint64_t block_size = 0;
  uint64_t block_count = 0;
  std::vector<std::string> block_sha256;  // hex; empty if block_count > kMaxStoredBlocks
  bool blocks_omitted = false;
  std::string merkle_root;                // hex
  static constexpr uint64_t kMaxStoredBlocks = 100'000;
};

using DigestList = std::vector<std::pair<Algo, std::string>>;  // (algorithm, lowercase hex), request order

class MultiHasher {
 public:
  explicit MultiHasher(const HashRequest& req);
  ~MultiHasher();
  MultiHasher(const MultiHasher&) = delete;
  MultiHasher& operator=(const MultiHasher&) = delete;

  void update(std::span<const uint8_t> data);
  DigestList finish();
  // Valid after finish() when piecewise hashing was requested.
  const std::optional<PiecewiseResult>& piecewise() const { return piecewise_result_; }

 private:
  class Piecewise;
  std::vector<std::pair<Algo, std::unique_ptr<Hasher>>> hashers_;
  std::unique_ptr<Piecewise> piecewise_;
  std::optional<PiecewiseResult> piecewise_result_;
};

void validate_request(const HashRequest& req);  // throws Error(InvalidArgument)

}  // namespace hv
