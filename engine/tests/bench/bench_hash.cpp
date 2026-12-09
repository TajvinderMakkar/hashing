// File-hashing performance (Phase 6): per-algorithm throughput, single-pass multi-algorithm
// cost, read chunk size, and file-level concurrency. Files are written to %TEMP% first and are
// then read from the Windows file cache, so these numbers measure the CPU side of the pipeline;
// on a real job the drive's own read speed is the ceiling (see BENCHMARKS.md).
#include <benchmark/benchmark.h>

#include <process.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

#include "hashvault/algorithms.h"
#include "hashvault/file_hash.h"
#include "hashvault/jobs.h"
#include "hashvault/multi_hasher.h"
#include "hashvault/store.h"
#include "hashvault/text.h"
#include "hashvault/walker.h"

namespace {

namespace fs = std::filesystem;

const std::vector<uint8_t>& buffer() {
  static const std::vector<uint8_t> b = [] {
    std::vector<uint8_t> v(64u << 20);
    std::mt19937_64 rng(1);
    for (size_t i = 0; i < v.size(); i += 8) {
      const uint64_t x = rng();
      std::memcpy(v.data() + i, &x, 8);
    }
    return v;
  }();
  return b;
}

const std::vector<uint8_t> kKey(32, 0x5A);

void BM_Algorithm(benchmark::State& st) {
  const auto& info = hv::all_algorithms()[static_cast<size_t>(st.range(0))];
  const auto& buf = buffer();
  for (auto _ : st) {
    auto h = hv::make_hasher(info.id, info.keyed ? std::span<const uint8_t>(kKey) : std::span<const uint8_t>());
    h->update(buf.data(), buf.size());
    benchmark::DoNotOptimize(h->finish());
  }
  st.SetBytesProcessed(static_cast<int64_t>(st.iterations()) * static_cast<int64_t>(buf.size()));
  st.SetLabel(std::string(info.name));
}

void AlgorithmArgs(benchmark::Benchmark* b) {
  for (size_t i = 0; i < hv::all_algorithms().size(); ++i) b->Arg(static_cast<int64_t>(i));
}
BENCHMARK(BM_Algorithm)->Apply(AlgorithmArgs)->Unit(benchmark::kMillisecond)->UseRealTime();

// Single pass over 64 MiB with several algorithms: the chunk goes to each hasher in parallel.
std::vector<hv::Algo> preset(int k) {
  auto a = [](const char* s) { return *hv::parse_algo(s); };
  switch (k) {
    case 0: return {a("sha256")};
    case 1: return {a("md5"), a("sha1"), a("sha256")};
    case 2: return {a("md5"), a("sha1"), a("sha256"), a("sha512"), a("blake3")};
    default: {
      std::vector<hv::Algo> all;
      for (const auto& i : hv::all_algorithms())
        if (!i.keyed) all.push_back(i.id);
      return all;
    }
  }
}

void BM_MultiHasher(benchmark::State& st) {
  const auto algos = preset(static_cast<int>(st.range(0)));
  const auto& buf = buffer();
  constexpr size_t kChunk = 4u << 20;
  for (auto _ : st) {
    hv::MultiHasher mh(hv::HashRequest{algos, {}, 0});
    for (size_t o = 0; o < buf.size(); o += kChunk) mh.update(std::span<const uint8_t>(buf.data() + o, kChunk));
    benchmark::DoNotOptimize(mh.finish());
  }
  st.SetBytesProcessed(static_cast<int64_t>(st.iterations()) * static_cast<int64_t>(buf.size()));
  static const char* names[] = {"SHA-256", "MD5+SHA-1+SHA-256", "MD5+SHA-1+SHA-256+SHA-512+BLAKE3", "all unkeyed"};
  st.SetLabel(names[std::min<int64_t>(st.range(0), 3)] + std::string(" (") + std::to_string(algos.size()) + " algorithms)");
}
BENCHMARK(BM_MultiHasher)->DenseRange(0, 3)->Unit(benchmark::kMillisecond)->UseRealTime();

// Test files under %TEMP%, created once per process.
// Defined before g_cleanup (same translation unit), so it outlives it.
const fs::path g_temp = fs::temp_directory_path() / ("hv-bench-" + std::to_string(_getpid()));

fs::path temp_dir() {
  fs::create_directories(g_temp);
  return g_temp;
}

void write_file(const fs::path& p, size_t size, uint64_t seed) {
  std::ofstream o(p, std::ios::binary);
  const auto& buf = buffer();
  size_t off = seed % 4096;
  while (size) {
    const size_t n = std::min(size, buf.size() - off);
    o.write(reinterpret_cast<const char*>(buf.data() + off), static_cast<std::streamsize>(n));
    size -= n;
    off = 0;
  }
}

const fs::path& big_file() {
  static const fs::path p = [] {
    auto f = temp_dir() / "big.bin";
    write_file(f, 512u << 20, 0);
    return f;
  }();
  return p;
}

// Read chunk size for one large file (SHA-256 + BLAKE3).
void BM_FileChunk(benchmark::State& st) {
  const size_t chunk = static_cast<size_t>(st.range(0)) << 10;
  const auto& f = big_file();
  const hv::HashRequest req{{*hv::parse_algo("sha256"), *hv::parse_algo("blake3")}, {}, 0};
  for (auto _ : st) benchmark::DoNotOptimize(hv::hash_file(f, req, nullptr, nullptr, chunk));
  st.SetBytesProcessed(static_cast<int64_t>(st.iterations()) * static_cast<int64_t>(fs::file_size(f)));
  st.SetLabel(std::to_string(st.range(0)) + " KiB chunks");
}
BENCHMARK(BM_FileChunk)->Arg(64)->Arg(256)->Arg(1024)->Arg(4096)->Arg(16384)->Unit(benchmark::kMillisecond)->UseRealTime();

// Many files at once with N reader threads (as a job does per drive).
std::vector<fs::path> make_files(const char* tag, size_t count, size_t size) {
  std::vector<fs::path> v;
  const auto dir = temp_dir() / tag;
  fs::create_directories(dir);
  for (size_t i = 0; i < count; ++i) {
    v.push_back(dir / (std::to_string(i) + ".bin"));
    if (!fs::exists(v.back())) write_file(v.back(), size, i);
  }
  return v;
}

void run_files(benchmark::State& st, const std::vector<fs::path>& files, size_t each) {
  const unsigned threads = static_cast<unsigned>(st.range(0));
  const hv::HashRequest req{{*hv::parse_algo("sha256")}, {}, 0};
  for (auto _ : st) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
      pool.emplace_back([&] {
        for (size_t i; (i = next++) < files.size();) benchmark::DoNotOptimize(hv::hash_file(files[i], req, nullptr, nullptr));
      });
    for (auto& t : pool) t.join();
  }
  st.SetItemsProcessed(static_cast<int64_t>(st.iterations() * files.size()));
  st.SetBytesProcessed(static_cast<int64_t>(st.iterations() * files.size() * each));
  st.SetLabel(std::to_string(threads) + " readers");
}

void BM_SmallFiles(benchmark::State& st) {
  static const auto files = make_files("small", 4000, 16u << 10);
  run_files(st, files, 16u << 10);
}
BENCHMARK(BM_SmallFiles)->Arg(1)->Arg(2)->Arg(4)->Arg(6)->Arg(8)->Arg(12)->Arg(16)->Unit(benchmark::kMillisecond)->UseRealTime();

void BM_LargeFiles(benchmark::State& st) {
  static const auto files = make_files("large", 12, 64u << 20);
  run_files(st, files, 64u << 20);
}
BENCHMARK(BM_LargeFiles)->Arg(1)->Arg(2)->Arg(4)->Arg(6)->Arg(8)->Arg(12)->Unit(benchmark::kMillisecond)->UseRealTime();

// Walking the folder (enumeration, filters, sizes) for the small-file set.
void BM_WalkSmallFiles(benchmark::State& st) {
  static const auto files = make_files("small", 4000, 16u << 10);
  hv::WalkOptions w;
  for (auto _ : st) {
    size_t n = 0;
    hv::walk({temp_dir() / "small"}, w, nullptr, [&](hv::WalkEntry&&) { ++n; }, [](hv::WalkProblem&&) {});
    benchmark::DoNotOptimize(n);
  }
  st.SetItemsProcessed(static_cast<int64_t>(st.iterations() * files.size()));
}
BENCHMARK(BM_WalkSmallFiles)->Unit(benchmark::kMillisecond)->UseRealTime();

// A whole file_hash job in process (walk, hash, records, notifications), no RPC pipe.
void BM_JobSmallFiles(benchmark::State& st) {
  static const auto files = make_files("small", 4000, 16u << 10);
  const bool features = st.range(0) != 0;
  int run = 0;
  for (auto _ : st) {
    st.PauseTiming();
    const auto db = temp_dir() / ("job" + std::to_string(st.range(0)) + "-" + std::to_string(run++) + ".sqlite");
    auto store = std::make_unique<hv::Store>(db);
    std::atomic<int64_t> done_id{0};
    std::atomic<size_t> notes{0};
    auto jobs = std::make_unique<hv::JobManager>(*store, [&](const std::string& m, const nlohmann::json& p) {
      ++notes;
      if (m == "job.state" && p.value("state", "") == "completed") done_id = p.value("id", int64_t{0});
    });
    st.ResumeTiming();
    const auto row = jobs->submit("file_hash",
                                  {{"inputs", {hv::path_to_utf8(temp_dir() / "small")}},
                                   {"algorithms", {"sha256"}},
                                   {"useCache", features},
                                   {"compareWithHistory", features}},
                                  {}, std::nullopt, "bench");
    while (done_id.load() != row.id) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    store->flush();
    st.PauseTiming();
    st.counters["notifications"] = static_cast<double>(notes.load());
    jobs.reset();
    store.reset();
    st.ResumeTiming();
  }
  st.SetItemsProcessed(static_cast<int64_t>(st.iterations() * files.size()));
  st.SetLabel(features ? "cache + history" : "no cache, no history");
}
BENCHMARK(BM_JobSmallFiles)->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond)->UseRealTime()->Iterations(3);

struct Cleanup {
  ~Cleanup() {
    std::error_code ec;
    fs::remove_all(g_temp, ec);
  }
} g_cleanup;

}  // namespace
