#!/usr/bin/env python3
"""Pack Zeus avatar still + clips into one binary image for the `media` flash partition.

Layout (little endian):
  u32 magic 'ZPK1', u32 nclips
  per clip (28 B): char name[16], u32 nframes, u32 fps, u32 index_off
  per clip index at index_off: nframes * (u32 off, u32 size)
  JPEG frame data (each baseline 4:2:0, SIZExSIZE)
Usage: pack_media.py [out.bin]
"""
import struct, subprocess, sys, tempfile, pathlib

SIZE, FPS, QV = 416, 12, 6  # 416 = multiple of 8, which the decoder needs to rotate; panel is 412 so 2 px is clipped each side
SRC = pathlib.Path(__file__).resolve().parent.parent / "media" / "src"
CLIPS = [  # (pack name, source, is_video, ffmpeg pre-filter or "")
    ("modesel", "mode-select.webp", False, ""),         # agent select screen (still)
    ("idle", "idle.mp4", True, ""),                      # nothing happening; also the face while speaking
    ("listen", "listen.mp4", True, "crop=448:448:0:140"),  # source is 448x768 portrait: square crop on the face
    ("wake", "waking.mp4", True, ""),                    # starting a task
    ("work", "working.mp4", True, ""),                   # researching / working
    ("level", "milestone-level-up.mp4", True, ""),       # goal reached
]


def frames(src, video, tmp, pre=""):
    vf = (pre + "," if pre else "") + f"scale={SIZE}:{SIZE}" + (f",fps={FPS}" if video else "")
    pat = str(tmp / "f%04d.jpg")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", str(src), "-vf", vf,
                    "-pix_fmt", "yuvj420p", "-q:v", str(QV), pat], check=True)
    return [p.read_bytes() for p in sorted(tmp.glob("f*.jpg"))]


def main(out):
    clips = []
    for name, f, video, pre in CLIPS:
        with tempfile.TemporaryDirectory() as t:
            fr = frames(SRC / f, video, pathlib.Path(t), pre)
        clips.append((name, fr, FPS if video else 0))
        print(f"{name}: {len(fr)} frames, {sum(map(len, fr)) / 1e6:.2f} MB")
    head = 8 + 28 * len(clips)
    idx_off, pos = [], head
    for _, fr, _ in clips:
        idx_off.append(pos)
        pos += 8 * len(fr)
    blob, table = bytearray(), bytearray()
    data_start = pos
    for (name, fr, fps), io in zip(clips, idx_off):
        table += struct.pack("<16sIII", name.encode(), len(fr), fps, io)
    index = bytearray()
    for _, fr, _ in clips:
        for j in fr:
            index += struct.pack("<II", data_start + len(blob), len(j))
            blob += j
    img = struct.pack("<4sI", b"ZPK1", len(clips)) + table + index + blob
    pathlib.Path(out).write_bytes(img)
    print(f"wrote {out}: {len(img) / 1e6:.2f} MB (partition is 11 MB)")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "media/media.bin")
