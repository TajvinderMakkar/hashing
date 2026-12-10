// The only translation unit that includes TLSH's headers: tlsh_win_version.h defines
// lower-case macros (`buckets`) that must not leak into the rest of the engine.
#include "hashvault/fuzzy.h"

#include <tlsh.h>

#include <algorithm>
#include <climits>
#include <cstring>

#include "hashvault/text.h"

namespace hv {
namespace {

constexpr size_t kTlshBytes = 35;  // hex digest without "T1": 70 characters

class TlshHasher final : public Hasher {
 public:
  void update(const uint8_t* d, size_t n) override {
    // TLSH's fast path skips the first 4 bytes of the first call and records them only if
    // that same call goes past them, so a first call under 5 bytes would lose them. Hold
    // input back until the first call can carry at least kFirstCall bytes.
    if (!started_) {
      head_.insert(head_.end(), d, d + n);
      if (head_.size() < kFirstCall) return;
      started_ = true;
      feed(head_.data(), head_.size());
      head_.clear();
      head_.shrink_to_fit();
      return;
    }
    feed(d, n);
  }
  std::vector<uint8_t> finish() override {
    if (!started_ && !head_.empty()) feed(head_.data(), head_.size());  // under 5 bytes: no digest either way
    t_.final();
    if (!t_.isValid()) return {};
    char buf[TLSH_STRING_BUFFER_LEN] = {};
    t_.getHash(buf, sizeof(buf), /*showvers=*/0);
    const auto bytes = from_hex(std::string_view(buf));
    if (!bytes || bytes->size() != kTlshBytes) return {};
    return *bytes;
  }

 private:
  static constexpr size_t kFirstCall = 5;  // TLSH's sliding window
  void feed(const uint8_t* d, size_t n) {
    // Tlsh::update takes an unsigned int length.
    while (n > 0) {
      const auto part = static_cast<unsigned int>(std::min<size_t>(n, UINT_MAX / 2));
      t_.update(d, part);
      d += part;
      n -= part;
    }
  }
  Tlsh t_;
  bool started_ = false;
  std::vector<uint8_t> head_;
};

// Reference parser wants uppercase hex, with or without the "T1" prefix.
bool load(Tlsh& t, std::string_view s) {
  if (s.size() >= 2 && (s[0] == 'T' || s[0] == 't') && s[1] == '1') s.remove_prefix(2);
  if (s.size() != kTlshBytes * 2) return false;
  char buf[TLSH_STRING_BUFFER_LEN] = {};
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hex) return false;
    buf[i] = (c >= 'a' && c <= 'f') ? static_cast<char>(c - 'a' + 'A') : c;
  }
  return t.fromTlshStr(buf) == 0 && t.isValid();
}

}  // namespace

std::unique_ptr<Hasher> make_tlsh_hasher() { return std::make_unique<TlshHasher>(); }

std::optional<int> tlsh_distance(std::string_view a, std::string_view b, bool include_length) {
  Tlsh ta, tb;
  if (!load(ta, a) || !load(tb, b)) return std::nullopt;
  return ta.totalDiff(&tb, include_length);
}

TlshVerdict tlsh_verdict(int d) {
  if (d < 30) return {"very_similar", "Very similar", 0.00181};
  if (d < 70) return {"similar", "Similar", 1.84};
  if (d < 100) return {"weakly_similar", "Weakly similar", 6.43};
  return {"not_similar", "Not similar", 100.0};
}

std::string tlsh_library_version() { return Tlsh::version(); }

}  // namespace hv
