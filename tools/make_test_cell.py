#!/usr/bin/env python3
"""
make_test_cell.py — write a synthetic .n2c that the C++ host test parses back.

This is how the chart format is verified without GDAL, without an ENC, and
without a card reader: Python writes the bytes, and test/host_test.cpp reads
them with chartParse() — the exact function that runs on the boat. If the two
ever disagree about endianness, field order, record size or the point-pool
accounting, the test fails on a laptop instead of on the water.

The cell deliberately contains awkward cases:
  - a closed polygon and an open polyline
  - single-point features (soundings, a buoy)
  - negative latitude and longitude, to catch sign errors in the int32 packing
  - a negative attr (an unknown-depth obstruction, stored as -1)
  - a mix of zero and non-zero SCAMIN, to exercise the scale filter
  - features written out of type order, so the writer's sort is tested too

Run from tools/:   ./make_test_cell.py ../test/testcell.n2c
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import n2c


def build():
    f = []

    # Deliberately NOT in draw order — write_cell() must sort these.
    f.append(n2c.Feature(type=n2c.CF_BUOY, attr=2, scale_min=15000,
                         points=[(41.5010000, -71.3020000)]))

    # Sounding with a negative coordinate pair and a depth of 3.7 m -> 37 dm.
    f.append(n2c.Feature(type=n2c.CF_SOUNDING, attr=37, scale_min=12000,
                         points=[(-33.8600000, -151.2100000)]))

    # Obstruction of unknown depth: attr -1 exercises the signed int16 path.
    f.append(n2c.Feature(type=n2c.CF_OBSTRUCTION, attr=-1, scale_min=0,
                         points=[(41.5030000, -71.3040000)]))

    # A closed depth-area ring, always visible (scale_min 0).
    f.append(n2c.Feature(type=n2c.CF_DEPTH_AREA, attr=20, scale_min=0, closed=True,
                         points=[(41.5000000, -71.3000000),
                                 (41.5000000, -71.2900000),
                                 (41.5100000, -71.2900000),
                                 (41.5100000, -71.3000000)]))

    # An open coastline with a coarse SCAMIN, so it survives when zoomed out.
    f.append(n2c.Feature(type=n2c.CF_COASTLINE, attr=0, scale_min=90000,
                         points=[(41.4950000, -71.3100000),
                                 (41.4960000, -71.3050000),
                                 (41.4975000, -71.3010000),
                                 (41.4990000, -71.2980000)]))

    # A long-ish contour, to make the point pool accounting non-trivial.
    pts = [(41.4900000 + i * 0.00005, -71.3200000 + i * 0.00007) for i in range(250)]
    f.append(n2c.Feature(type=n2c.CF_DEPTH_CONTOUR, attr=100, scale_min=45000,
                         points=pts))
    return f


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "testcell.n2c"
    feats = build()
    total = n2c.write_cell(out, feats)

    # Read it straight back with the Python reader as a first sanity gate; the
    # real check is the C++ parser in host_test.cpp.
    meta, back = n2c.read_cell(out)
    assert meta["feature_count"] == len(feats), "feature count mismatch"
    assert meta["point_count"] == total, "point count mismatch"
    assert meta["trailing_bytes"] == 0, "unexpected trailing bytes"
    types = [x.type for x in back]
    assert types == sorted(types), "features are not sorted by type"

    print(f"wrote {out}: {meta['feature_count']} features, {meta['point_count']} points, "
          f"{os.path.getsize(out)} bytes")
    print(f"  bbox {meta['min_lat']:.6f},{meta['min_lon']:.6f} .. "
          f"{meta['max_lat']:.6f},{meta['max_lon']:.6f}")


if __name__ == "__main__":
    main()
