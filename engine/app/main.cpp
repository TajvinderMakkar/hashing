// hashvault_engine: the HashVault sidecar process.
//   hashvault_engine --rpc                         JSON-RPC server on stdin/stdout (used by the app)
//   hashvault_engine hash <paths...> -a sha256,md5  hash files/folders (sha256sum-style output)
//   hashvault_engine check <file> <expected>       verify one file against a hash
//   hashvault_engine verify <checksum-file>        verify files listed in a checksum file
//   hashvault_engine gpu-selftest [--report f]     NVIDIA GPU check, parity and speed (also --gpu-selftest)
//   hashvault_engine algorithms | version
#include <CLI/CLI.hpp>

#include <atomic>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <thread>

#include "hashvault/compute.h"
#include "hashvault/error.h"
#include "hashvault/export.h"
#include "hashvault/file_hash.h"
#include "hashvault/system_info.h"
#include "hashvault/log.h"
#include "hashvault/manifest.h"
#include "hashvault/rpc.h"
#include "hashvault/service.h"
#include "hashvault/text.h"
#include "hashvault/version.h"
#include "hashvault/walker.h"
#include "hashvault/win.h"

namespace {

using namespace hv;

std::mutex g_out_m;
void out(const std::string& s) {
  std::lock_guard lk(g_out_m);
  std::fwrite(s.data(), 1, s.size(), stdout);
}
void err(const std::string& s) {
  std::lock_guard lk(g_out_m);
  std::fwrite(s.data(), 1, s.size(), stderr);
}

std::vector<Algo> parse_algo_list(const std::string& csv) {
  std::vector<Algo> v;
  size_t start = 0;
  while (start <= csv.size()) {
    const size_t comma = csv.find(',', start);
    const std::string tok = csv.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!tok.empty()) {
      auto a = parse_algo(tok);
      if (!a) throw Error(ErrorCode::InvalidArgument, "Unknown algorithm \"" + tok + "\". Run \"hashvault_engine algorithms\".");
      v.push_back(*a);
    }
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  if (v.empty()) throw Error(ErrorCode::InvalidArgument, "No algorithm given.");
  return v;
}

std::string display_name(const WalkEntry& e) {
  std::string s = path_to_utf8(e.path);
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

int cmd_hash(const std::vector<std::string>& inputs, const std::string& algos_csv, bool recursive,
             const std::vector<std::string>& include, const std::vector<std::string>& exclude, bool as_json) {
  const auto algos = parse_algo_list(algos_csv);
  HashRequest req{algos, {}, 0};
  validate_request(req);
  WalkOptions w;
  w.recursive = recursive;
  w.include = include;
  w.exclude = exclude;
  std::vector<std::filesystem::path> paths;
  for (const auto& s : inputs) paths.push_back(path_from_utf8(s));
  std::vector<WalkEntry> files;
  int failures = 0;
  JobControl ctl;
  walk(paths, w, &ctl, [&](WalkEntry&& e) { files.push_back(std::move(e)); },
       [&](WalkProblem&& p) {
         err("hashvault: " + p.message + "\n");
         ++failures;
       });
  std::vector<std::string> lines(files.size());
  std::atomic<size_t> next{0};
  std::atomic<int> errors{0};
  const unsigned threads = std::max(1u, std::min<unsigned>(4, static_cast<unsigned>(files.size())));
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; ++t)
    pool.emplace_back([&] {
      for (size_t i; (i = next++) < files.size();) {
        try {
          auto r = hash_file(files[i].path, req, &ctl, nullptr);
          if (as_json) {
            nlohmann::json j = {{"path", path_to_utf8(r.id.path)}, {"size", r.id.size}};
            // An empty TLSH (too little data to describe) is null, as "TNULL" is in TLSH's own tool.
            for (const auto& [a, hex] : r.digests)
              j["digests"][std::string(algo_info(a).key)] = hex.empty() ? nlohmann::json() : nlohmann::json(display_digest(a, hex));
            lines[i] = j.dump() + "\n";
          } else {
            for (const auto& [a, hex] : r.digests)
              lines[i] += (algos.size() > 1 ? std::string(algo_info(a).key) + " " : "") +
                          (hex.empty() ? std::string("TNULL") : display_digest(a, hex)) + "  " + display_name(files[i]) + "\n";
          }
        } catch (const Error& e) {
          err("hashvault: " + std::string(e.what()) + "\n");
          ++errors;
        }
      }
    });
  for (auto& t : pool) t.join();
  for (const auto& l : lines) out(l);
  return (failures + errors) ? 1 : 0;
}

int cmd_check(const std::string& file, const std::string& expected_in, const std::string& algo_name) {
  const std::string expected = normalize_hex(expected_in);
  std::vector<Algo> cands;
  if (!algo_name.empty()) cands = parse_algo_list(algo_name);
  else cands = algos_for_hex_length(expected.size());
  if (cands.empty()) throw Error(ErrorCode::InvalidArgument, "That hash length does not match any supported algorithm.");
  for (Algo a : cands) require_exact_algorithm(a);
  auto r = hash_file(path_from_utf8(file), HashRequest{cands, {}, 0}, nullptr, nullptr);
  for (const auto& [a, hex] : r.digests) {
    if (hex == expected) {
      out("MATCH (" + std::string(algo_info(a).name) + ")  " + file + "\n");
      return 0;
    }
  }
  out("MISMATCH  " + file + "\n  expected: " + expected + "\n  computed: " + r.digests.front().second + " (" +
      std::string(algo_info(r.digests.front().first).name) + ")\n");
  return 1;
}

int cmd_verify(const std::string& manifest_file, const std::string& base_dir, const std::string& algo_name) {
  const auto mpath = path_from_utf8(manifest_file);
  std::optional<Algo> override;
  if (!algo_name.empty()) override = parse_algo_list(algo_name).front();
  if (override) require_exact_algorithm(*override);
  Manifest m = load_manifest(mpath, override);
  for (const auto& w : m.warnings) err("hashvault: warning: " + w + "\n");
  const auto base = base_dir.empty() ? mpath.parent_path() : path_from_utf8(base_dir);
  int bad = 0, ok = 0, missing = 0;
  for (const auto& e : m.entries) {
    const auto p = resolve_manifest_path(base, e.path);
    std::vector<Algo> algos;
    for (const auto& [a, h] : e.expected) algos.push_back(a);
    try {
      auto r = hash_file(p, HashRequest{algos, {}, 0}, nullptr, nullptr);
      bool good = true;
      for (size_t i = 0; i < r.digests.size(); ++i)
        if (r.digests[i].second != e.expected[i].second) good = false;
      out(e.path + ": " + (good ? "OK" : "FAILED") + "\n");
      (good ? ok : bad)++;
    } catch (const Error& ex) {
      out(e.path + ": " + (ex.code() == ErrorCode::NotFound ? "MISSING" : "ERROR") + "\n");
      if (ex.code() == ErrorCode::NotFound) ++missing;
      else ++bad;
      err("hashvault: " + std::string(ex.what()) + "\n");
    }
  }
  err("hashvault: " + std::to_string(ok) + " OK, " + std::to_string(bad) + " failed, " + std::to_string(missing) + " missing\n");
  return (bad || missing) ? 1 : 0;
}

// Prints a readable report and writes the full JSON report (to send back from a GPU machine).
// Exit code: 0 passed (or no GPU to test), 1 a GPU check failed.
int cmd_gpu_selftest(std::string report_file) {
  auto& router = compute::Router::global();
  nlohmann::json rep = router.selftest([](const std::string& s) { err("  " + s + "...\n"); });
  rep["engineVersion"] = HV_VERSION_STRING;
  rep["cpu"] = cpu_info().brand;
  rep["windows"] = windows_version();
  rep["createdUtc"] = iso_utc(now_ms());
  const auto& st = rep["status"];
  std::string o = "HashVault GPU self-test (engine " HV_VERSION_STRING ")\n";
  o += "  Windows:        " + rep["windows"].get<std::string>() + "\n";
  o += "  CPU:            " + rep["cpu"].get<std::string>() + "\n";
  o += "  GPU component:  " + (st["loaded"].get<bool>() ? st["build"].get<std::string>() : std::string("not loaded")) + "\n";
  o += "  NVIDIA driver:  " + st["driverVersion"].get<std::string>() + " (CUDA runtime " + st["runtimeVersion"].get<std::string>() + ")\n";
  for (const auto& d : st["devices"])
    o += "  Device " + std::to_string(d["index"].get<int>()) + ":       " + d["name"].get<std::string>() + ", compute capability " +
         d["computeCapability"].get<std::string>() + ", " + std::to_string(d["memoryBytes"].get<uint64_t>() >> 20) + " MiB" +
         (d["usable"].get<bool>() ? "" : " (not usable: " + d["reason"].get<std::string>() + ")") + "\n";
  o += "  In use:         " + st["device"].get<std::string>() +
       (st["reason"].get<std::string>().empty() ? "" : " (" + st["reason"].get<std::string>() + ")") + "\n";
  for (const auto& c : rep["checks"])
    o += std::string("  [") + (c["passed"].get<bool>() ? "PASS" : "FAIL") + "] " + c["name"].get<std::string>() + ": " +
         c["detail"].get<std::string>() + "\n";
  for (const auto& t : rep["timings"])
    o += "  speed  " + t["operation"].get<std::string>() + " n=" + std::to_string(t["size"].get<size_t>()) + ": CPU " +
         std::to_string(static_cast<int>(t["cpuMs"].get<double>() + 0.5)) + " ms, GPU " +
         (t["gpuMs"].is_null() ? std::string("failed") : std::to_string(static_cast<int>(t["gpuMs"].get<double>() + 0.5)) + " ms") + "\n";
  o += "  Result:         " + rep["summary"].get<std::string>() + "\n";
  if (report_file.empty()) {
    std::string stamp = rep["createdUtc"].get<std::string>();
    std::replace(stamp.begin(), stamp.end(), ':', '-');
    report_file = "hashvault-gpu-selftest-" + stamp + ".json";
  }
  {
    AtomicFileWriter w(path_from_utf8(report_file));
    w.write(rep.dump(2));
    w.commit();
  }
  o += "  Report written: " + report_file + "\n";
  out(o);
  return rep["passed"].get<bool>() ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t** wargv) {
  ::SetConsoleOutputCP(CP_UTF8);
  ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);  // no "insert disk" dialogs
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i) args.push_back(hv::wide_to_utf8(wargv[i]));
  std::vector<const char*> argv;
  for (auto& a : args) argv.push_back(a.c_str());

  CLI::App app{"HashVault engine " HV_VERSION_STRING};
  app.fallthrough();  // global options (--data-dir, -v) may also follow the subcommand
  app.set_version_flag("--version", HV_VERSION_STRING);
  bool rpc = false, verbose = false;
  std::string data_dir;
  app.add_flag("--rpc", rpc, "Run the JSON-RPC server on stdin/stdout (used by the HashVault app)");
  app.add_option("--data-dir", data_dir, "Folder for the database and logs (default: %LOCALAPPDATA%\\HashVault)");
  app.add_flag("-v,--verbose", verbose, "Verbose logging");

  auto* hash = app.add_subcommand("hash", "Hash files and folders");
  std::vector<std::string> h_inputs, h_inc, h_exc;
  std::string h_algos = "sha256";
  bool h_norec = false, h_json = false;
  hash->add_option("paths", h_inputs, "Files or folders")->required();
  hash->add_option("-a,--algorithms", h_algos, "Algorithms, comma-separated or repeated (default sha256)")
      ->delimiter(',')
      ->multi_option_policy(CLI::MultiOptionPolicy::Join);  // "-a md5 -a sha1" == "-a md5,sha1"
  hash->add_flag("--no-recursive", h_norec, "Do not descend into sub-folders");
  hash->add_option("--include", h_inc, "Only files matching this pattern (repeatable)");
  hash->add_option("--exclude", h_exc, "Skip files and folders matching this pattern (repeatable)");
  hash->add_flag("--json", h_json, "One JSON object per file");

  auto* check = app.add_subcommand("check", "Verify one file against an expected hash");
  std::string c_file, c_hash, c_algo;
  check->add_option("file", c_file)->required();
  check->add_option("expected", c_hash)->required();
  check->add_option("-a,--algorithm", c_algo, "Algorithm (default: detected from the hash length)");

  auto* verify = app.add_subcommand("verify", "Verify the files listed in a checksum file");
  std::string v_file, v_base, v_algo;
  verify->add_option("checksum-file", v_file)->required();
  verify->add_option("--base-dir", v_base, "Folder the listed paths are relative to (default: the checksum file's folder)");
  verify->add_option("-a,--algorithm", v_algo, "Algorithm, if it cannot be detected");

  auto* selftest = app.add_subcommand("gpu-selftest", "Check the NVIDIA GPU: detection, CPU/GPU parity, speed; writes a report");
  std::string s_report;
  bool selftest_flag = false;
  // A global option, so it works both after "gpu-selftest" (fallthrough) and with --gpu-selftest.
  app.add_option("--report", s_report, "GPU self-test report file (default: hashvault-gpu-selftest-<time>.json here)");
  app.add_flag("--gpu-selftest", selftest_flag, "Same as the gpu-selftest command");

  auto* algos = app.add_subcommand("algorithms", "List supported algorithms");
  auto* version = app.add_subcommand("version", "Print version and library information");

  try {
    app.parse(static_cast<int>(argv.size()), argv.data());
  } catch (const CLI::ParseError& e) {
    // --help / --version print and succeed; anything else is a usage error (documented exit code 2).
    const int rc = app.exit(e);
    return rc == 0 ? 0 : 2;
  }

  const auto dir = data_dir.empty() ? hv::default_data_dir() : hv::path_from_utf8(data_dir);
  try {
    if (*hash) return cmd_hash(h_inputs, h_algos, !h_norec, h_inc, h_exc, h_json);
    if (*check) return cmd_check(c_file, c_hash, c_algo);
    if (*verify) return cmd_verify(v_file, v_base, v_algo);
    if (*selftest || selftest_flag) return cmd_gpu_selftest(s_report);
    if (*algos) {
      for (const auto& a : hv::all_algorithms())
        out(std::string(a.key) + "\t" + std::string(a.name) + "\t" + std::to_string(a.bits) + " bits" +
            (a.legacy ? "\tlegacy" : "") + (a.keyed ? "\tneeds key" : "") +
            (a.family == hv::AlgoFamily::Fuzzy ? "\tsimilarity hash" : "") + "\n");
      return 0;
    }
    if (*version) {
      out("HashVault engine " HV_VERSION_STRING "\n");
      for (const auto& [n, v] : hv::crypto_library_versions()) out("  " + n + " " + v + "\n");
      return 0;
    }
    if (!rpc) {
      out(app.help());
      return 2;
    }

    // ---- RPC server mode ----
    hv::RpcServer server;
    server.attach_stdio();  // before anything can print
    hv::log::init(dir / L"logs", verbose);
    hv::log::info("engine.start", {{"version", HV_VERSION_STRING}, {"pid", static_cast<int64_t>(::GetCurrentProcessId())}});
    {
      hv::Service service({dir, HV_VERSION_STRING}, server);
      server.notify("engine.ready", {{"version", HV_VERSION_STRING}, {"protocolVersion", hv::RpcServer::kProtocolVersion}});
      server.run();
      hv::log::info("engine.stopping");
    }
    hv::log::flush();
    return 0;
  } catch (const hv::Error& e) {
    err("hashvault: " + std::string(e.what()) + "\n");
    hv::log::error("engine.fatal", {{"error", e.what()}});
    hv::log::flush();
    return e.code() == hv::ErrorCode::InvalidArgument ? 2 : 3;
  } catch (const std::exception& e) {
    err("hashvault: internal error: " + std::string(e.what()) + "\n");
    hv::log::error("engine.fatal", {{"error", e.what()}});
    hv::log::flush();
    return 3;
  }
}
