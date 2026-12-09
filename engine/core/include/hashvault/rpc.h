#pragma once
// JSON-RPC 2.0 over stdin/stdout, one UTF-8 JSON message per line.
// The original stdout/stdin handles are taken over for the protocol and the C runtime's
// stdout/stdin are pointed at NUL, so library output can never corrupt the stream.
#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hv {

class RpcServer {
 public:
  using json = nlohmann::json;
  using Handler = std::function<json(const json& params)>;

  static constexpr int kProtocolVersion = 1;
  static constexpr size_t kMaxMessageBytes = 64u << 20;

  RpcServer();
  ~RpcServer();
  // Takes over the process's standard handles for the protocol. Call once, early in main(),
  // before anything else can write to stdout.
  void attach_stdio();

  void on(const std::string& method, Handler h);
  void notify(const std::string& method, const json& params);  // thread-safe
  // Reads requests until stdin closes or shutdown() is called. Returns when done.
  void run();
  void shutdown();

  // Builds the response for one raw line (exposed for tests).
  json handle_line(const std::string& line, bool* is_notification);

 private:
  void write_line(const std::string& s);
  void worker_loop();

  void* in_ = nullptr;
  void* out_ = nullptr;
  std::atomic<unsigned long> reader_thread_id_{0};
  std::mutex out_m_;
  std::map<std::string, Handler> handlers_;
  std::atomic<bool> stopping_{false};

  std::mutex q_m_;
  std::condition_variable q_cv_;
  std::deque<std::string> queue_;
  std::vector<std::thread> workers_;
};

}  // namespace hv
