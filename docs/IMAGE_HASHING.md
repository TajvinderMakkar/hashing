# Image hashing in HashVault

This document specifies every image hash HashVault computes. The specification is exact, so a third party can reproduce each value. It also gives the measured accuracy, the default thresholds and the known limitations. The code is in `engine/core/src/image*.cpp`, `engine/core/include/hashvault/hv_kernels_math.h` and `engine/core/src/similarity.cpp`.

An independent Python implementation of this specification is at `engine/tests/data/images/make_fixtures.py`; it writes `expected.json`. The engine's unit tests check the C++ results against it on about 40 test images.

## 1. What is computed

| Hash | Size | What it identifies | Cryptographic |
|---|---|---|---|
| File SHA-256 (and any other selected algorithm) | 256 bits | The exact bytes of the file | Yes |
| Raw pixel hash | SHA-256 | The exact decoded picture, whatever the file format or metadata | Yes |
| Metadata hash | SHA-256, or none | The embedded metadata blocks (EXIF, XMP, ICC, IPTC, text, comments) | Yes |
| aHash, dHash, pHash, wHash | 64 bits each | What the picture looks like (stays close under resizing or recompression) | No |
| PDQ | 256 bits, plus a quality score from 0 to 100 | What the picture looks like (Meta's algorithm) | No |

Perceptual hashes show **likeness, not identity**. Two different pictures can have close perceptual hashes. Only the file hash and the pixel hash prove that two items are the same.

## 2. Decoding and the canonical pixel form

**Supported formats** (detected from magic bytes, not the extension):

| Format | Library |
|---|---|
| JPEG (8, 12 and 16-bit, CMYK/YCCK) | libjpeg-turbo |
| PNG and APNG | libpng |
| GIF | giflib |
| WebP (lossy, lossless, animated) | libwebp |
| TIFF and BigTIFF | libtiff |
| BMP (core, info, V4 and V5 headers; bitfields; RLE4/RLE8; embedded ICC) | HashVault's own decoder |
| HEIC | libheif with libde265 |
| AVIF | libheif with dav1d |

The decoded image is put into one **canonical form** before hashing:

1. **First frame only.**
   - Animated GIF, APNG and animated WebP: frame 1 is composited onto a transparent canvas, and the frame count is reported.
   - Multi-page TIFF: the first page is used.
2. **Orientation applied.**
   - JPEG, PNG and WebP: the EXIF Orientation tag (1–8).
   - TIFF: its own Orientation tag.
   - HEIC and AVIF: the container's rotation and mirror transforms.

   The stored width and height are the values after orientation.
3. **Colour expanded.**
   - Palette and grayscale images are expanded to RGB.
   - CMYK JPEG is converted to RGB, inverting Adobe CMYK where the file marks it.
4. **Alpha.** The alpha channel is kept only if at least one pixel is not fully opaque, so an opaque RGBA file hashes the same as the RGB version of that picture.
5. **Depth.** Samples are 8 bits, or 16 bits stored little-endian. 16-bit PNG and JPEG stay at 16 bits.

**Pixel hash:**

```
SHA-256( "HVPX1" || u32le width || u32le height || u8 channels (3 or 4) || u8 bit depth (8 or 16) || pixels )
```

`pixels` are row-major and interleaved (RGB or RGBA), with no row padding.

**Metadata hash:**

```
SHA-256( "HVMD1" || for each block in file order: u32le len(kind) || kind || u64le len(bytes) || bytes )
```

- `kind` is a label such as `EXIF`, `XMP`, `ICC`, `IPTC`, `Comment` or `Text:<keyword>`.
- For TIFF, IFD0 metadata tags are hashed as their raw value bytes, together with the serialized EXIF and GPS sub-IFDs.
- A file with no metadata has no metadata hash (shown as "No embedded metadata").

Consequences:

- **Changing only the metadata** (stripping EXIF or editing a caption) changes the file hash and the metadata hash. The pixel hash stays the same.
- **Re-saving losslessly** in another format (PNG → BMP, TIFF or lossless WebP) keeps the pixel hash the same.
- **Any lossy re-encode** (JPEG, lossy WebP, HEIC, AVIF) changes the pixels, so the pixel hash changes. Use the perceptual hashes for those.

## 3. Perceptual hashes (aHash, dHash, pHash, wHash)

These are HashVault's own integer-only variants. Every step is integer arithmetic, so the CPU code and the future CUDA kernels (Phase 5) give bit-identical results.

The values are **not** equal to those of the Python `imagehash` package, which uses floating point and PIL resampling. Compare values only with other HashVault values.

| Step | Definition |
|---|---|
| 16-bit to 8-bit | `v8 = (v16 · 255 + 32767) / 65535` |
| Alpha | Composited over white: `c' = (c·a + 255·(255 − a) + 127) / 255` |
| Luma | `Y = (77 R + 150 G + 29 B + 128) >> 8` (BT.601 weights) |
| Downscale | Area average over integer spans. Cell `i` of `n` covers source rows (and columns) `[i·H/n, (i+1)·H/n)`, at least one. Value = `(sum + count/2) / count`. |
| aHash | 8×8 grid. Bit = `64·p > Σp` (above the mean). |
| dHash | 9 wide × 8 high grid. Bit = `p[r][c+1] > p[r][c]`. |
| pHash | 32×32 grid, then a 2-D DCT-II with a Q14 cosine table (int32 rows, int64 columns). Keep the 8×8 lowest frequencies. Bit = `2·d > m31 + m32`, where `m31` and `m32` are the middle two of the 64 sorted values (above the median). |
| wHash | 64×64 grid, then 3 levels of the integer Haar approximation band: `ll = (((a+b)>>1) + ((c+d)>>1)) >> 1`. This gives an 8×8 band, thresholded at the median as for pHash. |
| Bit order | Bit `i` (row-major, `i` = 0..63) is stored at `1 << (63 − i)`. The 16-digit hex form reads left to right, top to bottom. |

Because all four hashes are computed from luma, **a grayscale copy of a colour image has the same or nearly the same perceptual hashes** as the original. The test images show this: `gray.png` has pHash distance 0 from `base.png`.

**SIMD.** The luma and downscale steps have an AVX2 path, chosen at run time by a CPUID check, plus a scalar path. Unit tests check that both give identical results.

**Measured on a 12-thread CPU with a 12 MP image:**

| Step | Scalar | AVX2 |
|---|---|---|
| Luma | 12.5 ms | 5.9 ms |
| Tiles | 5.0 ms | 3.3 ms |

All five perceptual hashes of a 12 MP image take 32 ms. Decoding usually costs more than hashing: a 1600×1004 JPEG takes 16 ms to decode.

## 4. PDQ

PDQ is Meta's 256-bit perceptual hash. HashVault uses the reference C++ implementation, vendored unmodified (BSD licence) from ThreatExchange commit `6f969578753cb3b772f2cf0005584d7c90beac16`, in `engine/third_party/pdq/`.

- Input is the canonical RGB image. As in the reference tool, an image larger than 512 px on either side is first resized to 512×512 with nearest-neighbour sampling.
- The output matches all 8 reference images shipped with PDQ, bit for bit (unit test `ImagePdq.MatchesMetaReferenceHashes`).
- **Quality** runs from 0 to 100 and measures how much gradient detail the image has. Below 50, PDQ hashes are unreliable, so similarity search leaves such images out of PDQ results by default (`minPdqQuality`, default 50).

## 5. Similarity search and grouping

**Distance** is the Hamming distance: the number of differing bits, out of 64 for aHash, dHash, pHash and wHash, or 256 for PDQ.

**Index** (`HammingIndex` in `similarity.cpp`):

- The search is a multi-index Hamming search. Each hash is split into 16-bit chunks: 4 for a 64-bit hash, 16 for PDQ. Each chunk has a table, stored in compressed sparse row form, of the hashes that hold each of the 65,536 chunk values.
- By the pigeonhole principle, a hash within distance `d` of the query differs from it by at most `⌊d / chunks⌋` bits in at least one chunk. The search probes every 16-bit value within that radius in each chunk's table. Each candidate is counted once and then checked against the full distance.
- When the number of probes reaches a quarter of the number of stored hashes, the search scans all hashes linearly instead, which is faster in that case. Either way the results are exact: no approximate nearest-neighbour search is used.

**Groups.**

- **Exact groups:** images with identical pixel hashes.
- **Similar groups:** connected components of the "within distance ≤ threshold" graph (single linkage, union-find). A group can therefore contain two images further apart than the threshold if a chain of close images connects them. Each group reports its largest distance from the first member.

**Measured on a 12-thread CPU with 100,000 random hashes:**

| Operation | Time |
|---|---|
| Build the index (64-bit hashes) | 2.5 ms |
| Build the index (PDQ) | 11 ms |
| One pHash query at threshold 10 | 17 µs (about 58,000 queries/s); linear scan: 93 µs |
| One PDQ query at threshold 31 | 24 µs; linear scan: 204 µs |
| Cluster all 100,000 hashes | about 200 ms |

## 6. Accuracy and default thresholds

The engine's robustness test, `ImageRobustness.Report` in `tests/unit/test_image.cpp`, edits 1 photograph and 10 procedural images and measures how far each hash moves. It also measures the closest pair among 200 unrelated images, which is 19,900 pairs.

Worst distance per edit type, in bits (64 bits for aHash–wHash, 256 for PDQ):

| Edit | aHash | dHash | pHash | wHash | PDQ |
|---|---|---|---|---|---|
| Resize 0.5×–2× | ≤ 1 | ≤ 4 | ≤ 4 | ≤ 4 | ≤ 22 |
| JPEG quality 50–95 | ≤ 2 | ≤ 5 | ≤ 2 | ≤ 4 | ≤ 4 |
| Crop 5% | 3 | 8 | 8 | 9 | **58** |
| Brightness +20% | 5 | 7 | 6 | 5 | 16 |
| **Closest unrelated pair** | **3** | 9 | 16 | **4** | 94 |

The default thresholds were set from these numbers. An edit at or below the threshold counts as similar.

| Algorithm | Default | Covers | False matches among 19,900 unrelated pairs |
|---|---|---|---|
| pHash (recommended) | 10 | All edits above | 0 |
| dHash | 8 | All edits above | 0 |
| PDQ | 31 (the PDQ authors' recommended threshold) | All edits except cropping | 0 |
| aHash | 5 | All edits above | 1 (0.005%) |
| wHash | 9 | All edits above | 22 (0.11%) |

The defaults can be changed in the Image Analysis screen and in the compare view.

## 7. Limitations

These are stated plainly so that examiners can weigh the results.

- **PDQ is not robust to cropping.** A 5% crop moves PDQ by 32–58 bits, beyond its threshold. Use pHash or dHash to find cropped copies.
- **aHash and wHash separate edits from unrelated images poorly.**
  - Their unrelated-pair minima (3 and 4 bits) fall below their edit maxima (5 and 9 bits), so no threshold separates the two completely.
  - The UI labels both as low precision. Use them to widen a search, and confirm any match by eye.
- **Grayscale and colour copies match.** All five perceptual hashes ignore colour. This is by design, and it means a recoloured copy of an image is still found.
- **Only the first frame of animations and multi-page files is analysed.** For the other frames, use the file hash; video frame analysis is planned for Phase 4.
- **TIFF limits.** TIFF files with more than 8 bits per sample are reduced to 8 bits. TIFF alpha is premultiplied, because libtiff's RGBA interface returns it that way. The pixel hash of such a file is still stable, but it will not equal that of a 16-bit or straight-alpha PNG of the same picture.
- **Lossy re-encoding changes the pixel hash** (see §2). Only lossless conversions keep it.
- **Limits:**
  - Images larger than 250 megapixels, or files over 1 GiB, are refused for image analysis. Their file hashes are still computed.
  - A file that cannot be decoded keeps its file hash, and the error is shown with the result.
- **TLSH (fuzzy file hashing) is not included yet.** It has no vcpkg port and will be vendored from its Apache-2.0 source in a later phase.

## 8. Where it is used

**New Hash Job, category F:**

| Option | Request parameter | Turns on |
|---|---|---|
| Raw pixel hash | `params.image.pixel` | The pixel hash |
| EXIF / metadata hash | `params.image.metadata` | The metadata hash |
| Perceptual hashes | `params.image.perceptual` | aHash, dHash, pHash, wHash and PDQ |

A 256 px WebP thumbnail is made whenever the pixel or perceptual hashes are on. It is stored as `<data dir>\thumbs\<aa>\<pixel sha-256>.webp`.

**Image Analysis screen** (`image_scan` job):

- Scans files and folders and computes every image hash, a thumbnail and the file SHA-256.
- Shows the exact and similar groups.
- Looks up a single image (`similarity.query`).

**Verify / Compare:** comparing two image files adds the pixel, metadata and dimension checks, and every perceptual distance with an adjustable threshold.

**Thumbnails** are served to the UI only through `hv://thumb/<64 lowercase hex>`. The main process accepts no other name, so the route cannot read any other file.
