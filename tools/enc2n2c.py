#!/usr/bin/env python3
"""
enc2n2c.py — bake a NOAA ENC cell into the .n2c format the display reads.

    brew install gdal          # or: apt install gdal-bin python3-gdal
    ./enc2n2c.py US5MA13M.000 -o /Volumes/NO\\ NAME/charts/US5MA13M.n2c

Why this is a desktop step at all is explained in ../ChartFormat.h: S-57 is
ISO/IEC 8211 records plus a catalogue of hundreds of object classes plus update
cells that must be applied in sequence. GDAL does all of that in one call; the
ESP32 then reads flat records and draws lines.

TWO THINGS THIS SCRIPT GETS RIGHT THAT ARE EASY TO GET WRONG
------------------------------------------------------------
1. UPDATES. A NOAA cell ships as US5MA13M.000 with corrections in .001, .002 …
   Those are not optional extras: they carry moved buoys and re-surveyed depths.
   GDAL applies them only when told to, so UPDATES=APPLY is set below and the
   update files must be sitting in the same directory as the base cell.

2. SCAMIN. Nearly every S-57 object carries a minimum display scale. Drop it and
   a harbour cell paints every sounding in the port when you are zoomed out to a
   passage view — illegibly slow. It is carried through to the device, which
   filters on it every redraw.

What this deliberately does NOT do: S-52 symbology (real chart symbols, light
sectors, colour tables) or text labels. The display draws simplified geometry.
It is a situational-awareness plot, not an ECDIS.
"""

import argparse
import glob
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import n2c  # noqa: E402

try:
    from osgeo import ogr, gdal
except ImportError:
    sys.exit("GDAL Python bindings not found.\n"
             "  macOS:  brew install gdal\n"
             "  Debian: sudo apt install gdal-bin python3-gdal\n"
             "Then re-run. (ogr2ogr on PATH alone is not enough; this needs the "
             "python bindings.)")

# ── S-57 object class -> our feature type ───────────────────────────────────
# The value is (feature type, attribute field or None). Anything not listed is
# skipped: the display draws a navigational sketch, not the full catalogue.
LAYER_MAP = {
    "DEPARE": (n2c.CF_DEPTH_AREA,    "DRVAL1"),   # shallow edge of the band
    "DRGARE": (n2c.CF_DEPTH_AREA,    "DRVAL1"),   # dredged area
    "DEPCNT": (n2c.CF_DEPTH_CONTOUR, "VALDCO"),
    "LNDARE": (n2c.CF_LAND_AREA,     None),
    "COALNE": (n2c.CF_COASTLINE,     None),
    "SLCONS": (n2c.CF_COASTLINE,     None),       # shoreline construction (quays, etc)
    "SOUNDG": (n2c.CF_SOUNDING,      None),       # depth comes from the geometry Z
    "BOYLAT": (n2c.CF_BUOY,          "BOYSHP"),
    "BOYCAR": (n2c.CF_BUOY,          "BOYSHP"),
    "BOYSAW": (n2c.CF_BUOY,          "BOYSHP"),
    "BOYSPP": (n2c.CF_BUOY,          "BOYSHP"),
    "BOYISD": (n2c.CF_BUOY,          "BOYSHP"),
    "BCNLAT": (n2c.CF_BEACON,        "BCNSHP"),
    "BCNCAR": (n2c.CF_BEACON,        "BCNSHP"),
    "BCNSAW": (n2c.CF_BEACON,        "BCNSHP"),
    "BCNSPP": (n2c.CF_BEACON,        "BCNSHP"),
    "BCNISD": (n2c.CF_BEACON,        "BCNSHP"),
    "LIGHTS": (n2c.CF_LIGHT,         "COLOUR"),
    "OBSTRN": (n2c.CF_OBSTRUCTION,   "VALSOU"),
    "WRECKS": (n2c.CF_OBSTRUCTION,   "VALSOU"),
    "UWTROC": (n2c.CF_OBSTRUCTION,   "VALSOU"),
}


def metres_to_dm(v):
    """Depths are carried as int16 decimetres: 0.1 m resolution over +-3276 m,
    which covers every sounding on a coastal chart. None/absent becomes -1,
    which the renderer treats as 'unknown depth'."""
    if v is None:
        return -1
    try:
        dm = int(round(float(v) * 10.0))
    except (TypeError, ValueError):
        return -1
    return max(-32768, min(32767, dm))


def field_value(feat, name):
    if name is None:
        return None
    idx = feat.GetFieldIndex(name)
    if idx < 0 or not feat.IsFieldSet(idx):
        return None
    return feat.GetField(idx)


DEPTH_FIELDS = ("DRVAL1", "VALDCO", "VALSOU")


def attr_of(feat, attr_field):
    """Depth-valued attributes become decimetres; category attributes become a
    small integer code. S-57 list-valued fields (COLOUR can be "1,3") are taken
    as their first entry, since the renderer only colours by one."""
    if attr_field is None:
        return 0
    v = field_value(feat, attr_field)
    if attr_field in DEPTH_FIELDS:
        return metres_to_dm(v)
    if v is None:
        return 0
    if isinstance(v, (list, tuple)):
        v = v[0] if v else 0
    if isinstance(v, str):
        v = v.split(",")[0].strip() or 0
    try:
        return max(-32768, min(32767, int(v)))
    except (TypeError, ValueError):
        return 0


def scamin_of(feat):
    v = field_value(feat, "SCAMIN")
    try:
        return max(0, int(v)) if v is not None else 0
    except (TypeError, ValueError):
        return 0


def rings_of(geom):
    """Flatten a geometry into (points, closed) pairs. Points are (lat, lon):
    OGR gives X=lon, Y=lat, and swapping those is the classic way to end up
    plotting Rhode Island in the Indian Ocean."""
    out = []
    if geom is None:
        return out
    gtype = geom.GetGeometryType()
    flat = ogr.GT_Flatten(gtype)

    if flat == ogr.wkbPoint:
        out.append(([(geom.GetY(0), geom.GetX(0))], False))
    elif flat in (ogr.wkbLineString, ogr.wkbLinearRing):
        pts = [(geom.GetY(i), geom.GetX(i)) for i in range(geom.GetPointCount())]
        if pts:
            out.append((pts, False))
    elif flat == ogr.wkbPolygon:
        for i in range(geom.GetGeometryCount()):
            ring = geom.GetGeometryRef(i)
            pts = [(ring.GetY(k), ring.GetX(k)) for k in range(ring.GetPointCount())]
            if len(pts) > 2:
                # The device closes the ring itself, so drop a duplicated last
                # point rather than storing it twice.
                if pts[0] == pts[-1]:
                    pts = pts[:-1]
                out.append((pts, True))
    elif flat in (ogr.wkbMultiPoint, ogr.wkbMultiLineString,
                  ogr.wkbMultiPolygon, ogr.wkbGeometryCollection):
        for i in range(geom.GetGeometryCount()):
            out.extend(rings_of(geom.GetGeometryRef(i)))
    return out


def simplify(pts, tol_deg):
    """Drop vertices closer together than tol_deg. Crude compared with
    Douglas-Peucker, but it is O(n), it never moves a point (so a coastline
    cannot drift seaward), and at these tolerances the visual difference on a
    5-inch panel is nil. First and last are always kept."""
    if tol_deg <= 0 or len(pts) < 3:
        return pts
    out = [pts[0]]
    for p in pts[1:-1]:
        dlat = p[0] - out[-1][0]
        dlon = p[1] - out[-1][1]
        if (dlat * dlat + dlon * dlon) >= tol_deg * tol_deg:
            out.append(p)
    out.append(pts[-1])
    return out


def convert(src, args):
    gdal.SetConfigOption("OGR_S57_OPTIONS",
                         "RETURN_PRIMITIVES=OFF,RETURN_LINKAGES=OFF,"
                         "LNAM_REFS=ON,UPDATES=APPLY,SPLIT_MULTIPOINT=ON,"
                         "ADD_SOUNDG_DEPTH=ON")
    ds = ogr.Open(src)
    if ds is None:
        sys.exit(f"cannot open {src} — is it an S-57 .000 cell, and is the GDAL "
                 f"S57 driver present? (ogrinfo --formats | grep S57)")

    features = []
    skipped_scamin = 0
    per_layer = {}

    for li in range(ds.GetLayerCount()):
        layer = ds.GetLayerByIndex(li)
        name = layer.GetName()
        if name not in LAYER_MAP:
            continue
        ftype, attr_field = LAYER_MAP[name]
        if ftype == n2c.CF_SOUNDING and args.no_soundings:
            continue

        count = 0
        sounding_idx = 0
        layer.ResetReading()
        for feat in layer:
            geom = feat.GetGeometryRef()
            scale_min = 0 if args.ignore_scamin else scamin_of(feat)

            # A hard floor lets you strip clutter the chart producer was happy
            # to show but a 5-inch screen is not.
            if args.min_scamin and scale_min and scale_min < args.min_scamin:
                skipped_scamin += 1
                continue

            if ftype == n2c.CF_SOUNDING:
                for pts, _closed in rings_of(geom):
                    sounding_idx += 1
                    if args.sounding_step > 1 and (sounding_idx % args.sounding_step):
                        continue
                    depth = field_value(feat, "DEPTH")
                    if depth is None and geom is not None:
                        try:
                            depth = geom.GetZ(0)
                        except RuntimeError:
                            depth = None
                    features.append(n2c.Feature(type=ftype, attr=metres_to_dm(depth),
                                                scale_min=scale_min, points=pts[:1]))
                    count += 1
                continue

            attr = attr_of(feat, attr_field)

            for pts, closed in rings_of(geom):
                if len(pts) < 1:
                    continue
                if len(pts) > 2:
                    pts = simplify(pts, args.simplify)
                # Split anything past the 65535-point record limit rather than
                # dropping it: a single long coastline is common in a cell.
                for i in range(0, len(pts), 65000):
                    chunk = pts[i:i + 65000]
                    if len(chunk) < 1:
                        continue
                    features.append(n2c.Feature(type=ftype, attr=attr,
                                                scale_min=scale_min,
                                                closed=closed and len(chunk) == len(pts),
                                                points=chunk))
                    count += 1
        if count:
            per_layer[name] = count

    if not features:
        sys.exit("no usable features found — wrong file, or every layer was empty")

    total_pts = sum(len(f.points) for f in features)

    print(f"{os.path.basename(src)}:")
    for name in sorted(per_layer):
        print(f"    {name:8s} {per_layer[name]:6d} features")
    if skipped_scamin:
        print(f"    (dropped {skipped_scamin} features below --min-scamin)")
    print(f"  total: {len(features)} features, {total_pts} points")

    # Budget check against the device pools. Warn loudly rather than silently
    # producing a cell the ESP32 will refuse at sea.
    over = []
    if len(features) > args.max_features:
        over.append(f"features {len(features)} > {args.max_features}")
    if total_pts > args.max_points:
        over.append(f"points {total_pts} > {args.max_points}")
    if over:
        print("\n  *** TOO BIG FOR THE DEVICE POOLS: " + "; ".join(over))
        print("      The display will refuse this cell. Options:")
        print("        --simplify 0.00002      drop near-duplicate vertices")
        print("        --sounding-step 4       keep every 4th sounding")
        print("        --no-soundings          drop them entirely")
        print("        --min-scamin 20000      drop the finest detail")
        print("      or raise CHART_MAX_FEATURES / CHART_MAX_POINTS in ChartData.h")
        if not args.force:
            sys.exit("\n  refusing to write (use --force to write anyway)")

    written = n2c.write_cell(args.output, features)
    size = os.path.getsize(args.output)
    print(f"  wrote {args.output}: {written} points, {size/1024:.0f} KB")


def cell_bbox(path):
    """(min_lat, min_lon, max_lat, max_lon) from the cell's own coverage."""
    gdal.SetConfigOption("OGR_S57_OPTIONS",
                         "RETURN_PRIMITIVES=OFF,RETURN_LINKAGES=OFF,UPDATES=APPLY")
    try:
        ds = ogr.Open(path)
    except Exception:
        return None
    if ds is None:
        return None
    lyr = ds.GetLayerByName("M_COVR")
    if lyr is None or lyr.GetFeatureCount() == 0:
        return None
    try:
        min_lon, max_lon, min_lat, max_lat = lyr.GetExtent(force=1)
    except Exception:
        return None
    return (min_lat, min_lon, max_lat, max_lon)


def batch(args):
    """Bake every cell within --radius of --near.

    One harbour cell is not enough to go anywhere: cross its edge and the
    display has nothing to show. Baking the neighbours is what makes the
    device's automatic cell switching actually useful."""
    pattern = os.path.join(args.source, "*", "*.000")
    cells = sorted(glob.glob(pattern))
    if args.band:
        cells = [c for c in cells if os.path.basename(c)[2] in args.band]
    if not cells:
        sys.exit(f"no .000 cells under {args.source}")

    lat, lon = args.near
    # A degree of latitude is ~60 nm; longitude shrinks with the cosine.
    dlat = args.radius / 60.0
    dlon = args.radius / (60.0 * max(0.1, math.cos(math.radians(lat))))
    lo_lat, hi_lat = lat - dlat, lat + dlat
    lo_lon, hi_lon = lon - dlon, lon + dlon

    print(f"scanning {len(cells)} cells within {args.radius} nm of {lat}, {lon} ...")
    todo = []
    for n, path in enumerate(cells, 1):
        if n % 100 == 0:
            print(f"  ...{n}/{len(cells)}", flush=True)
        bb = cell_bbox(path)
        if not bb:
            continue
        min_lat, min_lon, max_lat, max_lon = bb
        # Rectangle intersection, not centre distance: a long thin coastal cell
        # can be relevant while its centre is far away.
        if (min_lat <= hi_lat and max_lat >= lo_lat and
                min_lon <= hi_lon and max_lon >= lo_lon):
            todo.append(path)

    if not todo:
        sys.exit("no cells in range")

    print(f"\n{len(todo)} cell(s) in range; baking to {args.output}\n")
    os.makedirs(args.output, exist_ok=True)
    ok = skipped = 0
    for path in todo:
        name = os.path.splitext(os.path.basename(path))[0]
        sub = argparse.Namespace(**vars(args))
        sub.output = os.path.join(args.output, name + ".n2c")
        try:
            convert(path, sub)
            ok += 1
        except SystemExit as e:
            # convert() exits on an over-budget cell. In batch that must skip
            # the cell, not abandon the whole run.
            print(f"  SKIPPED {name}: {e}\n")
            skipped += 1
    print(f"done: {ok} baked, {skipped} skipped")


def main():
    ap = argparse.ArgumentParser(
        description="Bake a NOAA ENC (S-57) cell into the display's .n2c format.",
        epilog="Update cells (.001, .002 ...) must sit alongside the base .000 "
               "file; they are applied automatically.")
    ap.add_argument("source", help="an ENC base cell (.000), or ENC_ROOT with --batch")
    ap.add_argument("--batch", action="store_true",
                    help="treat source as ENC_ROOT and bake everything near --near")
    ap.add_argument("--near", nargs=2, type=float, metavar=("LAT", "LON"),
                    help="centre for --batch; longitude negative for west")
    ap.add_argument("--radius", type=float, default=15.0,
                    help="--batch radius in nautical miles (default 15)")
    ap.add_argument("--band", help="--batch: only these scale bands, e.g. 45")
    ap.add_argument("-o", "--output", help="output .n2c path (default: alongside source)")
    ap.add_argument("--simplify", type=float, default=0.0,
                    help="drop vertices closer than this many degrees "
                         "(0.00001 ~ 1 m; default 0 = keep all)")
    ap.add_argument("--sounding-step", type=int, default=1,
                    help="keep every Nth sounding (default 1 = all)")
    ap.add_argument("--no-soundings", action="store_true", help="drop soundings entirely")
    ap.add_argument("--min-scamin", type=int, default=0,
                    help="drop features whose SCAMIN is below this denominator")
    ap.add_argument("--ignore-scamin", action="store_true",
                    help="store 0 for every SCAMIN, so nothing is scale-filtered")
    ap.add_argument("--max-features", type=int, default=20000,
                    help="device CHART_MAX_FEATURES (default 20000)")
    ap.add_argument("--max-points", type=int, default=400000,
                    help="device CHART_MAX_POINTS (default 400000)")
    ap.add_argument("--force", action="store_true", help="write even if over budget")
    args = ap.parse_args()

    if args.batch:
        if not args.near:   sys.exit("--batch needs --near LAT LON")
        if not args.output: sys.exit("--batch needs -o OUTPUT_DIR")
        batch(args)
        return

    if not args.output:
        args.output = os.path.splitext(args.source)[0] + ".n2c"
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    convert(args.source, args)


if __name__ == "__main__":
    main()
