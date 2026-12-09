#include "hashvault/log.h"

#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <cstdio>
#include <mutex>

#include "hashvault/text.h"

namespace hv::log {
namespace {
std::mutex g_m;
std::shared_ptr<spdlog::logger> g_logger;
std::filesystem::path g_file;

// Rotating file sink that opens files with wide-character APIs, so a log folder under
// a non-ASCII Windows user name (e.g. Hindi) works. Keeps `max_files` old logs.
class WideRotatingSink final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  WideRotatingSink(std::filesystem::path file, size_t max_size, size_t max_files)
      : file_(std::move(file)), max_size_(max_size), max_files_(max_files) {
    open();
  }
  ~WideRotatingSink() override {
    if (f_) std::fclose(f_);
  }

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    spdlog::memory_buf_t buf;
    formatter_->format(msg, buf);
    if (size_ + buf.size() > max_size_) rotate();
    if (!f_) return;
    std::fwrite(buf.data(), 1, buf.size(), f_);
    size_ += buf.size();
  }
  void flush_() override {
    if (f_) std::fflush(f_);
  }

 private:
  void open() {
    f_ = _wfsopen(file_.c_str(), L"ab", _SH_DENYWR);
    if (!f_) throw spdlog::spdlog_ex("cannot open log file");
    std::fseek(f_, 0, SEEK_END);
    size_ = static_cast<size_t>(std::ftell(f_));
  }
  std::filesystem::path numbered(size_t i) const {
    auto p = file_;
    p.replace_extension(L"." + std::to_wstring(i) + file_.extension().native());
    return p;
  }
  void rotate() {
    if (f_) std::fclose(f_);
    f_ = nullptr;
    std::error_code ec;
    std::filesystem::remove(numbered(max_files_), ec);
    for (size_t i = max_files_; i > 1; --i) std::filesystem::rename(numbered(i - 1), numbered(i), ec);
    std::filesystem::rename(file_, numbered(1), ec);
    try {
      open();
    } catch (const spdlog::spdlog_ex&) {
      f_ = nullptr;
    }
  }

  std::filesystem::path file_;
  size_t max_size_, max_files_;
  std::FILE* f_ = nullptr;
  size_t size_ = 0;
};
}  // namespace

void init(const std::filesystem::path& log_dir, bool verbose) {
  std::lock_guard lk(g_m);
  if (g_logger) return;
  std::vector<spdlog::sink_ptr> sinks;
  std::error_code ec;
  std::filesystem::create_directories(log_dir, ec);
  g_file = log_dir / L"engine.log";
  try {
    auto file = std::make_shared<WideRotatingSink>(g_file, 10 * 1024 * 1024, 5);
    file->set_level(verbose ? spdlog::level::debug : spdlog::level::info);
    sinks.push_back(file);
  } catch (const spdlog::spdlog_ex&) {
    g_file.clear();  // log directory not writable: keep going with stderr only
  }
  // stderr carries warnings for the parent process; stdout is reserved for JSON-RPC.
  auto err = std::make_shared<spdlog::sinks::stderr_color_sink_mt>(spdlog::color_mode::never);
  err->set_level(spdlog::level::warn);
  sinks.push_back(err);
  g_logger = std::make_shared<spdlog::logger>("hv", sinks.begin(), sinks.end());
  g_logger->set_level(verbose ? spdlog::level::debug : spdlog::level::info);
  // The message itself is a JSON fragment ("event":...,fields...), so the line is valid JSON.
  g_logger->set_pattern(R"({"ts":"%Y-%m-%dT%H:%M:%S.%eZ","level":"%l","tid":%t,%v})", spdlog::pattern_time_type::utc);
  g_logger->flush_on(spdlog::level::warn);
  spdlog::flush_every(std::chrono::seconds(2));
}

std::filesystem::path current_log_file() {
  std::lock_guard lk(g_m);
  return g_file;
}

void write(Level lvl, std::string_view event, const nlohmann::json& fields) {
  std::shared_ptr<spdlog::logger> lg;
  {
    std::lock_guard lk(g_m);
    lg = g_logger;
  }
  if (!lg) return;
  const auto sl = lvl == Level::Debug  ? spdlog::level::debug
                  : lvl == Level::Info ? spdlog::level::info
                  : lvl == Level::Warn ? spdlog::level::warn
                                       : spdlog::level::err;
  if (!lg->should_log(sl)) return;
  std::string body = "\"event\":" + nlohmann::json(std::string(event)).dump();
  if (fields.is_object()) {
    for (auto it = fields.begin(); it != fields.end(); ++it) {
      body += ",";
      body += nlohmann::json(it.key()).dump();
      body += ":";
      body += it.value().dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
  }
  lg->log(sl, body);
}

void flush() {
  std::lock_guard lk(g_m);
  if (g_logger) g_logger->flush();
}

}  // namespace hv::log
