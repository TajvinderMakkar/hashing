#include "hashvault/file_reader.h"

#include <memory>

#include "hashvault/error.h"
#include "hashvault/text.h"

namespace hv {
namespace {

FileIdentity query_identity(HANDLE h, const std::filesystem::path& requested) {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info))
    throw win32_error(::GetLastError(), "read information about", path_to_utf8(requested));
  FileIdentity id;
  id.size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  id.mtime = filetime_to_int64(info.ftLastWriteTime);
  id.volume_serial = info.dwVolumeSerialNumber;
  id.file_index = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
  id.attributes = info.dwFileAttributes;

  // Canonical path (real case, resolved 8.3 names). Fall back to the requested path.
  std::wstring buf(1024, L'\0');
  DWORD n = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED);
  if (n >= buf.size()) {
    buf.resize(n + 1);
    n = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED);
  }
  if (n > 0 && n < buf.size()) {
    buf.resize(n);
    id.path = strip_extended_prefix(std::filesystem::path(buf));
  } else {
    id.path = strip_extended_prefix(std::filesystem::path(to_extended_path(requested)));
  }
  return id;
}

struct Slot {
  std::unique_ptr<uint8_t[]> buf;
  OVERLAPPED ov{};
  UniqueHandle event;
  bool pending = false;
  bool eof = false;
};

}  // namespace

InputFile InputFile::open(const std::filesystem::path& p) {
  const std::wstring ext = to_extended_path(p);
  const std::string shown = path_to_utf8(strip_extended_prefix(std::filesystem::path(ext)));

  const DWORD attrs = ::GetFileAttributesW(ext.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) throw win32_error(::GetLastError(), "open", shown);
  if (attrs & FILE_ATTRIBUTE_DIRECTORY) throw Error(ErrorCode::InvalidArgument, "\"" + shown + "\" is a folder, not a file.");
  // Reading a cloud placeholder (OneDrive "online-only") would trigger a download.
  if (attrs & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_OFFLINE))
    throw Error(ErrorCode::Unsupported, "\"" + shown +
                                            "\" is stored online only (cloud placeholder). Make it available on this "
                                            "device first, then hash it.");

  HANDLE h = ::CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) throw win32_error(::GetLastError(), "open", shown);

  InputFile f;
  f.h_.reset(h);
  f.id_ = query_identity(h, p);
  return f;
}

uint64_t InputFile::read_all(size_t chunk, JobControl* ctl, const Sink& sink) {
  if (chunk == 0 || chunk > (1u << 30)) throw Error(ErrorCode::InvalidArgument, "Invalid chunk size");
  const std::string shown = path_to_utf8(id_.path);

  // A file smaller than the chunk needs only a buffer one byte larger than itself: the read
  // comes back short, which ends the loop without another read. Buffers are not zero-filled.
  // (Allocating and clearing two 4 MiB buffers per file made small files ~2 ms each.)
  if (id_.size < chunk) chunk = std::max<size_t>(4096, (static_cast<size_t>(id_.size) + 1 + 4095) & ~size_t{4095});
  Slot slots[2];
  for (auto& s : slots) {
    s.buf = std::make_unique_for_overwrite<uint8_t[]>(chunk);
    s.event.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!s.event.valid()) throw win32_error(::GetLastError(), "read", shown);
  }

  // Outstanding reads must complete (or be cancelled) before buffers are freed,
  // including when sink() or checkpoint() throws.
  struct Drain {
    HANDLE h;
    Slot* slots;
    ~Drain() {
      for (int i = 0; i < 2; ++i) {
        if (!slots[i].pending) continue;
        ::CancelIoEx(h, &slots[i].ov);
        DWORD n = 0;
        ::GetOverlappedResult(h, &slots[i].ov, &n, TRUE);
        slots[i].pending = false;
      }
    }
  } drain{h_.get(), slots};

  auto issue = [&](Slot& s, uint64_t offset) {
    s.ov = OVERLAPPED{};
    s.ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
    s.ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    s.ov.hEvent = s.event.get();
    s.eof = false;
    if (!::ReadFile(h_.get(), s.buf.get(), static_cast<DWORD>(chunk), nullptr, &s.ov)) {
      const DWORD e = ::GetLastError();
      if (e == ERROR_HANDLE_EOF) {
        s.eof = true;
        return;
      }
      if (e != ERROR_IO_PENDING) throw win32_error(e, "read", shown);
    }
    s.pending = true;
  };
  auto wait = [&](Slot& s) -> DWORD {
    if (s.eof) return 0;
    DWORD n = 0;
    const BOOL ok = ::GetOverlappedResult(h_.get(), &s.ov, &n, TRUE);
    s.pending = false;
    if (!ok) {
      const DWORD e = ::GetLastError();
      if (e == ERROR_HANDLE_EOF) return 0;
      throw win32_error(e, "read", shown);
    }
    return n;
  };

  uint64_t offset = 0;
  int cur = 0;
  issue(slots[cur], 0);
  for (;;) {
    const DWORD n = wait(slots[cur]);
    if (n == 0) break;
    const bool full = (n == chunk);
    if (full) issue(slots[cur ^ 1], offset + n);  // read ahead while this chunk is hashed
    if (ctl) ctl->checkpoint();
    sink(std::span<const uint8_t>(slots[cur].buf.get(), n));
    offset += n;
    if (!full) break;  // short read = end of file
    cur ^= 1;
  }
  return offset;
}

bool InputFile::changed_since_open() const {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h_.get(), &info)) return true;
  const uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  return size != id_.size || filetime_to_int64(info.ftLastWriteTime) != id_.mtime;
}

}  // namespace hv
