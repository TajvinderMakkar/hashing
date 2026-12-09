"""Generates the image test fixtures and their expected hashes.

Run from any directory:  python make_fixtures.py
Requires Pillow (>= 11, with WebP, AVIF and libtiff) and pillow-heif (HEIC fixture only).

Expected values in expected.json are computed here with an independent pure-Python
implementation of the HashVault image-hash specification (docs/IMAGE_HASHING.md), so the
C++ unit tests check the engine against a second implementation, not against itself.
Orientation fixtures are verified with Pillow's own ImageOps.exif_transpose.
"""
import hashlib
import io
import json
import math
import os
import struct

from PIL import Image, ImageDraw, ImageOps

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 70, 45  # deliberately not multiples of the tile sizes


def path(name):
    return os.path.join(HERE, name)


def base_image():
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            px[x, y] = ((x * 255) // (W - 1), (y * 255) // (H - 1), ((x * y) * 7) % 256)
    d = ImageDraw.Draw(im)
    d.rectangle([5, 4, 24, 18], fill=(250, 240, 20))      # top-left block: makes every orientation distinct
    d.ellipse([40, 20, 66, 42], fill=(20, 30, 200))
    d.line([0, H - 1, W - 1, 10], fill=(255, 255, 255), width=2)
    return im


def palette_image():
    im = Image.new("P", (W, H))
    pal = []
    for i in range(256):
        pal += [(i * 37) % 256, (i * 91) % 256, (i * 13) % 256]
    im.putpalette(pal)
    px = im.load()
    for y in range(H):
        for x in range(W):
            px[x, y] = (x // 5 + (y // 5) * 14) % 200
    return im


# ---------------- reference implementation of the specification ----------------
DCT = [[int(math.floor(16384 * math.cos(math.pi * (2 * n + 1) * k / 64) + 0.5)) for n in range(32)] for k in range(8)]


def canonical(im):
    """(width, height, channels, bit_depth, bytes) of the canonical 8-bit buffer (RGB/RGBA)."""
    im = ImageOps.exif_transpose(im)
    if im.mode in ("RGBA", "LA", "PA") or (im.mode == "P" and "transparency" in im.info):
        im = im.convert("RGBA")
        if im.getchannel("A").getextrema() == (255, 255):
            im = im.convert("RGB")
    else:
        im = im.convert("RGB")
    return im.width, im.height, len(im.mode), 8, im.tobytes()


def pixel_sha256(w, h, ch, depth, data):
    return hashlib.sha256(b"HVPX1" + struct.pack("<II", w, h) + bytes([ch, depth]) + data).hexdigest()


def luma_plane(w, h, ch, data):
    out = []
    for i in range(w * h):
        r, g, b = data[i * ch], data[i * ch + 1], data[i * ch + 2]
        if ch == 4:
            a = data[i * ch + 3]
            r, g, b = [(c * a + 255 * (255 - a) + 127) // 255 for c in (r, g, b)]
        out.append((77 * r + 150 * g + 29 * b + 128) >> 8)
    return out


def span(i, n, src):
    lo, hi = (i * src) // n, ((i + 1) * src) // n
    if hi <= lo:
        hi = lo + 1
    if hi > src:
        lo, hi = src - 1, src
    return lo, hi


def tile(y, w, h, tw, th):
    out = []
    for i in range(th):
        lo, hi = span(i, th, h)
        for j in range(tw):
            clo, chi = span(j, tw, w)
            s = sum(y[r * w + c] for r in range(lo, hi) for c in range(clo, chi))
            cnt = (hi - lo) * (chi - clo)
            out.append((s + cnt // 2) // cnt)
    return out


def bits_to_hex(bits):
    v = 0
    for b in bits:
        v = (v << 1) | (1 if b else 0)
    return "%016x" % v


def median_bits(vals):
    s = sorted(vals)
    m2 = s[31] + s[32]
    return [2 * v > m2 for v in vals]


def ahash(t):
    s = sum(t)
    return bits_to_hex([64 * p > s for p in t])


def dhash(t):
    return bits_to_hex([t[r * 9 + c + 1] > t[r * 9 + c] for r in range(8) for c in range(8)])


def phash(t):
    rows = [[sum(DCT[k][n] * t[j * 32 + n] for n in range(32)) for k in range(8)] for j in range(32)]
    d = [sum(DCT[u][j] * rows[j][v] for j in range(32)) for u in range(8) for v in range(8)]
    return bits_to_hex(median_bits(d))


def whash(t):
    a = list(t)
    n = 64
    for _ in range(3):
        m = n // 2
        nxt = [0] * (m * m)
        for r in range(m):
            for c in range(m):
                p, q = a[(2 * r) * n + 2 * c], a[(2 * r) * n + 2 * c + 1]
                s, u = a[(2 * r + 1) * n + 2 * c], a[(2 * r + 1) * n + 2 * c + 1]
                nxt[r * m + c] = (((p + q) >> 1) + ((s + u) >> 1)) >> 1
        a, n = nxt, m
    return bits_to_hex(median_bits(a))


def expected_for(im):
    w, h, ch, depth, data = canonical(im)
    y = luma_plane(w, h, ch, data)
    return {
        "width": w,
        "height": h,
        "channels": ch,
        "pixelSha256": pixel_sha256(w, h, ch, depth, data),
        "ahash": ahash(tile(y, w, h, 8, 8)),
        "dhash": dhash(tile(y, w, h, 9, 8)),
        "phash": phash(tile(y, w, h, 32, 32)),
        "whash": whash(tile(y, w, h, 64, 64)),
    }


# ---------------- EXIF helpers ----------------
def exif_bytes(orientation=1, make=None, model=None, dto=None):
    ex = Image.Exif()
    ex[0x0112] = orientation
    if make:
        ex[0x010F] = make
    if model:
        ex[0x0110] = model
    if dto:
        ex.get_ifd(0x8769)[0x9003] = dto
    return ex.tobytes()


INVERSE = {1: None, 2: Image.Transpose.FLIP_LEFT_RIGHT, 3: Image.Transpose.ROTATE_180, 4: Image.Transpose.FLIP_TOP_BOTTOM,
           5: Image.Transpose.TRANSPOSE, 6: Image.Transpose.ROTATE_90, 7: Image.Transpose.TRANSVERSE,
           8: Image.Transpose.ROTATE_270}


def main():
    exp = {}
    base = base_image()
    base.save(path("base.png"))
    exp["base"] = expected_for(base)

    # Same pixels, other containers / extra metadata: identical pixel hash.
    from PIL import PngImagePlugin
    info = PngImagePlugin.PngInfo()
    info.add_text("Comment", "HashVault test fixture")
    base.save(path("base_text.png"), pnginfo=info)
    base.save(path("base.bmp"))
    base.save(path("base.tif"), compression=None)
    base.save(path("base_lzw.tif"), compression="tiff_lzw")
    base.save(path("base_lossless.webp"), lossless=True, exact=True)
    base.save(path("base_exif.png"), exif=exif_bytes(1, "HashVault", "Fixture Cam", "2026:12:09 10:11:12"))

    # Lossy encodings (decode is checked for success and perceptual closeness only).
    base.save(path("base_q95.jpg"), quality=95, exif=exif_bytes(1, "HashVault", "Fixture Cam", "2026:12:09 10:11:12"))
    base.save(path("base_progressive.jpg"), quality=90, progressive=True)
    base.convert("CMYK").save(path("base_cmyk.jpg"), quality=100)
    base.save(path("base.avif"), quality=95)
    try:
        import pillow_heif
        pillow_heif.register_heif_opener()
        base.save(path("base.heic"), quality=95)
    except ImportError:
        print("pillow-heif not installed: base.heic not regenerated")

    # Orientation: stored raster + EXIF tag displays as `base`.
    for o in range(1, 9):
        stored = base if INVERSE[o] is None else base.transpose(INVERSE[o])
        stored.save(path(f"orient_{o}.png"), exif=exif_bytes(o))
        check = ImageOps.exif_transpose(Image.open(path(f"orient_{o}.png")))
        assert check.tobytes() == base.tobytes(), f"orientation {o} fixture is wrong"
        if o >= 5:
            stored.save(path(f"orient_{o}.tif"), compression=None, tiffinfo={274: o})
            stored.save(path(f"orient_{o}.webp"), lossless=True, exact=True, exif=exif_bytes(o))

    # Palette, gray and alpha.
    pal = palette_image()
    pal.save(path("pal.png"))
    pal.save(path("pal.gif"))
    pal.save(path("pal8.bmp"))
    exp["pal"] = expected_for(pal)
    frame2 = pal.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
    pal.save(path("anim.gif"), save_all=True, append_images=[frame2], duration=100, loop=0)

    gray = base.convert("L")
    gray.save(path("gray.png"))
    gray.convert("RGB").save(path("gray_rgb.png"))
    exp["gray"] = expected_for(gray)

    alpha = base.convert("RGBA")
    a = alpha.getchannel("A")
    d = ImageDraw.Draw(a)
    d.rectangle([30, 0, 69, 15], fill=96)
    d.rectangle([0, 30, 15, 44], fill=0)
    alpha.putalpha(a)
    alpha.save(path("alpha.png"))
    alpha.save(path("alpha_lossless.webp"), lossless=True, exact=True)
    exp["alpha"] = expected_for(alpha)

    opaque_rgba = base.convert("RGBA")
    opaque_rgba.save(path("opaque_rgba.png"))  # alpha all 255: canonical form drops it

    g16 = Image.new("I;16", (W, H))
    g16.putdata([(x * 1000 + y * 37) % 65536 for y in range(H) for x in range(W)])
    g16.save(path("gray16.png"))

    with open(path("expected.json"), "w", encoding="utf-8") as f:
        json.dump(exp, f, indent=2, sort_keys=True)
        f.write("\n")
    print("fixtures written to", HERE)


if __name__ == "__main__":
    main()
