#include "hashvault/export.h"

#include <ctime>
#include <set>

#include "hashvault/error.h"
#include "hashvault/json_views.h"
#include "hashvault/manifest.h"
#include "hashvault/text.h"
#include "hashvault/win.h"

namespace hv {

std::string iso_utc(int64_t ms) {
  const std::time_t t = static_cast<std::time_t>(ms / 1000);
  std::tm tm{};
  gmtime_s(&tm, &t);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

AtomicFileWriter::AtomicFileWriter(const std::filesystem::path& target) : target_(target) {
  const std::wstring ext = to_extended_path(target);
  temp_ = ext + L".hv-partial";
  HANDLE h = ::CreateFileW(temp_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD e = ::GetLastError();
    auto err = win32_error(e, "create", path_to_utf8(target));
    if (err.code() == ErrorCode::ReadError) throw Error(ErrorCode::WriteError, err.what());
    throw err;
  }
  h_ = h;
  buf_.reserve(1 << 20);
}

AtomicFileWriter::~AtomicFileWriter() {
  if (h_) ::CloseHandle(static_cast<HANDLE>(h_));
  if (!committed_) ::DeleteFileW(temp_.c_str());
}

void AtomicFileWriter::write(std::string_view s) {
  buf_.append(s);
  if (buf_.size() >= (1 << 20)) flush_buffer();
}

void AtomicFileWriter::flush_buffer() {
  size_t off = 0;
  while (off < buf_.size()) {
    DWORD n = 0;
    const DWORD want = static_cast<DWORD>(std::min<size_t>(buf_.size() - off, 1u << 30));
    if (!::WriteFile(static_cast<HANDLE>(h_), buf_.data() + off, want, &n, nullptr)) {
      const DWORD e = ::GetLastError();
      auto err = win32_error(e, "write", path_to_utf8(target_));
      throw Error(err.code() == ErrorCode::ReadError ? ErrorCode::WriteError : err.code(), err.what());
    }
    off += n;
  }
  buf_.clear();
}

void AtomicFileWriter::commit() {
  flush_buffer();
  ::FlushFileBuffers(static_cast<HANDLE>(h_));
  ::CloseHandle(static_cast<HANDLE>(h_));
  h_ = nullptr;
  const std::wstring dst = to_extended_path(target_);
  if (!::MoveFileExW(temp_.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD e = ::GetLastError();
    throw win32_error(e, "save", path_to_utf8(target_));
  }
  committed_ = true;
}

namespace {

constexpr int kPage = 2000;

template <class F>
void for_each_item(Store& store, int64_t job, F&& f) {
  for (int64_t off = 0;; off += kPage) {
    auto page = store.items(job, off, kPage, "");
    for (auto& it : page.items) f(it);
    if (static_cast<int64_t>(page.items.size()) < kPage) break;
  }
}

std::vector<std::string> algorithm_columns(Store& store, const JobRow& job) {
  std::vector<std::string> cols;
  if (job.params.contains("algorithms") && job.params["algorithms"].is_array())
    for (const auto& a : job.params["algorithms"])
      if (a.is_string())
        if (auto al = parse_algo(a.get<std::string>())) cols.emplace_back(algo_info(*al).key);
  if (!cols.empty()) return cols;
  std::set<std::string> seen;
  for_each_item(store, job.id, [&](const ItemRow& it) {
    for (auto k = it.digests.begin(); k != it.digests.end(); ++k) seen.insert(k.key());
  });
  // Registry order for stable output.
  for (const auto& info : all_algorithms())
    if (seen.count(std::string(info.key))) cols.emplace_back(info.key);
  return cols;
}

std::string gnu_line(const std::string& hex, std::string name) {
  bool escape = name.find('\n') != std::string::npos || name.find('\r') != std::string::npos;
  if (escape) {
    std::string e;
    for (char c : name) {
      if (c == '\n') e += "\\n";
      else if (c == '\r') e += "\\r";
      else if (c == '\\') e += "\\\\";
      else e += c;
    }
    return "\\" + hex + "  " + e + "\n";
  }
  return hex + "  " + name + "\n";
}

}  // namespace

json export_job(Store& store, const ExportRequest& req, const std::string& engine_version) {
  store.flush();
  const auto job = store.job(req.job_id);
  if (!job) throw Error(ErrorCode::NotFound, "Job not found.");
  if (job->state == "running" || job->state == "paused" || job->state == "queued")
    throw Error(ErrorCode::InvalidArgument, "Wait for the job to finish before exporting its results.");
  int64_t count = 0;
  json result = {{"path", path_to_utf8(req.output)}, {"format", req.format}};

  if (req.format == "csv") {
    const auto cols = algorithm_columns(store, *job);
    AtomicFileWriter w(req.output);
    w.write("\xEF\xBB\xBF");  // BOM so Excel opens UTF-8 (Hindi, emoji) correctly
    std::string header = "path,relative_path,size,modified_utc,status,cached,error";
    for (const auto& c : cols) header += "," + c;
    w.write(header + "\r\n");
    for_each_item(store, job->id, [&](const ItemRow& it) {
      std::string line = csv_escape(it.path) + "," + csv_escape(it.rel) + "," +
                         (it.size ? std::to_string(*it.size) : "") + "," +
                         (it.mtime ? iso_utc(filetime_ticks_to_unix_ms(*it.mtime)) : "") + "," + it.status + "," +
                         (it.cached ? "yes" : "no") + "," + csv_escape(it.error);
      for (const auto& c : cols) line += "," + it.digests.value(c, std::string());
      w.write(line + "\r\n");
      ++count;
    });
    w.commit();
  } else if (req.format == "json") {
    AtomicFileWriter w(req.output);
    json head = {{"hashvault", {{"version", engine_version}, {"exportedUtc", iso_utc(now_ms())}}},
                 {"job", job_to_json(*job)}};
    std::string s = head.dump(2, ' ', false, json::error_handler_t::replace);
    s.pop_back();  // remove closing brace and newline handling below
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    w.write(s + ",\n  \"items\": [");
    bool first = true;
    for_each_item(store, job->id, [&](const ItemRow& it) {
      w.write(first ? "\n    " : ",\n    ");
      w.write(item_to_json(it).dump(-1, ' ', false, json::error_handler_t::replace));
      first = false;
      ++count;
    });
    w.write("\n  ]\n}\n");
    w.commit();
  } else if (req.format == "checksum") {
    std::string key;
    if (req.algorithm) {
      key = std::string(algo_info(*req.algorithm).key);
    } else {
      const auto cols = algorithm_columns(store, *job);
      if (cols.empty()) throw Error(ErrorCode::InvalidArgument, "This job has no hashes to export.");
      key = cols.front();
    }
    result["algorithm"] = key;
    const std::filesystem::path out_dir = strip_extended_prefix(std::filesystem::path(to_extended_path(req.output))).parent_path();
    AtomicFileWriter w(req.output);
    int64_t skipped = 0;
    for_each_item(store, job->id, [&](const ItemRow& it) {
      const std::string hex = it.digests.value(key, std::string());
      if (hex.empty()) {
        ++skipped;
        return;
      }
      std::filesystem::path p = path_from_utf8(it.path);
      std::error_code ec;
      std::filesystem::path rel = std::filesystem::relative(p, out_dir, ec);
      const std::wstring r = rel.native();
      std::wstring name = (!ec && !r.empty() && r.rfind(L"..", 0) != 0 && !rel.is_absolute()) ? r : p.native();
      std::replace(name.begin(), name.end(), L'\\', L'/');
      w.write(gnu_line(hex, wide_to_utf8(name)));
      ++count;
    });
    w.commit();
    result["skipped"] = skipped;
  } else {
    throw Error(ErrorCode::InvalidArgument, "Unknown export format \"" + req.format + "\".");
  }
  result["items"] = count;
  return result;
}

}  // namespace hv
