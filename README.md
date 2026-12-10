# HashVault

HashVault is a Windows desktop app for hashing and verifying files, folders, images and
videos. It keeps a tamper-evident record of what was hashed. Everything runs on the local
computer: HashVault makes no network connections.

It has two parts:

- **Engine** (`engine/`): a C++20 program, `hashvault_engine.exe`. It does all hashing,
  decoding and storage, and the app runs it in the background. It is also a command-line
  tool.
- **App** (`app/`): an Electron and React desktop app that drives the engine.

An NVIDIA GPU is optional. Without one, everything runs on the CPU with identical results.

## Features

**File hashing**
- MD5, SHA-1, SHA-256, SHA-512, SHA3-256, SHA3-512, BLAKE3, xxHash3-64/128, CRC32,
  CRC32C, and HMAC-SHA-256/512 with a key. Several algorithms are computed in one read.
- Folder filters, and hashing of the entries inside ZIP, ISO and other archives without
  extracting them.
- Piecewise hashing with a Merkle root.
- Jobs can be paused, resumed and cancelled, and resume after a restart.
- A cache of earlier results skips unchanged files.
- TLSH similarity hashes (Trend Micro's locality-sensitive hash). These show that files
  are alike, not that they are the same, so they are never used to verify files or in
  checksum files.

**Verification**
- Check one file against an expected hash, or verify a checksum file
  (`sha256sum`/`md5sum`, BSD tag style, `hashdeep` and CSV formats).
- Compare two files or folders. A two-file compare also gives a TLSH similarity distance,
  so an edited copy shows as "very similar" rather than just "different".
- Compare with history: every file is checked against its last result in an earlier job.
  A file whose content changed while its size and modified time did not is flagged as a
  mismatch.

**Images**
- A pixel hash, unaffected by metadata or lossless re-saving.
- A metadata hash.
- Perceptual hashes: aHash, dHash, pHash, wHash and PDQ.
- Duplicate and near-duplicate groups.
- Formats: JPEG, PNG, WebP, BMP, TIFF, GIF, HEIC and AVIF.

**Videos**
- Frame hashes, sampled at intervals, on scene changes, from keyframes, or for every frame.
- A video fingerprint that still matches re-encoded, resized or trimmed copies.
- Find a clip inside a longer video, and compare two videos on a timeline.
- Decoding uses FFmpeg (LGPL build). Hardware decoding uses NVDEC or D3D11VA when available.

**Case work**
- Cases.
- Hash libraries: import NSRL RDS, `hashdeep`, `md5sum` and CSV lists, and flag files as
  known-good or known-bad.
- An audit log chained with SHA-256.
- Reports: a PDF certificate, DFXML, CSV and JSON. The PDF and CSV include the image hashes
  (pixel, metadata and perceptual) and TLSH results.

**Interface**
- English and Hindi, light and dark themes, adjustable text size.

Licensing and release:
- The installer shows HashVault's licence terms and installs them, the third-party notices and
  the LGPL source offer. Settings → About opens them.
- Each build writes the LGPL source package next to the installer.
- `build.ps1 -Release` signs every HashVault binary and refuses to build without the
  distributor's details. See [docs/RELEASING.md](docs/RELEASING.md).

Not included:
- ssdeep (GPL; TLSH is used instead);
- a FIPS-validated mode.

See [ARCHITECTURE.md §15](ARCHITECTURE.md) for details.

## Installing

Run `HashVault-Setup-<version>-x64.exe`.

- It installs for the current user and needs no administrator rights, unless you choose a
  folder such as Program Files.
- It needs Windows 10 or 11, 64-bit.
- It includes everything it needs, including the Visual C++ runtime, so nothing else has to
  be installed first.

The installer is **not code-signed** yet. Windows SmartScreen shows "Windows protected your
PC": choose *More info → Run anyway*. Check the installer's SHA-256 against
`SHA256SUMS.txt` before you do. Signing is prepared in `app/electron-builder.config.cjs`.

**Where data is kept:** `%LOCALAPPDATA%\HashVault`. This holds the SQLite database (jobs,
results, cases, the audit log), the logs, image thumbnails and GPU self-test reports.
Uninstalling does **not** delete this folder: it may hold evidence records. Delete it by hand
if you no longer need it.

**GPU:** on a PC with an NVIDIA GPU (Turing, the RTX 20 series, or newer) and a current
driver, open **Settings → Compute** and run the self-test. It checks the GPU against the CPU
bit for bit and calibrates when the GPU is used. See [GPU_TESTING.md](GPU_TESTING.md).

## Command line

The engine is installed at `<install folder>\resources\engine\hashvault_engine.exe`.

```
hashvault_engine hash -a sha256,blake3 D:\evidence          # hash a folder (add --json for JSON lines)
hashvault_engine check file.iso 9f86d08188...               # verify one file; the algorithm is detected
hashvault_engine verify SHA256SUMS                           # verify a checksum file
hashvault_engine algorithms                                  # list algorithm names
hashvault_engine gpu-selftest --report gpu.json              # NVIDIA GPU self-test
```

Exit codes:

| Code | Meaning |
|---|---|
| 0 | Success |
| 1 | A mismatch or an unreadable file |
| 2 | Wrong usage or an invalid argument |
| 3 | Any other error (for example, `check` cannot open the file) |

## Building from source

Requirements:

| Tool | Version |
|---|---|
| Windows | 10 or 11, x64 |
| Visual Studio or Build Tools | 2022 or newer, with *Desktop development with C++* |
| CMake | 3.30 or newer (the copy in Visual Studio works) |
| vcpkg | cloned and bootstrapped, at `C:\vcpkg` or `%VCPKG_ROOT%` |
| Node.js | 22 or newer |
| CUDA Toolkit | 13.5, only for the GPU backend |

Then, from the repository root:

```powershell
.\build.ps1                 # engine, all tests, app, installer, install test
.\build.ps1 -Preset cpu     # without the GPU backend (no CUDA Toolkit needed)
.\build.ps1 -SkipE2E        # skip the Playwright tests
```

The installer is written to `app\release\`, with `SHA256SUMS.txt`. The first build takes
much longer, because vcpkg compiles the C++ libraries, FFmpeg included.

`build.ps1` runs these steps, and stops at the first failure:

1. Configure and build the engine (`engine/CMakePresets.json`: `cpu` or `cuda`).
2. Run the engine tests (GoogleTest, through `ctest`).
3. Run `npm ci`, the type check, the app unit tests and the app build.
4. Run the Playwright end-to-end tests against the real engine.
5. Stage the engine. `tools/stage_engine.ps1` follows the DLL imports, so test libraries
   are never shipped, and copies the licence notices.
6. Build the installer with electron-builder (NSIS). Electron fuses are set: no run-as-Node,
   no `NODE_OPTIONS`, no `--inspect`, and the app is loaded only from a verified `app.asar`.
7. Install silently, smoke-test the installed app with real files, and uninstall.

### Working on the code

```powershell
cd engine
cmake --preset cpu                    # or cuda
cmake --build --preset cpu-release
ctest --preset cpu-release
.\build\cpu\Release\hashvault_bench.exe   # benchmarks

cd ..\app
npm ci
npm run build
npm start                             # runs against engine\build\cuda or engine\build\cpu
npm run e2e
```

## Repository

| Path | Contents |
|---|---|
| `engine/core` | `hashvault_core`: hashing, files, images, video, database, jobs, JSON-RPC service |
| `engine/cuda` | `hashvault_cuda.dll`, the optional CUDA backend, loaded at run time |
| `engine/app` | `hashvault_engine.exe` (command line and `--rpc` server) |
| `engine/tests` | Unit tests, test data and benchmarks |
| `app/src` | Electron main process, sandboxed preload, React renderer, shared IPC schemas |
| `app/tests` | Unit tests and Playwright end-to-end tests |
| `app/scripts` | Build helpers, icon generator, after-pack hook, packaged-app smoke test, installer test |
| `tools` | Engine staging, job benchmark, test-vector extraction |

## Documentation

| Document | Contents |
|---|---|
| [ARCHITECTURE.md](ARCHITECTURE.md) | Design, decisions, and implementation notes per phase |
| [BENCHMARKS.md](BENCHMARKS.md) | Measured performance and where each kind of work runs |
| [GPU_TESTING.md](GPU_TESTING.md) | Testing the CUDA backend on an NVIDIA PC |
| [docs/INSTALL_TESTING.md](docs/INSTALL_TESTING.md) | Installer checklists for a clean PC and a GPU PC |
| [docs/RELEASING.md](docs/RELEASING.md) | release.json, code signing, the LGPL source package, release checklist |
| [docs/IMAGE_HASHING.md](docs/IMAGE_HASHING.md) | Image hashes: definitions, thresholds, robustness |
| [docs/VIDEO_HASHING.md](docs/VIDEO_HASHING.md) | Video sampling, fingerprints, matching |
| [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) | Open-source components and their licences |

## Licence

HashVault is proprietary and closed source. It ships open-source components under their
own licences, none of them GPL. The full notices are installed in
`<install folder>\resources\licenses`, and the summary is in
[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
