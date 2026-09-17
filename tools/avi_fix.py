#!/usr/bin/env python3
"""
avi_fix.py — repair the header of a recording made before the fixes below.

    ./avi_fix.py /Volumes/CARD/video/0003.avi -o fixed.avi

The frames in those files are fine — valid JPEGs, correct index, correct movi
size. Only four header fields were wrong, and both faults are fixed in
VideoRecorder.h now. This exists so recordings you already made are not wasted.

WHAT WAS WRONG
--------------
1. RIFF size too small. The recorder read File::size() to compute it without
   flushing first, so up to a batch of buffered frames was not counted. Tolerant
   players (ffmpeg, VLC) ignore the field and scan the chunks; strict ones
   (QuickTime/AVFoundation) treat the file as truncated and refuse it.

2. Frame rate quantised to an integer. dwRate was set to 1000000/usecPerFrame
   with integer division, so a real 1.10 fps became dwRate=1, dwScale=1 -> 1 fps.
   AVI expresses rate as the ratio dwRate/dwScale precisely so it does not have
   to be an integer; setting dwScale=usecPerFrame and dwRate=1000000 keeps the
   exact measured rate.
"""

import argparse
import os
import struct
import sys


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def put32(b, o, v):
    struct.pack_into("<I", b, o, v)


# Must match the layout in ../VideoRecorder.h
OFF_RIFF_SIZE = 4
OFF_USEC_FRAME = 32
OFF_TOTALFRAMES = 48
OFF_AVIH_BUFSIZE = 60
OFF_STRH_SCALE = 128
OFF_STRH_RATE = 132
OFF_STRH_LENGTH = 140
OFF_STRH_BUFSIZE = 144
OFF_MOVI_SIZE = 216
MOVI_DATA = 224


def main():
    ap = argparse.ArgumentParser(description="Repair an ESP32 MJPEG/AVI recording.")
    ap.add_argument("source")
    ap.add_argument("-o", "--output", help="default: alongside, with -fixed")
    args = ap.parse_args()
    out = args.output or os.path.splitext(args.source)[0] + "-fixed.avi"

    d = bytearray(open(args.source, "rb").read())
    if d[0:4] != b"RIFF" or d[8:12] != b"AVI ":
        sys.exit("not an AVI")

    # Walk the frame chunks: the file itself is the truth about how many frames
    # there are and how big the largest one is, not the header.
    off, frames, biggest = MOVI_DATA, 0, 0
    while off + 8 <= len(d):
        tag = bytes(d[off:off + 4])
        size = u32(d, off + 4)
        if tag == b"idx1":
            break
        if tag != b"00dc":
            print(f"  unexpected chunk {tag!r} at {off} - stopping the walk")
            break
        frames += 1
        biggest = max(biggest, size)
        off += 8 + size + (size & 1)
    movi_bytes = off - (MOVI_DATA - 4)

    usec = u32(d, OFF_USEC_FRAME)
    print(f"{os.path.basename(args.source)}: {frames} frames, "
          f"{usec} us/frame -> {1e6/usec if usec else 0:.2f} fps")
    print(f"  RIFF size    {u32(d, OFF_RIFF_SIZE):>10} -> {len(d)-8}")
    print(f"  dwScale      {u32(d, OFF_STRH_SCALE):>10} -> {usec}")
    print(f"  dwRate       {u32(d, OFF_STRH_RATE):>10} -> 1000000")
    print(f"  totalFrames  {u32(d, OFF_TOTALFRAMES):>10} -> {frames}")
    print(f"  movi size    {u32(d, OFF_MOVI_SIZE):>10} -> {movi_bytes}")

    put32(d, OFF_RIFF_SIZE, len(d) - 8)
    put32(d, OFF_TOTALFRAMES, frames)
    put32(d, OFF_STRH_LENGTH, frames)
    put32(d, OFF_MOVI_SIZE, movi_bytes)
    if usec:
        put32(d, OFF_STRH_SCALE, usec)
        put32(d, OFF_STRH_RATE, 1000000)
    put32(d, OFF_AVIH_BUFSIZE, biggest)
    put32(d, OFF_STRH_BUFSIZE, biggest)

    open(out, "wb").write(d)
    print(f"  wrote {out}")


if __name__ == "__main__":
    main()
