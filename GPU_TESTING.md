# Testing HashVault on an NVIDIA GPU

HashVault's optional GPU backend (`hashvault_cuda.dll`) was built and tested on a machine **without** an NVIDIA GPU. There, it loads, reports "No NVIDIA GPU found." and leaves all work on the CPU. Its GPU code has **not yet run on real NVIDIA hardware**. This page explains how to run the self-test on a machine that has one, and what to send back.

## What you need

- Windows 10 or 11, 64-bit.
- An NVIDIA GPU with compute capability 7.5 or newer: GeForce GTX 16 series, RTX 20 series and every later RTX, Quadro/RTX workstation cards from Turing onwards, and data-centre GPUs from T4 onwards. GTX 10 series (Pascal) and older are reported as "GPU not supported". CUDA 13 removed support for them.
- A current NVIDIA driver (version 580 or newer). The CUDA Toolkit is **not** needed on the test machine.
- A HashVault build made with the `cuda` preset. It contains `hashvault_cuda.dll` next to `hashvault_engine.exe`.

## Run the self-test

From the command line, in the folder that holds `hashvault_engine.exe`:

```
hashvault_engine gpu-selftest --report gpu-report.json
```

(`hashvault_engine --gpu-selftest` does the same.) Alternatively, in the app, open **Settings → Compute → Run GPU self-test**. The app saves the report in the data folder under `reports\`, and **Show report file** opens it.

The self-test:

1. **Detects** the driver and every NVIDIA GPU, and checks that the DLL contains code for each one.
2. **Compares GPU and CPU results**, which must be bit-identical:
   - aHash, dHash, pHash and wHash of 4,096 test images (noise, flat areas, gradients, extremes);
   - all similar pairs among 20,000 64-bit hashes (within 10 bits);
   - all similar pairs among 4,000 256-bit PDQ hashes (within 31 bits).
3. **Resets the GPU** and checks that it recovers.
4. **Measures speed** on the CPU and the GPU:
   - perceptual hashing of 256, 4,096 and 32,768 images;
   - brute-force similarity search over 5,000, 20,000 and 60,000 hashes.

   From these numbers it sets the routing thresholds for this GPU and stores them. They are applied at every start.

Exit code 0 means everything passed, or there was no GPU to test. Exit code 1 means a GPU check failed. In that case HashVault stops using the GPU for the session.

## What to send back

The JSON report file. It contains:

- the Windows version and the CPU;
- the driver and CUDA runtime versions;
- each GPU's name, compute capability and memory;
- every check, with pass or fail and details;
- the CPU and GPU timings;
- the calibration it derived.

It contains no file names or file contents.

## What the results mean

| Reason shown | Meaning |
|---|---|
| No NVIDIA GPU found. | No NVIDIA adapter, or the driver sees no CUDA device. |
| NVIDIA driver not installed. | An NVIDIA adapter is present but has no driver. |
| NVIDIA driver too old: update to 580 or newer. | The driver predates CUDA 13. |
| GPU not supported (compute capability X.Y)… | The GPU is older than Turing. |
| GPU disabled in Settings. | Settings → Compute → Use the GPU is set to "Never". |
| The GPU's results differ from the CPU's… | The startup parity check failed, so the GPU is not used. Please send the report. |
| GPU disabled after a driver error during this session (…) | A kernel failed in a way that corrupts the CUDA context, and one reset did not fix it. Please send the log file. |
| GPU component missing (hashvault_cuda.dll)… | This is a CPU-only build, or the DLL was removed. |

## What runs on the GPU

- **Similarity search, brute force.** Image and video duplicate grouping use this for large collections. It is used only when the GPU's measured speed beats the CPU's multi-index search for that collection's size and threshold. The rule is in `Router::would_use_gpu_for_pairs`.
- **Video decoding with NVDEC.** When an NVIDIA GPU is active and "Use the graphics card to decode" is ticked, FFmpeg's CUDA decoder is tried first, then D3D11VA, then software. Frames are copied back to system memory and hashed exactly as before, so the frame hashes do not change.
- **Perceptual hashing of image tiles.** The kernel exists and is checked by the self-test. The image scan does not use it: hashing takes 2.8 µs per image, while decoding a 1600×1004 JPEG takes 11.6 ms. See ARCHITECTURE.md §15.
- **Cryptographic file hashes** (SHA-2/3, BLAKE3, MD5 and so on) always run on the CPU.

Every GPU operation that fails is redone on the CPU, and the job continues. For example, when memory runs out the batch is halved and retried first. Job results are identical either way. The tests in `engine/tests/unit/test_compute.cpp` check this with a fault-injecting backend.

## Known limits of this first GPU version

- The kernels compute one image or one comparison per thread with the shared integer code. They are correct by construction, but not tuned. Phase 6 measures them on your report's numbers.
- NVDEC has not been exercised on hardware. If it fails to open, decoding falls back to D3D11VA or software, and the result's decoder field says which one ran.
