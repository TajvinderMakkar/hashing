# HashVault — Architecture & Plan (Phase 0)

Status: **Phases 0–7 complete**, plus TLSH, image hashes in reports and release readiness (engine, Electron app, image hashing, video hashing, optional CUDA backend, performance, packaging). Start with [README.md](README.md); performance numbers are in [BENCHMARKS.md](BENCHMARKS.md). Plan written 2026-12-08; §15 records where the implementation differs from the plan.

This document covers what is in the project folder, the full UI inventory, every place dummy data must be replaced, the toolchain, the architecture, the CPU/CUDA compute-backend design, and the phased plan. Decisions I made with sensible defaults are marked **[Decision]**. Questions that need an answer are in §14.

---

## 1. What is in `C:\Aman\Hashing` today

| Item | What it is | Assessment |
|---|---|---|
| `Hash vault.zip` | The UI design (Google Stitch export) | **Source of truth.** Left untouched. Extracted fresh to `_work/design/`. |
| `Hash vault_extracted/`, `extracted/`, `extracted_ui/` | Three earlier extractions of the same zip | Byte-identical to the zip (verified by SHA-256). Redundant. |
| `hvcore/` | An earlier C++ engine attempt (CLI, NDJSON, ~70 KB source) plus a `build2/` folder holding vcpkg packages (~6,000 files) | Targets a different, broader "court forensic suite" spec (DSC signing, EWF, PoDoFo PDF). **Never compiled.** Configured with MinGW g++ rather than MSVC. Has correctness bugs: the zero-byte path returns hardcoded wrong digests (all-zero SHA-512, wrong BLAKE3, `"7e8f0a1b..."` placeholder for SHA3-256) and errors become empty results. Links **Exiv2, which is GPL**. **Not reusable.** |
| `electron-hvcore/` | An earlier Electron shell (plain JS, single 77 KB HTML) | Not TypeScript, no CSP, no validation layer. Superseded. |
| `docs/` | Earlier specs (ARCHITECTURE, CLI_SPEC, JSON_PROTOCOL, REPORTING, DECISIONS, STATUS) | Written for the other spec. Useful only as background. |
| `cAmanHashinghvcorebenchmarks/`, `cAmanHashinghvcoresrc/`, `cAmanHashinghvcoretests/` | Empty folders | Artifacts of a shell command that lost its backslashes. Safe to remove. |
| `.claude/` | Claude Code session state | Leave alone. |

**Proposal:** move `hvcore/`, `electron-hvcore/`, `docs/` and the three redundant extractions into `_archive/2026-12-08-previous-attempt/` (moved, not deleted), delete the three empty `cAmanHashing*` folders, and build the new layout in §7.2. See question Q4.

---

## 2. UI inventory

### 2.1 Tech stack of the design

| Aspect | What the design uses | Consequence for the product |
|---|---|---|
| Framework | None. Four standalone static HTML pages with inline vanilla JS (IIFE per page). | Needs a real app framework for live data. |
| Build tool | None | Need a bundler. |
| Styling | **Tailwind CSS v3 Play CDN** (`cdn.tailwindcss.com`, compiles in the browser at runtime) with an inline `tailwind.config`, plus a little custom CSS (high-contrast mode, `--hv-scale` text scaling, reduced motion) | The Play CDN cannot ship: it needs the network, injects `<style>` at runtime, and breaks a strict CSP. Must be **precompiled at build time** with the identical config. |
| Fonts/icons | Google Fonts CDN: IBM Plex Sans, JetBrains Mono, Noto Sans, Noto Sans Devanagari, Material Symbols Outlined | Must be **bundled locally** as woff2 (all OFL / Apache-2.0). The app must work offline. |
| State management | None. DOM toggled directly. | Need a store for engine status, jobs and settings. |
| Navigation | Relative links to files that do not exist (`../dashboard/Dashboard.html`, ...) and `#hash` anchors | Replace with a client-side router. |
| i18n | A 7-key EN/HI dictionary on the dashboard only | Need full i18n of every string. |
| Design system | `hashvault_design_system.md`: colors, type scale, spacing, radius, motion, voice. It references `components/*.html` sticker sheets **that are not in the zip**. | Rebuild the components from the screens themselves. |

**[Decision] Renderer stack:** React 19 + TypeScript + Vite 8, **Tailwind CSS 3.4 (v3-lts)** using the design's config verbatim (v4 changes config format and some class semantics; v3 reproduces the design exactly), Zustand for the store, a hash router, and fonts/icons bundled. Markup is ported from the Stitch HTML with the same classes. Visual parity is checked with Playwright screenshot comparisons against the original pages, after removing dummy data.

### 2.2 App shell (shared by all screens)

| Element | Design behavior | Real backing needed |
|---|---|---|
| Sidebar toggle | Hides sidebar | Pure UI. Persist in settings. |
| Brand "HashVault · Forensic Integrity Suite" | Static | None |
| **Case selector** (`CASE-2026-0418 — State Forensic Lab`, `CASE-2026-0392 — Treasury Audit Q4`, `Quick Verification (No Case)`) | Hardcoded options | Cases table in SQLite; jobs tagged with a case. **(Scope: Q1)** |
| Simple / Expert mode toggle | Shows/hides wizard vs. expert panel | Persisted setting |
| Language EN / हिन्दी | Swaps 7 strings | Full i18n catalog for every string. Hindi drafted by me, flagged for native review. |
| Text size 100–175% | Sets `--hv-scale` | Persisted setting |
| Theme Light / Dark / High Contrast | Toggles classes | Persisted setting |
| Help / 4-step tour modal | Static text | Static content. Step 4 promises an immutable audit log and PDF/DFXML reports, so it must only mention features that exist. **(Q1)** |
| **User profile "EV · E. Vance · Senior Examiner"** | Hardcoded | **[Decision]** "Examiner name" and "Role/title" in Settings, defaulting to the Windows account's display name. No login or user accounts unless Q1 says otherwise. |
| Breadcrumbs | Static | Derived from route |
| "Processed locally – files never leave this computer" | Static | True by design: the engine makes no network calls. Auto-update (a placeholder) is off by default so this stays true. |
| Status bar: "Engine Ready (v4.2)" | Hardcoded | Real engine state (starting / ready / busy / crashed-restarting) and real version |
| Status bar: "CPU: 12% \| GPU: Off" | Hardcoded | Engine process CPU % and GPU utilization (NVML when CUDA is active, otherwise "GPU: Not used" plus the reason) |
| Status bar: "Queue: 0 / 4 files" | Hardcoded | Live job queue count |
| Status bar: "Offline / Local-Only" | Static | True statement (see above) |
| **Status bar: "FIPS 140-3: Active"** | Hardcoded | **Cannot be shown as-is.** See §3 and Q2. |

### 2.3 Screen: Dashboard (`hashvault_dashboard`)

| Element | Dummy data | Real data source |
|---|---|---|
| Header + "Hash a File" CTA | – | Route to New Hash Job |
| Card "Jobs Today: 14 — 12 completed, 2 queued" | Hardcoded | `db.stats` → count of jobs since local midnight, grouped by state |
| Card "Files Hashed: 1,428 — 412.6 GB verified locally" | Hardcoded | `db.stats` → files and bytes processed today |
| Card "Mismatches Found: 1 — Action Needed" | Hardcoded | Count of unacknowledged mismatch results |
| Card "Pending Verifications: 3 — Awaiting Sign-off" | Hardcoded | Count of results with an expected hash/manifest still unverified, or awaiting acknowledgement. "Sign-off" wording depends on Q1. |
| Quick actions: Hash a file / Verify a hash / Compare two items | Links | Routes |
| Table "Recent Hash Jobs" (4 rows: `suspect_laptop_image.dd`, `bodycam_unit14.mp4`, `crime_scene_photo_09.png`, `financial_records_2025.zip`; size, time, algorithm, truncated digest, status) | Hardcoded | `job.list({limit: 5})` + primary digest of each job's first item |
| "View all results" | Link | Route to Batch Jobs/history |
| System Health: "FIPS 140-3 Mode Enabled" | Hardcoded | Q2 |
| System Health: "Hardware Engine 12 Threads" | Hardcoded | `engine.info` → worker threads, SIMD level (AVX2/scalar), compute device |
| System Health: "NSRL Reference Set v2026.09 Loaded" | Hardcoded | Q1 (Hash Libraries). If out of scope: replace with "Hash database: N records, cache size". |
| System Health: "Network Isolation Air-Gapped" | Hardcoded | The app cannot truthfully certify air-gapping. **[Decision]** Replace with "Network use: None (HashVault never connects)". |
| Footer status bar | Hardcoded | §2.2 |

### 2.4 Screen: New Hash Job (`hashvault_new_hash_job`)

| Element | Dummy data | Real backing |
|---|---|---|
| "Show Expert Terms" toggle | Swaps `data-plain` / `data-expert` labels | Pure UI + i18n |
| Simple Mode 3-step wizard banner | Static | Wizard state machine |
| Drop zone "Drop files, folders, images or videos here, or click to browse" | Button does nothing | Electron drag-and-drop (`webUtils.getPathForFile`) + native open dialogs (files and folders) |
| Drop-zone hint: "Supports disk images (.dd, .e01), archives (.zip, .iso), documents (.pdf)..." | Static | Any file can be hashed as bytes. Parsing **E01 contents** and **ZIP/ISO entries** is extra scope (Q1). |
| Queued files table (4 rows, name, "Detected Type" e.g. "PNG Image (EXIF present)", "MP4 Video (H.264 + AAC)", "ZIP Archive (412 entries)", size, Remove) | Hardcoded | `fs.probe(paths)` → magic-byte type detection, image metadata presence, FFmpeg stream probe (codec names), archive entry count. Folder rows show recursive count/size with include/exclude filters. |
| **Text input** hashing (brief) | Not in design | **[Decision]** Add a "Text" tab beside the drop zone, same styling. |
| **Include/exclude filters** for folders (brief) | Not in design | **[Decision]** Add a collapsible "Folder filters" row (glob patterns, hidden/system toggle, follow-symlinks off by default). |
| Purpose presets (6 radio cards) | Static | Map to algorithm sets (§5). "Legal evidence" mentions a chain-of-custody report and "images" mentions **PDQ**: Q1. |
| Category A: SHA-256, SHA-512, MD5, SHA-1, BLAKE3, SHA3-256/SHA3-512 checkboxes + badges ("FIPS Approved", "Legacy") | Static | `engine.algorithms` → registry with labels, bit length, badges. The "FIPS Approved" badge (an algorithm property) is accurate regardless of Q2. |
| Category B–E: HMAC key (password field), piecewise block size + Merkle root, xxHash3, CRC32C, ssdeep, TLSH | Static | HMAC: OpenSSL. Piecewise + Merkle: straightforward. xxHash3: official lib. **CRC32 vs CRC32C:** brief says CRC32, design says CRC32C; **[Decision]** support both. ssdeep: GPL, Q3. TLSH: Apache-2.0. |
| Category F: Raw Pixel Hash, EXIF/Metadata Hash, Perceptual (pHash, dHash, PDQ) | Static | Pixel hash + aHash/dHash/pHash/wHash (brief). Metadata hash = hash of the raw metadata blocks (EXIF/XMP/ICC/text chunks) in file order. PDQ: Q1. |
| Category G & H: Per-Stream Hashes, Frame SHA-256 (Keyframes), In-Memory Archive Entries | Static | Per-stream = hash of each stream's packet payloads via libavformat. Frame hashes per brief §3 with the 4 sampling modes (needs a sampling-mode control, **[Decision]** added inside category G). Archive entries: Q1. |
| "Auto-filtered for queued files" headings naming specific files | Hardcoded file names | Computed from probe results |
| "4 selected" counter | Hardcoded | Computed |
| Output format: "Results Table + DFXML / .sha256 / PDF Certificate" | Static | Brief requires CSV, JSON, checksum files. DFXML and PDF: Q1. |
| "Start Hashing" (link) | Navigates only | `job.start` → navigate to the live job view |
| Help-term popover | Static text | Static content (i18n) |

### 2.5 Screen: Results View (`hashvault_results_view`)

| Element | Dummy data | Real backing |
|---|---|---|
| Breadcrumb/title "JOB-2026-0891", "Completed 2026-12-07 19:08:14 UTC (19:08:14 PST)" | Hardcoded. Note the bug: the PST time equals UTC. | `job.get(id)`. Local time from the OS time zone. |
| Copy All / Export / Verify Against… | Non-functional | Clipboard (via main), `export.write` with a native save dialog, route to Verify prefilled |
| Mismatch alert + "Acknowledge Mismatch" → "Acknowledged by E. Vance" | Hardcoded, including "Two video frames (00:14:22 and 00:14:23) do not match" | A mismatch exists when a result differs from (a) an expected hash/manifest entry or (b) **the previous record of the same file in the hash database**. Frame-level localization compares stored per-frame hashes of the two runs. Acknowledgement is stored with examiner name + timestamp. |
| Results table (file, size, time, algorithm & bits, 8-char-grouped hash, Copy, status) | 3 hardcoded rows | `job.results(id, page)`, paginated and virtualized for 100k+ rows. One row per file with an expandable per-algorithm list. |
| **Live progress** (brief: files done, bytes/s, ETA, device, pause/resume/cancel) | Not in design | **[Decision]** The same screen shows a progress header while the job runs (progress bar, counters, device badge "CPU · AVX2 · 12 threads" or "GPU · RTX 4070", Pause/Resume/Cancel), then switches to the completed state. |
| Expanded record: Decoded Pixel Hash (RGB 8-bit), EXIF/Metadata Hash, pHash (64-bit), Timestamps | Hardcoded | Per-item detail from `job.item(id)` |
| Evidence-bag label QR (fake SVG pattern) | Fake | Real QR code of the SHA-256 (and job ID), generated locally in the renderer (`qrcode-generator`, MIT). Printable. |

### 2.6 Screen: Verify & Compare (`hashvault_verify_compare`)

| Element | Dummy data | Real backing |
|---|---|---|
| Tab 1: Target file + "Change", Expected SHA-256 input (prefilled) | Hardcoded | Open dialog / drop. **[Decision]** Auto-detect the algorithm from the digest length with a dropdown to disambiguate (64 hex → SHA-256 / SHA3-256 / BLAKE3). Spaces and case are ignored. |
| Verdict banner MATCH/MISMATCH + "Simulate Mismatch" button | Fake toggle | Real `verify.expected` result. **"Simulate Mismatch" is removed.** A progress state is shown while hashing a large file. |
| Tab 2: Item A/B cards (name, size, 4032×3024) | Hardcoded | Probe both items |
| Tab 2 table: Cryptographic SHA-256 / Perceptual pHash+dHash "94% Similar (Hamming 4)" / Fuzzy ssdeep "78/100" | Hardcoded | `compare.items`: crypto equality; perceptual Hamming per algorithm with a user-adjustable threshold (**[Decision]** slider added); fuzzy row = TLSH (or ssdeep per Q3). Folder-vs-folder compare (brief) uses the same tab with a diff table. **Video-vs-video timeline compare** (brief) is not designed: it gets its own panel (§2.7). |
| Tab 3: Manifest audit "/Evidence/CASE-2026-0418/" vs `intake_manifest.sha256`, counts OK/Modified/Missing/New, table | Hardcoded | `verify.manifest`: parses `sha256sum`/`md5sum` text format (both `  ` and ` *` binary markers), `.sha256`/`.md5`/`.sha1`/`.sha512`/`.b3`, BSD-style `SHA256 (file) = ...`, and HashVault JSON/CSV exports |

### 2.7 Sidebar destinations with **no design** (8 screens)

The sidebar links to these, but they are only `#anchors`. Each needs a new screen built from the same design system. **[Decision]** I will design them in the existing visual language (same shell, cards, tables, badges) and show you screenshots at the end of Phase 2/3/4 for approval.

| Screen | Needed for | Contents |
|---|---|---|
| **Image Analysis** | Brief §2 | Folder scan → duplicate groups (exact pixel) and near-duplicate clusters (perceptual) with thumbnails, threshold slider, algorithm picker, "keep/reveal in Explorer" actions; single-image lookup against the index |
| **Video Analysis** | Brief §3 | Per-video frame table (timestamp, pixel hash, pHash), duplicate/near-duplicate videos, "find this image/clip in videos", two-video timeline compare (aligned similarity strip) |
| **Batch Jobs** | Brief: pause/resume/cancel, history | Running + queued + finished jobs, per-job device and throughput, controls |
| **Settings** | Brief: compute device, GPU info, self-test | Compute device (Auto / CPU only / specific GPU), GPU name, VRAM, driver, CUDA active + reason in plain words, "Run GPU self-test" button, threads, cache controls, examiner name, log-file button, appearance |
| **Cases & Evidence** | Design only | Q1 |
| **Reports** | Design only | Q1 (export history at minimum) |
| **Hash Libraries** | Design only | Q1 (known-hash sets, NSRL import) |
| **Audit Log** | Design only | Q1 (hash-chained action log) |

---

## 3. Design elements I cannot support honestly as drawn

| Design element | Problem | Proposed alternative |
|---|---|---|
| "FIPS 140-3 Mode: Enabled / Active" | A FIPS claim is only true if the bundled crypto module is a CMVP-validated build (e.g. the OpenSSL FIPS provider built exactly per its certificate's security policy) running in FIPS mode. vcpkg's OpenSSL is not that. | Q2: either remove the badge, or ship the validated OpenSSL FIPS provider as a separate build step and show "FIPS provider: active (OpenSSL x.y, cert #...)" only when the self-test passes. |
| "Network Isolation: Air-Gapped" | The app cannot verify that a machine is air-gapped. | "Network use: none". True and verifiable. |
| "Simulate Mismatch" button | Demo control | Removed |
| ssdeep (GPL-2.0) | Linking GPL code into a closed product is not allowed. | Q3 |
| "E. Vance, Senior Examiner" | No user system in the brief | Examiner name from Settings |
| Mismatch text naming specific frames | Only possible if a prior run stored frame hashes | Shown only when that data exists; otherwise "File hash differs from the record of <date>". |

---

## 4. Toolchain on this machine

| Tool | Found | Version | Needed for | Action |
|---|---|---|---|---|
| Visual Studio Build Tools 2022 | Yes | 17.14 (MSVC 14.44.35207) | C++ engine, CUDA host compiler | **Use this.** Supported by CUDA 13.5 (VS 2022 17.x). |
| Visual Studio Build Tools 2026 | Yes | 18.8 (MSVC 14.51.36231) | Alternative | Also supported by CUDA 13.5. Kept as a fallback. |
| Visual Studio Build Tools 2019 | Yes | 16.11 (MSVC 14.29) | – | Not used. |
| Windows SDK | Yes | 10.0.26100.0 | Win32 APIs | OK |
| CMake | Yes | 4.4.4 | Build | OK |
| Ninja | Yes (via WinLibs MinGW on PATH) | – | Build | I will use the Ninja that ships with VS Build Tools via CMake presets, so CMake can't pick up MinGW `g++` by accident again (the old `hvcore/build2` did exactly that). |
| vcpkg | Yes, `C:\vcpkg` | 2026-11-30 | C++ deps | OK. `VCPKG_ROOT` is not set; the CMake presets will point at `C:\vcpkg`. |
| Node.js | Yes (nvm) | 24.18.1 | Electron toolchain | OK |
| npm | Yes | 11.16.0 | | OK |
| Git | Yes | 2.55.0 | Commits | OK |
| Python | Yes | 3.14.6 | Test-asset scripts | OK |
| FFmpeg CLI | Yes (winget, Gyan 9.1 full) | 9.1 | **Generating test videos only** | OK. The engine links FFmpeg *libraries* from vcpkg (LGPL, shared DLLs), not this GPL CLI build. |
| **CUDA Toolkit** | **Yes (installed 2026-12-09, Phase 5)** | 13.5.79 | Building `hashvault_cuda.dll` | **Install CUDA Toolkit 13.5 Update 1** (latest per NVIDIA's release notes, Dec 2026) for Windows x86_64. You need these components: *CUDA → Development → Compiler (nvcc)*, *Runtime → Libraries (cudart)*, *Development → Libraries headers*, *Visual Studio Integration*. Skip the display driver (the installer no longer bundles it since 13.1, and this machine has no NVIDIA GPU). Needed by Phase 5; Phases 1–4 build with `HASHVAULT_ENABLE_CUDA=OFF` until then. |
| NVIDIA driver / GPU | No (Intel Iris Xe) | – | – | Expected. CPU paths are fully tested here; GPU runs via the self-test on a GPU machine. |
| Electron | npm | 45.6.1 (latest) | App | Installed by npm in Phase 2 |
| electron-builder | npm | 26.18.0 | Installer | npm |
| Playwright | npm | latest | E2E | npm |

Machine: Intel i5-1335U (10 cores / 12 threads, AVX2), 15.7 GB RAM, 175 GB free. Benchmark numbers in BENCHMARKS.md will be from this laptop CPU, which is a modest baseline.

**Only one install is required from you: CUDA Toolkit 13.5 Update 1** (before Phase 5).

---

## 5. Feature → backend mapping

`RPC` = engine JSON-RPC method. `CB` = ComputeBackend. All jobs stream `job.progress` notifications.

| UI feature | Screen | Engine RPC | Core module | Compute | Library | Storage |
|---|---|---|---|---|---|---|
| Hash files/folders/drag-drop | New Job, Results | `job.start{kind:"file_hash"}` | `io`, `crypto`, `jobs` | CPU only (§8.6) | OpenSSL 3 (MD5, SHA-1, SHA-2, SHA-3, HMAC), BLAKE3 official, xxHash official, zlib-ng (CRC32), crc32c lib | `file_records`, `digests` cache |
| Hash text input | New Job | `hash.text` | `crypto` | CPU | same | none |
| Multi-algorithm single pass | – | (internal) | `crypto::MultiHasher` | CPU, one task per algorithm per chunk | – | – |
| Piecewise block hashes + Merkle root | New Job | option on `file_hash` | `crypto::Piecewise` | CPU | OpenSSL | `piecewise` |
| Verify vs expected hash | Verify tab 1 | `job.start{kind:"verify_expected"}` | `verify` | CPU | – | `results` |
| Verify vs checksum file | Verify tab 3 | `job.start{kind:"verify_manifest"}` | `verify::ManifestParser` | CPU | – | `results` |
| Compare two files/folders | Verify tab 2 | `job.start{kind:"compare"}` | `verify`, `image`, `fuzzy` | CPU/GPU | TLSH | `results` |
| Export CSV/JSON/checksum | Results | `export.write` | `export` | – | – | reads `results` |
| Exact pixel hash | New Job, Image | `file_hash` option / `image_scan` | `image::Decoder`, `image::Canonical` | CPU decode | libjpeg-turbo, libpng, libwebp, libtiff, giflib, libheif + libde265 | `image_hashes` |
| aHash / dHash / pHash / wHash | Image | `job.start{kind:"image_scan"}` | `phash` | **CB** (batched) | own integer implementation (§8.5) | `image_hashes` |
| Duplicate / near-duplicate search | Image | `similarity.query`, `similarity.groups` | `index::MultiIndex` | **CB** (GPU brute-force popcount above a size threshold) | – | `image_hashes` + in-memory index |
| Video frame hashing | Video | `job.start{kind:"video_scan"}` | `video::Decoder`, `video::Sampler` | **CB** (NVDEC→kernels when GPU active) | FFmpeg (avformat/avcodec/avutil/swscale, shared, LGPL) with `nvdec`, `d3d11va`, `dxva2` | `video_files`, `frame_hashes` |
| Video fingerprint, dup videos | Video | `video.fingerprint`, `similarity.videos` | `video::Fingerprint` | CB | – | `video_fingerprints` |
| Find image/clip inside video | Video | `video.locate` | `video::Locate` | CB | – | – |
| Timeline compare | Video | `video.compareTimeline` | `video::Align` | CB | – | – |
| Per-stream hashes | New Job | `file_hash` option | `video::Streams` | CPU | FFmpeg | `digests` |
| Detected type, size, EXIF present, codecs | New Job | `fs.probe` | `probe` | CPU | magic bytes + FFmpeg probe | – |
| Live progress, pause/resume/cancel | Results, Batch Jobs | `job.pause/resume/cancel`, notif `job.progress` | `jobs::Scheduler` | – | oneTBB | `jobs` |
| Job history, dashboard metrics | Dashboard, Batch Jobs | `job.list`, `db.stats` | `store` | – | SQLite | `jobs`, `results` |
| Mismatch vs previous record + acknowledge | Results, Dashboard | `results.acknowledge` | `store` | – | – | `acknowledgements` |
| Compute status, device select | Settings, status bar | `compute.status`, `compute.select` | `compute::Registry` | – | – | `settings` |
| GPU self-test | Settings, CLI `--gpu-selftest` | `compute.selftest` | `compute::SelfTest` | CPU+GPU | – | report file |
| Engine health (CPU %, queue) | Status bar | `engine.health` (polled 1 Hz) | `engine` | – | Win32 `GetProcessTimes` | – |
| Settings, appearance | Header, Settings | `settings.get/set` | `store` | – | – | `settings` |
| Open log file | Settings | main process (`shell.openPath`) | – | – | spdlog (engine), electron-log (main) | `%LOCALAPPDATA%\HashVault\logs` |
| Cases, audit log, hash libraries, reports, PDF, DFXML, PDQ, archive entries, E01 | various | – | – | – | – | **Q1** |

### Algorithm presets (design §2 → engine)

| Preset | Algorithms |
|---|---|
| Legal evidence | MD5 + SHA-1 + SHA-256 + SHA-512 |
| Verify download | SHA-256 |
| Duplicate/similar images | pixel hash + pHash + dHash (+ aHash, wHash available) (+ PDQ if Q1) |
| Was video edited | per-stream hashes + frame pixel hash + frame pHash + fingerprint |
| Fast check | xxHash3-128 + CRC32 |
| Government archival | SHA-256 + SHA3-512 + BLAKE3 |

---

## 6. Recommended architecture: summary

```
┌──────────────────────────── Electron app ─────────────────────────────┐
│ Renderer (React, sandboxed, CSP)                                      │
│   └─ typed API layer  src/renderer/api/*.ts  ──► window.hashvault.*   │
│ Preload (TS, contextBridge, ~15 functions, no Node exposed)           │
│ Main (TS)                                                             │
│   ├─ IPC handlers: every message validated with zod schemas           │
│   ├─ EngineHost: spawns engine, JSON-RPC client, restart/backoff      │
│   ├─ dialogs, clipboard, shell.openPath, save-path tokens             │
│   └─ hv:// protocol: serves app files + engine thumbnail cache        │
└───────────────┬───────────────────────────────────────────────────────┘
                │ stdin/stdout: JSON-RPC 2.0, one JSON object per line (UTF-8)
┌───────────────▼─────────── hashvault_engine.exe ──────────────────────┐
│ rpc ─► jobs (oneTBB work-stealing, pipelines, pause/cancel tokens)    │
│        ├─ crypto  ├─ image  ├─ video  ├─ index  ├─ verify  ├─ export   │
│        └─ store (SQLite, WAL)                                          │
│ ComputeBackend interface ─► CpuBackend (AVX2 / scalar)                 │
│                          └► CudaBackend ──LoadLibraryEx──► hashvault_cuda.dll
│                                                (C ABI, cudart64_13.dll)│
└───────────────────────────────────────────────────────────────────────┘
```

**Sidecar vs Node-API addon.** The sidecar wins, and I found no strong reason to use an addon. Crash isolation is the key: FFmpeg on a malformed file or a GPU driver fault can kill a process, and that must not be Electron. The sidecar also needs no ABI rebuild per Electron release, gets its own heap and threads, can be killed for a hard cancel, and its CLI mode (`hashvault_engine hash ...`) doubles as a test harness. The cost is JSON serialization, which is negligible next to hashing; large result sets are paginated.

---

## 7. Detailed architecture

### 7.1 C++ engine targets

| Target | Type | Contents |
|---|---|---|
| `hashvault_core` | static lib | algorithms, CPU implementations, job system, I/O, image/video decode, index, store, ComputeBackend interface + CpuBackend + CudaBackend *loader* (no CUDA headers or libs) |
| `hashvault_cuda` | **DLL**, only when `HASHVAULT_ENABLE_CUDA=ON` | kernels + device management. Exports one C function `hv_cuda_get_api(uint32_t abi_version)` that returns a struct of C function pointers. Only C types cross the boundary, so CRT/STL mismatches are impossible. |
| `hashvault_engine` | exe | RPC server + CLI (`--gpu-selftest`, `hash`, `verify`, `bench`). **Links neither CUDA nor nvcuda.** |
| `hashvault_tests` | exe | GoogleTest suites |
| `hashvault_bench` | exe | Google Benchmark suites |

C++20, MSVC 14.44, `/W4 /permissive- /utf-8 /EHsc`, warnings as errors in CI. Dynamic CRT (`/MD`), because FFmpeg/libheif ship as DLLs and must share the CRT. vcpkg triplet **x64-windows** (DLLs) for LGPL libraries; the others link statically via a custom overlay triplet `x64-windows-hv` that sets per-port linkage. Application manifest: `longPathAware`, UTF-8 active code page, `asInvoker`.

**vcpkg dependencies:** openssl, blake3, xxhash, zlib-ng, crc32c, libjpeg-turbo, libpng, libwebp, tiff, giflib, libheif (+ libde265), ffmpeg[avcodec,avformat,swscale,nvcodec,dav1d] (no `gpl` feature), tbb, sqlite3, nlohmann-json, spdlog, cli11, gtest, benchmark, tlsh (if no vcpkg port, vendored with its Apache-2.0 license). All versions pinned via `builtin-baseline`.

### 7.2 Repository layout

```
/ARCHITECTURE.md  README.md  BENCHMARKS.md  GPU_TESTING.md  THIRD_PARTY_LICENSES.md
/build.ps1                      one-command build: engine (CUDA) → UI → installer
/engine/
  CMakeLists.txt  CMakePresets.json  vcpkg.json  triplets/
  core/      include/hashvault/...  src/{io,crypto,image,video,index,verify,export,jobs,store,compute,probe,rpc}
  cuda/      include/hv_cuda_api.h (C ABI)  src/*.cu
  shared/    hv_kernels_math.h   (__host__ __device__ integer math shared by CPU and GPU, §8.5)
  engine/    main.cpp
  tests/     unit/ parity/ fallback/ robustness/  data/ (generated)
  bench/
/app/
  package.json  electron-builder.yml  vite.config.ts  tailwind.config.ts (design config verbatim)
  src/main/  src/preload/  src/renderer/{api,screens,components,store,i18n}  src/shared/ (IPC schemas, types)
  e2e/  (Playwright)
/tools/      gen-test-media.py (FFmpeg/Pillow test assets), license collection
/_work/design/   extracted design (reference)
```

### 7.3 Engine ↔ main protocol

- **Transport:** JSON-RPC 2.0, UTF-8, **one message per line** on stdin/stdout. JSON escapes all newlines, so framing is unambiguous.
- **Stdout protection:** at startup the engine duplicates the real stdout handle for RPC, then points fd 1 at `NUL`, so any library that `printf`s cannot corrupt the stream. FFmpeg logs go through `av_log_set_callback` into spdlog.
- **Requests** (main → engine): `engine.info`, `engine.health`, `engine.shutdown`, `compute.status`, `compute.select`, `compute.selftest`, `fs.probe`, `hash.text`, `job.start`, `job.pause`, `job.resume`, `job.cancel`, `job.list`, `job.get`, `job.results` (cursor-paginated), `job.item`, `results.acknowledge`, `verify.*` (as job kinds), `similarity.query`, `similarity.groups`, `video.locate`, `video.compareTimeline`, `export.write`, `db.stats`, `settings.get/set`, `cache.clear`.
- **Notifications** (engine → main): `job.progress` (throttled to 10 Hz: files done/total, bytes done/total, bytes/s, ETA, current file, device), `job.state`, `compute.changed`, `engine.log` (warnings only).
- **Versioning:** `engine.info` returns `protocolVersion`. Main refuses a mismatched engine with a clear message.
- **Crash handling:** EngineHost restarts the engine with backoff (1 s, 2 s, 5 s; at most 3 in 60 s). Jobs in flight are marked `interrupted` in SQLite, with checkpoints of completed items. The UI offers **Resume**, which skips finished files. If the crash happened while the GPU was active, the restarted engine runs that job **CPU-only** and logs why.

### 7.4 Job system & performance

- **oneTBB** (Apache-2.0) provides the work-stealing scheduler and `parallel_pipeline` / flow graphs, which is mature and avoids hand-writing a scheduler. **[Decision]**
- **File hashing pipeline:** enumerate (directory walk, filters) → read (overlapped `ReadFile`, 4 MiB chunks, 2–3 buffers in flight per file, `FILE_FLAG_SEQUENTIAL_SCAN`) → hash (each selected algorithm runs as its own task on the same chunk, so one read pass costs the *slowest* algorithm rather than the sum) → record. Many files run concurrently; concurrency is limited per volume (HDD: 1–2 files, SSD/NVMe: more; detected via `IOCTL_STORAGE_QUERY_PROPERTY` seek penalty) so spinning disks don't thrash.
- **Buffered reads instead of memory-mapping [Decision]:** on Windows, an I/O error on a mapped file (network drive dropout, bad sector) arrives as an `EXCEPTION_IN_PAGE_ERROR` access violation in the middle of the hash code. Overlapped buffered reads return a clean error code and are equally fast for sequential reads. Files over 4 GB are handled with 64-bit offsets throughout.
- **BLAKE3** large files use its multithreaded `update_tbb` path.
- **Pause** = workers block at the next chunk boundary (hash state stays in memory, so a 64 GB file pauses mid-file). **Cancel** = token checked at each chunk; the engine responds within ~50 ms.
- **Cache:** key = volume serial + NTFS file ID + full path + size + last-write time (+ algorithm set). Unchanged files are served from SQLite; the UI shows "cached" and the user can force rehash.
- **Windows correctness:** all paths are `std::filesystem::path` (wide) internally and UTF-8 on the wire; `\\?\` prefix for long paths; files opened with `FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE`; error codes mapped to plain messages ("File is in use by another program", "Access denied", "Network path not found", "Path too long for this drive"). Each item fails independently; the job continues.
- **SIMD:** AVX2 with runtime CPUID dispatch and scalar fallback for pixel conversion, area downscale, the integer DCT and popcount. Tests run both paths and require identical output.

### 7.5 Storage (SQLite, owned by the engine)

Single DB `%LOCALAPPDATA%\HashVault\hashvault.db`, WAL mode, `user_version` migrations. Only the engine opens it, so main never touches SQLite (no native Node module). Tables: `settings`, `jobs`, `job_items`, `file_records` (identity + size + mtime), `digests` (file_record, algorithm, value), `image_hashes` (pixel hash, ahash/dhash/phash/whash as INTEGER 64-bit, decoder versions), `video_files`, `frame_hashes` (pts, pixel hash, phash), `video_fingerprints`, `results` (job verdicts), `acknowledgements`, plus Q1 tables. Thumbnails are cached as small WebP files under `%LOCALAPPDATA%\HashVault\thumbs`.

### 7.6 Electron security

- `contextIsolation: true`, `nodeIntegration: false`, `sandbox: true`, `webSecurity: true`; no `remote`; `setWindowOpenHandler` → deny; `will-navigate` blocked; permission requests denied.
- Content is served from a custom `hv://app/` protocol (not `file://`). CSP: `default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' hv: data:; font-src 'self'; connect-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'`. Tailwind is precompiled, so no inline styles or scripts are needed.
- Preload exposes `window.hashvault` with a fixed list of functions. Every IPC payload is validated in main with **zod** schemas shared with the renderer types; unknown channels and invalid payloads are rejected and logged.
- File access: the renderer never names a path to *write*. Exports go to a path chosen in main's save dialog. Read paths come from dialogs, drag-and-drop or typed input and are normalized/validated in main.
- Electron Fuses: `RunAsNode` off, `EnableNodeOptionsEnvironmentVariable` off, `EnableNodeCliInspectArguments` off, ASAR integrity on, `OnlyLoadAppFromAsar` on.

---

## 8. Compute backend design (CPU / CUDA)

### 8.1 Interface

```cpp
class ComputeBackend {
 public:
  virtual BackendInfo info() const = 0;                 // name, device, VRAM, reason if unavailable
  // Batched perceptual hashing of pre-downscaled 8-bit gray tiles (CPU-decoded images)
  virtual Status perceptualBatch(std::span<const GrayTile> in, HashKinds k, std::span<PHashSet> out) = 0;
  // Frames already in device memory (NVDEC); CPU backend reports Unsupported
  virtual Status perceptualDeviceFrames(const DeviceFrameBatch&, HashKinds, std::span<FrameHashes>) = 0;
  // Hamming search: query(ies) against a packed 64-bit hash set
  virtual Status hammingSearch(const HashSetView&, std::span<const uint64_t> q, int maxDist, Hits&) = 0;
  virtual ~ComputeBackend() = default;
};
```

Features call `compute::Router`, which picks a backend per operation (§8.4) and wraps every GPU call in the fallback policy (§8.3). Only the router knows CUDA exists. Adding a future backend (DirectML, Vulkan, OpenCL) means one new class + one registry entry.

### 8.2 Loading & detection (never required at load time)

1. `hashvault_engine.exe` has **no import** of any CUDA DLL. This is verified by a test that runs `dumpbin /dependents` on the built exe.
2. At startup (unless the setting is "CPU only"), `LoadLibraryExW(L"hashvault_cuda.dll", nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)` loads only from the app folder and System32, which prevents DLL-planting. `hashvault_cuda.dll` imports `cudart64_13.dll` (bundled). The CUDA runtime loads `nvcuda.dll` (the driver) **lazily**, so the DLL loads fine on a machine with no NVIDIA driver.
3. `hv_cuda_get_api(ABI)` → ABI check → `probe()` inside the DLL, checking every return code:
   - `cudaDriverGetVersion` = 0 or `cudaErrorInsufficientDriver` / `cudaErrorNoDevice` → reason.
   - driver version < runtime's minimum (13.x needs R580+) → "Driver too old — update the NVIDIA driver to version 580 or newer".
   - per device: `cudaGetDeviceProperties` → name, CC, VRAM, `kernelExecTimeoutEnabled` (display GPU with TDR watchdog), integrated flag; `cudaFuncGetAttributes` on a probe kernel confirms the fatbin has usable code for that CC → otherwise "GPU too old (compute capability 6.1); HashVault's GPU acceleration needs 7.5 or newer".
   - a tiny parity smoke test (8 known tiles) must match the CPU before the device is enabled.
4. Default device = the most capable one: highest (SM count × clock), ties broken by VRAM; non-display GPUs preferred over display GPUs.
5. Every outcome is logged and surfaced as `compute.status { active, device, reason }`. Plain-language reasons: "No NVIDIA GPU found", "NVIDIA driver not installed", "Driver too old — update to version 580 or newer", "GPU not supported (compute capability X.Y)", "GPU disabled in Settings", "GPU disabled after a driver error during this session", "GPU component missing (hashvault_cuda.dll) — reinstall to enable acceleration".

### 8.3 Runtime fallback

- Every GPU operation returns a `Status`; any non-success (OOM, `cudaErrorLaunchFailure`, `cudaErrorIllegalAddress`, timeout/TDR `cudaErrorLaunchTimeout`, ECC, unknown) → that **batch is recomputed on the CPU**, the job continues, and the job records "N batches fell back to CPU (reason)".
- OOM → halve the batch size and retry on the GPU (down to a floor) before falling back.
- "Sticky" errors (illegal address, launch failure, launch timeout) corrupt the CUDA context → the backend marks itself unhealthy, attempts `cudaDeviceReset` once, and otherwise disables the GPU for the rest of the session (with a reason shown).
- If the driver faults hard enough to crash the engine process, main restarts the engine and resumes the job CPU-only (§7.3).
- Calls into the DLL are wrapped in SEH `__try/__except` so an access violation inside the DLL becomes a backend failure rather than a crash where possible.
- **Testing without a GPU:** a `FaultInjectingBackend` (test-only) implements the interface and fails on command (missing DLL, no device, OOM at batch k, kernel failure at batch k). The fallback tests run here and assert that job results equal pure-CPU results. "DLL missing" and "no device" are also tested for real on this machine: the real `hashvault_cuda.dll` built here reports `cudaErrorInsufficientDriver`, because no NVIDIA driver is present.

### 8.4 Automatic routing (never send work that is slower on the GPU)

| Operation | Rule (initial thresholds, recalibrated from self-test benchmark results and stored per device) |
|---|---|
| Image perceptual hashing | Decode is CPU-bound and dominates. GPU only if the batch ≥ 256 tiles and the CPU's hash stage is the bottleneck (measured: if hash time > 20% of decode time). Otherwise CPU. |
| Video frames | GPU path (NVDEC + kernels) when the codec/profile is NVDEC-supported (`cuvidGetDecoderCaps`) and the GPU is active. Otherwise D3D11VA/DXVA2 → CPU hashing, otherwise software decode. |
| Hamming search | GPU brute force when (set size × queries) ≥ ~2×10⁸ comparisons and the set fits in VRAM. Otherwise CPU multi-index hashing. |
| Crypto file hashes | Always CPU (§8.6) |

### 8.5 CPU/GPU bit-exact determinism

- All perceptual-hash math is **integer-only**: area-average downscale with integer sums and fixed rounding; pHash uses an **integer DCT** (32×32 → top-left 8×8 with a fixed-point Q14 coefficient table and 64-bit accumulation); wHash uses an integer Haar transform; medians are computed by exact selection; the threshold compare is integer. The result is the same on any CPU or GPU, with no float rounding to flip bits.
- The per-element math lives in **one header, `hv_kernels_math.h`, written as `__host__ __device__` inline functions**. The CPU backend compiles it with MSVC; the kernels compile it with nvcc. CPU and GPU therefore execute *the same source*, and the CPU side is fully unit-tested on this machine. GPU-specific code is reduced to indexing and reductions, and those are covered by the self-test parity run.
- Grayscale = luma via fixed integer weights (BT.601 `(77R + 150G + 29B + 128) >> 8`). For video, the decoded **Y plane is used directly**, with no color conversion at all.
- **Video decode parity:** H.264/HEVC/VP9/AV1 decoding is bit-exact by specification, so NVDEC and libavcodec produce identical planes. The engine canonicalizes layout (NV12 → planar I420, P010 → 16-bit planar) before the exact frame hash, so the frame hash doesn't depend on which decoder ran.
- These are HashVault's own precisely specified pHash/aHash/dHash/wHash variants. Values will not equal Python `imagehash` output (that library uses float math and PIL resampling). This is documented, with the exact algorithm spec in README.

### 8.6 Cryptographic hashes stay on CPU (to be confirmed by numbers)

SHA-x/MD5 are sequential per file, so one file can't spread over GPU cores. Throughput is bounded by disk (NVMe ~3–7 GB/s; SHA-256 with SHA-NI ~2 GB/s/core; BLAKE3 multithreaded > 5 GB/s). A GPU path would only make sense for huge batches of tiny files, which are I/O- and syscall-bound anyway. Phase 6 benchmarks this; BENCHMARKS.md records the numbers and the decision. I will not add a GPU crypto path unless measurement shows a win.

### 8.7 CUDA build

- **CUDA Toolkit 13.5 Update 1**. In 13.x the minimum architecture is **Turing (sm_75)**: Maxwell, Pascal and Volta were removed in 13.0.
- `CMAKE_CUDA_ARCHITECTURES=all`: SASS for every real architecture the installed nvcc supports, plus PTX for the highest virtual architecture, so future GPUs JIT-compile. The exact list is printed from `nvcc --list-gpu-code` into the build log and recorded in GPU_TESTING.md once the toolkit is installed.
- `--Werror all-warnings`, `-lineinfo` in RelWithDebInfo, kernel launches sized so no single launch exceeds ~50 ms (well under the ~2 s Windows TDR limit).
- `HASHVAULT_ENABLE_CUDA` (default **ON**). With OFF, the CUDA language is never enabled, `hashvault_cuda` isn't defined, and the engine reports "GPU acceleration not included in this build". CI-style script builds **both** configurations.
- NVDEC comes through FFmpeg's `nvdec`/`cuda` hwaccel, which uses the MIT-licensed `nv-codec-headers` and loads `nvcuvid.dll`/`nvcuda.dll` at runtime. No Video Codec SDK is needed at build time. The FFmpeg hw device context is created on the CUDA **primary context** (`AV_CUDA_USE_PRIMARY_CONTEXT`) so frames are directly usable by our kernels in `hashvault_cuda.dll`.
- **Redistribution:** only `cudart64_13.dll` is bundled (listed in Attachment A of the CUDA EULA as redistributable), with the EULA notice in THIRD_PARTY_LICENSES.md. Users need only a normal NVIDIA driver ≥ 580.

---

## 9. Algorithms & libraries

| Algorithm | Library | Test vectors |
|---|---|---|
| MD5 | OpenSSL 3 EVP | RFC 1321 |
| SHA-1, SHA-256, SHA-512 | OpenSSL 3 EVP | NIST CAVP SHAVS (short/long msg) + FIPS 180-4 examples |
| SHA3-256, SHA3-512 | OpenSSL 3 EVP | NIST CAVP SHA-3 |
| HMAC-SHA-256/512 | OpenSSL 3 | RFC 4231 |
| BLAKE3 | official C impl (`blake3`) | official `test_vectors.json` |
| xxHash3-64 / XXH3-128 | official `xxhash` | vectors from xxHash's sanity test |
| CRC32 (IEEE) | zlib-ng | `"123456789"` → `cbf43926` + others |
| CRC32C | `crc32c` (Google) | RFC 3720 vectors |
| TLSH | official TLSH | upstream test files |
| aHash/dHash/pHash/wHash | own, integer (§8.5) | golden files + robustness suite |

A 0-byte file is hashed normally by the libraries; there are no hardcoded empty-input digests. 0-byte inputs are covered by test vectors.

---

## 10. Testing strategy

| Suite | Runs on this machine | Content |
|---|---|---|
| Crypto unit tests | Yes | Official vectors for every algorithm; multi-algo single pass = per-algo results; chunk-boundary tests; > 4 GB sparse file |
| Windows path tests | Yes | Hindi (`परीक्षण.txt`) and emoji (`📁/🎞️.mp4`) names, > 260-char paths, locked file (held open with deny-share), ACL-denied file, unreachable UNC path |
| Image tests | Yes | Pixel hash invariant to metadata changes/re-save as PNG; EXIF orientation 1–8; perceptual robustness: resize (0.5×–2×), JPEG q=50–95, 5% crop, ±20% brightness within threshold; 200 unrelated images exceed threshold; corrupt/truncated files reported and skipped |
| Video tests | Yes | Synthetic clips made with the FFmpeg CLI (H.264, HEVC, VP9, AV1; 8/10-bit; VFR); every sampling mode; re-encoded/resized/trimmed copies match the original fingerprint; locate a frame/clip; corrupt file handling |
| SIMD parity | Yes | AVX2 vs scalar identical |
| Fallback tests | Yes | FaultInjectingBackend: DLL missing, no device, OOM at batch k, kernel failure at batch k → job completes with results equal to CPU-only |
| Real CUDA DLL, no driver | Yes | The DLL loads, reports "NVIDIA driver not installed", the engine continues on CPU |
| CPU↔GPU parity | **GPU machine** | `--gpu-selftest`: bundled sample images/videos, compare every hash bit-for-bit |
| Electron E2E | Yes | Playwright for Electron: every screen, real engine, real files; a check that no hardcoded design sample strings (e.g. `suspect_laptop_image.dd`, `E. Vance`) appear |
| Benchmarks | Yes (CPU), GPU machine | MB/s per algorithm, images/s, frames/s |

---

## 11. Packaging

*As built in Phase 7, see §15. `cudart64_13.dll` is not shipped (the CUDA runtime is inside `hashvault_cuda.dll`), the Visual C++ runtime is shipped, and there is no separate self-test media (the self-test generates its data).* Original plan: electron-builder → NSIS x64 installer. `resources/engine/` holds `hashvault_engine.exe`, `hashvault_cuda.dll`, `cudart64_13.dll`, FFmpeg DLLs (`avcodec`, `avformat`, `avutil`, `swscale`, `swresample`), libheif/libde265, dav1d, TBB, and the self-test sample media. The installer is identical for GPU and non-GPU machines. Placeholders: `win.signtoolOptions` / Azure Trusted Signing config (commented, with instructions), `publish` provider for electron-updater (commented, off by default). `build.ps1` runs vcpkg+CMake (CUDA ON), the tests, the app build and the installer, and fails on any error.

---

## 12. Phased plan

| Phase | Deliverable | Exit criteria |
|---|---|---|
| **0** (this) | ARCHITECTURE.md, inventory, decisions | Your answers to §14 |
| **1** Engine core + CPU file hashing | CMake presets (CUDA on/off), vcpkg manifest, `hashvault_core` I/O + crypto + multi-pass + oneTBB jobs + pause/cancel + SQLite cache + checksum-file verify + export (CSV/JSON/checksum) + JSON-RPC server + CLI; `ComputeBackend` interface + CpuBackend stub-free; GoogleTest vectors; Windows path tests | Builds with CUDA OFF; all tests pass; CLI hashes match `certutil`/`Get-FileHash`/`b3sum` |
| **2** Electron integration | `/app`: Vite+React+TS, Tailwind precompiled, fonts bundled, shell + Dashboard + New Hash Job + Results + Verify/Compare + Batch Jobs + Settings (compute section shows "not built yet" honestly), EngineHost, zod IPC, CSP, i18n EN/HI, logging; Playwright E2E | Every element on the 4 designed screens is live; zero design sample data; screenshots for your review |
| **3** Pixel hashing (CPU) | Decoders (JPEG/PNG/WebP/BMP/TIFF/GIF/HEIC), EXIF orientation, pixel hash, metadata hash, a/d/p/wHash (AVX2+scalar), multi-index search, duplicate groups, Image Analysis screen, compare-two-images | Robustness suite passes; 100k-hash search benchmark |
| **4** Frame hashing (CPU + HW decode) | FFmpeg decode with D3D11VA/DXVA2/software (NVDEC hooks ready), 4 sampling modes, scene detection, frame hashes, fingerprint, locate, timeline compare, Video Analysis screen | Video test suite passes |
| **5** CUDA backend | CUDA Toolkit install, `hashvault_cuda.dll` fat binary, loader, detection, routing, fallback, batched image kernels, NVDEC path, GPU Hamming search, self-test CLI + Settings button + report, GPU_TESTING.md | Builds with CUDA ON and OFF; fallback tests pass; engine runs normally here with the CUDA DLL present (reports "No NVIDIA GPU found") |
| **6** Performance | Profiling, pipeline tuning, thresholds, BENCHMARKS.md (CPU numbers here, GPU columns from your self-test report) | Documented numbers + routing decisions |
| **7** Tests, packaging, docs | Full E2E, NSIS installer, build.ps1, README, THIRD_PARTY_LICENSES.md, signing/update placeholders | Clean-VM install test (non-GPU); installer checklist for a GPU machine |
| Q1 extras | Slotted into phases 2–4 depending on your answer | |

Each phase ends with: build, run tests, run the app, short summary to you, git commit.

---

## 13. Decisions made with defaults

1. Start fresh; prior code is reference only (§1).
2. Renderer: React 19 + TS + Vite + Tailwind 3.4 + Zustand; design markup ported class-for-class.
3. Undesigned screens are designed by me in the same system and shown to you for approval.
4. Examiner name from Settings (default: Windows display name); no login.
5. "Air-Gapped" → "Network use: none". "Simulate Mismatch" removed.
6. Support both CRC32 and CRC32C.
7. Add text-input hashing, folder filters, sampling-mode control, similarity-threshold slider, live progress with pause/resume/cancel, all in the existing visual language.
8. Engine owns SQLite; main never opens it.
9. JSON-RPC over NDJSON; stdout protected from stray library output.
10. oneTBB for work-stealing + pipelines.
11. Buffered overlapped reads rather than memory-mapping (safer on network drives and bad media).
12. Integer-only perceptual math, shared `__host__ __device__` header → CPU/GPU bit-exact.
13. Own minimal EXIF orientation reader (only tag 0x0112, bounds-checked, fuzz-tested) instead of Exiv2, because **Exiv2 is GPL**.
14. FFmpeg from vcpkg as shared DLLs without the `gpl` feature (LGPL-2.1). The GPL `ffmpeg.exe` on this machine is used only to generate test media and is never shipped.
15. CUDA 13.5 U1, VS 2022 17.14 host compiler, `CUDA_ARCHITECTURES=all`. **Consequence:** GTX 10-series (Pascal) and older GPUs run on CPU and show "GPU not supported". Supporting Pascal would require CUDA 12.9 (older toolkit, deprecated archs); tell me if Pascal matters.
16. Dynamic `cudart64_13.dll` bundled, per the brief.
17. Auto-update off by default (keeps "files never leave this computer / no network" true).
18. Hindi strings drafted by me, flagged for native-speaker review before release.

---

## 14. Questions — resolved 2026-12-08

- **Q1 — Forensic extras → lightweight subset.** In scope: **Cases** (jobs tagged with a case; case selector + Cases & Evidence screen), **tamper-evident Audit Log** (SHA-256 hash-chained entries in SQLite, with a chain verification check), **Reports** (PDF certificate via Electron `printToPDF` from an HTML template, plus DFXML), **Hash Libraries** (import known-hash sets: NSRL RDS SQLite edition, `hashdeep`/`md5sum`/CSV lists; match results flagged known-good / known-bad), **PDQ** image hash (implemented to Meta's published spec, BSD reference used for test vectors), **ZIP/ISO entry hashing** without extraction (libarchive, BSD). **Removed from the UI:** E01 contents parsing (an .e01 file is still hashed as a file) and the sign-off workflow. The "Pending Verifications — Awaiting Sign-off" card becomes "Pending Verifications — Awaiting acknowledgement" (unacknowledged mismatches + items with an expected hash not yet verified).
- **Q2 — FIPS → claim removed.** The status-bar badge and the dashboard "FIPS 140-3 Mode" row are removed. Per-algorithm "FIPS Approved" badges stay (they describe the algorithm, not the module). The System Health row becomes "Crypto library: OpenSSL x.y.z".
- **Q3 — Closed-source → TLSH replaces ssdeep.** No GPL code is shipped. LGPL components (FFmpeg, libheif, libde265) ship as replaceable DLLs with notices and source-offer text in THIRD_PARTY_LICENSES.md.
- **Q4 — Prior attempt → archived** to `_archive/2026-12-08-previous-attempt/` (excluded from git). The three empty `c:AmanHashing*` folders were deleted.

Phase plan impact: Cases, Audit Log and Hash Libraries land in Phase 2 (they are store + UI work); PDF/DFXML reports in Phase 2; ZIP/ISO entries in Phase 1 (crypto over archive streams); PDQ in Phase 3.

## 15. Implementation notes (differences from the plan)

### Release readiness (2026-12-10)

- **Gated release build.** `build.ps1 -Release` stops before building unless all of these hold:
  - `release.json` names the distributor: legal name, an address or email, and the governing law;
  - a certificate is configured;
  - timestamping is on;
  - no tests are skipped.

  During the build it requires every HashVault signature to be trusted by Windows. A build without `-Release` is a development build, and says so in its EULA, source offer and Settings → About.
- **Signing.** `tools/sign.ps1` is the one signing path. It is configured only through `HV_SIGN_*` environment variables: a PFX, a store thumbprint (including EV tokens) or a signtool dlib (Azure Trusted Signing).
  - The engine binaries are signed when staged, before `engine-manifest.json` records their hashes.
  - electron-builder's custom hook (`app/scripts/sign.cjs`) signs `HashVault.exe` after the fuses are flipped, then the uninstaller, the NSIS `elevate.exe` and the installer.
  - Third-party DLLs are not re-signed.
  - `test-installer.ps1 -Signed` checks that every one of our binaries carries a signature from a single certificate; `-RequireTrusted` also requires status `Valid`.
  - This was exercised end to end with a throwaway self-signed certificate (status `UnknownError`, as expected for an untrusted root). The certificate was deleted afterwards and was never committed.
- **LGPL source.** `tools/lgpl_sources.ps1` packages the corresponding source of FFmpeg, libheif and libde265:
  - the upstream archives, checked against the portfile SHA-512;
  - the exact port trees from vcpkg's git history (`core.autocrlf=false`), with every file checked against `vcpkg_abi_info.txt`;
  - the triplet, the manifest and `REBUILD.txt`.

  It is published next to the installer. This also corrected an earlier claim: vcpkg does patch these libraries (12, 5 and 1 patches), so the source is not "unmodified upstream".
- **EULA and source offer.** `legal/*.template.txt` are expanded by `tools/stage_legal.ps1`. The installer shows the EULA on its licence page.
  - EULA section 4 grants the LGPL rights (replacing the libraries, and reverse engineering to debug such changes) and exempts them from the reverse-engineering restriction.
  - The text is ASCII, for NSIS. It needs legal review, and its licence-grant terms are a business choice for the distributor (docs/RELEASING.md).
- **App.** `app.info` returns the release info. Settings → About shows the distributor (or "Development build, not for distribution") and opens the EULA, the third-party notices and the source offer through `shell.openLicense`, which accepts only those three names.
- **Still needed from the distributor:** `release.json` (name, contact, governing law), a code-signing certificate, and legal review of the EULA. Until then only development builds can be made.

### After Phase 7: TLSH and image hashes in reports (2026-12-10)

- **TLSH** is vendored from trendmicro/tlsh at commit `ebdec8fde93a` (the BSD option of its Apache-2.0 OR BSD-3-Clause licence), since there is no vcpkg port. Build: 128 buckets, 1-byte checksum, no threads. That gives the standard `T1` + 70 hex digest.
  - Two upstream defects are worked around without editing the vendored files; `engine/third_party/tlsh/README.md` has the details.
    - On MSVC, a `__BYTE_ORDER__` test chose the big-endian bit-field order, which swapped a nibble in every digest. Fixed with build definitions.
    - The first `update()` call lost its bytes when it was shorter than 5 bytes. Fixed by buffering in `fuzzy.cpp`.
  - The tests reproduce all 80 upstream reference digests and all 160 reference distances.
- **TLSH is a new algorithm family, `fuzzy`.**
  - It is stored as lowercase hex like every other digest. It is shown and exported as `T1` + uppercase (`display_digest`).
  - Files under 50 bytes, or too uniform, have no TLSH. The digest is stored empty and shown as "—" (the CLI prints `TNULL`, as upstream does).
- **TLSH never stands in for an exact hash.** `require_exact_algorithm` refuses it in all of these:
  - `verify_expected`, including a pasted `T1…` value;
  - `verify_manifest`;
  - the CLI's `check` and `verify`;
  - checksum exports.

  Manifest parsing ignores TLSH columns, and a 70-digit value is never guessed to be TLSH.
- **A two-file compare** computes TLSH alongside the requested hashes. It reports `detail.fuzzy`: both digests, the distance with and without the length term, and a verdict. TLSH is kept among the item's digests only if it was asked for.
  - Verdict tiers and false-positive rates come from Table II of Oliver, Cheng & Chen (CTC 2013):

    | Distance | Verdict | False-positive rate |
    |---|---|---|
    | under 30 | very similar | 0.00181% |
    | under 70 | similar | 1.84% |
    | under 100 | weakly similar | 6.43% |
    | 100 or more | not similar | — |

  - These rates were measured on the authors' corpus, and the UI and PDF say so.
  - Folder compares do not use TLSH: their pairing is by path and exact hash.
- **Image hashes in reports.**
  - CSV adds `image_format … pdq_quality, image_error` columns to jobs that analyse images.
  - The PDF prints, under each image, its format and size, pixel and metadata SHA-256, the four perceptual hashes and PDQ with its quality, or the error.
  - Image comparisons show pixel and metadata equality and the perceptual distances.
  - TLSH results appear in the PDF too.
  - Explanatory notes appear only when such data is present.

### Phase 7: packaging and docs (2026-12-10)

- **`build.ps1`** goes from source to a tested installer, and any failure stops it:
  - checks the tools;
  - builds the engine (preset `auto`, `cuda` or `cpu`) and runs ctest;
  - runs `npm ci`, the type check, the unit tests, the app build and the Playwright tests;
  - stages the engine;
  - runs electron-builder;
  - runs the install test;
  - writes `SHA256SUMS.txt`.
- **Staging (`tools/stage_engine.ps1`):** the shipped files are found by following import tables with `dumpbin`. The starting points are `hashvault_engine.exe` and the two DLLs loaded at run time, `hashvault_cuda.dll` and `heif-dav1d.dll`. Each import must resolve to:
  - the build folder;
  - the VC++ runtime; or
  - Windows.

  Anything else stops the build. Test libraries are never reached. NVIDIA and test DLLs are refused explicitly.
- **Licences:** each shipped DLL is traced to its vcpkg port through `vcpkg_installed/vcpkg/info/*.list`, and the port's licence file is shipped. The build fails if THIRD_PARTY_LICENSES.md does not name the port. `engine-manifest.json` records the SHA-256 of each engine file.
- **The VC++ runtime ships app-local** (`msvcp140`, `vcruntime140`, `vcruntime140_1`). The plan did not mention it, but without it the engine would not start on a PC without the Visual C++ Redistributable.
- **Installer:**
  - NSIS, per-user by default, with no administrator prompt; the folder can be changed.
  - Desktop and Start menu shortcuts.
  - `%LOCALAPPDATA%\HashVault` (evidence data) is kept on uninstall.
  - Code signing and auto-update are documented but commented out in `app/electron-builder.config.cjs`. Auto-update stays off (decision 17).
  - Icon: the title bar's `shield_lock` mark, rendered by `app/scripts/make-icon.cjs`.
- **Electron fuses** (`app/scripts/after-pack.cjs`):
  - turned off: RunAsNode, NODE_OPTIONS, `--inspect`, and the extra privileges for `file://`;
  - turned on: OnlyLoadAppFromAsar, embedded asar integrity validation, and cookie encryption.

  Checked by hand: a copy whose `app.asar` had one byte changed aborts at start-up.
- **Tests of the package:**
  - `app/scripts/smoke-packaged.mjs` drives a packaged or installed `HashVault.exe` over the Chromium debugging protocol. Playwright's Electron launcher can't do this, because the inspect fuse is off. It checks the fuses, the window, the engine, file hashes (against Node's SHA-256), JPEG/PNG/HEIC/AVIF and H.264/AV1 decoding, and the compute status.
  - `app/scripts/test-installer.ps1` installs silently, checks the files, shortcuts, uninstall entry and engine manifest, runs the smoke test, then uninstalls and checks the cleanup.
- **Not tested on a clean PC.** This machine runs Windows Home, which has no Windows Sandbox, and it has every developer tool installed. [docs/INSTALL_TESTING.md](docs/INSTALL_TESTING.md) has the clean-PC and GPU-PC checklists to run before a release.
- **Still open:**
  - **Resolved in "Release readiness":** the LGPL source offer, code signing and the EULA (see that section).

### Phase 6: performance (2026-12-09)

Method, numbers and caveats are in [BENCHMARKS.md](BENCHMARKS.md).

- **New benchmarks:**
  - `bench_hash.cpp`: every algorithm, multi-algorithm sets, chunk sizes, readers per drive, folder walking, and a whole job in process.
  - `BM_TileHashesOneImage`.
  - `tools/bench_job.py`: times a job over RPC, and can alternate several engine builds on the same files.
- **Small files:** `read_all` sizes its two buffers to the file and no longer zero-fills them. Small-file reads went from 1,970 to about 27,000 files/s.
- **No per-file notification.** The engine sent a `job.item` notification for every file, and the app never used it (results are paged with `job.results`). It is removed. The `job.item` *request* (one item's detail) is unchanged. The protocol list in §7 never included this notification; it listed a `job.itemDone` that did not exist.
- **Database reads during jobs:**
  - Cache and hash-library lookups use a pool of read connections with statements kept prepared. They no longer share one connection under a lock.
  - The history comparison now runs on the writer thread, immediately before the item is inserted. On a reader thread it averaged about 700 µs per file while the job was writing the same table, against 6 µs alone.
  - Status counts for items compared with history are taken on the writer thread, and the job flushes the store before it writes its summary.
  - The writer keeps its per-item statements prepared.
  - Together these make a default job over small files about 2× faster, and up to 3.5× without cache or history.
- **Kept as they were, because the measurements support them:** 4 MiB read chunks, 6 readers per SSD on this machine, crypto on the CPU only, and image tile hashes on the CPU.
- **Not measured here:** GPU timings. This laptop has no NVIDIA GPU. The self-test measures and calibrates them on each NVIDIA machine.

### Phase 5: CUDA backend (2026-12-09)

How to test on an NVIDIA machine, and what the self-test checks, is in [GPU_TESTING.md](GPU_TESTING.md).

- **Toolkit:** CUDA 13.5 (13.5.79), installed with winget. The `cuda` preset builds `hashvault_cuda.dll` for sm_75, 80, 86, 87, 88, 89, 90, 100, 103, 107, 110, 120 and 121, plus PTX. The `cpu` preset builds without it, and the engine then reports "GPU acceleration is not included in this build."
- **No `cudart64_13.dll`.** This differs from decision 16. Since CUDA 13.2, NVIDIA's "shared" runtime on Windows is a *hybrid* runtime: `cudart.lib` is built into the DLL and reaches the driver at run time. The DLL imports only Windows and VC runtime DLLs, so there is nothing to bundle.
  - The ctest `EngineImportsNoCuda` runs `dumpbin` on two files:
    - `hashvault_engine.exe` must import no CUDA or NVIDIA DLL;
    - `hashvault_cuda.dll` must import no NVIDIA DLL.
  - On this machine (no NVIDIA driver) the DLL loads and reports "No NVIDIA GPU found."
- **Loading and fallback follow §8.2–8.3:**
  - `LoadLibraryExW` searches only the DLL's own folder and System32.
  - The ABI is versioned.
  - Every call into the DLL is guarded by SEH.
  - Before a GPU is enabled, it must pass a parity check against the CPU on 8 tiles.
  - When memory runs out, the batch is halved.
  - Any other failure redoes that batch on the CPU. A similarity search resumes from the first unfinished row, so no pair is reported twice.
  - Sticky errors trigger one reset, then the GPU is disabled for the session.
  - A fault-injecting `GpuApi` tests all of these paths.
- **Identical results by construction.** The kernels call the same `__host__ __device__` functions in `hv_kernels_math.h` as the CPU.
  - wHash was rewritten into an equivalent block form, so one GPU thread needs about 1 KB of local memory instead of 16 KB. A test checks it against the original.
  - The DCT table has a host copy (`constexpr`) and a device copy (`__constant__`), both generated from one initializer.
- **Routing (§8.4):**
  - *Similarity pairs:* the GPU is used when n(n−1)/2 ≥ `pairsMinComparisons` and the GPU's brute force, divided by the measured speed-up, beats the CPU's estimated multi-index work. The defaults are 2×10⁸ and 20×; the self-test replaces them per device.
  - *Image tiles:* the image scan stays on the CPU. Measured on this laptop: the four perceptual hashes take 2.8 µs per image (`BM_TileHashesOneImage`), against 11.6 ms to decode a 1600×1004 JPEG (`BM_DecodeJpeg1600`). That is about 0.02% of decode time, far under the 20% rule in §8.4. The batched kernel is kept and checked by the self-test, in case a future workload is hash-bound.
  - *Video:* NVDEC is tried first when an NVIDIA GPU is active, then D3D11VA, then software.
- **NVDEC copies frames to system memory.** It does not hash frames in device memory as §8.1 planned. Hashing is a small share of decode time, the frame hash stays byte-for-byte the same, and the DLL does not need to share FFmpeg's CUDA context.
- **Other changes:**
  - `HammingIndex::clusters` now orders groups by their smallest member. The order used to depend on parallel union order, on the CPU too.
  - A Phase 4 test assumed which video becomes a group's reference. It now compares offsets between the trimmed copy and the source instead.
- **New pieces:**
  - The RPC methods `compute.status`, `compute.setMode`, `compute.selectDevice` and `compute.selftest`, with the `compute.changed` and `compute.selftestProgress` events.
  - The `computeMode` and `computeCalibration` settings.
  - The CLI command `gpu-selftest` (also `--gpu-selftest`).
  - Settings → Compute: device list, CPU-only switch, self-test results.
- **Not verified here:** the kernels, NVDEC and the calibration have not run on NVIDIA hardware. Run GPU_TESTING.md on a GPU machine before relying on them.

### Phase 4: video hashing (2026-12-09)

The full specification, measurements and limitations are in [docs/VIDEO_HASHING.md](docs/VIDEO_HASHING.md).

- **FFmpeg 9.1** from vcpkg, LGPL-2.1+ shared DLLs (`avcodec`, `avformat`, `avutil`, `swscale`, with `dav1d` and `libz`). CMake stops if swscale is missing, and a unit test fails if `avcodec_license()` is not LGPL.
- **Hardware decoding is D3D11VA only**, not D3D11VA/DXVA2 as planned. D3D11VA covers every DirectX 11 GPU on Windows 10/11, and DXVA2 would add a second code path with no extra hardware. Hardware and software frame hashes are tested to be identical. NVDEC is left to Phase 5.
- **Frame hash** is a SHA-256 over decoded samples with a fixed header (`HVVF1`), so it survives remuxing. Perceptual matching uses a one-pHash-per-second fingerprint.
- **Library matching** seeds candidate pairs with exact 16-bit chunk lookups (seed distance 3), then aligns each pair at the full threshold. Measured: 255 ms for 1,000 videos of 600 s, against 24 s exhaustive, with the same pairs found.
- **New engine pieces:**
  - The `video_scan` job kind.
  - The `params.video` option for `file_hash`, and `videoCompare` for two-file `compare`.
  - The RPC methods `video.frames`, `video.groups`, `video.locate` and `video.compareTimeline`.
  - `fs.probe` reports video media details.
  - SQLite schema v4, with a `video_files` table (frames and fingerprint stored packed).
- **App:** a Video Analysis screen (scan, groups, locate, timeline compare), video panels in Job view and Verify, and the "G" category in New Hash Job.
- **Not done in Phase 4:**
  - Audio fingerprints.
  - Video hashes in PDF and CSV exports: they are in the JSON export through each item's `detail`.

### Phase 3: image hashing (2026-12-09)

The full specification, measured accuracy and limitations are in [docs/IMAGE_HASHING.md](docs/IMAGE_HASHING.md).

- **PDQ uses Meta's vendored reference code**, not a reimplementation (BSD, `engine/third_party/pdq`). It matches all 8 reference hashes bit for bit.
- **Formats:**
  - BMP uses HashVault's own decoder, which handles core/info/V4/V5 headers, bitfields, RLE and embedded ICC.
  - AVIF is decoded by libheif's dav1d plugin. The engine loads `heif-dav1d.dll` explicitly from its own folder and does not search the PATH.
  - The x265 encoder (GPL) is not built.
- **Default thresholds come from measurements:** aHash 5, dHash 8, pHash 10, wHash 9, PDQ 31. aHash and wHash have a small measured false-match rate, which the UI states.
- **New engine pieces:**
  - The `image_scan` job kind.
  - The `params.image` option for `file_hash`.
  - The RPC methods `similarity.groups` and `similarity.query`.
  - SQLite schema v3, with an `image_hashes` table.
  - WebP thumbnails under `<data dir>\thumbs`, served to the UI only by the `hv://thumb/<64 hex>` route.
- **CSP:** `img-src` now allows the `hv:` scheme. Only HashVault's own protocol handler serves that scheme. Chromium did not match the narrower `hv://thumb` host-source.
- **Not done in Phase 3:**
  - TLSH: there is no vcpkg port, so it will be vendored from its Apache-2.0 source.
  - Image hashes in PDF and CSV exports: they are already in the JSON export through each item's `detail`.
