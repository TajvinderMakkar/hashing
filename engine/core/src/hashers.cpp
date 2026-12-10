// Hasher implementations. All primitives come from established libraries:
// OpenSSL 3 (MD5, SHA-1, SHA-2, SHA-3, HMAC), the official BLAKE3 C implementation,
// the official xxHash library, zlib-ng (CRC32) and Google crc32c (CRC32C).
#include <blake3.h>
#include <crc32c/crc32c.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <xxhash.h>
#include <zlib-ng.h>

#include <limits>
#include <mutex>

#include "hashvault/algorithms.h"
#include "hashvault/error.h"
#include "hashvault/fuzzy.h"

namespace hv {
namespace {

[[noreturn]] void throw_openssl(const char* what) {
  char buf[256] = {};
  const unsigned long e = ERR_get_error();
  if (e != 0) ERR_error_string_n(e, buf, sizeof buf);
  throw Error(ErrorCode::Internal, std::string("OpenSSL ") + what + " failed" + (e ? std::string(": ") + buf : ""));
}

// Fetched EVP_MD objects are immutable and shareable across threads; fetch once.
const EVP_MD* fetch_md(Algo a) {
  static std::once_flag once;
  static const EVP_MD* mds[static_cast<size_t>(Algo::Count_)] = {};
  std::call_once(once, [] {
    auto f = [](Algo x, const char* name) { mds[static_cast<size_t>(x)] = EVP_MD_fetch(nullptr, name, nullptr); };
    f(Algo::MD5, "MD5");
    f(Algo::SHA1, "SHA1");
    f(Algo::SHA256, "SHA256");
    f(Algo::SHA512, "SHA512");
    f(Algo::SHA3_256, "SHA3-256");
    f(Algo::SHA3_512, "SHA3-512");
  });
  const EVP_MD* md = mds[static_cast<size_t>(a)];
  if (!md) throw_openssl("EVP_MD_fetch");
  return md;
}

class EvpHasher final : public Hasher {
 public:
  explicit EvpHasher(Algo a) : ctx_(EVP_MD_CTX_new()) {
    if (!ctx_) throw_openssl("EVP_MD_CTX_new");
    if (EVP_DigestInit_ex2(ctx_, fetch_md(a), nullptr) != 1) throw_openssl("EVP_DigestInit_ex2");
  }
  ~EvpHasher() override { EVP_MD_CTX_free(ctx_); }
  void update(const uint8_t* d, size_t n) override {
    if (n && EVP_DigestUpdate(ctx_, d, n) != 1) throw_openssl("EVP_DigestUpdate");
  }
  std::vector<uint8_t> finish() override {
    std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
    unsigned int len = 0;
    if (EVP_DigestFinal_ex(ctx_, out.data(), &len) != 1) throw_openssl("EVP_DigestFinal_ex");
    out.resize(len);
    return out;
  }

 private:
  EVP_MD_CTX* ctx_;
};

class HmacHasher final : public Hasher {
 public:
  HmacHasher(const char* digest, std::span<const uint8_t> key) {
    if (key.empty()) throw Error(ErrorCode::InvalidArgument, "HMAC needs a secret key");
    mac_ = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
    if (!mac_) throw_openssl("EVP_MAC_fetch");
    ctx_ = EVP_MAC_CTX_new(mac_);
    if (!ctx_) throw_openssl("EVP_MAC_CTX_new");
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, const_cast<char*>(digest), 0),
        OSSL_PARAM_construct_end()};
    if (EVP_MAC_init(ctx_, key.data(), key.size(), params) != 1) throw_openssl("EVP_MAC_init");
  }
  ~HmacHasher() override {
    EVP_MAC_CTX_free(ctx_);
    EVP_MAC_free(mac_);
  }
  void update(const uint8_t* d, size_t n) override {
    if (n && EVP_MAC_update(ctx_, d, n) != 1) throw_openssl("EVP_MAC_update");
  }
  std::vector<uint8_t> finish() override {
    std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
    size_t len = 0;
    if (EVP_MAC_final(ctx_, out.data(), &len, out.size()) != 1) throw_openssl("EVP_MAC_final");
    out.resize(len);
    return out;
  }

 private:
  EVP_MAC* mac_ = nullptr;
  EVP_MAC_CTX* ctx_ = nullptr;
};

class Blake3Hasher final : public Hasher {
 public:
  Blake3Hasher() { blake3_hasher_init(&h_); }
  void update(const uint8_t* d, size_t n) override {
#if defined(BLAKE3_USE_TBB)
    // The TBB variant splits large inputs across cores; for small inputs it is plain update.
    if (n >= kParallelThreshold) {
      blake3_hasher_update_tbb(&h_, d, n);
      return;
    }
#endif
    blake3_hasher_update(&h_, d, n);
  }
  std::vector<uint8_t> finish() override {
    std::vector<uint8_t> out(BLAKE3_OUT_LEN);
    blake3_hasher_finalize(&h_, out.data(), out.size());
    return out;
  }
  bool internally_parallel() const override {
#if defined(BLAKE3_USE_TBB)
    return true;
#else
    return false;
#endif
  }

 private:
  static constexpr size_t kParallelThreshold = 256 * 1024;
  blake3_hasher h_;
};

class Xxh3_64Hasher final : public Hasher {
 public:
  Xxh3_64Hasher() : s_(XXH3_createState()) {
    if (!s_ || XXH3_64bits_reset(s_) != XXH_OK) throw Error(ErrorCode::Internal, "xxHash init failed");
  }
  ~Xxh3_64Hasher() override { XXH3_freeState(s_); }
  void update(const uint8_t* d, size_t n) override {
    if (XXH3_64bits_update(s_, d, n) != XXH_OK) throw Error(ErrorCode::Internal, "xxHash update failed");
  }
  std::vector<uint8_t> finish() override {
    XXH64_canonical_t c;
    XXH64_canonicalFromHash(&c, XXH3_64bits_digest(s_));
    return {c.digest, c.digest + sizeof c.digest};
  }

 private:
  XXH3_state_t* s_;
};

class Xxh3_128Hasher final : public Hasher {
 public:
  Xxh3_128Hasher() : s_(XXH3_createState()) {
    if (!s_ || XXH3_128bits_reset(s_) != XXH_OK) throw Error(ErrorCode::Internal, "xxHash init failed");
  }
  ~Xxh3_128Hasher() override { XXH3_freeState(s_); }
  void update(const uint8_t* d, size_t n) override {
    if (XXH3_128bits_update(s_, d, n) != XXH_OK) throw Error(ErrorCode::Internal, "xxHash update failed");
  }
  std::vector<uint8_t> finish() override {
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, XXH3_128bits_digest(s_));
    return {c.digest, c.digest + sizeof c.digest};
  }

 private:
  XXH3_state_t* s_;
};

std::vector<uint8_t> be32(uint32_t v) {
  return {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8),
          static_cast<uint8_t>(v)};
}

class Crc32Hasher final : public Hasher {
 public:
  void update(const uint8_t* d, size_t n) override {
    // zng_crc32 takes a 32-bit length; feed in bounded pieces.
    while (n > 0) {
      const uint32_t piece = static_cast<uint32_t>(std::min<size_t>(n, 1u << 30));
      crc_ = zng_crc32(crc_, d, piece);
      d += piece;
      n -= piece;
    }
  }
  std::vector<uint8_t> finish() override { return be32(static_cast<uint32_t>(crc_)); }

 private:
  uint32_t crc_ = 0;
};

class Crc32cHasher final : public Hasher {
 public:
  void update(const uint8_t* d, size_t n) override { crc_ = crc32c::Extend(crc_, d, n); }
  std::vector<uint8_t> finish() override { return be32(crc_); }

 private:
  uint32_t crc_ = 0;
};

}  // namespace

std::unique_ptr<Hasher> make_hasher(Algo a, std::span<const uint8_t> key) {
  switch (a) {
    case Algo::MD5:
    case Algo::SHA1:
    case Algo::SHA256:
    case Algo::SHA512:
    case Algo::SHA3_256:
    case Algo::SHA3_512:
      return std::make_unique<EvpHasher>(a);
    case Algo::BLAKE3:
      return std::make_unique<Blake3Hasher>();
    case Algo::XXH3_64:
      return std::make_unique<Xxh3_64Hasher>();
    case Algo::XXH3_128:
      return std::make_unique<Xxh3_128Hasher>();
    case Algo::CRC32:
      return std::make_unique<Crc32Hasher>();
    case Algo::CRC32C:
      return std::make_unique<Crc32cHasher>();
    case Algo::HMAC_SHA256:
      return std::make_unique<HmacHasher>("SHA256", key);
    case Algo::HMAC_SHA512:
      return std::make_unique<HmacHasher>("SHA512", key);
    case Algo::TLSH:
      return make_tlsh_hasher();
    case Algo::Count_:
      break;
  }
  throw Error(ErrorCode::InvalidArgument, "Unknown algorithm");
}

std::vector<std::pair<std::string, std::string>> crypto_library_versions() {
  return {
      {"OpenSSL", OpenSSL_version(OPENSSL_VERSION_STRING)},
      {"BLAKE3", blake3_version()},
      {"xxHash", std::to_string(XXH_versionNumber() / 10000) + "." +
                     std::to_string((XXH_versionNumber() / 100) % 100) + "." +
                     std::to_string(XXH_versionNumber() % 100)},
      {"zlib-ng", zlibng_version()},
      {"crc32c", HV_CRC32C_VERSION},
      {"TLSH", tlsh_library_version()},
  };
}

}  // namespace hv
