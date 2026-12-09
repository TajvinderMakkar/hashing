#include <gtest/gtest.h>

#include "hashvault/error.h"
#include "hashvault/rpc.h"
#include "hashvault/service.h"
#include "hashvault/text.h"
#include "test_util.h"

using json = nlohmann::json;

namespace {
json call(hv::RpcServer& rpc, const json& req, bool* notif = nullptr) {
  bool n = false;
  auto r = rpc.handle_line(req.dump(), &n);
  if (notif) *notif = n;
  return r;
}
}  // namespace

TEST(Rpc, ProtocolErrors) {
  hv::RpcServer rpc;
  rpc.on("echo", [](const json& p) { return p; });
  rpc.on("boom", [](const json&) -> json { throw hv::Error(hv::ErrorCode::NotFound, "gone"); });
  rpc.on("bad", [](const json&) -> json { throw hv::Error(hv::ErrorCode::InvalidArgument, "nope"); });
  bool n = false;

  auto r = rpc.handle_line("{not json", &n);
  EXPECT_EQ(r["error"]["code"], -32700);
  EXPECT_TRUE(r["id"].is_null());

  r = call(rpc, {{"jsonrpc", "1.0"}, {"id", 1}, {"method", "echo"}});
  EXPECT_EQ(r["error"]["code"], -32600);

  r = call(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "missing"}});
  EXPECT_EQ(r["error"]["code"], -32601);
  EXPECT_EQ(r["id"], 2);

  r = call(rpc, {{"jsonrpc", "2.0"}, {"id", "s"}, {"method", "echo"}, {"params", 5}});
  EXPECT_EQ(r["error"]["code"], -32602);

  r = call(rpc, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "echo"}, {"params", {{"x", "नमस्ते"}}}});
  EXPECT_EQ(r["result"]["x"], "नमस्ते");

  r = call(rpc, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "boom"}});
  EXPECT_EQ(r["error"]["code"], 1000 + static_cast<int>(hv::ErrorCode::NotFound));
  EXPECT_EQ(r["error"]["data"]["kind"], "NotFound");
  EXPECT_EQ(r["error"]["message"], "gone");

  r = call(rpc, {{"jsonrpc", "2.0"}, {"id", 5}, {"method", "bad"}});
  EXPECT_EQ(r["error"]["code"], -32602);

  call(rpc, {{"jsonrpc", "2.0"}, {"method", "echo"}}, &n);
  EXPECT_TRUE(n);
}

class ServiceTest : public ::testing::Test {
 protected:
  ServiceTest() : svc(hv::ServiceConfig{t / L"data", "test"}, rpc) {}
  json ok(const std::string& method, const json& params) {
    const auto r = call(rpc, {{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}, {"params", params}});
    EXPECT_FALSE(r.contains("error")) << method << ": " << r.dump();
    return r.value("result", json());
  }
  json err(const std::string& method, const json& params) {
    const auto r = call(rpc, {{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}, {"params", params}});
    EXPECT_TRUE(r.contains("error")) << method;
    return r.value("error", json());
  }
  hvtest::TempDir t;
  hv::RpcServer rpc;
  hv::Service svc;
  int id = 0;
};

TEST_F(ServiceTest, EngineInfoAndAlgorithms) {
  const auto info = ok("engine.info", json::object());
  EXPECT_EQ(info.at("protocolVersion"), hv::RpcServer::kProtocolVersion);
  EXPECT_EQ(info.at("version"), "test");
  const auto algos = ok("algorithms.list", json::object());
  EXPECT_EQ(algos.size(), static_cast<size_t>(hv::Algo::Count_));
}

TEST_F(ServiceTest, HashText) {
  const auto r = ok("hash.text", {{"text", "abc"}, {"algorithms", {"sha256", "crc32"}}});
  EXPECT_EQ(r.at("digests").at("sha256"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(r.at("digests").at("crc32"), "352441c2");
  const auto h = ok("hash.text", {{"text", "what do ya want for nothing?"}, {"algorithms", {"hmac-sha256"}},
                                  {"hmacKey", {{"encoding", "utf8"}, {"value", "Jefe"}}}});
  EXPECT_EQ(h.at("digests").at("hmac-sha256"), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  const auto hx = ok("hash.text", {{"text", "what do ya want for nothing?"}, {"algorithms", {"hmac-sha256"}},
                                   {"hmacKey", {{"encoding", "hex"}, {"value", "4a656665"}}}});
  EXPECT_EQ(hx.at("digests"), h.at("digests"));
  EXPECT_EQ(err("hash.text", {{"text", "x"}, {"algorithms", {"hmac-sha256"}}}).at("code"), -32602);
  EXPECT_EQ(err("hash.text", {{"text", "x"}, {"algorithms", {"rot13"}}}).at("code"), -32602);
}

TEST_F(ServiceTest, ProbeAndJobRoundTrip) {
  hvtest::write_file(t / L"f.txt", "abc");
  const auto probe = ok("fs.probe", {{"paths", {hv::path_to_utf8(t / L"f.txt")}}});
  ASSERT_EQ(probe.size(), 1u);

  const auto started = ok("job.start", {{"kind", "file_hash"},
                                        {"params", {{"inputs", {hv::path_to_utf8(t / L"f.txt")}}, {"algorithms", {"sha256"}}}}});
  const int64_t job = started.at("id").get<int64_t>();
  ASSERT_TRUE(hvtest::wait_until([&] { return ok("job.get", {{"jobId", job}}).at("state") == "completed"; }));
  const auto res = ok("job.results", {{"jobId", job}, {"offset", 0}, {"limit", 10}});
  ASSERT_EQ(res.at("items").size(), 1u);
  EXPECT_EQ(res.at("items")[0].at("digests").at("sha256"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_TRUE(ok("audit.verify", json::object()).at("valid").get<bool>());
  EXPECT_EQ(err("job.get", {{"jobId", 999999}}).at("data").at("kind"), "NotFound");
}
