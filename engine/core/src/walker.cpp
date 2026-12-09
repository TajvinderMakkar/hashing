#include "hashvault/walker.h"

#include "hashvault/win.h"  // must precede <winioctl.h> (defines OSVER via sdkddkver.h)
#include <winioctl.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

#include "hashvault/error.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {
namespace {

std::wstring upper(std::wstring s) {
  if (!s.empty()) ::CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
  return s;
}

// Wildcard match on upper-cased wide strings. '*' / '?' stop at '/', '**' crosses it,
// and "**/" also matches zero folders. Memoized on (pattern pos, text pos), so the cost
// is O(|p| * |t|) however many wildcards the pattern has.
class GlobMatcher {
 public:
  GlobMatcher(std::wstring_view p, std::wstring_view t) : p_(p), t_(t), memo_((p.size() + 1) * (t.size() + 1), -1) {}
  bool run() { return at(0, 0); }

 private:
  bool at(size_t pi, size_t ti) {
    int8_t& m = memo_[pi * (t_.size() + 1) + ti];
    if (m < 0) m = compute(pi, ti) ? 1 : 0;
    return m == 1;
  }
  bool compute(size_t pi, size_t ti) {
    if (pi == p_.size()) return ti == t_.size();
    if (p_[pi] == L'*') {
      const bool deep = pi + 1 < p_.size() && p_[pi + 1] == L'*';
      const size_t next = pi + (deep ? 2 : 1);
      if (deep && next < p_.size() && p_[next] == L'/' && at(next + 1, ti)) return true;  // "**/" = zero folders
      for (size_t k = ti;; ++k) {
        if (at(next, k)) return true;
        if (k == t_.size() || (!deep && t_[k] == L'/')) return false;
      }
    }
    if (ti == t_.size()) return false;
    if (p_[pi] == L'?' ? t_[ti] != L'/' : p_[pi] == t_[ti]) return at(pi + 1, ti + 1);
    return false;
  }

  std::wstring_view p_, t_;
  std::vector<int8_t> memo_;
};

bool match_impl(std::wstring_view p, std::wstring_view t) { return GlobMatcher(p, t).run(); }

bool is_link(const WIN32_FIND_DATAW& fd) {
  return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         (fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK || fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
}

struct Walker {
  const WalkOptions& opt;
  JobControl* ctl;
  const std::function<void(WalkEntry&&)>& on_file;
  const std::function<void(WalkProblem&&)>& on_problem;
  std::vector<std::wstring> inc, exc;

  bool matches_any(const std::vector<std::wstring>& pats, const std::wstring& rel_upper, const std::wstring& name_upper) {
    for (const auto& pat : pats) {
      const bool has_slash = pat.find(L'/') != std::wstring::npos;
      if (match_impl(pat, has_slash ? rel_upper : name_upper)) return true;
    }
    return false;
  }

  bool skip_by_attributes(DWORD attrs) const {
    if (!opt.include_hidden && (attrs & FILE_ATTRIBUTE_HIDDEN)) return true;
    if (!opt.include_system && (attrs & FILE_ATTRIBUTE_SYSTEM)) return true;
    return false;
  }

  void walk_dir(const std::filesystem::path& root, const std::wstring& dir_ext, const std::wstring& rel) {
    if (ctl) ctl->checkpoint();
    WIN32_FIND_DATAW fd;
    // \\?\ paths are passed to the file system verbatim, so never produce "\\".
    const std::wstring sep = (!dir_ext.empty() && dir_ext.back() == L'\\') ? L"" : L"\\";
    const std::wstring pattern = dir_ext + sep + L"*";
    HANDLE h = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                  FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
      const DWORD e = ::GetLastError();
      if (e != ERROR_FILE_NOT_FOUND && e != ERROR_NO_MORE_FILES) {
        const auto shown = strip_extended_prefix(std::filesystem::path(dir_ext));
        on_problem({shown, win32_error(e, "list the contents of", path_to_utf8(shown)).what()});
      }
      return;
    }
    std::vector<std::pair<std::wstring, std::wstring>> subdirs;  // (ext path, rel)
    do {
      const std::wstring name = fd.cFileName;
      if (name == L"." || name == L"..") continue;
      const std::wstring child_rel = rel.empty() ? name : rel + L"/" + name;
      const std::wstring child_ext = dir_ext + sep + name;
      const std::wstring rel_u = upper(child_rel), name_u = upper(name);
      if (skip_by_attributes(fd.dwFileAttributes)) continue;
      if (is_link(fd) && !opt.follow_links) continue;
      if (matches_any(exc, rel_u, name_u)) continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (opt.recursive) subdirs.emplace_back(child_ext, child_rel);
        continue;
      }
      if (!inc.empty() && !matches_any(inc, rel_u, name_u)) continue;
      WalkEntry e;
      e.path = strip_extended_prefix(std::filesystem::path(child_ext));
      e.root = root;
      e.relative = wide_to_utf8(child_rel);
      e.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
      e.mtime = filetime_to_int64(fd.ftLastWriteTime);
      on_file(std::move(e));
    } while (::FindNextFileW(h, &fd));
    const DWORD last = ::GetLastError();
    ::FindClose(h);
    if (last != ERROR_NO_MORE_FILES) {
      const auto shown = strip_extended_prefix(std::filesystem::path(dir_ext));
      on_problem({shown, win32_error(last, "list the contents of", path_to_utf8(shown)).what()});
    }
    // Stable, predictable order: files of a folder first, then sub-folders by name.
    std::sort(subdirs.begin(), subdirs.end(),
              [](const auto& a, const auto& b) { return ::CompareStringOrdinal(a.second.c_str(), -1, b.second.c_str(), -1, TRUE) == CSTR_LESS_THAN; });
    for (const auto& [ext, r] : subdirs) walk_dir(root, ext, r);
  }
};

std::wstring to_pattern(std::string_view utf8) {
  std::wstring w = utf8_to_wide(utf8);
  std::replace(w.begin(), w.end(), L'\\', L'/');
  while (!w.empty() && w.front() == L'/') w.erase(w.begin());
  return upper(std::move(w));
}

}  // namespace

bool glob_match(std::string_view pattern, std::string_view relative_path) {
  const std::wstring p = to_pattern(pattern);
  std::wstring t = upper(utf8_to_wide(relative_path));
  std::replace(t.begin(), t.end(), L'\\', L'/');
  if (p.find(L'/') == std::wstring::npos) {
    const auto slash = t.rfind(L'/');
    if (slash != std::wstring::npos) t = t.substr(slash + 1);
  }
  return match_impl(p, t);
}

void walk(const std::vector<std::filesystem::path>& inputs, const WalkOptions& opt, JobControl* ctl,
          const std::function<void(WalkEntry&&)>& on_file, const std::function<void(WalkProblem&&)>& on_problem) {
  // With several inputs, a folder and one of its sub-folders (or a file inside it) may both
  // be selected; each file is reported once. A single input needs no bookkeeping.
  std::unordered_set<std::wstring> seen;
  const std::function<void(WalkEntry&&)> once = [&](WalkEntry&& e) {
    if (seen.insert(upper(e.path.wstring())).second) on_file(std::move(e));
  };
  const auto& emit = inputs.size() > 1 ? once : on_file;
  Walker w{opt, ctl, emit, on_problem, {}, {}};
  for (const auto& s : opt.include) w.inc.push_back(to_pattern(s));
  for (const auto& s : opt.exclude) w.exc.push_back(to_pattern(s));

  for (const auto& in : inputs) {
    if (ctl) ctl->checkpoint();
    std::wstring ext;
    try {
      ext = to_extended_path(in);
    } catch (const Error& e) {
      on_problem({in, e.what()});
      continue;
    }
    while (ext.size() > 7 && (ext.back() == L'\\' || ext.back() == L'/')) ext.pop_back();
    const auto shown = strip_extended_prefix(std::filesystem::path(ext));
    WIN32_FILE_ATTRIBUTE_DATA ad{};
    if (!::GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &ad)) {
      on_problem({shown, win32_error(::GetLastError(), "open", path_to_utf8(shown)).what()});
      continue;
    }
    if (ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      w.walk_dir(shown, ext, L"");
    } else {
      // A file the user chose explicitly is always included, regardless of filters.
      WalkEntry e;
      e.path = shown;
      e.root = shown.parent_path();
      e.relative = path_to_utf8(shown.filename());
      e.size = (static_cast<uint64_t>(ad.nFileSizeHigh) << 32) | ad.nFileSizeLow;
      e.mtime = filetime_to_int64(ad.ftLastWriteTime);
      emit(std::move(e));
    }
  }
}

std::wstring volume_root(const std::filesystem::path& p) {
  std::wstring ext;
  try {
    ext = to_extended_path(p);
  } catch (const Error&) {
    return {};
  }
  std::wstring buf(ext.size() + 2, L'\0');
  if (!::GetVolumePathNameW(ext.c_str(), buf.data(), static_cast<DWORD>(buf.size()))) return {};
  buf.resize(wcslen(buf.c_str()));
  return strip_extended_prefix(std::filesystem::path(buf)).native();
}

StorageKind classify_storage(const std::filesystem::path& p) {
  static std::mutex m;
  static std::map<std::wstring, StorageKind> cache;
  const std::wstring root = volume_root(p);
  if (root.empty()) return StorageKind::Unknown;
  {
    std::lock_guard lk(m);
    if (auto it = cache.find(root); it != cache.end()) return it->second;
  }
  StorageKind kind = StorageKind::Unknown;
  const UINT type = ::GetDriveTypeW(root.c_str());
  if (type == DRIVE_REMOTE || root.rfind(LR"(\\)", 0) == 0) {
    kind = StorageKind::Network;
  } else if (type == DRIVE_REMOVABLE || type == DRIVE_CDROM) {
    kind = StorageKind::Removable;
  } else if (root.size() >= 2 && root[1] == L':') {
    // Opening the volume with no access rights is allowed for non-admin users and is
    // enough for IOCTL_STORAGE_QUERY_PROPERTY.
    const std::wstring dev = LR"(\\.\)" + root.substr(0, 2);
    UniqueHandle h(::CreateFileW(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (h.valid()) {
      STORAGE_PROPERTY_QUERY q{};
      q.PropertyId = StorageDeviceSeekPenaltyProperty;
      q.QueryType = PropertyStandardQuery;
      DEVICE_SEEK_PENALTY_DESCRIPTOR d{};
      DWORD got = 0;
      if (::DeviceIoControl(h.get(), IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr) &&
          got >= sizeof d)
        kind = d.IncursSeekPenalty ? StorageKind::Rotational : StorageKind::SolidState;
    }
  }
  std::lock_guard lk(m);
  cache[root] = kind;
  return kind;
}

unsigned file_concurrency_for(StorageKind k) {
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  switch (k) {
    case StorageKind::SolidState: return std::clamp(hw / 2, 2u, 8u);
    case StorageKind::Rotational: return 1;   // parallel reads make a spinning disk seek
    case StorageKind::Network: return 4;      // hides latency without flooding the link
    case StorageKind::Removable: return 1;
    case StorageKind::Unknown: return 2;
  }
  return 2;
}

const char* storage_kind_name(StorageKind k) {
  switch (k) {
    case StorageKind::SolidState: return "ssd";
    case StorageKind::Rotational: return "hdd";
    case StorageKind::Network: return "network";
    case StorageKind::Removable: return "removable";
    case StorageKind::Unknown: return "unknown";
  }
  return "unknown";
}

}  // namespace hv
