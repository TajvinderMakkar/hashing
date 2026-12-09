#include "hashvault/error.h"

#include "hashvault/win.h"

namespace hv {

std::string_view error_code_name(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::NotFound: return "NotFound";
    case ErrorCode::AccessDenied: return "AccessDenied";
    case ErrorCode::InUse: return "InUse";
    case ErrorCode::PathTooLong: return "PathTooLong";
    case ErrorCode::NetworkError: return "NetworkError";
    case ErrorCode::DeviceError: return "DeviceError";
    case ErrorCode::ReadError: return "ReadError";
    case ErrorCode::WriteError: return "WriteError";
    case ErrorCode::DiskFull: return "DiskFull";
    case ErrorCode::Corrupt: return "Corrupt";
    case ErrorCode::Unsupported: return "Unsupported";
    case ErrorCode::Cancelled: return "Cancelled";
    case ErrorCode::ChangedDuringRead: return "ChangedDuringRead";
    case ErrorCode::Internal: return "Internal";
  }
  return "Internal";
}

Error win32_error(uint32_t code, std::string_view action, std::string_view path) {
  const std::string p = "\"" + std::string(path) + "\"";
  const std::string act(action);
  switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_DRIVE:
      return Error(ErrorCode::NotFound, "Not found: " + p + ". It may have been moved, renamed or deleted.");
    case ERROR_ACCESS_DENIED:
    case ERROR_PRIVILEGE_NOT_HELD:
      return Error(ErrorCode::AccessDenied,
                   "Access denied: " + p + ". Your Windows account does not have permission to " + act + " it.");
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
      return Error(ErrorCode::InUse,
                   "File is in use by another program: " + p + ". Close the program that has it open and try again.");
    case ERROR_FILENAME_EXCED_RANGE:
    case ERROR_BUFFER_OVERFLOW:
      return Error(ErrorCode::PathTooLong, "Path is too long for this drive or file system: " + p + ".");
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case ERROR_NETNAME_DELETED:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_NETWORK_BUSY:
    case ERROR_BAD_NET_RESP:
    case ERROR_SEM_TIMEOUT:
    case ERROR_CONNECTION_ABORTED:
    case ERROR_HOST_UNREACHABLE:
      return Error(ErrorCode::NetworkError,
                   "Network location could not be reached while trying to " + act + " " + p +
                       ". Check the network connection and that the share is available.");
    case ERROR_CRC:
    case ERROR_IO_DEVICE:
    case ERROR_SECTOR_NOT_FOUND:
    case ERROR_DEVICE_HARDWARE_ERROR:
    case ERROR_FILE_CORRUPT:
    case ERROR_DISK_CORRUPT:
      return Error(ErrorCode::DeviceError,
                   "The drive reported a read error (possible damaged media) while trying to " + act + " " + p + ".");
    case ERROR_NOT_READY:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_DEVICE_REMOVED:
    case ERROR_NO_MEDIA_IN_DRIVE:
      return Error(ErrorCode::DeviceError, "The drive holding " + p + " is not available (disconnected or not ready).");
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
      return Error(ErrorCode::DiskFull, "The disk is full while trying to " + act + " " + p + ".");
    case ERROR_CANT_ACCESS_FILE:
    case ERROR_CANT_RESOLVE_FILENAME:
      return Error(ErrorCode::AccessDenied,
                   "Windows cannot access " + p + " (it may be a link, a cloud placeholder or a special file).");
    default: {
      wchar_t* msg = nullptr;
      ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
      std::string text;
      if (msg) {
        const int n = ::WideCharToMultiByte(CP_UTF8, 0, msg, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
          text.resize(static_cast<size_t>(n - 1));
          ::WideCharToMultiByte(CP_UTF8, 0, msg, -1, text.data(), n, nullptr, nullptr);
        }
        ::LocalFree(msg);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '.'))
          text.pop_back();
      }
      return Error(ErrorCode::ReadError, "Could not " + act + " " + p + ": " + (text.empty() ? "error" : text) +
                                             " (Windows error " + std::to_string(code) + ").");
    }
  }
}

}  // namespace hv
