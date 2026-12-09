#include "hashvault/probe.h"

#include <array>
#include <chrono>
#include <cstring>

#include "hashvault/error.h"
#include "hashvault/file_hash.h"
#include "hashvault/json_views.h"
#include "hashvault/text.h"
#include "hashvault/walker.h"
#include "hashvault/win.h"

namespace hv {
namespace {

struct Detected {
  const char* type;
  const char* label;
  const char* category;
};

bool starts(const std::string& b, size_t off, std::string_view sig) {
  return b.size() >= off + sig.size() && std::memcmp(b.data() + off, sig.data(), sig.size()) == 0;
}

std::wstring lower_ext(const std::filesystem::path& p) {
  std::wstring e = p.extension().native();
  for (auto& c : e) c = static_cast<wchar_t>(::towlower(c));
  return e;
}

Detected detect(const std::string& head, const std::string& iso_block, const std::filesystem::path& p, uint64_t size) {
  using namespace std::string_view_literals;
  if (starts(head, 0, "\x89PNG\r\n\x1a\n"sv)) return {"png", "PNG Image", "image"};
  if (starts(head, 0, "\xFF\xD8\xFF"sv)) return {"jpeg", "JPEG Image", "image"};
  if (starts(head, 0, "GIF87a"sv) || starts(head, 0, "GIF89a"sv)) return {"gif", "GIF Image", "image"};
  if (starts(head, 0, "RIFF"sv) && starts(head, 8, "WEBP"sv)) return {"webp", "WebP Image", "image"};
  if (starts(head, 0, "RIFF"sv) && starts(head, 8, "AVI "sv)) return {"avi", "AVI Video", "video"};
  if (starts(head, 0, "RIFF"sv) && starts(head, 8, "WAVE"sv)) return {"wav", "WAV Audio", "audio"};
  if (starts(head, 0, "BM"sv) && head.size() >= 26) return {"bmp", "BMP Image", "image"};
  if (starts(head, 0, "II*\0"sv) || starts(head, 0, "MM\0*"sv)) return {"tiff", "TIFF Image", "image"};
  if (starts(head, 4, "ftyp"sv) && head.size() >= 12) {
    const std::string brand = head.substr(8, 4);
    if (brand == "heic" || brand == "heix" || brand == "mif1" || brand == "msf1" || brand == "heim" || brand == "heis")
      return {"heic", "HEIC/HEIF Image", "image"};
    if (brand == "avif") return {"avif", "AVIF Image", "image"};
    if (brand == "qt  ") return {"mov", "QuickTime Video", "video"};
    if (brand == "M4A " || brand == "M4B ") return {"m4a", "MPEG-4 Audio", "audio"};
    return {"mp4", "MP4 Video", "video"};
  }
  if (starts(head, 0, "\x1A\x45\xDF\xA3"sv)) {
    if (head.find("webm") != std::string::npos) return {"webm", "WebM Video", "video"};
    return {"mkv", "Matroska Video", "video"};
  }
  if (starts(head, 0, "\x47"sv) && head.size() > 188 && head[188] == 0x47) return {"ts", "MPEG Transport Stream", "video"};
  if (starts(head, 0, "\x00\x00\x01\xBA"sv)) return {"mpg", "MPEG Video", "video"};
  if (starts(head, 0, "ID3"sv) || starts(head, 0, "\xFF\xFB"sv)) return {"mp3", "MP3 Audio", "audio"};
  if (starts(head, 0, "fLaC"sv)) return {"flac", "FLAC Audio", "audio"};
  if (starts(head, 0, "PK\x03\x04"sv) || starts(head, 0, "PK\x05\x06"sv)) {
    const auto e = lower_ext(p);
    if (e == L".docx" || e == L".xlsx" || e == L".pptx") return {"ooxml", "Office Document", "document"};
    return {"zip", "ZIP Archive", "archive"};
  }
  if (starts(head, 0, "7z\xBC\xAF\x27\x1C"sv)) return {"7z", "7-Zip Archive", "archive"};
  if (starts(head, 0, "Rar!\x1A\x07"sv)) return {"rar", "RAR Archive", "archive"};
  if (starts(head, 0, "\x1F\x8B"sv)) return {"gz", "GZIP Archive", "archive"};
  if (starts(head, 0, "\xFD" "7zXZ\0"sv)) return {"xz", "XZ Archive", "archive"};
  if (starts(head, 0, "\x28\xB5\x2F\xFD"sv)) return {"zst", "Zstandard Archive", "archive"};
  if (starts(head, 0, "BZh"sv)) return {"bz2", "BZIP2 Archive", "archive"};
  if (starts(head, 0, "MSCF"sv)) return {"cab", "Cabinet Archive", "archive"};
  if (starts(head, 0, "EVF\x09\x0D\x0A\xFF\x00"sv)) return {"e01", "EnCase Evidence File (E01)", "disk"};
  if (starts(head, 0, "LVF\x09\x0D\x0A\xFF\x00"sv)) return {"l01", "EnCase Logical Evidence (L01)", "disk"};
  if (starts(head, 0, "conectix"sv)) return {"vhd", "Virtual Hard Disk (VHD)", "disk"};
  if (starts(head, 0, "vhdxfile"sv)) return {"vhdx", "Virtual Hard Disk (VHDX)", "disk"};
  if (starts(head, 0, "KDMV"sv)) return {"vmdk", "VMware Disk (VMDK)", "disk"};
  if (starts(iso_block, 1, "CD001"sv)) return {"iso", "ISO 9660 Disc Image", "disk"};
  if (starts(head, 0, "%PDF-"sv)) return {"pdf", "PDF Document", "document"};
  if (starts(head, 0, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"sv)) return {"ole", "Office Document (legacy)", "document"};
  if (starts(head, 0, "SQLite format 3\0"sv)) return {"sqlite", "SQLite Database", "document"};
  if (starts(head, 0, "MZ"sv)) return {"exe", "Windows Executable", "other"};
  if (starts(head, 0, "\x7F" "ELF"sv)) return {"elf", "ELF Executable", "other"};
  if (starts(head, 0, "\xD4\xC3\xB2\xA1"sv) || starts(head, 0, "\xA1\xB2\xC3\xD4"sv) || starts(head, 0, "\x0A\x0D\x0D\x0A"sv))
    return {"pcap", "Network Capture", "other"};
  const auto e = lower_ext(p);
  // Raw disk images have no signature; a partition table at sector 0 or the extension is the hint.
  const bool mbr = head.size() >= 512 && static_cast<uint8_t>(head[510]) == 0x55 && static_cast<uint8_t>(head[511]) == 0xAA;
  if ((e == L".dd" || e == L".img" || e == L".raw" || e == L".001" || mbr) && size % 512 == 0 && size >= 512 * 64)
    return {"raw", "Raw Disk Image", "disk"};
  bool text = !head.empty();
  for (unsigned char c : head)
    if (c == 0 || (c < 0x09)) {
      text = false;
      break;
    }
  if (text) return {"text", "Text File", "document"};
  return {"binary", "File", "other"};
}

}  // namespace

nlohmann::json probe_path(const std::filesystem::path& p) {
  nlohmann::json r = {{"path", path_to_utf8(p)}, {"exists", false}};
  std::wstring ext;
  try {
    ext = to_extended_path(p);
  } catch (const Error& e) {
    r["error"] = e.what();
    return r;
  }
  const auto shown = strip_extended_prefix(std::filesystem::path(ext));
  r["path"] = path_to_utf8(shown);
  WIN32_FILE_ATTRIBUTE_DATA ad{};
  if (!::GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &ad)) {
    r["error"] = win32_error(::GetLastError(), "open", path_to_utf8(shown)).what();
    return r;
  }
  r["exists"] = true;
  r["mtimeUtc"] = filetime_ticks_to_unix_ms(filetime_to_int64(ad.ftLastWriteTime));
  if (ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
    r["isDir"] = true;
    r["type"] = "folder";
    r["category"] = "folder";
    // Bounded scan so a huge tree or slow share cannot stall the queue view.
    uint64_t files = 0, bytes = 0;
    bool capped = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    JobControl ctl;
    try {
      walk({shown}, WalkOptions{}, &ctl,
           [&](WalkEntry&& e) {
             ++files;
             bytes += e.size;
             if (files >= 200000 || std::chrono::steady_clock::now() > deadline) {
               capped = true;
               ctl.cancel();
             }
           },
           [](WalkProblem&&) {});
    } catch (const Error& e) {
      if (e.code() != ErrorCode::Cancelled) r["error"] = e.what();
    }
    r["entries"] = files;
    r["size"] = bytes;
    r["entriesCapped"] = capped;
    r["label"] = "Folder";
    return r;
  }
  r["isDir"] = false;
  const uint64_t size = (static_cast<uint64_t>(ad.nFileSizeHigh) << 32) | ad.nFileSizeLow;
  r["size"] = size;
  std::string head, iso;
  if (ad.dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_OFFLINE)) {
    r["type"] = "cloud";
    r["label"] = "Online-only file (not downloaded)";
    r["category"] = "other";
    return r;
  }
  UniqueHandle h(::CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr));
  if (!h.valid()) {
    r["error"] = win32_error(::GetLastError(), "open", path_to_utf8(shown)).what();
    r["type"] = "unknown";
    r["label"] = "File";
    r["category"] = "other";
    return r;
  }
  head.resize(1024);
  DWORD n = 0;
  if (::ReadFile(h.get(), head.data(), static_cast<DWORD>(head.size()), &n, nullptr)) head.resize(n);
  else head.clear();
  if (size >= 0x8000 + 8) {
    LARGE_INTEGER off;
    off.QuadPart = 0x8000;
    if (::SetFilePointerEx(h.get(), off, nullptr, FILE_BEGIN)) {
      iso.resize(8);
      if (::ReadFile(h.get(), iso.data(), 8, &n, nullptr)) iso.resize(n);
      else iso.clear();
    }
  }
  const Detected d = detect(head, iso, shown, size);
  r["type"] = d.type;
  r["label"] = d.label;
  r["category"] = d.category;
  if (std::string_view(d.category) == "archive" || std::string_view(d.type) == "iso") {
    if (auto cnt = count_archive_entries(shown, 100000)) {
      r["entries"] = *cnt;
      r["entriesCapped"] = *cnt >= 100000;
    }
  }
  return r;
}

}  // namespace hv
