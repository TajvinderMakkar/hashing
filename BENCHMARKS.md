# HashVault benchmarks

Phase 6 (2026-12-09). These numbers come from one laptop and are meant for comparing
settings and routing choices, not for advertising. Re-run them on your own hardware
with the commands in §6.

## 1. Machine

| | |
|---|---|
| CPU | Intel Core i5-1335U: 2 performance cores + 8 efficiency cores, 12 threads, SHA extensions |
| RAM | 15.7 GB |
| Storage | Internal SSD |
| OS | Windows 11 Home 25H2 (build 26200) |
| GPU | Intel integrated only; no NVIDIA GPU, so no CUDA numbers from this machine (§5) |
| Build | MSVC v143, `cpu-release` preset |

### Caveats

- **Files come from the Windows file cache.** The benchmarks read files they have just written. A cold read is limited by the drive, and the drive's sequential read speed is the real ceiling for large files.
- **Windows Defender scans a file the first time it is opened.** Real-time protection is on here. The first job over 6,000 newly written files ran at 130–480 files/s; later runs over the same files reach several thousand per second. Users will see the slower figure the first time they hash freshly copied data.
- **Laptop clocks vary.** Between sessions the same benchmark moved by up to 2×, depending on power state and temperature. Before/after comparisons in §3 were run alternately in the same session.

## 2. Hashing speed (one core, data in memory)

`BM_Algorithm`: one update over 64 MiB.

| Algorithm | Speed |
|---|---|
| MD5 | 907 MiB/s |
| SHA-1 | 2.11 GiB/s |
| SHA-256 | 1.91 GiB/s |
| SHA-512 | 800 MiB/s |
| SHA3-256 | 549 MiB/s |
| SHA3-512 | 297 MiB/s |
| BLAKE3 | 15.3 GiB/s (multithreaded) |
| xxHash3-64 | 13.6 GiB/s |
| xxHash3-128 | 12.9 GiB/s |
| CRC32 | 11.9 GiB/s |
| CRC32C | 17.5 GiB/s |
| HMAC-SHA-256 | 1.86 GiB/s |
| HMAC-SHA-512 | 817 MiB/s |

`BM_MultiHasher`: several algorithms in one pass. Each algorithm runs on its own thread, so a set runs at roughly the speed of its slowest member.

| Set | Speed | Slowest member alone |
|---|---|---|
| SHA-256 | 1.86 GiB/s | 1.91 GiB/s |
| MD5 + SHA-1 + SHA-256 | 863 MiB/s | MD5, 907 MiB/s |
| 5 algorithms | 638 MiB/s | SHA-512, 800 MiB/s |
| All 11 unkeyed | 239 MiB/s | SHA3-512, 297 MiB/s |

The larger sets lose about 20% because some threads land on efficiency cores.

## 3. Files and jobs

### Read chunk size

`BM_FileChunk`: one 512 MiB file, SHA-256 + BLAKE3.

| Chunk | Speed |
|---|---|
| 64 KiB | 0.99 GiB/s |
| 256 KiB | 1.15 GiB/s |
| 1 MiB | 1.28 GiB/s |
| **4 MiB (default)** | 1.27 GiB/s |
| 16 MiB | 1.24 GiB/s |

**Decision:** keep 4 MiB. Anything from 1 MiB up performs the same, and larger chunks only use more memory.

### Readers per drive

`BM_LargeFiles` (12 × 64 MiB, SHA-256) and `BM_SmallFiles` (4,000 × 16 KiB, SHA-256):

| Readers | Large files | Small files |
|---|---|---|
| 1 | 1.18 GiB/s | 5,819 files/s |
| 4 | 3.83 GiB/s | 23,420 files/s |
| 6 | 5.33 GiB/s | **31,984 files/s** |
| 8 | not run in this session | 28,110 files/s |
| 12 | 6.45 GiB/s | 26,790 files/s |

**Decision:** keep the SSD default `clamp(threads / 2, 2, 8)`, which gives 6 readers here: the best small-file figure, and most of the large-file one. Hard disks keep 1 reader; seeking costs more than parallelism gains.

### Fix 1: small-file reads

Every file used to get two zero-filled 4 MiB buffers, even a 16 KiB file. Buffers are now sized to the file (rounded up to 4 KiB) and left uninitialised. Small files at 12 readers went from 1,970 to 26,790 files/s; at 1 reader, from 456 to 5,819 files/s.

### Fixes 2–4: per-file job overhead

A whole job adds more per file than the hashing itself: walking the folder, the cache, the history comparison and storing the result. Three causes were found and fixed:

1. **A notification per file that nothing used.** The engine sent `job.item` over the pipe for every file. The app pages results with `job.results` and never read these notifications. They are removed.
2. **One shared reader connection.** Cache lookups ran one at a time through one SQLite connection, preparing the SQL again on every call. They now use a pool of connections, one per reader thread, with statements kept prepared.
3. **History lookups during writes.** Comparing with history read the `items` table while the same job was writing to it. After each commit every reader had to reload those pages: about 700 µs per lookup, against 6 µs when no job was writing. The comparison now runs on the database's writer thread, just before the item is stored; that thread's page cache stays valid. The writer also keeps its per-item INSERT statements prepared.

`tools/bench_job.py`: the whole job over RPC, 6,000 × 16 KiB, SHA-256. Times are measured inside the engine. Old and new engines ran alternately on the same files in one session.

| Mode | Before | After | Speed-up |
|---|---|---|---|
| Defaults (cache + history), files unchanged | 1.81–2.77 s | 0.91–1.50 s | about 2× |
| History only | 2.07–2.27 s | 0.83–0.98 s | about 2.3× |
| Cache only | 1.57–1.86 s | 0.50–0.52 s | about 3.3× |
| No cache, no history | 1.69–2.06 s | 0.53–0.55 s | about 3.5× |

With the defaults that is roughly 4,000–6,500 small files per second, end to end. Large files are limited by the hash speed and the drive, not by per-file overhead.

Walking alone (`BM_WalkSmallFiles`) runs at about 1.4 million entries per second, so it is never the bottleneck.

## 4. Images and video

Measured in a later session, when this laptop was running about 1.7× slower overall; compare rows with each other, not with §2–3.

| Benchmark | Time | Note |
|---|---|---|
| Decode a 1600 × 1004 JPEG (`BM_DecodeJpeg1600`) | 19.8 ms | 11.6 ms in the faster session |
| aHash + dHash + pHash + wHash from prepared tiles (`BM_TileHashesOneImage`) | 5.75 µs | 2.8 µs in the faster session; 0.03% of the decode either way |
| 12 MP luma conversion, scalar / AVX2 (`BM_Luma12MP`) | 22.3 / 10.6 ms | |
| 12 MP tile preparation, scalar / AVX2 (`BM_Tiles12MP`) | 9.1 / 5.8 ms | |
| Every image hash for one 12 MP image: pixel SHA-256, metadata, four perceptual hashes, PDQ (`BM_AllHashes12MP`) | 61.6 ms | excludes decoding |

Similarity search over 100,000 hashes (`bench_image.cpp`):

| Benchmark | Multi-index search | Linear scan |
|---|---|---|
| 64-bit hash, distance ≤ 10, one query | 49.7 µs | 184 µs |
| 256-bit PDQ, distance ≤ 31, one query | 76.0 µs | 368 µs |
| Build index: 64-bit / PDQ | 5.95 ms / 24.0 ms | n/a |
| Group all 100k, 64-bit ≤ 10 / PDQ ≤ 31 | 524 ms / 548 ms | n/a |

Video decoding and hashing (`bench_video.cpp`, decoded frames per second, software decoding):

| Clip | Frames per second |
|---|---|
| H.264, every frame | 4,012 |
| H.264, scene sampling + fingerprint | 4,030 |
| HEVC 10-bit, every frame | 1,056 |
| AV1, every frame | 826 |

Video numbers are in [docs/VIDEO_HASHING.md §9](docs/VIDEO_HASHING.md): hashing all 250 frames of the H.264 test clip takes about 38 ms; matching a library of 1,000 ten-minute fingerprints takes 255 ms.

## 5. Where work runs: routing decisions

| Work | Runs on | Why |
|---|---|---|
| Cryptographic and checksum hashes | CPU, always | Each file's digest is a sequential chain that one GPU can't split. SHA-256 already runs at 1.9 GiB/s per core with SHA extensions, and BLAKE3 at 15 GiB/s, both above typical SSD read speed. A GPU would only add copying. No GPU crypto path is built (§8.6 of ARCHITECTURE.md). |
| Perceptual hashes of images | CPU | The four hashes take 2.8 µs per image, against 11.6 ms to decode a typical JPEG: about 0.02% of the time (0.03% in the slower session). Moving them cannot speed up a scan. The CUDA kernel exists and is checked by the self-test, but nothing routes to it by default. |
| Similarity search over many hashes | GPU when the self-test shows it wins, else CPU | Brute force on the GPU is used only when the number of comparisons reaches `pairsMinComparisons` (default 2×10⁸) **and** the GPU is estimated faster than the CPU's multi-index search, scaled by the measured speed-up (default 20×). The self-test measures both on the actual device and replaces the defaults. |
| Video decoding | NVDEC (NVIDIA), then D3D11VA, then software | Decoding is most of the cost of video analysis. Frame hashes are identical on every path. |

### GPU numbers

This laptop has no NVIDIA GPU, so the GPU columns cannot be measured here and are not filled in with estimates. On an NVIDIA machine, **Settings → Compute → Run self-test**, or

```
hashvault_engine gpu-selftest --report gpu-selftest.json
```

checks GPU results against the CPU, times tiles and similarity pairs on both, and stores the thresholds it calibrates. [GPU_TESTING.md](GPU_TESTING.md) explains the report. Those measurements are what the router uses on that machine.

## 6. Reproducing

```powershell
cd engine
cmake --build --preset cpu-release
.\build\cpu\Release\hashvault_bench.exe                       # all micro-benchmarks
.\build\cpu\Release\hashvault_bench.exe --benchmark_filter=BM_SmallFiles/6`|BM_JobSmallFiles
cd ..
python tools\bench_job.py engine\build\cpu\Release\hashvault_engine.exe --files 6000 --variants
# Compare two engine builds on the same files, alternating runs:
python tools\bench_job.py old\hashvault_engine.exe new\hashvault_engine.exe --variants --rounds 2
```

Run `BM_JobSmallFiles` after another benchmark that reads the same files (as in the filter above), or its first iteration includes Defender's first-open scan.
