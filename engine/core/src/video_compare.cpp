// Video comparison over per-second pHash fingerprints (docs/VIDEO_HASHING.md §5).
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <unordered_map>

#include "hashvault/similarity.h"
#include "hashvault/video.h"

namespace hv {

namespace {

int popdist(uint64_t a, uint64_t b) { return std::popcount(a ^ b); }

// Seconds this close seed the offset votes of match_videos: with four 16-bit substrings, d <= 3
// means one substring is identical, so seeding is exact lookups only. A copy (re-encode,
// resize) has many such seconds at its true offset (test_video.cpp FingerprintAlignsCopies).
constexpr int kSeedDistance = 3;

bool better(const Alignment& x, const Alignment& y) {
  if (x.matched != y.matched) return x.matched > y.matched;
  if (x.compared != y.compared) return x.compared < y.compared;  // same matches over a tighter overlap
  if (x.mean_distance != y.mean_distance) return x.mean_distance < y.mean_distance;
  return std::llabs(x.offset) < std::llabs(y.offset);
}

// Offsets (b second - a second) voted by near-identical usable seconds, most votes first.
std::vector<int64_t> voted_offsets(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b, int max_dist,
                                   size_t keep) {
  std::vector<uint64_t> data;
  std::vector<int64_t> pos;
  for (size_t j = 0; j < b.size(); ++j)
    if (!b[j].flat) {
      data.push_back(b[j].phash);
      pos.push_back(static_cast<int64_t>(j));
    }
  if (data.empty()) return {};
  HammingIndex idx(1, std::move(data));
  std::unordered_map<int64_t, int> votes;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].flat) continue;
    for (const auto& h : idx.query(&a[i].phash, max_dist)) ++votes[pos[h.index] - static_cast<int64_t>(i)];
  }
  std::vector<std::pair<int64_t, int>> v(votes.begin(), votes.end());
  std::sort(v.begin(), v.end(), [](const auto& x, const auto& y) {
    return x.second != y.second ? x.second > y.second : x.first < y.first;
  });
  std::vector<int64_t> out;
  for (size_t i = 0; i < v.size() && i < keep; ++i) out.push_back(v[i].first);
  return out;
}

}  // namespace

int usable_seconds(std::span<const FingerprintEntry> fp) {
  return static_cast<int>(std::count_if(fp.begin(), fp.end(), [](const FingerprintEntry& e) { return !e.flat; }));
}

Alignment alignment_at(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b, int64_t offset,
                       int max_dist) {
  Alignment al;
  al.offset = offset;
  const int64_t na = static_cast<int64_t>(a.size()), nb = static_cast<int64_t>(b.size());
  const int64_t lo = std::max<int64_t>(0, -offset), hi = std::min(na, nb - offset);
  int64_t sum = 0;
  for (int64_t i = lo; i < hi; ++i) {
    const FingerprintEntry& x = a[static_cast<size_t>(i)];
    const FingerprintEntry& y = b[static_cast<size_t>(i + offset)];
    if (x.flat || y.flat) continue;
    const int d = popdist(x.phash, y.phash);
    ++al.compared;
    if (d <= max_dist) {
      ++al.matched;
      sum += d;
    }
  }
  al.mean_distance = al.matched ? static_cast<double>(sum) / al.matched : 0.0;
  return al;
}

std::optional<Alignment> align_fingerprints(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b,
                                            int max_dist) {
  if (a.empty() || b.empty()) return std::nullopt;
  std::optional<Alignment> best;
  auto consider = [&](int64_t off) {
    const Alignment al = alignment_at(a, b, off, max_dist);
    if (al.matched > 0 && (!best || better(al, *best))) best = al;
  };
  const int64_t na = static_cast<int64_t>(a.size()), nb = static_cast<int64_t>(b.size());
  if (static_cast<uint64_t>(na) * static_cast<uint64_t>(nb) <= 50'000'000ull) {
    // Exhaustive: every offset with an overlap.
    for (int64_t off = -(na - 1); off <= nb - 1; ++off) consider(off);
  } else {
    // Long videos: score only the offsets that near-identical seconds vote for (and neighbours,
    // which absorb the one-second quantisation of the fingerprint).
    for (int64_t off : voted_offsets(a, b, max_dist, 8))
      for (int64_t d = -1; d <= 1; ++d) consider(off + d);
  }
  return best;
}

bool is_duplicate_alignment(const Alignment& al, int usable_a, int usable_b) {
  const int shorter = std::min(usable_a, usable_b);
  return al.matched >= std::max(3, (shorter + 1) / 2);
}

bool is_clip_alignment(const Alignment& al, int usable_clip) {
  return al.matched >= std::max(2, (usable_clip * 3 + 4) / 5);
}

std::vector<VideoPairMatch> match_videos(const std::vector<std::span<const FingerprintEntry>>& fps, int max_dist,
                                         JobControl* ctl) {
  std::vector<uint64_t> data;
  std::vector<uint32_t> owner;
  std::vector<int64_t> second;
  for (size_t v = 0; v < fps.size(); ++v)
    for (size_t s = 0; s < fps[v].size(); ++s)
      if (!fps[v][s].flat) {
        data.push_back(fps[v][s].phash);
        owner.push_back(static_cast<uint32_t>(v));
        second.push_back(static_cast<int64_t>(s));
      }
  if (data.empty()) return {};
  HammingIndex idx(1, std::move(data));

  // votes[(a, b)][offset] for a < b, offset = b second - a second. Votes come from seconds
  // within kSeedDistance (a quarter of the multi-index probes of the full threshold); each
  // voted offset is then scored over the whole overlap with max_dist.
  std::mutex m;
  std::map<std::pair<uint32_t, uint32_t>, std::unordered_map<int64_t, int>> votes;
  idx.pairs(
      std::min(max_dist, kSeedDistance),
      [&](size_t i, size_t j, int) {
        uint32_t va = owner[i], vb = owner[j];
        if (va == vb) return;
        int64_t off = second[j] - second[i];
        if (va > vb) {
          std::swap(va, vb);
          off = -off;
        }
        std::lock_guard lk(m);
        ++votes[{va, vb}][off];
      },
      ctl);

  std::vector<int> usable(fps.size());
  for (size_t v = 0; v < fps.size(); ++v) usable[v] = usable_seconds(fps[v]);

  std::vector<VideoPairMatch> out;
  for (const auto& [key, offs] : votes) {
    if (ctl) ctl->checkpoint();
    const auto [va, vb] = key;
    std::vector<std::pair<int64_t, int>> v(offs.begin(), offs.end());
    std::sort(v.begin(), v.end(), [](const auto& x, const auto& y) {
      return x.second != y.second ? x.second > y.second : x.first < y.first;
    });
    std::optional<Alignment> best;
    for (size_t k = 0; k < v.size() && k < 4; ++k)
      for (int64_t d = -1; d <= 1; ++d) {
        const Alignment al = alignment_at(fps[va], fps[vb], v[k].first + d, max_dist);
        if (al.matched > 0 && (!best || better(al, *best))) best = al;
      }
    if (best && is_duplicate_alignment(*best, usable[va], usable[vb])) out.push_back({va, vb, *best});
  }
  return out;
}

const char* timeline_state_name(TimelineState s) {
  switch (s) {
    case TimelineState::Same: return "same";
    case TimelineState::Different: return "different";
    case TimelineState::Missing: return "missing";
    case TimelineState::Flat: return "flat";
  }
  return "missing";
}

Timeline compare_timeline(std::span<const FingerprintEntry> a, std::span<const FingerprintEntry> b, int max_dist) {
  Timeline t;
  t.alignment = align_fingerprints(a, b, max_dist);
  const int64_t off = t.alignment ? t.alignment->offset : 0;
  const int64_t na = static_cast<int64_t>(a.size()), nb = static_cast<int64_t>(b.size());
  // Walk a's time axis: from where b starts (if earlier) to where the later of the two ends.
  const int64_t from = std::min<int64_t>(0, -off), to = std::max(na, nb - off);
  t.cells.reserve(static_cast<size_t>(std::max<int64_t>(0, to - from)));
  for (int64_t s = from; s < to; ++s) {
    TimelineCell c;
    const int64_t sb = s + off;
    c.a_second = s >= 0 && s < na ? s : -1;
    c.b_second = sb >= 0 && sb < nb ? sb : -1;
    if (c.a_second < 0 || c.b_second < 0) {
      c.state = TimelineState::Missing;
      ++t.missing;
    } else {
      const FingerprintEntry& x = a[static_cast<size_t>(c.a_second)];
      const FingerprintEntry& y = b[static_cast<size_t>(c.b_second)];
      c.distance = popdist(x.phash, y.phash);
      if (x.flat && y.flat) {
        c.state = TimelineState::Flat;  // both near-uniform: pHash cannot tell them apart reliably
        ++t.flat;
      } else if (x.flat != y.flat || c.distance > max_dist) {
        c.state = TimelineState::Different;
        ++t.different;
      } else {
        c.state = TimelineState::Same;
        ++t.same;
      }
    }
    t.cells.push_back(c);
  }
  return t;
}

}  // namespace hv
