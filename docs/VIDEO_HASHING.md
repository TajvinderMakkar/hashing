# Video hashing

This document describes what HashVault computes for video files (Phase 4), how two videos are matched, and where the method stops working. The code is in `engine/core/src/video.cpp` (decoding and frame hashes), `video_compare.cpp` (alignment, matching, timeline) and `video_analysis.cpp` (options, JSON, grouping).

## 1. Decoding

- **Library:** FFmpeg from vcpkg, built as LGPL-2.1+ shared DLLs (`avcodec`, `avformat`, `avutil`, `swscale`, with `dav1d` for AV1 and `libz`). The engine reports `avcodec_license()` in `engine.info`; a unit test fails if it is not an LGPL build.
- **Input:** files are read through HashVault's own AVIOContext over a Windows handle, so Unicode and long paths work. Nested opens (playlists, `concat:` and similar) are refused, so a crafted file cannot make the decoder read other files. Cancellation is checked by FFmpeg's interrupt callback.
- **Threads:** `min(16, max(2, hardware threads / 4))` decoder threads per file, so several files can be decoded in parallel.
- **Hardware decoding (optional, `hwDecode`):** D3D11VA, which works on any DirectX 11 GPU (Intel, AMD, NVIDIA). Frames are copied back to system memory before hashing. A unit test checks that the D3D11VA frame hashes of the H.264 fixture are identical to the software hashes. If D3D11VA cannot be opened for a stream, that stream is decoded in software; the result's decoder field reads "(software)" or "(D3D11VA)". DXVA2 is not used. NVDEC is in the FFmpeg build (its `nvcodec` feature loads NVIDIA's libraries at run time only) and is wired up in Phase 5.

## 2. Frame hash

Each sampled frame gets a SHA-256 over its decoded samples, independent of the container and of the compressed bitstream:

```
SHA-256( "HVVF1" ‖ u32le width ‖ u32le height ‖ u8 layout ‖ u8 bit depth ‖ u8 full_range ‖ planes )
```

| Layout | Code | Planes in hash order |
|---|---|---|
| Gray | 0 | Y |
| 4:2:0 | 1 | Y, U, V |
| 4:2:2 | 2 | Y, U, V |
| 4:4:4 | 3 | Y, U, V |
| RGB | 4 | R, G, B |

- If the frame has alpha, `0x10` is added to the layout code and the alpha plane is appended.
- Samples are read through FFmpeg's pixel-format descriptor, so packed and planar storage of the same picture hash identically. When any component is deeper than 8 bits, every sample is written as 16-bit little-endian. Row padding is never hashed.
- Palette (PAL8) frames are expanded to RGB.
- The frame hash ignores display rotation: it describes the decoded picture as stored.

Two files with the same frame hashes decoded the same pictures. That holds across remuxing (MP4 → MKV, stream copy), which a file hash does not survive. It does not hold across re-encoding.

## 3. Perceptual hashes per frame

From the luma (Y) plane, with display rotation applied:

- **pHash:** 32×32 area-average tile → the 64-bit DCT pHash used for images (Phase 3).
- **dHash:** 9×8 area-average tile → 64-bit difference hash.
- **Flat flag:** set when the 32×32 tile's mean absolute deviation is below 3. Black, white and single-colour frames have no usable perceptual hash; they are marked flat and are never counted as matches.

## 4. Sampling modes

| Mode | Frames hashed |
|---|---|
| `all` | Every decoded frame. |
| `keyframes` | Keyframes only. If no fingerprint is needed, non-key frames are skipped inside the decoder (`AVDISCARD_NONKEY`), which is much faster. |
| `interval` | The first frame at or after each multiple of `intervalSec` (0.04–3600 s). At 25 fps and 2.5 s the frames are at 0, 2520, 5000, 7520 ms: there is no frame exactly at 2500 ms. |
| `scene` (default for scans) | The first frame, then every frame whose 32×32 tile differs from the previous sampled-scene frame by a mean absolute difference ≥ `sceneThreshold` (1–255, default 24), at least 400 ms after the last cut. |

Each frame record stores its index, presentation time, key/scene flags, SHA-256, pHash and dHash. The store keeps them packed (65 bytes per frame) in schema v4's `video_files` table.

## 5. Stream hashes

For each stream the engine also hashes the compressed packets in decode order (SHA-256 over packet payloads), with the packet count and byte count. These hashes show whether a remux copied the bitstream unchanged.

**Caveat:** packet payloads depend on the container's bitstream format. H.264/HEVC in MP4 or MKV uses length-prefixed NAL units; in MPEG-TS it uses Annex B start codes. A stream copied from MP4 to TS therefore gets a different stream hash although no picture changed. The frame hashes stay equal in that case; use them to decide.

## 6. Fingerprint and matching

The fingerprint is one pHash per second of video (the first sampled frame at or after each second), with a flat flag. It is always computed in `video_scan`.

**Alignment** of fingerprint A against B tries offsets in whole seconds:

- If `len(A) × len(B) ≤ 50,000,000`, every offset is scored.
- Otherwise, offsets are voted for through the multi-index Hamming search used for images, and the best-voted offsets are scored with ±1 s around them.
- At each offset, a pair of seconds **matches** when neither is flat and the pHash distance is ≤ `maxDistance` (default 10 of 64 bits).
- The best offset is the one with the most matches, then the most compared pairs, then the lowest mean distance, then the smallest |offset|.

**Decisions:**

- **Duplicate:** matched ≥ max(3, ⌈half of the shorter video's usable seconds⌉).
- **Clip** (one video is a part of the other): matched ≥ max(2, ⌈0.6 × the shorter video's usable seconds⌉).

**Library matching** (`video_scan` groups): every fingerprint second goes into the Hamming index. Candidate pairs are found by exact 16-bit chunk lookups (seed distance 3, which with four chunks means at least one chunk is identical), then each pair is aligned on its four best-voted offsets ±1 at the full `maxDistance`. Pairs that pass the duplicate or clip rule are joined into groups.

## 7. Timeline compare

`video.compareTimeline` aligns two videos and returns one cell per second of the overlap:

| State | Meaning |
|---|---|
| `same` | Both seconds have usable hashes within `maxDistance`. |
| `different` | Distance above `maxDistance`, or only one side is flat. |
| `missing` | The second exists in one video only. |
| `flat` | Both sides are flat (for example, black). |

Verdict: **same content** when the alignment is a duplicate, at most one cell is missing and none differs; **overlapping** when it is a duplicate or a clip; otherwise **different**.

`video.locate` finds where an image, a frame of another video, or a 64-bit pHash appears in the analysed videos, with the time in milliseconds.

## 8. Damaged files

- Decoding errors are counted; the frames that decoded are still hashed.
- **Truncation** is detected by comparing the container's frame count with the video packets actually present, or, without a frame count, the end of the last packet with the container duration. The result carries a note containing "truncated".
- Corrupt and non-video files give an error for that file; the job continues.
- A still image inside a video container (one frame) is analysed normally.

## 9. Measurements (this machine, release build)

| Operation | Time |
|---|---|
| H.264 192×144 test fixture, all 250 frames hashed, with fingerprint | ≈ 38 ms |
| Library match, 1,000 videos × 600 s fingerprints | 255 ms (seed distance 4: 3.2 s; exhaustive: 24 s; same 117 pairs found) |
| Align two 2-hour fingerprints | 75 ms |

Benchmarks are in `engine/tests/bench/bench_video.cpp`.

## 10. Limitations

- Fingerprints have one-second resolution. Alignment offsets are whole seconds; a video shifted by half a second still aligns, with slightly higher distances.
- Matching uses luma only. Colour-only changes (tint, grading) are not detected as differences.
- Mirroring, cropping by more than a few percent, picture-in-picture, heavy overlays and speed changes defeat the fingerprint.
- Videos with long flat stretches (slides on black, mostly dark footage) have few usable seconds; the duplicate and clip rules need at least 3 and 2 matches respectively.
- Audio is not fingerprinted.
- Frame hashes are exact: any re-encode changes them. Use the fingerprint and timeline for re-encoded copies.
