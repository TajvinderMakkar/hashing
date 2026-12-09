#pragma once
// Error model. Internally the engine throws hv::Error; every per-file / per-item
// failure is caught at the item boundary, recorded with a plain-language message,
// and the job continues.
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hv {

enum class ErrorCode : uint16_t {
  Ok = 0,
  InvalidArgument,
  NotFound,
  AccessDenied,
  InUse,            // sharing / lock violation
  PathTooLong,
  NetworkError,
  DeviceError,      // bad sector, CRC error, device removed
  ReadError,
  WriteError,
  DiskFull,
  Corrupt,          // malformed input (manifest, archive, image...)
  Unsupported,
  Cancelled,
  ChangedDuringRead,
  Internal,
};

std::string_view error_code_name(ErrorCode code);

class Error : public std::runtime_error {
 public:
  Error(ErrorCode code, std::string message)
      : std::runtime_error(std::move(message)), code_(code) {}
  ErrorCode code() const noexcept { return code_; }

 private:
  ErrorCode code_;
};

// Maps a Win32 error code (GetLastError) to an hv::Error with a plain-language
// message that names the file. `what` describes the attempted action.
Error win32_error(uint32_t win32_code, std::string_view action, std::string_view path_utf8);

}  // namespace hv
