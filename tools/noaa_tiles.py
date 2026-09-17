#!/usr/bin/env python3
"""
noaa_tiles.py — cache NOAA chart tiles to the SD card as raw RGB565.

    ./noaa_tiles.py --near 26.533 -81.960 --radius 12 --zoom 11 14 \
                    -o "/Volumes/NO NAME/tiles"

Downloads from NOAA's Chart Display Service (an ArcGIS cached map service in
EPSG:3857) and converts each 256x256 PNG to raw little-endian RGB565 — the
exact pixel format LVGL uses on this panel — so the device blits tiles straight
from the card with no decoding at all.

THREE THINGS LEARNED THE HARD WAY FROM THE LIVE SERVICE
------------------------------------------------------
1. THE ZOOM NUMBERING IS OFFSET BY TWO. The service's LOD 0 has the resolution
   of standard slippy-map z2, so a URL for standard zoom Z uses LOD Z-2. Using
   Z directly returns 404 at every level, which looks exactly like "no coverage
   here" and is not.

2. THE CACHE STOPS AT STANDARD z14 (about 8.5 m/pixel). z15 and deeper return
   404 everywhere, at least off south-west Florida. That is the real detail
   limit of the raster view, and it is why the vector ENC view is still worth
   having: it keeps rendering when you zoom past what raster can show.

3. 404 IS NORMAL, NOT AN ERROR. A cached ArcGIS service returns 404 for tiles it
   has no data for. Those are skipped quietly; the device simply draws water
   where a tile is missing.

Requires ffmpeg for the PNG -> RGB565 conversion (GDAL's Homebrew build has no
PNG driver, and this avoids adding Pillow just for one decode).
"""

import argparse
import math
import os
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request

SERVICE = ("https://gis.charttools.noaa.gov/arcgis/rest/services/"
           "MarineChart_Services/NOAACharts/MapServer/tile")

TILE_PX = 256
LOD_OFFSET = 2          # service LOD 0 == standard slippy z2
MAX_CACHED_Z = 14       # verified 2026-08-18: the MapServer advertises LODs
                        # to 16 (z18, 0.6 m/px) but the CACHE stops at LOD 12
                        # (z14, 8.55 m/px). z15+ return HTTP 404. Do not raise
                        # this without re-probing an actual tile.


def deg2tile(lat, lon, z):
    n = 2 ** z
    x = int((lon + 180.0) / 360.0 * n)
    y = int((1.0 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2.0 * n)
    return x, y


def png_to_rgb565(png_path, out_path):
    """PNG -> raw little-endian RGB565, via ffmpeg."""
    r = subprocess.run(
        ["ffmpeg", "-y", "-loglevel", "error", "-i", png_path,
         "-pix_fmt", "rgb565le", "-f", "rawvideo", out_path],
        capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(out_path):
        return False
    want = TILE_PX * TILE_PX * 2
    if os.path.getsize(out_path) != want:
        os.remove(out_path)
        return False
    return True


def fetch(args):
    if not shutil.which("ffmpeg"):
        sys.exit("ffmpeg not found — brew install ffmpeg")

    lat, lon = args.near
    dlat = args.radius / 60.0
    dlon = args.radius / (60.0 * max(0.1, math.cos(math.radians(lat))))

    tmp_png = os.path.join(args.output, ".tmp.png")
    os.makedirs(args.output, exist_ok=True)

    got = skipped = missing = failed = 0
    for z in range(args.zoom[0], args.zoom[1] + 1):
        if z > MAX_CACHED_Z:
            print(f"z{z}: beyond the service cache (max z{MAX_CACHED_Z}) — skipping")
            continue
        x0, y1 = deg2tile(lat - dlat, lon - dlon, z)   # south-west
        x1, y0 = deg2tile(lat + dlat, lon + dlon, z)   # north-east
        nx, ny = abs(x1 - x0) + 1, abs(y1 - y0) + 1
        print(f"z{z}: {nx} x {ny} = {nx*ny} tiles")

        for x in range(min(x0, x1), max(x0, x1) + 1):
            for y in range(min(y0, y1), max(y0, y1) + 1):
                dest_dir = os.path.join(args.output, str(z), str(x))
                dest = os.path.join(dest_dir, f"{y}.565")
                if os.path.exists(dest):
                    skipped += 1
                    continue
                os.makedirs(dest_dir, exist_ok=True)

                url = f"{SERVICE}/{z - LOD_OFFSET}/{y}/{x}"
                try:
                    req = urllib.request.Request(
                        url, headers={"User-Agent": "n2k-display-tile-cache/1.0"})
                    with urllib.request.urlopen(req, timeout=30) as r:
                        data = r.read()
                except urllib.error.HTTPError as e:
                    if e.code == 404:
                        missing += 1          # no data cached here: expected
                    else:
                        failed += 1
                        print(f"  z{z}/{x}/{y}: HTTP {e.code}")
                    continue
                except Exception as e:
                    failed += 1
                    print(f"  z{z}/{x}/{y}: {e}")
                    continue

                if data[:4] != b"\x89PNG":
                    missing += 1
                    continue
                with open(tmp_png, "wb") as fh:
                    fh.write(data)
                if png_to_rgb565(tmp_png, dest):
                    got += 1
                else:
                    failed += 1

                # Be a good citizen: this is a free public service and there is
                # no reason to hammer it.
                time.sleep(args.delay)
        print(f"  running totals: {got} fetched, {skipped} already present, "
              f"{missing} no-data, {failed} failed")

    if os.path.exists(tmp_png):
        os.remove(tmp_png)

    total_mb = got * TILE_PX * TILE_PX * 2 / (1024 * 1024)
    print(f"\ndone: {got} tiles written ({total_mb:.0f} MB), {skipped} skipped, "
          f"{missing} with no data, {failed} failed")
    if got:
        print(f"tiles are in {args.output} as z/x/y.565 — point the device's "
              f"/tiles at this directory")


def main():
    ap = argparse.ArgumentParser(
        description="Cache NOAA chart tiles as raw RGB565 for the display.",
        epilog="Tiles are ~128 KB each. A 12 nm radius at z11-z14 is a few "
               "hundred MB, which is nothing on a modern card.")
    ap.add_argument("--near", nargs=2, type=float, required=True,
                    metavar=("LAT", "LON"), help="centre; longitude negative for west")
    ap.add_argument("--radius", type=float, default=10.0, help="nautical miles (default 10)")
    ap.add_argument("--zoom", nargs=2, type=int, default=[11, 14], metavar=("MIN", "MAX"),
                    help=f"standard slippy zoom range (default 11 14; "
                         f"the service caches no deeper than {MAX_CACHED_Z})")
    ap.add_argument("--delay", type=float, default=0.05,
                    help="seconds between requests (default 0.05)")
    ap.add_argument("-o", "--output", required=True, help="output tile directory")
    args = ap.parse_args()
    fetch(args)


if __name__ == "__main__":
    main()
