#pragma once
// TLSH similarity digests (Trend Micro Locality Sensitive Hash, vendored in
// third_party/tlsh). A TLSH digest describes the byte-trigram distribution of a file;
// the distance between two digests says how alike the files are (0 = near identical).
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "hashvault/algorithms.h"

namespace hv {

// Incremental TLSH. finish() returns the 35 digest bytes, or no bytes when the input
// is under 50 bytes or too uniform for TLSH to describe (the reference tool's "TNULL").
std::unique_ptr<Hasher> make_tlsh_hasher();

// Distance between two TLSH digests, each given as stored hex (lowercase) or in display
// form ("T1" + hex). `include_length` counts a difference in file length, as TLSH's own
// tool does by default. Returns nothing if either digest is empty or malformed.
std::optional<int> tlsh_distance(std::string_view a, std::string_view b, bool include_length = true);

// How to read a distance. The tiers and false-positive rates are from Table II of
// Oliver, Cheng & Chen, "TLSH - A Locality Sensitive Hash" (CTC 2013), measured on
// their corpus; they are a guide, not a guarantee for other kinds of files.
struct TlshVerdict {
  const char* key;    // "very_similar" | "similar" | "weakly_similar" | "not_similar"
  const char* label;  // English text for reports
  double false_positive_percent;  // the paper's FP rate at this tier's upper bound
};
TlshVerdict tlsh_verdict(int distance);

std::string tlsh_library_version();

}  // namespace hv
