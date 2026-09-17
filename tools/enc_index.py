#!/usr/bin/env python3
"""
enc_index.py — which ENC cells cover a position, asked authoritatively.

    ./enc_index.py /Volumes/CARD/ENC_ROOT 26.5330 -81.9600

A full NOAA regional download is several hundred cells and the file names encode
only the scale band, not the area, so picking the right one by hand means opening
them until you find it.

WHY NOT JUST READ CATALOG.031
-----------------------------
You can, and a crude regex over it does in fact give the right answer — I checked
one against this tool and they agreed exactly. But it agrees by luck as much as
design: the catalog is ISO/IEC 8211, and skimming it for "8 characters followed
by .000, then the next four decimal numbers" assumes those numbers belong to the
record the name came from. Nothing in the format guarantees that, so a layout
variation would silently pair a real cell with another cell's bounding box —
and you would only find out after baking and loading the wrong chart.

This asks GDAL instead: each cell's own coverage geometry, read from the cell.
Slower (seconds per hundred cells) and correct.

Prints cells covering the point, finest scale band last, since that is the one
you usually want to bake first.
"""

import argparse
import glob
import os
import sys

try:
    from osgeo import ogr, gdal
except ImportError:
    sys.exit("GDAL Python bindings not found — run: brew install gdal")

ogr.UseExceptions()
gdal.UseExceptions()

BAND_DESC = {
    "1": ("overview", "~1:1,500,000", "ocean passages"),
    "2": ("general", "~1:600,000", "coastal planning"),
    "3": ("coastal", "~1:150,000", "day runs"),
    "4": ("approach", "~1:50,000", "approaching port"),
    "5": ("harbour", "~1:12,000", "manoeuvring, anchoring"),
    "6": ("berthing", "~1:4,000", "docking"),
}


def cell_extent(path):
    """(min_lon, max_lon, min_lat, max_lat) for a cell, or None.

    M_COVR is the cell's declared coverage and is both authoritative and cheap;
    only fall back to unioning every layer's extent when it is absent."""
    gdal.SetConfigOption("OGR_S57_OPTIONS",
                         "RETURN_PRIMITIVES=OFF,RETURN_LINKAGES=OFF,UPDATES=APPLY")
    try:
        ds = ogr.Open(path)
    except Exception:
        return None
    if ds is None:
        return None

    lyr = ds.GetLayerByName("M_COVR")
    if lyr is not None and lyr.GetFeatureCount() > 0:
        try:
            return lyr.GetExtent(force=1)
        except Exception:
            pass

    box = None
    for i in range(ds.GetLayerCount()):
        l = ds.GetLayerByIndex(i)
        try:
            if l.GetFeatureCount() == 0:
                continue
            e = l.GetExtent(force=1)
        except Exception:
            continue
        if e is None or e[0] > e[1]:
            continue
        box = e if box is None else (min(box[0], e[0]), max(box[1], e[1]),
                                     min(box[2], e[2]), max(box[3], e[3]))
    return box


def main():
    ap = argparse.ArgumentParser(description="Find ENC cells covering a position.")
    ap.add_argument("enc_root", help="path to ENC_ROOT")
    ap.add_argument("lat", type=float)
    ap.add_argument("lon", type=float, help="negative for west")
    ap.add_argument("--band", help="only scan this scale band, e.g. 5")
    args = ap.parse_args()

    pattern = os.path.join(args.enc_root, "*", "*.000")
    cells = sorted(glob.glob(pattern))
    if args.band:
        cells = [c for c in cells if os.path.basename(c)[2] == args.band]
    if not cells:
        sys.exit(f"no .000 cells under {args.enc_root}")

    print(f"scanning {len(cells)} cells for {args.lat}, {args.lon} ...", flush=True)
    hits = []
    for n, path in enumerate(cells, 1):
        if n % 50 == 0:
            print(f"  ...{n}/{len(cells)}", flush=True)
        e = cell_extent(path)
        if not e:
            continue
        min_lon, max_lon, min_lat, max_lat = e
        if min_lat <= args.lat <= max_lat and min_lon <= args.lon <= max_lon:
            hits.append((os.path.basename(path), e, os.path.getsize(path)))

    if not hits:
        sys.exit("\nno cell covers that position — check the sign of the longitude "
                 "(west is negative) and that this is the right region download")

    # Finest band last: it is what you bake first, so it should be the line
    # left on screen.
    hits.sort(key=lambda h: h[0][2])
    print(f"\n{len(hits)} cell(s) cover {args.lat}, {args.lon}:\n")
    for name, (min_lon, max_lon, min_lat, max_lat), size in hits:
        band = name[2]
        desc, scale, use = BAND_DESC.get(band, ("?", "?", "?"))
        tall = (max_lat - min_lat) * 60
        wide = (max_lon - min_lon) * 60
        print(f"  {name}   band {band} {desc:9s} {scale:>13s}  {use}")
        print(f"      {min_lat:.4f}..{max_lat:.4f} N   {min_lon:.4f}..{max_lon:.4f} E"
              f"   ({tall:.1f} x {wide:.1f} nm, {size/1024:.0f} KB)")

    best = hits[-1][0]
    print(f"\nbake the finest one first:\n"
          f"  python3 tools/enc2n2c.py {args.enc_root}/{best[:-4]}/{best} \\\n"
          f"      -o /Volumes/YOURCARD/charts/{best[:-4]}.n2c")


if __name__ == "__main__":
    main()
