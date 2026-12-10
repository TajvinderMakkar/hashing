// Official known-answer tests for every algorithm. Sources:
//   MD5        RFC 1321 appendix A.5
//   SHA-1/2    FIPS 180-4 examples (NIST CSRC "Examples with intermediate values")
//   SHA-3      FIPS 202 examples (NIST CSRC)
//   HMAC       RFC 4231 test cases 1, 2 and 6
//   BLAKE3     test_vectors.json from the official BLAKE3 repository
//   XXH3       sanity-check vectors from the official xxHash repository (tests/sanity_test_vectors.h)
//   CRC-32     "123456789" check value (ISO-HDLC / zlib), CRC-32C (Castagnoli) check value
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>

#include "hashvault/algorithms.h"
#include "hashvault/error.h"
#include "hashvault/multi_hasher.h"
#include "hashvault/text.h"
#include "test_util.h"

#include "xxh_vectors.inc"

using hv::Algo;
using hvtest::bytes_of;

namespace {

std::string H(Algo a, std::string_view s, std::string_view key = {}) {
  const auto k = bytes_of(key);
  return hv::to_hex(hv::hash_bytes(a, bytes_of(s), k));
}

// Same digest computed in irregular increments, to exercise update() boundaries.
std::string H_incremental(Algo a, std::string_view s, std::string_view key = {}) {
  const auto k = bytes_of(key);
  auto h = hv::make_hasher(a, k);
  size_t pos = 0, step = 1;
  while (pos < s.size()) {
    const size_t n = std::min(step, s.size() - pos);
    h->update(reinterpret_cast<const uint8_t*>(s.data()) + pos, n);
    pos += n;
    step = step * 3 + 1;
  }
  return hv::to_hex(h->finish());
}

const std::string kMillionA(1'000'000, 'a');
const std::string k448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
const std::string k896 =
    "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";

}  // namespace

TEST(Vectors, MD5_RFC1321) {
  EXPECT_EQ(H(Algo::MD5, ""), "d41d8cd98f00b204e9800998ecf8427e");
  EXPECT_EQ(H(Algo::MD5, "a"), "0cc175b9c0f1b6a831c399e269772661");
  EXPECT_EQ(H(Algo::MD5, "abc"), "900150983cd24fb0d6963f7d28e17f72");
  EXPECT_EQ(H(Algo::MD5, "message digest"), "f96b697d7cb7938d525a2f31aaf161d0");
  EXPECT_EQ(H(Algo::MD5, "abcdefghijklmnopqrstuvwxyz"), "c3fcd3d76192e4007dfb496cca67e13b");
  EXPECT_EQ(H(Algo::MD5, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"),
            "d174ab98d277d9f5a5611c2c9f419d9f");
  EXPECT_EQ(H(Algo::MD5, hvtest::repeat("1234567890", 8)), "57edf4a22be3c955ac49da2e2107b67a");
}

TEST(Vectors, SHA1_FIPS180) {
  EXPECT_EQ(H(Algo::SHA1, ""), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
  EXPECT_EQ(H(Algo::SHA1, "abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
  EXPECT_EQ(H(Algo::SHA1, k448), "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
  EXPECT_EQ(H(Algo::SHA1, k896), "a49b2446a02c645bf419f995b67091253a04a259");
  EXPECT_EQ(H(Algo::SHA1, kMillionA), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

TEST(Vectors, SHA256_FIPS180) {
  EXPECT_EQ(H(Algo::SHA256, ""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(H(Algo::SHA256, "abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(H(Algo::SHA256, k448), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  EXPECT_EQ(H(Algo::SHA256, k896), "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
  EXPECT_EQ(H(Algo::SHA256, kMillionA), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Vectors, SHA512_FIPS180) {
  EXPECT_EQ(H(Algo::SHA512, ""),
            "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
  EXPECT_EQ(H(Algo::SHA512, "abc"),
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
  EXPECT_EQ(H(Algo::SHA512, k448),
            "204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c33596fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445");
  EXPECT_EQ(H(Algo::SHA512, k896),
            "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");
  EXPECT_EQ(H(Algo::SHA512, kMillionA),
            "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
}

TEST(Vectors, SHA3_FIPS202) {
  EXPECT_EQ(H(Algo::SHA3_256, ""), "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a");
  EXPECT_EQ(H(Algo::SHA3_256, "abc"), "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
  EXPECT_EQ(H(Algo::SHA3_256, k448), "41c0dba2a9d6240849100376a8235e2c82e1b9998a999e21db32dd97496d3376");
  EXPECT_EQ(H(Algo::SHA3_512, ""),
            "a69f73cca23a9ac5c8b567dc185a756e97c982164fe25859e0d1dcc1475c80a615b2123af1f5f94c11e3e9402c3ac558f500199d95b6d3e301758586281dcd26");
  EXPECT_EQ(H(Algo::SHA3_512, "abc"),
            "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0");
}

TEST(Vectors, HMAC_RFC4231) {
  // Test case 1
  const std::string key1(20, '\x0b');
  EXPECT_EQ(H(Algo::HMAC_SHA256, "Hi There", key1), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  EXPECT_EQ(H(Algo::HMAC_SHA512, "Hi There", key1),
            "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cdedaa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854");
  // Test case 2
  EXPECT_EQ(H(Algo::HMAC_SHA256, "what do ya want for nothing?", "Jefe"),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  EXPECT_EQ(H(Algo::HMAC_SHA512, "what do ya want for nothing?", "Jefe"),
            "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737");
  // Test case 6: key longer than the block size
  const std::string key6(131, '\xaa');
  EXPECT_EQ(H(Algo::HMAC_SHA256, "Test Using Larger Than Block-Size Key - Hash Key First", key6),
            "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

TEST(Vectors, KeyedWithoutKeyIsRejected) {
  EXPECT_THROW(hv::make_hasher(Algo::HMAC_SHA256), hv::Error);
}

TEST(Vectors, CRC_CheckValues) {
  EXPECT_EQ(H(Algo::CRC32, "123456789"), "cbf43926");
  EXPECT_EQ(H(Algo::CRC32C, "123456789"), "e3069283");
  EXPECT_EQ(H(Algo::CRC32, ""), "00000000");
}

TEST(Vectors, Incremental_MatchesOneShot) {
  const std::string data = hvtest::random_bytes(300'000, 7);
  for (const auto& info : hv::all_algorithms()) {
    const std::string key = info.keyed ? "secret key" : "";
    EXPECT_EQ(H_incremental(info.id, data, key), H(info.id, data, key)) << info.name;
  }
}

TEST(Vectors, BLAKE3_Official) {
  std::ifstream in(HV_BLAKE3_VECTORS, std::ios::binary);
  ASSERT_TRUE(in) << "missing " << HV_BLAKE3_VECTORS;
  const auto doc = nlohmann::json::parse(in);
  const auto& cases = doc.at("cases");
  ASSERT_GT(cases.size(), 30u);
  for (const auto& c : cases) {
    const size_t len = c.at("input_len").get<size_t>();
    std::string input(len, '\0');
    for (size_t i = 0; i < len; ++i) input[i] = static_cast<char>(i % 251);
    const std::string expected = c.at("hash").get<std::string>().substr(0, 64);  // extended output; first 32 bytes
    EXPECT_EQ(H(Algo::BLAKE3, input), expected) << "len " << len;
    EXPECT_EQ(H_incremental(Algo::BLAKE3, input), expected) << "len " << len;
  }
}

TEST(Vectors, BLAKE3_LargeInputUsesParallelPathCorrectly) {
  // 1 MiB+ triggers update_tbb; result must equal the serial reference computed in 1-byte-ish steps.
  const std::string data = hvtest::random_bytes((1u << 20) + 12345, 99);
  auto h = hv::make_hasher(Algo::BLAKE3);
  h->update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  EXPECT_EQ(hv::to_hex(h->finish()), H_incremental(Algo::BLAKE3, data));
}

namespace {
std::vector<uint8_t> xxh_test_buffer(size_t len) {
  std::vector<uint8_t> buf(len);
  uint64_t byte_gen = 2654435761U;
  for (size_t i = 0; i < len; ++i) {
    buf[i] = static_cast<uint8_t>(byte_gen >> 56);
    byte_gen *= 11400714785074694797ULL;
  }
  return buf;
}
}  // namespace

TEST(Vectors, XXH3_Official) {
  for (const auto& v : kXxh3_64Vectors) {
    const auto buf = xxh_test_buffer(v.len);
    EXPECT_EQ(hv::to_hex(hv::hash_bytes(Algo::XXH3_64, buf)), v.hex) << "xxh3-64 len " << v.len;
  }
  for (const auto& v : kXxh3_128Vectors) {
    const auto buf = xxh_test_buffer(v.len);
    EXPECT_EQ(hv::to_hex(hv::hash_bytes(Algo::XXH3_128, buf)), v.hex) << "xxh3-128 len " << v.len;
  }
}

TEST(Vectors, Registry) {
  EXPECT_EQ(hv::all_algorithms().size(), static_cast<size_t>(Algo::Count_));
  for (const auto& info : hv::all_algorithms()) {
    EXPECT_EQ(hv::parse_algo(info.key), info.id);
    const std::string key = info.keyed ? "k" : "";
    // TLSH needs 50+ varied bytes; it has no digest for "x".
    const std::string input = info.family == hv::AlgoFamily::Fuzzy ? hvtest::random_bytes(512, 1) : "x";
    EXPECT_EQ(hv::hash_bytes(info.id, bytes_of(input), bytes_of(key)).size() * 8, static_cast<size_t>(info.bits)) << info.name;
  }
  EXPECT_EQ(hv::parse_algo("SHA-256"), Algo::SHA256);
  EXPECT_EQ(hv::parse_algo("Sha3-256"), Algo::SHA3_256);
  EXPECT_FALSE(hv::parse_algo("rot13").has_value());
  EXPECT_FALSE(hv::crypto_library_versions().empty());
}

TEST(Text, HexAndUtf8) {
  EXPECT_EQ(hv::normalize_hex("A3:F1 c0-9E"), "a3f1c09e");
  EXPECT_FALSE(hv::from_hex("abc").has_value());
  EXPECT_FALSE(hv::from_hex("zz").has_value());
  EXPECT_EQ(hv::from_hex("00ff")->at(1), 0xFF);
  const std::string hindi = "\xE0\xA4\xB9\xE0\xA4\xBF\xE0\xA4\x82\xE0\xA4\xA6\xE0\xA5\x80 \xF0\x9F\x98\x80";
  EXPECT_TRUE(hv::is_valid_utf8(hindi));
  EXPECT_EQ(hv::wide_to_utf8(hv::utf8_to_wide(hindi)), hindi);
  EXPECT_FALSE(hv::is_valid_utf8("\xC0\x80"));
  EXPECT_THROW(hv::utf8_to_wide("\xFF"), hv::Error);
  const auto ext = hv::to_extended_path(L"C:\\a\\..\\b\\c.txt");
  EXPECT_EQ(ext, L"\\\\?\\C:\\b\\c.txt");
  EXPECT_EQ(hv::strip_extended_prefix(ext).wstring(), L"C:\\b\\c.txt");
  EXPECT_EQ(hv::to_extended_path(L"\\\\server\\share\\x"), L"\\\\?\\UNC\\server\\share\\x");
}
