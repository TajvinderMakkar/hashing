#include "hashvault/algorithms.h"

#include <array>

#include "hashvault/error.h"
#include "hashvault/text.h"

namespace hv {
namespace {

using F = AlgoFamily;
constexpr std::array<AlgoInfo, static_cast<size_t>(Algo::Count_)> kAlgos{{
    {Algo::MD5, "md5", "MD5", 128, F::Cryptographic, false, true, false},
    {Algo::SHA1, "sha1", "SHA-1", 160, F::Cryptographic, true, true, false},
    {Algo::SHA256, "sha256", "SHA-256", 256, F::Cryptographic, true, false, false},
    {Algo::SHA512, "sha512", "SHA-512", 512, F::Cryptographic, true, false, false},
    {Algo::SHA3_256, "sha3-256", "SHA3-256", 256, F::Cryptographic, true, false, false},
    {Algo::SHA3_512, "sha3-512", "SHA3-512", 512, F::Cryptographic, true, false, false},
    {Algo::BLAKE3, "blake3", "BLAKE3", 256, F::Cryptographic, false, false, false},
    {Algo::XXH3_64, "xxh3-64", "xxHash3-64", 64, F::Checksum, false, false, false},
    {Algo::XXH3_128, "xxh3-128", "xxHash3-128", 128, F::Checksum, false, false, false},
    {Algo::CRC32, "crc32", "CRC32", 32, F::Checksum, false, false, false},
    {Algo::CRC32C, "crc32c", "CRC32C", 32, F::Checksum, false, false, false},
    {Algo::HMAC_SHA256, "hmac-sha256", "HMAC-SHA-256", 256, F::Keyed, true, false, true},
    {Algo::HMAC_SHA512, "hmac-sha512", "HMAC-SHA-512", 512, F::Keyed, true, false, true},
    // 35 digest bytes: 1 checksum, 1 length, 1 quartile-ratio byte and 32 bucket bytes.
    {Algo::TLSH, "tlsh", "TLSH", 280, F::Fuzzy, false, false, false},
}};

// Registry order must match the enum (checked at compile time).
constexpr bool registry_ordered() {
  for (size_t i = 0; i < kAlgos.size(); ++i)
    if (static_cast<size_t>(kAlgos[i].id) != i) return false;
  return true;
}
static_assert(registry_ordered(), "kAlgos must be in Algo enum order");

std::string canonical_key(std::string_view s) {
  std::string out;
  for (char c : s) {
    if (c == '-' || c == '_' || c == ' ') continue;
    out.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c));
  }
  return out;
}

}  // namespace

std::span<const AlgoInfo> all_algorithms() { return kAlgos; }

const AlgoInfo& algo_info(Algo a) {
  const auto i = static_cast<size_t>(a);
  if (i >= kAlgos.size()) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm");
  return kAlgos[i];
}

std::optional<Algo> parse_algo(std::string_view key) {
  const std::string k = canonical_key(key);
  for (const auto& a : kAlgos)
    if (canonical_key(a.key) == k) return a.id;
  // Common aliases.
  if (k == "xxh3" || k == "xxh64" || k == "xxhash3") return Algo::XXH3_64;
  if (k == "xxh128" || k == "xxhash128") return Algo::XXH3_128;
  if (k == "b3") return Algo::BLAKE3;
  return std::nullopt;
}

std::string display_digest(Algo a, std::string_view hex) {
  if (a != Algo::TLSH || hex.empty()) return std::string(hex);
  std::string out = "T1";
  for (char c : hex) out.push_back(static_cast<char>((c >= 'a' && c <= 'f') ? c - 'a' + 'A' : c));
  return out;
}

std::string display_digest(std::string_view algo_key, std::string_view hex) {
  const auto a = parse_algo(algo_key);
  return a ? display_digest(*a, hex) : std::string(hex);
}

void require_exact_algorithm(Algo a) {
  if (algo_info(a).family == AlgoFamily::Fuzzy)
    throw Error(ErrorCode::InvalidArgument,
                std::string(algo_info(a).name) +
                    " is a similarity hash: matching values show that files are alike, not that a file is the one "
                    "expected. Verify with SHA-256 or another cryptographic hash, and use Compare to measure similarity.");
}

std::vector<uint8_t> hash_bytes(Algo a, std::span<const uint8_t> data, std::span<const uint8_t> key) {
  auto h = make_hasher(a, key);
  h->update(data.data(), data.size());
  return h->finish();
}

}  // namespace hv
