# Installer testing

`build.ps1` already tests every installer it builds, on the build machine
(`app/scripts/test-installer.ps1`):

1. Silent per-user install into a temporary folder.
2. Files, Start menu and desktop shortcuts, and the uninstall entry are present, along with the EULA, the
   source offer and `release-info.json`.
   - When signing is configured, the installer, `HashVault.exe`, the uninstaller, the engine and the CUDA DLL are
     all signed by one certificate.
   - With `-Release`, every signature must also be trusted by Windows.
3. Every engine file matches the SHA-256 recorded when it was staged.
4. Smoke test of the *installed* app (`app/scripts/smoke-packaged.mjs`):
   - the Electron fuses are set;
   - the window loads;
   - the engine answers;
   - SHA-256 is correct;
   - a file job matches Node's own SHA-256;
   - JPEG, PNG, HEIC and AVIF images are analysed;
   - H.264 and AV1 videos are analysed;
   - the compute status answers.
5. Silent uninstall; files, shortcuts and the uninstall entry are gone.

The build machine has Visual Studio, Node.js and CUDA installed, so it cannot show a missing
runtime. Before each release, run the two checklists below by hand.

## 1. Clean PC without an NVIDIA GPU

Use a fresh Windows 10 22H2 or Windows 11 virtual machine (Hyper-V "Quick Create", or
Windows Sandbox on Pro and Enterprise editions). It should have no Visual C++
redistributable, no Node.js and no developer tools. Copy in the installer and
`SHA256SUMS.txt` only. Use a signed release build (`build.ps1 -Release`, see [RELEASING.md](RELEASING.md)).

| # | Step | Expected |
|---|---|---|
| 1 | `Get-FileHash HashVault-Setup-*.exe` | Matches `SHA256SUMS.txt` |
| 2 | Right-click the installer → Properties → Digital Signatures | The distributor's certificate, with a timestamp. "This digital signature is OK." |
| 2a | Run the installer as a standard user | No "unknown publisher" warning; the publisher is the distributor. A new certificate may still get a SmartScreen reputation warning for a while. No administrator prompt for the default folder. |
| 2b | Licence page | Shows the EULA with the distributor's name, and no "DEVELOPMENT BUILD" line. |
| 3 | Finish with "Run HashVault" ticked | The app opens on the Dashboard. The status bar shows the engine with its version (v0.1.0). No error dialog. |
| 4 | Settings → Compute | "No NVIDIA GPU found." The CPU-only switch works. |
| 5 | New Hash Job: a folder with a few hundred files, SHA-256 + MD5 | Completes. Check two files with `Get-FileHash`. |
| 6 | Same folder again | Unchanged files show *Match* with history and *cached*. |
| 7 | Image Analysis on a folder with JPEG, PNG, HEIC and AVIF photos | Every image is analysed; no "decoding plugin" errors. |
| 8 | Video Analysis on an MP4 (H.264) and an MKV (AV1 or HEVC) | Both are analysed and show frames. |
| 9 | Reports: export a PDF certificate and DFXML | Both files open. |
| 10 | Audit Log → Verify chain | "Chain intact — n entries verified". |
| 11 | Close and reopen the app | Jobs and settings are kept. |
| 11a | Settings → About | Shows the distributor. *Licence terms*, *Third-party notices* and *LGPL source code* each open a document. |
| 12 | Task Manager after closing | No `hashvault_engine.exe` left running. |
| 13 | Settings → Apps → HashVault → Uninstall | Program folder and shortcuts removed; `%LOCALAPPDATA%\HashVault` kept (evidence data). |
| 14 | Install again over the kept data folder | Earlier jobs are still listed. |

Also check:
- **A user name with non-ASCII characters** (for example `परीक्षण`). Install and run step 5.
- **A non-default folder outside the user profile** (for example `D:\Apps\HashVault`). The
  installer asks for elevation; the app runs.

## 2. PC with an NVIDIA GPU

Use a GPU with compute capability 7.5 or newer (RTX 20 series or later) and a current NVIDIA
driver. The installer is the same one.

| # | Step | Expected |
|---|---|---|
| 1 | Install and open | As in §1. |
| 2 | Settings → Compute | The GPU is listed with its name, VRAM and driver version, and its State is "In use". |
| 3 | Run self-test | Every check passes: detection, tile parity, pair parity, reset. Speed figures are shown, and a report is written to `%LOCALAPPDATA%\HashVault\reports\`. |
| 4 | Send the self-test JSON report to the developers | Its numbers fill the GPU columns of BENCHMARKS.md. |
| 5 | Image Analysis on a large folder (10,000+ images), similarity on | Results are identical with *CPU only* on and off (compare the group counts). |
| 6 | Video Analysis on an H.264 or HEVC file | The video detail's Decoder reads, for example, `h264 (cuda)`, meaning NVDEC. `(d3d11va)` means NVDEC was not used. The frame hashes equal a CPU-only run. |
| 7 | Remove the GPU driver (or disable the GPU in Device Manager), reopen | "No NVIDIA GPU found"; everything still works on the CPU. |
| 8 | Command line: `resources\engine\hashvault_engine.exe gpu-selftest --report gpu.json` | Exit code 0; same checks as step 3. |

[GPU_TESTING.md](../GPU_TESTING.md) explains each self-test check and what to do when one
fails.
