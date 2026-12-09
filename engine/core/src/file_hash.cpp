#include "hashvault/file_hash.h"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include "hashvault/error.h"
#include "hashvault/text.h"

namespace hv {

FileHashResult hash_file(const std::filesystem::path& p, const HashRequest& req, JobControl* ctl,
                         const ProgressFn& progress, size_t chunk_size) {
  InputFile f = InputFile::open(p);
  return hash_open_file(f, req, ctl, progress, chunk_size);
}

ByteDiff compare_bytes(const std::filesystem::path& a, const std::filesystem::path& b, JobControl* ctl,
                       const ProgressFn& progress) {
  InputFile fa = InputFile::open(a);
  InputFile fb = InputFile::open(b);
  ByteDiff d;
  d.size_a = fa.identity().size;
  d.size_b = fb.identity().size;
  const uint64_t limit = std::min(d.size_a, d.size_b);

  // Read B on a helper thread into a bounded queue of chunks while A is read here.
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::vector<uint8_t>> queue;
  bool b_done = false;
  std::exception_ptr b_error;
  constexpr size_t kChunk = 1u << 20;
  JobControl stop_b;  // lets this thread stop the reader early
  std::thread reader([&] {
    try {
      fb.read_all(kChunk, &stop_b, [&](std::span<const uint8_t> c) {
        std::unique_lock lk(m);
        cv.wait(lk, [&] { return queue.size() < 8 || stop_b.cancelled(); });
        if (stop_b.cancelled()) throw Error(ErrorCode::Cancelled, "Cancelled");
        queue.emplace_back(c.begin(), c.end());
        cv.notify_all();
      });
    } catch (const Error& e) {
      if (e.code() != ErrorCode::Cancelled) b_error = std::current_exception();
    } catch (...) {
      b_error = std::current_exception();
    }
    std::lock_guard lk(m);
    b_done = true;
    cv.notify_all();
  });
  struct Join {
    std::thread& t;
    JobControl& s;
    std::condition_variable& cv;
    ~Join() {
      s.cancel();
      cv.notify_all();
      if (t.joinable()) t.join();
    }
  } join{reader, stop_b, cv};

  std::vector<uint8_t> pending;  // bytes of B not yet matched against A
  size_t pending_off = 0;
  uint64_t pos = 0;
  auto add_diff = [&](uint64_t off) {
    ++d.differing_bytes;
    if (!d.first_difference) d.first_difference = off;
    if (!d.ranges.empty() && d.ranges.back().offset + d.ranges.back().length == off) {
      ++d.ranges.back().length;
    } else if (d.ranges.size() < ByteDiff::kMaxRanges) {
      d.ranges.push_back({off, 1});
    } else {
      d.ranges_truncated = true;
    }
  };

  fa.read_all(kChunk, ctl, [&](std::span<const uint8_t> ca) {
    size_t i = 0;
    while (i < ca.size() && pos < limit) {
      if (pending_off == pending.size()) {
        std::unique_lock lk(m);
        cv.wait(lk, [&] { return !queue.empty() || b_done; });
        if (queue.empty()) {
          if (b_error) std::rethrow_exception(b_error);
          return;  // B ended (shorter, or changed while reading)
        }
        pending = std::move(queue.front());
        queue.pop_front();
        pending_off = 0;
        cv.notify_all();
      }
      const size_t n = std::min({ca.size() - i, pending.size() - pending_off, static_cast<size_t>(limit - pos)});
      const uint8_t* x = ca.data() + i;
      const uint8_t* y = pending.data() + pending_off;
      if (std::memcmp(x, y, n) != 0)
        for (size_t k = 0; k < n; ++k)
          if (x[k] != y[k]) add_diff(pos + k);
      i += n;
      pending_off += n;
      pos += n;
    }
    if (progress) progress(ca.size());
  });
  if (b_error) std::rethrow_exception(b_error);
  d.compared = pos;
  return d;
}

FileHashResult hash_open_file(InputFile& f, const HashRequest& req, JobControl* ctl, const ProgressFn& progress,
                              size_t chunk_size) {
  const auto t0 = std::chrono::steady_clock::now();
  MultiHasher mh(req);
  FileHashResult r;
  r.id = f.identity();
  r.bytes_read = f.read_all(chunk_size, ctl, [&](std::span<const uint8_t> chunk) {
    mh.update(chunk);
    if (progress) progress(chunk.size());
  });
  r.digests = mh.finish();
  r.piecewise = mh.piecewise();
  r.changed_during_read = f.changed_since_open() || r.bytes_read != r.id.size;
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  return r;
}

namespace {

struct ArchiveDeleter {
  void operator()(archive* a) const { archive_read_free(a); }
};
using ArchivePtr = std::unique_ptr<archive, ArchiveDeleter>;

ArchivePtr open_archive(const std::filesystem::path& p) {
  ArchivePtr a(archive_read_new());
  if (!a) throw Error(ErrorCode::Internal, "libarchive allocation failed");
  archive_read_support_filter_all(a.get());
  archive_read_support_format_all(a.get());
  const std::wstring ext = to_extended_path(p);
  if (archive_read_open_filename_w(a.get(), ext.c_str(), 1 << 20) != ARCHIVE_OK) {
    const char* msg = archive_error_string(a.get());
    throw Error(ErrorCode::Corrupt, "Could not open \"" + path_to_utf8(p) + "\" as an archive: " +
                                        (msg ? std::string(msg) : std::string("unknown format")));
  }
  return a;
}

std::string entry_name(archive_entry* e) {
  if (const char* u = archive_entry_pathname_utf8(e)) return u;
  if (const wchar_t* w = archive_entry_pathname_w(e)) return wide_to_utf8(w);
  if (const char* n = archive_entry_pathname(e)) return is_valid_utf8(n) ? std::string(n) : ansi_to_utf8(n);
  return "(unnamed entry)";
}

}  // namespace

bool is_archive_path(const std::filesystem::path& p) {
  static constexpr std::array<std::wstring_view, 12> kExt = {L".zip", L".iso", L".tar", L".tgz", L".gz",  L".7z",
                                                            L".cab", L".tbz2", L".bz2", L".xz", L".txz", L".zst"};
  std::wstring ext = p.extension().native();
  for (auto& c : ext) c = static_cast<wchar_t>(::towlower(c));
  for (auto k : kExt)
    if (ext == k) return true;
  return false;
}

ArchiveResult hash_archive_entries(const std::filesystem::path& p, const HashRequest& req, JobControl* ctl,
                                   const ProgressFn& progress) {
  ArchiveResult out;
  ArchivePtr a;
  try {
    a = open_archive(p);
  } catch (const Error& e) {
    out.error = e.what();
    return out;
  }
  std::vector<uint8_t> buf(1 << 20);
  for (;;) {
    if (ctl) ctl->checkpoint();
    archive_entry* e = nullptr;
    const int rc = archive_read_next_header(a.get(), &e);
    if (rc == ARCHIVE_EOF) break;
    if (rc == ARCHIVE_FATAL) {
      const char* m = archive_error_string(a.get());
      out.error = std::string("Archive is damaged or truncated: ") + (m ? m : "read error");
      break;
    }
    if (out.format.empty() && archive_format_name(a.get())) out.format = archive_format_name(a.get());
    if (archive_entry_filetype(e) != AE_IFREG) continue;  // directories, links, devices

    ArchiveEntryResult r;
    r.path = entry_name(e);
    if (archive_entry_is_encrypted(e)) {
      r.error = "Entry is encrypted; it cannot be hashed without the password.";
      out.entries.push_back(std::move(r));
      continue;
    }
    MultiHasher mh(req);
    try {
      for (;;) {
        if (ctl) ctl->checkpoint();
        const la_ssize_t n = archive_read_data(a.get(), buf.data(), buf.size());
        if (n == 0) break;
        if (n < 0) {
          const char* m = archive_error_string(a.get());
          throw Error(ErrorCode::Corrupt, std::string("Entry could not be decompressed: ") + (m ? m : "read error"));
        }
        mh.update(std::span<const uint8_t>(buf.data(), static_cast<size_t>(n)));
        r.size += static_cast<uint64_t>(n);
        if (progress) progress(static_cast<uint64_t>(n));
      }
      r.digests = mh.finish();
    } catch (const Error& err) {
      if (err.code() == ErrorCode::Cancelled) throw;
      r.error = err.what();
      r.digests.clear();
    }
    out.entries.push_back(std::move(r));
  }
  return out;
}

std::optional<uint64_t> count_archive_entries(const std::filesystem::path& p, uint64_t limit) {
  try {
    ArchivePtr a = open_archive(p);
    uint64_t n = 0;
    archive_entry* e = nullptr;
    int rc;
    while ((rc = archive_read_next_header(a.get(), &e)) == ARCHIVE_OK || rc == ARCHIVE_WARN) {
      if (archive_entry_filetype(e) == AE_IFREG) ++n;
      if (n >= limit) break;
      archive_read_data_skip(a.get());
    }
    if (rc == ARCHIVE_FATAL) return std::nullopt;
    return n;
  } catch (const Error&) {
    return std::nullopt;
  }
}

}  // namespace hv
