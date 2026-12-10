# Third-party components

HashVault is closed source. It uses the open-source components below; none of them is under the GPL.

The installer puts every notice under `<install folder>\resources\licenses\`:

| Folder or file | Contents |
|---|---|
| `native\<port>.txt` | The full licence text of each native component, copied from vcpkg's `share/<port>/copyright`. This includes the LGPL-2.1, LGPL-3.0 and GPL-3.0 texts that the LGPL components require. |
| `native\pdq.txt` | PDQ's licence |
| `native\tlsh.txt` | TLSH's licence (Apache-2.0 or BSD-3-Clause; HashVault uses the BSD option) and its NOTICE |
| `native\nvidia-cuda-runtime.txt` | The CUDA Toolkit EULA (GPU build only) |
| `npm\*.txt` | Licences of the npm packages bundled into the app window (see "App window and Electron" below) |
| `THIRD_PARTY_LICENSES.md` | This file |
| `EULA.txt` | HashVault's own licence terms, generated from `legal/EULA.template.txt` and `release.json` |
| `SOURCE_OFFER.txt` | Where to get the LGPL source code, and the written offer |

Electron's licence (`LICENSE.electron.txt`) and Chromium's notices (`LICENSES.chromium.html`) sit in the install folder itself.

The installer ships only DLLs that the engine actually loads. `tools/stage_engine.ps1` finds them by following the engine's import tables. Every DLL is traced to the vcpkg port that built it, and the build fails if any port has no licence file or is missing from this document.

## LGPL components (dynamically linked, replaceable)

| Component | Version | Licence | Shipped as |
|---|---|---|---|
| libheif | 1.23.7 | LGPL-3.0 | `heif.dll`, plus the `heif-dav1d.dll` decoder plugin |
| libde265 | 1.1.3 | LGPL-3.0 | `libde265.dll` |
| FFmpeg (libavcodec, libavformat, libavutil, libswscale) | 9.1 (vcpkg port 9.1#3) | LGPL-2.1-or-later | `avcodec-63.dll`, `avformat-63.dll`, `avutil-61.dll`, `swscale-10.dll` |

FFmpeg is built without the `gpl`, `version3` and `nonfree` options, so no GPL or non-free code is included. The engine checks this at run time with `avcodec_license()`, which reports "LGPL version 2.1 or later", and a unit test fails on any other answer. The `ffmpeg.exe` used on the build machine to make test videos is a separate GPL build and is not shipped.

What HashVault does to meet the LGPL:

- **Dynamic linking only.** The libraries are separate DLLs and are not statically linked. A user can replace them with their own builds of a compatible version.
- **Source code.** vcpkg builds the libraries from upstream release archives. It applies its port patches: 12 for FFmpeg, 5 for libheif and 1 for libde265. These are mostly build fixes; one FFmpeg patch adds `av_stream_get_first_dts`, which HashVault does not use.
  - Port versions are pinned in `engine/vcpkg.json` and the vcpkg baseline.
  - Every build writes `HashVault-<version>-LGPL-sources.zip` with `tools/lgpl_sources.ps1`. It holds the upstream archives (checked against the portfiles' SHA-512), the exact ports with their patches (checked against vcpkg's build record), and rebuild instructions.
  - It is published next to the installer (LGPL-2.1 §6(d), LGPL-3.0 §4(d)).
  - `SOURCE_OFFER.txt` adds a written offer, valid for three years, using the distributor's contact from `release.json`. See [docs/RELEASING.md](docs/RELEASING.md).
- **Licence texts.** The LGPL-2.1, LGPL-3.0 and GPL-3.0 texts are installed under `resources\licenses\native\` (`ffmpeg.txt`, `libheif.txt`, `libde265.txt`).
- **EULA compatibility.** LGPL-3.0 §4 and LGPL-2.1 §6 require that users may modify these libraries, and reverse engineer HashVault to debug such modifications. EULA section 4 grants this explicitly and exempts it from the reverse-engineering restriction in section 3(c).

## NVIDIA CUDA runtime (in hashvault_cuda.dll)

| Component | Version | Licence | Shipped as |
|---|---|---|---|
| CUDA Runtime (cudart, hybrid) | 13.5 | NVIDIA CUDA Toolkit EULA (redistributable runtime library, Attachment A) | linked into `hashvault_cuda.dll` |

`hashvault_cuda.dll` is optional: the CPU-only build does not contain it. The CUDA runtime is linked into it, as CUDA 13.2+ does on Windows. The NVIDIA driver (`nvcuda.dll`, plus `nvcuvid.dll` for NVDEC) belongs to the user's driver installation and is not shipped. FFmpeg's NVDEC support uses the MIT-licensed `nv-codec-headers` and loads the driver at run time. The CUDA Toolkit EULA is installed as `resources\licenses\native\nvidia-cuda-runtime.txt`.

## Permissive components

**Image decoding and hashing (Phase 3):**

| Component | Version | Licence | Use |
|---|---|---|---|
| libjpeg-turbo | 3.2.1 | IJG, BSD-3-Clause, zlib | JPEG decoding |
| libpng | 1.6.59 | libpng License v2 | PNG decoding |
| libwebp (with libsharpyuv and libwebpdemux) | 1.6.0 | BSD-3-Clause | WebP decoding, thumbnails |
| libtiff | 4.7.2 | libtiff licence (BSD-style) | TIFF decoding |
| giflib | 6.1.3 | MIT | GIF decoding |
| dav1d | 1.5.5 | BSD-2-Clause | AV1 decoding, for AVIF (through libheif) and AV1 video (through FFmpeg) |
| PDQ (Meta ThreatExchange, commit `6f969578753c`) | vendored in `engine/third_party/pdq` | BSD (see `engine/third_party/pdq/LICENSE`) | PDQ perceptual hash |
| TLSH (Trend Micro, commit `ebdec8fde93a`) | vendored in `engine/third_party/tlsh` | Apache-2.0 OR BSD-3-Clause, BSD option used (see `engine/third_party/tlsh/LICENSE` and `NOTICE.txt`) | TLSH similarity hash |
| liblzma (XZ Utils) | 5.8.5 | 0BSD | TIFF LZMA compression; archives |

**Hashing, storage and engine (Phases 1–2):**

| Component | Version | Licence |
|---|---|---|
| OpenSSL | 3.5.10 | Apache-2.0 |
| BLAKE3 | 1.8.9 | CC0-1.0 or Apache-2.0 |
| xxHash | 0.8.4 | BSD-2-Clause |
| crc32c | 1.1.2 | BSD-3-Clause |
| zlib / zlib-ng | 1.4 / 2.3.3 | zlib (zlib is also shipped as `libz.dll` for FFmpeg) |
| SQLite | 3.54.1 | Public domain |
| oneTBB | 2023.2.0 | Apache-2.0 |
| libarchive | 3.8.9 | BSD-2-Clause |
| bzip2 | 1.0.8 | bzip2 licence (BSD-style) |
| Zstandard | 1.6.0 | BSD-3-Clause (used under the BSD option of its dual licence) |
| spdlog and fmt | 1.17.0 / 12.2.1 | MIT |
| nlohmann/json | 3.12.0 | MIT |
| CLI11 | 2.7.2 | BSD-3-Clause |

**Header-only and statically linked:** nlohmann/json, CLI11 and crc32c (above), plus nv-codec-headers 13.1 (MIT): FFmpeg's NVDEC interface, which loads the NVIDIA driver at run time.

**Visual C++ runtime:** `msvcp140.dll`, `vcruntime140.dll` and `vcruntime140_1.dll` ship next to the engine, so it runs on PCs without the Visual C++ Redistributable. They are redistributable files of Microsoft Visual Studio, under its licence terms.

## App window and Electron

| Component | Version | Licence |
|---|---|---|
| Electron (with Chromium, Node.js and Chromium's FFmpeg) | 45.6.2 | MIT; Chromium components under their own licences (`LICENSES.chromium.html`) |
| React, React DOM, scheduler | 19.3.1 / 0.28.0 | MIT |
| Zod | 4.6.7 | MIT |
| Zustand | 5.1.0 | MIT |
| qrcode-generator | 2.0.4 | MIT |
| IBM Plex Sans, JetBrains Mono, Noto Sans, Noto Sans Devanagari (Fontsource) | 5.3.x | SIL Open Font License 1.1 |
| Material Symbols (icons) | 0.50.0 | Apache-2.0 |

**Test-only (not shipped):** GoogleTest 1.18.0 (BSD-3-Clause) and Google Benchmark 1.10.0 (Apache-2.0); Pillow and pillow-heif, used to generate test fixtures.
