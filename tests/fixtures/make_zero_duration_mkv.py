#!/usr/bin/env python3
"""Generate the MD-1 fixture: a 2 s AAC MKV whose container Duration element is zero.

FFmpeg then reports duration N/A while the stream still contains samples, which is exactly the
declared-duration spoof AudioClip::decode must cap on actual produced samples.

Usage:
  python make_zero_duration_mkv.py --ffmpeg C:/dev/ffmpeg/bin/ffmpeg.exe --out fixture.mkv
"""
import argparse
import os
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--out", required=True)
    parser.add_argument("--seconds", type=float, default=2.0)
    args = parser.parse_args()

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    subprocess.run(
        [
            args.ffmpeg,
            "-hide_banner",
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            "anullsrc=r=48000:cl=stereo",
            "-t",
            str(args.seconds),
            "-c:a",
            "aac",
            "-b:a",
            "32k",
            "-y",
            args.out,
        ],
        check=True,
    )

    data = bytearray(open(args.out, "rb").read())
    index = data.find(b"\x44\x89")  # Matroska Duration element id
    if index < 0:
        print("Duration element not found", file=sys.stderr)
        return 1
    size = data[index + 2]
    if size == 0x84:  # 4-byte float
        data[index + 3 : index + 7] = b"\x00\x00\x00\x00"
    elif size == 0x88:  # 8-byte double
        data[index + 3 : index + 11] = b"\x00" * 8
    else:
        print(f"unexpected Duration size {size:#x}", file=sys.stderr)
        return 1
    open(args.out, "wb").write(data)
    print(args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
