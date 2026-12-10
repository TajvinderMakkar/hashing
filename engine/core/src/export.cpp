#include "hashvault/export.h"

#include <ctime>
#include <iterator>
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

// Image analysis columns for CSV, in order; filled from an item's detail.image.
bool job_has_images(const JobRow& job) {
  return job.kind == "image_scan" || (job.params.contains("image") && job.params["image"].is_object());
}
constexpr const char* kImageColumns[] = {"image_format", "image_width", "image_height", "pixel_sha256",
                                         "metadata_sha256", "ahash", "dhash", "phash", "whash", "pdq",
                                         "pdq_quality", "image_error"};

std::vector<std::string> image_cells(const ItemRow& it) {
  std::vector<std::string> c(std::size(kImageColumns));
  if (!it.detail.is_object() || !it.detail.contains("image") || !it.detail["image"].is_object()) return c;
  const json& im = it.detail["image"];
  auto str = [&](const json& o, const char* k) -> std::string {
    if (!o.contains(k) || o[k].is_null()) return {};
    return o[k].is_string() ? o[k].get<std::string>() : o[k].dump();
  };
  if (im.contains("error")) {
    c[11] = str(im, "error");
    return c;
  }
  c[0] = str(im, "format");
  c[1] = str(im, "width");
  c[2] = str(im, "height");
  c[3] = str(im, "pixelSha256");
  c[4] = str(im, "metadataSha256");
  if (im.contains("perceptual") && im["perceptual"].is_object()) {
    const json& p = im["perceptual"];
    c[5] = str(p, "ahash");
    c[6] = str(p, "dhash");
    c[7] = str(p, "phash");
    c[8] = str(p, "whash");
    c[9] = str(p, "pdq");
    c[10] = str(p, "pdqQuality");
  }
  return c;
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

// XML 1.0 text: escape markup, drop characters XML cannot represent.
std::string xml_escape(std::string_view s) {
  std::string o;
  o.reserve(s.size());
  for (char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    switch (ch) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&apos;"; break;
      default:
        if (c < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') o += "\xEF\xBF\xBD";  // U+FFFD
        else o += ch;
    }
  }
  return o;
}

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
    const bool images = job_has_images(*job);
    AtomicFileWriter w(req.output);
    w.write("\xEF\xBB\xBF");  // BOM so Excel opens UTF-8 (Hindi, emoji) correctly
    std::string header = "path,relative_path,size,modified_utc,status,cached,error";
    for (const auto& c : cols) header += "," + c;
    if (images)
      for (const char* c : kImageColumns) header += std::string(",") + c;
    w.write(header + "\r\n");
    for_each_item(store, job->id, [&](const ItemRow& it) {
      std::string line = csv_escape(it.path) + "," + csv_escape(it.rel) + "," +
                         (it.size ? std::to_string(*it.size) : "") + "," +
                         (it.mtime ? iso_utc(filetime_ticks_to_unix_ms(*it.mtime)) : "") + "," + it.status + "," +
                         (it.cached ? "yes" : "no") + "," + csv_escape(it.error);
      for (const auto& c : cols) line += "," + display_digest(c, it.digests.value(c, std::string()));
      if (images)
        for (const auto& cell : image_cells(it)) line += "," + csv_escape(cell);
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
      require_exact_algorithm(*req.algorithm);  // a checksum file is for verification
      key = std::string(algo_info(*req.algorithm).key);
    } else {
      for (const auto& c : algorithm_columns(store, *job)) {
        const auto a = parse_algo(c);
        if (a && algo_info(*a).family != AlgoFamily::Fuzzy) {
          key = c;
          break;
        }
      }
      if (key.empty()) throw Error(ErrorCode::InvalidArgument, "This job has no hashes that a checksum file can hold.");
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
  } else if (req.format == "dfxml") {
    // Digital Forensics XML (DFXML 1.x): one <fileobject> per hashed file, readable by
    // other forensic tools (e.g. the DFXML Python tools, hashdeep -d output consumers).
    AtomicFileWriter w(req.output);
    w.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    w.write("<dfxml xmlns=\"http://www.forensicswiki.org/wiki/Category:Digital_Forensics_XML\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" version=\"1.2.0\">\n");
    w.write("  <metadata>\n    <dc:type>Hash List</dc:type>\n  </metadata>\n");
    w.write("  <creator version=\"1.0\">\n    <program>HashVault</program>\n    <version>" + xml_escape(engine_version) +
            "</version>\n    <execution_environment>\n      <start_time>" +
            iso_utc(job->started_utc.value_or(job->created_utc)) + "</start_time>\n    </execution_environment>\n");
    w.write("    <hashvault_job>" + xml_escape(job->display_id) + "</hashvault_job>\n  </creator>\n");
    int64_t skipped = 0;
    for_each_item(store, job->id, [&](const ItemRow& it) {
      if (it.digests.empty()) {
        ++skipped;
        return;
      }
      std::string o = "  <fileobject>\n    <filename>" + xml_escape(it.path) + "</filename>\n";
      if (it.size) o += "    <filesize>" + std::to_string(*it.size) + "</filesize>\n";
      if (it.mtime) o += "    <mtime>" + iso_utc(filetime_ticks_to_unix_ms(*it.mtime)) + "</mtime>\n";
      // Registry order keeps the output stable.
      for (const auto& info : all_algorithms()) {
        const std::string key(info.key);
        if (!it.digests.contains(key) || info.keyed) continue;
        const std::string v = display_digest(info.id, it.digests[key].get<std::string>());
        if (v.empty()) continue;  // TLSH of a file too small to describe
        o += "    <hashdigest type=\"" + key + "\">" + v + "</hashdigest>\n";
      }
      o += "  </fileobject>\n";
      w.write(o);
      ++count;
    });
    w.write("</dfxml>\n");
    w.commit();
    result["skipped"] = skipped;
  } else {
    throw Error(ErrorCode::InvalidArgument, "Unknown export format \"" + req.format + "\".");
  }
  result["items"] = count;
  return result;
}

}  // namespace hv
