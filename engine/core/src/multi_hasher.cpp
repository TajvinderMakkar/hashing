#include "hashvault/multi_hasher.h"

#include <tbb/task_group.h>

#include <algorithm>
#include <array>

#include "hashvault/error.h"
#include "hashvault/text.h"

namespace hv {

using Digest32 = std::array<uint8_t, 32>;

namespace {
Digest32 sha256_parts(std::initializer_list<std::span<const uint8_t>> parts) {
  auto h = make_hasher(Algo::SHA256);
  for (auto p : parts) h->update(p.data(), p.size());
  const auto v = h->finish();
  Digest32 d;
  std::copy(v.begin(), v.end(), d.begin());
  return d;
}
}  // namespace

class MultiHasher::Piecewise {
 public:
  explicit Piecewise(uint64_t block) : block_(block) { start_block(); }

  void update(std::span<const uint8_t> data) {
    while (!data.empty()) {
      const uint64_t room = block_ - in_block_;
      const size_t take = static_cast<size_t>(std::min<uint64_t>(room, data.size()));
      cur_->update(data.data(), take);
      in_block_ += take;
      data = data.subspan(take);
      if (in_block_ == block_) end_block();
    }
  }

  PiecewiseResult finish() {
    if (in_block_ > 0) end_block();
    PiecewiseResult r;
    r.block_size = block_;
    r.block_count = count_;
    r.blocks_omitted = count_ > PiecewiseResult::kMaxStoredBlocks;
    if (!r.blocks_omitted) r.block_sha256 = std::move(blocks_);
    if (stack_.empty()) {
      const auto empty = sha256_parts({});
      r.merkle_root = to_hex(empty);
    } else {
      // Fold remaining complete subtrees right-to-left (RFC 6962 MTH).
      Digest32 acc = stack_.back().first;
      for (size_t i = stack_.size() - 1; i-- > 0;) acc = node(stack_[i].first, acc);
      r.merkle_root = to_hex(acc);
    }
    return r;
  }

 private:
  static Digest32 node(const Digest32& l, const Digest32& r) {
    static constexpr uint8_t kNode = 0x01;
    return sha256_parts({std::span<const uint8_t>(&kNode, 1), l, r});
  }

  void start_block() {
    cur_ = make_hasher(Algo::SHA256);
    in_block_ = 0;
  }

  void end_block() {
    const auto d = cur_->finish();
    if (count_ < PiecewiseResult::kMaxStoredBlocks) blocks_.push_back(to_hex(d));
    else blocks_.clear(), blocks_.shrink_to_fit();
    ++count_;
    static constexpr uint8_t kLeaf = 0x00;
    Digest32 leaf = sha256_parts({std::span<const uint8_t>(&kLeaf, 1), d});
    // Binary-counter merge: equal-height subtrees combine immediately.
    uint32_t height = 0;
    while (!stack_.empty() && stack_.back().second == height) {
      leaf = node(stack_.back().first, leaf);
      stack_.pop_back();
      ++height;
    }
    stack_.emplace_back(leaf, height);
    start_block();
  }

  uint64_t block_;
  uint64_t in_block_ = 0;
  uint64_t count_ = 0;
  std::unique_ptr<Hasher> cur_;
  std::vector<std::string> blocks_;
  std::vector<std::pair<Digest32, uint32_t>> stack_;
};

void validate_request(const HashRequest& req) {
  if (req.algos.empty() && req.piecewise_block_size == 0)
    throw Error(ErrorCode::InvalidArgument, "Select at least one algorithm.");
  for (size_t i = 0; i < req.algos.size(); ++i) {
    if (static_cast<size_t>(req.algos[i]) >= static_cast<size_t>(Algo::Count_))
      throw Error(ErrorCode::InvalidArgument, "Unknown algorithm.");
    for (size_t j = 0; j < i; ++j)
      if (req.algos[j] == req.algos[i]) throw Error(ErrorCode::InvalidArgument, "Algorithm selected twice.");
    if (algo_info(req.algos[i]).keyed && req.hmac_key.empty())
      throw Error(ErrorCode::InvalidArgument, "Enter an HMAC secret key to use " +
                                                  std::string(algo_info(req.algos[i]).name) + ".");
  }
  if (req.piecewise_block_size != 0 && (req.piecewise_block_size < 512 || req.piecewise_block_size > (1ull << 32)))
    throw Error(ErrorCode::InvalidArgument, "Piecewise block size must be between 512 bytes and 4 GiB.");
}

MultiHasher::MultiHasher(const HashRequest& req) {
  validate_request(req);
  for (Algo a : req.algos) hashers_.emplace_back(a, make_hasher(a, req.hmac_key));
  if (req.piecewise_block_size) piecewise_ = std::make_unique<Piecewise>(req.piecewise_block_size);
}

MultiHasher::~MultiHasher() = default;

void MultiHasher::update(std::span<const uint8_t> data) {
  if (data.empty()) return;
  const size_t tasks = hashers_.size() + (piecewise_ ? 1 : 0);
  // Fan-out only pays off for chunks big enough to amortize task overhead.
  if (tasks <= 1 || data.size() < 64 * 1024) {
    for (auto& [a, h] : hashers_) h->update(data.data(), data.size());
    if (piecewise_) piecewise_->update(data);
    return;
  }
  tbb::task_group g;
  for (auto& entry : hashers_) {
    Hasher* h = entry.second.get();
    g.run([h, data] { h->update(data.data(), data.size()); });
  }
  if (piecewise_) {
    Piecewise* p = piecewise_.get();
    g.run([p, data] { p->update(data); });
  }
  g.wait();  // rethrows the first exception from any task
}

DigestList MultiHasher::finish() {
  DigestList out;
  out.reserve(hashers_.size());
  for (auto& [a, h] : hashers_) out.emplace_back(a, to_hex(h->finish()));
  if (piecewise_) piecewise_result_ = piecewise_->finish();
  return out;
}

}  // namespace hv
