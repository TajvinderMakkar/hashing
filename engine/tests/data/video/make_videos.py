"""Generates the video test clips and their expected frame hashes.

Run from any directory:  python make_videos.py
Requires the FFmpeg command-line tools (ffmpeg, ffprobe) on PATH. Any build works; the
GPL encoders (x264, x265) are used only to make these test files and are never shipped.

expected.json holds, for selected clips, every frame's presentation time, key-frame flag and
HashVault frame hash. The frame hashes are computed here in Python from raw planes that
ffmpeg writes (-f rawvideo, no frame rate conversion), following the specification in
docs/VIDEO_HASHING.md, so the C++ tests check the engine against a second implementation.
"""
import hashlib
import json
import os
import struct
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
W, H, FPS = 192, 144, 25


def p(name):
    return os.path.join(HERE, name)


def run(*args):
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *args], check=True)


def probe_frames(name):
    out = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
         "frame=best_effort_timestamp_time,key_frame,pix_fmt,color_range,width,height", "-of", "json", p(name)],
        check=True, capture_output=True, text=True).stdout
    return json.loads(out)["frames"]


# pix_fmt -> (layout code, bit depth, raw pix_fmt to request, chroma shift x, chroma shift y)
LAYOUTS = {
    "gray": (0, 8, "gray", 0, 0),
    "yuv420p": (1, 8, "yuv420p", 1, 1),
    "yuvj420p": (1, 8, "yuvj420p", 1, 1),
    "yuv420p10le": (1, 10, "yuv420p10le", 1, 1),
    "yuv422p": (2, 8, "yuv422p", 1, 0),
    "yuv444p": (3, 8, "yuv444p", 0, 0),
    "gbrp": (4, 8, "gbrp", 0, 0),
    "bgr0": (4, 8, "gbrp", 0, 0),  # FFV1 stores 8-bit RGB packed; canonical form is planar R, G, B
}


def frame_hashes(name):
    frames = probe_frames(name)
    f0 = frames[0]
    layout, depth, raw_fmt, sx, sy = LAYOUTS[f0["pix_fmt"]]
    w, h = f0["width"], f0["height"]
    bps = 1 if depth == 8 else 2
    cw, ch = -(-w // (1 << sx)), -(-h // (1 << sy))
    planes = [w * h] if layout == 0 else [w * h, cw * ch, cw * ch]
    size = sum(planes) * bps
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", p(name), "-map", "0:v:0", "-fps_mode", "passthrough",
                          "-f", "rawvideo", "-pix_fmt", raw_fmt, "-"], check=True, capture_output=True).stdout
    assert len(raw) == size * len(frames), (name, len(raw), size, len(frames))
    full = 1 if f0.get("color_range") in ("pc", "jpeg") else 0
    header = b"HVVF1" + struct.pack("<IIBBB", w, h, layout, depth, full)
    out = []
    for i, fr in enumerate(frames):
        buf = raw[i * size:(i + 1) * size]
        if layout == 4:  # ffmpeg gbrp plane order is G, B, R; the canonical order is R, G, B
            n = w * h * bps
            g, b, r = buf[:n], buf[n:2 * n], buf[2 * n:]
            buf = r + g + b
        t = fr.get("best_effort_timestamp_time")
        out.append({
            "ptsMs": int(float(t) * 1000 + 0.5) if t is not None else None,
            "key": fr["key_frame"] == 1,
            "sha256": hashlib.sha256(header + buf).hexdigest(),
        })
    return {"pixFmt": f0["pix_fmt"], "width": w, "height": h, "frames": out}


def main():
    # Source: five visually distinct 2-second scenes with motion, plus a tone.
    scenes = [
        f"testsrc2=s={W}x{H}:r={FPS}:d=2",
        f"mandelbrot=s={W}x{H}:r={FPS}:end_scale=0.5,trim=duration=2",
        f"life=s={W}x{H}:r={FPS}:seed=7:ratio=0.3:mold=8:life_color=#20e020:death_color=#c03030,scale={W}:{H},trim=duration=2",
        f"smptehdbars=s={W}x{H}:r={FPS}:d=2,hue=H=2*PI*t",
        f"cellauto=s={W}x{H}:r={FPS}:seed=3:rule=30,trim=duration=2",
    ]
    graph = ";".join(f"{s},format=yuv420p,setsar=1[v{i}]" for i, s in enumerate(scenes))
    graph += ";" + "".join(f"[v{i}]" for i in range(len(scenes))) + f"concat=n={len(scenes)}:v=1:a=0[v]"
    x264 = ["-c:v", "libx264", "-preset", "medium", "-crf", "30", "-g", str(FPS), "-keyint_min", str(FPS),
            "-sc_threshold", "0", "-pix_fmt", "yuv420p"]
    run("-filter_complex", graph, "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=10",
        "-map", "[v]", "-map", "0:a", *x264, "-c:a", "aac", "-b:a", "64k", "-movflags", "+faststart",
        "-metadata", "creation_time=2026-01-02T03:04:05Z", p("src_h264.mp4"))

    # Same streams in another container: per-stream hashes must not change.
    run("-i", p("src_h264.mp4"), "-map", "0", "-c", "copy", p("src_h264.mkv"))
    # Other codecs and bit depths (re-encodes: frame hashes differ, perceptual hashes stay close).
    run("-i", p("src_h264.mp4"), "-an", "-c:v", "libx265", "-preset", "fast", "-crf", "28", "-x265-params",
        "log-level=error:keyint=25", "-tag:v", "hvc1", p("hevc.mp4"))
    run("-i", p("src_h264.mp4"), "-an", "-c:v", "libx265", "-preset", "fast", "-crf", "32", "-pix_fmt",
        "yuv420p10le", "-x265-params", "log-level=error", p("hevc10.mkv"))
    run("-i", p("src_h264.mp4"), "-an", "-c:v", "libvpx-vp9", "-b:v", "0", "-crf", "50", "-deadline", "realtime",
        "-cpu-used", "8", p("vp9.webm"))
    run("-i", p("src_h264.mp4"), "-an", "-c:v", "libaom-av1", "-crf", "50", "-cpu-used", "8", "-row-mt", "1",
        p("av1.mkv"))
    # Edited copies of the source.
    run("-i", p("src_h264.mp4"), "-an", "-vf", "scale=128:96", "-c:v", "libx264", "-crf", "32", p("resized.mp4"))
    run("-ss", "3", "-i", p("src_h264.mp4"), "-t", "5", "-an", "-c:v", "libx264", "-crf", "28", p("trimmed.mp4"))
    run("-ss", "4", "-i", p("src_h264.mp4"), "-t", "2", "-an", "-vf", "scale=160:120", "-c:v", "libx264", "-crf", "30",
        p("clip.mp4"))
    # Variable frame rate: drop every third frame of the first 4 s.
    run("-i", p("src_h264.mp4"), "-an", "-vf", "select='gte(t\\,4)+not(eq(mod(n\\,3)\\,2))'", "-fps_mode", "vfr",
        "-c:v", "libx264", "-crf", "28", p("vfr.mkv"))
    # Lossless copy of the first second: decoded frames identical to the source's.
    run("-i", p("src_h264.mp4"), "-t", "1", "-an", "-c:v", "ffv1", p("lossless_ffv1.mkv"))
    # Odd size (chroma planes round up), 4:2:2, 4:4:4, gray and planar RGB through FFV1.
    run("-f", "lavfi", "-i", f"testsrc2=s=162x122:r={FPS}:d=0.4,format=yuv444p,crop=161:121:0:0,format=yuv420p", "-pix_fmt", "yuv420p", "-c:v", "ffv1",
        p("odd_420.mkv"))
    for fmt in ("yuv422p", "yuv444p", "gray", "gbrp"):
        run("-f", "lavfi", "-i", f"testsrc2=s=96x64:r={FPS}:d=0.4", "-pix_fmt", fmt, "-c:v", "ffv1",
            p(f"ffv1_{fmt}.mkv"))
    # Unrelated content.
    run("-f", "lavfi", "-i", f"gradients=s={W}x{H}:r={FPS}:d=3:speed=0.03:seed=11", "-f", "lavfi", "-i",
        f"sierpinski=s={W}x{H}:r={FPS}:seed=5", "-filter_complex",
        "[0:v]format=yuv420p[a];[1:v]trim=duration=3,format=yuv420p[b];[a][b]concat=n=2:v=1:a=0[v]",
        "-map", "[v]", "-c:v", "libx264", "-crf", "28", p("unrelated.mp4"))
    # A still frame (t = 5.0 s, frame 125) for "find this image in videos".
    run("-i", p("src_h264.mp4"), "-vf", "select=eq(n\\,125)", "-fps_mode", "passthrough", "-frames:v", "1",
        p("still_125.png"))
    # Damaged files: the first 40 % of a fast-start MP4 (partly decodable), and of an MP4 whose
    # index is at the end (not decodable at all).
    with open(p("src_h264.mp4"), "rb") as f:
        data = f.read()
    with open(p("truncated.mp4"), "wb") as f:
        f.write(data[: len(data) * 4 // 10])
    run("-i", p("src_h264.mp4"), "-c", "copy", p("moov_end.mp4"))
    with open(p("moov_end.mp4"), "rb") as f:
        data = f.read()
    with open(p("no_index.mp4"), "wb") as f:
        f.write(data[: len(data) * 4 // 10])
    os.remove(p("moov_end.mp4"))

    expected = {}
    for name in ("src_h264.mp4", "lossless_ffv1.mkv", "hevc10.mkv", "vfr.mkv", "odd_420.mkv", "ffv1_yuv422p.mkv",
                 "ffv1_yuv444p.mkv", "ffv1_gray.mkv", "ffv1_gbrp.mkv", "vp9.webm", "av1.mkv"):
        expected[name] = frame_hashes(name)
    with open(p("expected.json"), "w", newline="\n") as f:
        json.dump(expected, f, indent=1)
        f.write("\n")
    total = sum(os.path.getsize(p(n)) for n in os.listdir(HERE) if not n.endswith(".py"))
    print(f"wrote {len(os.listdir(HERE)) - 1} files, {total / 1024:.0f} KiB")


if __name__ == "__main__":
    main()
