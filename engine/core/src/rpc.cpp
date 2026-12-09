#include "hashvault/rpc.h"

#include <fcntl.h>
#include <io.h>

#include <cstdio>

#include "hashvault/error.h"
#include "hashvault/log.h"
#include "hashvault/win.h"

namespace hv {
namespace {

int app_error_code(ErrorCode c) {
  // JSON-RPC reserves -32768..-32000; application errors use 1000+.
  return 1000 + static_cast<int>(c);
}

}  // namespace

RpcServer::RpcServer() {
  const unsigned n = 4;  // enough to keep slow requests (probing a network share) from blocking others
  for (unsigned i = 0; i < n; ++i) workers_.emplace_back([this] { worker_loop(); });
}

void RpcServer::attach_stdio() {
  HANDLE proc = ::GetCurrentProcess();
  HANDLE in = nullptr, out = nullptr;
  ::DuplicateHandle(proc, ::GetStdHandle(STD_INPUT_HANDLE), proc, &in, 0, FALSE, DUPLICATE_SAME_ACCESS);
  ::DuplicateHandle(proc, ::GetStdHandle(STD_OUTPUT_HANDLE), proc, &out, 0, FALSE, DUPLICATE_SAME_ACCESS);
  in_ = in;
  out_ = out;
  // Point the CRT and Win32 standard handles at NUL.
  std::fflush(stdout);
  FILE* f = nullptr;
  freopen_s(&f, "NUL", "w", stdout);
  freopen_s(&f, "NUL", "r", stdin);
  HANDLE nul_out = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  HANDLE nul_in = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  ::SetStdHandle(STD_OUTPUT_HANDLE, nul_out);
  ::SetStdHandle(STD_INPUT_HANDLE, nul_in);
}

RpcServer::~RpcServer() {
  shutdown();
  {
    std::lock_guard lk(q_m_);
  }
  q_cv_.notify_all();
  for (auto& t : workers_)
    if (t.joinable()) t.join();
  if (in_) ::CloseHandle(static_cast<HANDLE>(in_));
  if (out_) ::CloseHandle(static_cast<HANDLE>(out_));
}

void RpcServer::on(const std::string& method, Handler h) { handlers_[method] = std::move(h); }

void RpcServer::write_line(const std::string& s) {
  std::lock_guard lk(out_m_);
  if (!out_) return;
  std::string line = s;
  line.push_back('\n');
  size_t off = 0;
  while (off < line.size()) {
    DWORD n = 0;
    if (!::WriteFile(static_cast<HANDLE>(out_), line.data() + off, static_cast<DWORD>(line.size() - off), &n, nullptr)) {
      // The parent closed the pipe: nobody is listening any more.
      out_ = nullptr;
      shutdown();
      return;
    }
    off += n;
  }
}

void RpcServer::notify(const std::string& method, const json& params) {
  json msg = {{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
  write_line(msg.dump(-1, ' ', false, json::error_handler_t::replace));
}

RpcServer::json RpcServer::handle_line(const std::string& line, bool* is_notification) {
  *is_notification = false;
  json req = json::parse(line, nullptr, false);
  auto error = [](const json& id, int code, const std::string& msg, const json& data = nullptr) {
    json e = {{"code", code}, {"message", msg}};
    if (!data.is_null()) e["data"] = data;
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", e}};
  };
  if (req.is_discarded()) return error(nullptr, -32700, "Parse error: the message is not valid JSON.");
  if (!req.is_object() || req.value("jsonrpc", "") != "2.0" || !req.contains("method") || !req["method"].is_string())
    return error(req.is_object() && req.contains("id") ? req["id"] : json(nullptr), -32600, "Invalid request.");
  const bool has_id = req.contains("id");
  const json id = has_id ? req["id"] : json(nullptr);
  if (has_id && !(id.is_string() || id.is_number_integer() || id.is_null()))
    return error(nullptr, -32600, "Invalid request id.");
  *is_notification = !has_id;
  const std::string method = req["method"].get<std::string>();
  const json params = req.contains("params") ? req["params"] : json::object();
  if (!params.is_object() && !params.is_array()) return error(id, -32602, "Params must be an object.");
  auto it = handlers_.find(method);
  if (it == handlers_.end()) return error(id, -32601, "Unknown method \"" + method + "\".");
  try {
    json result = it->second(params.is_object() ? params : json::object());
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
  } catch (const Error& e) {
    const int code = e.code() == ErrorCode::InvalidArgument ? -32602 : app_error_code(e.code());
    if (e.code() != ErrorCode::InvalidArgument && e.code() != ErrorCode::NotFound)
      log::warn("rpc.error", {{"method", method}, {"kind", std::string(error_code_name(e.code()))}, {"error", e.what()}});
    return error(id, code, e.what(), {{"kind", std::string(error_code_name(e.code()))}});
  } catch (const json::exception& e) {
    return error(id, -32602, std::string("Invalid parameters: ") + e.what(), {{"kind", "InvalidArgument"}});
  } catch (const std::exception& e) {
    log::error("rpc.internal_error", {{"method", method}, {"error", e.what()}});
    return error(id, -32603, std::string("Internal error: ") + e.what(), {{"kind", "Internal"}});
  }
}

void RpcServer::worker_loop() {
  for (;;) {
    std::string line;
    {
      std::unique_lock lk(q_m_);
      q_cv_.wait(lk, [&] { return stopping_ || !queue_.empty(); });
      if (queue_.empty()) return;  // stopping and drained
      line = std::move(queue_.front());
      queue_.pop_front();
    }
    bool notification = false;
    json resp = handle_line(line, &notification);
    if (!notification) write_line(resp.dump(-1, ' ', false, json::error_handler_t::replace));
  }
}

void RpcServer::run() {
  if (!in_) throw Error(ErrorCode::Internal, "attach_stdio() was not called");
  reader_thread_id_ = ::GetCurrentThreadId();
  std::string buf;
  std::vector<char> chunk(64 * 1024);
  bool discarding = false;  // inside an oversized message
  while (!stopping_) {
    DWORD n = 0;
    if (!::ReadFile(static_cast<HANDLE>(in_), chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr) || n == 0)
      break;  // EOF: the parent process exited or closed our stdin
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
      if (chunk[i] != '\n') continue;
      if (!discarding) {
        buf.append(chunk.data() + start, i - start);
        if (!buf.empty() && buf.back() == '\r') buf.pop_back();
        if (!buf.empty()) {
          std::lock_guard lk(q_m_);
          queue_.push_back(std::move(buf));
          q_cv_.notify_one();
        }
      }
      buf.clear();
      discarding = false;
      start = i + 1;
    }
    if (!discarding) buf.append(chunk.data() + start, n - start);
    if (buf.size() > kMaxMessageBytes) {
      buf.clear();
      discarding = true;
      write_line(json{{"jsonrpc", "2.0"}, {"id", nullptr},
                      {"error", {{"code", -32600}, {"message", "Message too large."}}}}.dump());
    }
  }
  shutdown();
}

void RpcServer::shutdown() {
  stopping_ = true;
  q_cv_.notify_all();
  // Unblock the synchronous ReadFile in run().
  const DWORD tid = reader_thread_id_.load();
  if (tid != 0 && tid != ::GetCurrentThreadId()) {
    if (HANDLE t = ::OpenThread(THREAD_TERMINATE, FALSE, tid)) {
      ::CancelSynchronousIo(t);
      ::CloseHandle(t);
    }
  }
}

}  // namespace hv
