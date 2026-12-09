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
  Count_
};

enum class AlgoFamily : uint8_t { Cryptographic, Checksum, Keyed };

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
