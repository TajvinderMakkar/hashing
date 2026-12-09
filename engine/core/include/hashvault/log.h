#pragma once
// Structured logging: one JSON object per line in %LOCALAPPDATA%\HashVault\logs\engine.log
// (rotating, 5 x 10 MB). Messages are an event name plus fields:
//   hv::log::info("job.started", {{"job", id}, {"files", n}});
// Secrets (HMAC keys) must never be passed to the logger.
#include <nlohmann/json.hpp>

#include <filesystem>
#include <string_view>

namespace hv::log {

enum class Level { Debug, Info, Warn, Error };

// Installs the rotating file sink (and stderr for warnings and errors). Safe to call once.
void init(const std::filesystem::path& log_dir, bool verbose);
std::filesystem::path current_log_file();

void write(Level lvl, std::string_view event, const nlohmann::json& fields = nlohmann::json::object());
inline void debug(std::string_view e, const nlohmann::json& f = nlohmann::json::object()) { write(Level::Debug, e, f); }
inline void info(std::string_view e, const nlohmann::json& f = nlohmann::json::object()) { write(Level::Info, e, f); }
inline void warn(std::string_view e, const nlohmann::json& f = nlohmann::json::object()) { write(Level::Warn, e, f); }
inline void error(std::string_view e, const nlohmann::json& f = nlohmann::json::object()) { write(Level::Error, e, f); }

void flush();

}  // namespace hv::log
