#pragma once
// Algorithm registry: every hash the engine can compute, with the metadata the UI shows.
// Adding an algorithm = one enum value + one registry row (algorithms.cpp) + one Hasher
// implementation (hashers.cpp) + official test vectors (tests/unit/test_vectors.cpp).
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hv {

enum class Algo : uint8_t {
  MD5,
  SHA1,
  SHA256,
  SHA512,
  SHA3_256,
  SHA3_512,
  BLAKE3,
  XXH3_64,
  XXH3_128,
  CRC32,
  CRC32C,
  HMAC_SHA256,
  HMAC_SHA512,
  TLSH,
  Count_
};

// Fuzzy: a similarity digest (TLSH). Equal inputs give equal digests, but similar
// inputs give *close* digests, so it says how alike two files are, not that they are
// the same. It is never used to verify a file against an expected value.
enum class AlgoFamily : uint8_t { Cryptographic, Checksum, Keyed, Fuzzy };

struct AlgoInfo {
  Algo id;
  std::string_view key;         // stable wire / DB identifier, e.g. "sha256"
  std::string_view name;        // display name, e.g. "SHA-256"
  int bits;                     // digest length in bits
  AlgoFamily family;
  bool fips_approved;           // algorithm is FIPS-approved (says nothing about the module)
  bool legacy;                  // collision-broken; compatibility use only
  bool keyed;                   // needs an HMAC key
};

std::span<const AlgoInfo> all_algorithms();
const AlgoInfo& algo_info(Algo a);
std::optional<Algo> parse_algo(std::string_view key);   // case-insensitive; accepts "sha-256", "SHA256", ...

// Digests are stored as lowercase hex of the digest bytes. This returns the form people
// and other tools expect: unchanged for every algorithm except TLSH, which is written
// "T1" + uppercase hex (the reference implementation rejects lowercase). An empty digest
// (TLSH of a file too small or too uniform to describe) stays empty.
std::string display_digest(Algo a, std::string_view hex);
std::string display_digest(std::string_view algo_key, std::string_view hex);

// Throws InvalidArgument for a similarity hash (TLSH): it cannot prove that a file is
// the one expected, so verification against an expected value refuses it.
void require_exact_algorithm(Algo a);

// Incremental hasher. Not thread-safe; one instance per stream.
class Hasher {
 public:
  virtual ~Hasher() = default;
  virtual void update(const uint8_t* data, size_t len) = 0;
  // Finalizes and returns the digest bytes (big-endian / canonical form for checksums).
  virtual std::vector<uint8_t> finish() = 0;
  // True if update() itself uses multiple threads (BLAKE3 on large chunks).
  virtual bool internally_parallel() const { return false; }
};

// `key` is required for keyed algorithms and ignored otherwise.
std::unique_ptr<Hasher> make_hasher(Algo a, std::span<const uint8_t> key = {});

// One-shot helper.
std::vector<uint8_t> hash_bytes(Algo a, std::span<const uint8_t> data, std::span<const uint8_t> key = {});

// Versions of the underlying libraries, recorded in reports.
std::vector<std::pair<std::string, std::string>> crypto_library_versions();

}  // namespace hv
