# Third-party components

HashVault is closed source. It uses the open-source components below; none of them is under the GPL.

This file lists the native components shipped next to `hashvault_engine.exe` as of Phase 3. Phase 7 (packaging) will add:

- the full licence texts, copied from `engine/vcpkg_installed/x64-windows-hv/share/<port>/copyright`, into the installer;
- the Electron, Chromium and npm dependencies, whose notices are in `app/node_modules/electron/dist/LICENSES.chromium.html` and each package's `LICENSE` file;
- the FFmpeg components from Phase 4.

## LGPL components (dynamically linked, replaceable)

| Component | Version | Licence | Shipped as |
|---|---|---|---|
| libheif | 1.23.7 | LGPL-3.0 | `heif.dll`, plus the `heif-dav1d.dll` decoder plugin |
| libde265 | 1.1.3 | LGPL-3.0 | `libde265.dll` |

What HashVault does to meet the LGPL:

- **Dynamic linking only.** The libraries are separate DLLs and are not statically linked. A user can replace them with their own builds of a compatible version.
- **Unmodified source.** HashVault builds the libraries from unmodified upstream source using vcpkg (port versions are pinned in `engine/vcpkg.json` and the vcpkg baseline). The installer will include a written offer of that source and the build recipe.
- **Licence texts.** The LGPL-3.0 and GPL-3.0 texts are shipped with the installer (Phase 7).
- **EULA compatibility.** The HashVault licence terms must allow modification of these libraries, and reverse engineering of HashVault for debugging such modifications, as LGPL-3.0 §4 requires. *This needs to be checked when the EULA is written.*

## Permissive components

**Image decoding and hashing (Phase 3):**

| Component | Version | Licence | Use |
|---|---|---|---|
| libjpeg-turbo | 3.2.1 | IJG, BSD-3-Clause, zlib | JPEG decoding |
| libpng | 1.6.59 | libpng License v2 | PNG decoding |
| libwebp (with libsharpyuv and libwebpdemux) | 1.6.0 | BSD-3-Clause | WebP decoding, thumbnails |
| libtiff | 4.7.2 | libtiff licence (BSD-style) | TIFF decoding |
| giflib | 6.1.3 | MIT | GIF decoding |
| dav1d | 1.5.5 | BSD-2-Clause | AVIF (AV1) decoding through libheif |
| PDQ (Meta ThreatExchange, commit `6f969578753c`) | vendored in `engine/third_party/pdq` | BSD (see `engine/third_party/pdq/LICENSE`) | PDQ perceptual hash |
| liblzma (XZ Utils) | 5.8.5 | 0BSD | TIFF LZMA compression; archives |

**Hashing, storage and engine (Phases 1–2):**

| Component | Version | Licence |
|---|---|---|
| OpenSSL | 3.5.10 | Apache-2.0 |
| BLAKE3 | 1.8.9 | CC0-1.0 or Apache-2.0 |
| xxHash | 0.8.4 | BSD-2-Clause |
| crc32c | 1.1.2 | BSD-3-Clause |
| zlib / zlib-ng | 1.4 / 2.3.3 | zlib |
| SQLite | 3.54.1 | Public domain |
| oneTBB | 2023.2.0 | Apache-2.0 |
| libarchive | 3.8.9 | BSD-2-Clause |
| bzip2 | 1.0.8 | bzip2 licence (BSD-style) |
| Zstandard | 1.6.0 | BSD-3-Clause (used under the BSD option of its dual licence) |
| spdlog and fmt | 1.17.0 / 12.2.1 | MIT |
| nlohmann/json | 3.12.0 | MIT |
| CLI11 | 2.7.2 | BSD-3-Clause |

**Test-only (not shipped):** GoogleTest 1.18.0 (BSD-3-Clause) and Google Benchmark 1.10.0 (Apache-2.0); Pillow and pillow-heif, used to generate test fixtures.
