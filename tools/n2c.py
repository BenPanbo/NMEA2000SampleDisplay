"""
n2c.py — read and write the .n2c baked-chart format (version 2).

Shared by the ENC converter (enc2n2c.py) and the verifier (n2c_verify.py), and
deliberately dependency-free: importing this must not require GDAL, so the
format can be exercised — and the C++ parser tested against real bytes — on a
machine with no geospatial stack installed at all.

The authoritative description of the format is the header comment of
../ChartFormat.h. This module must agree with it byte for byte; test/host_test.cpp
proves that it does by parsing a file written here with the actual device parser.
"""

import struct
from dataclasses import dataclass, field
from typing import List, Tuple

MAGIC = b"N2KC"
VERSION = 2
HDR_BYTES = 32
FEAT_BYTES = 10

# Draw order is the enum order: lower values are painted first (underneath).
CF_DEPTH_AREA = 0
CF_DEPTH_CONTOUR = 1
CF_LAND_AREA = 2
CF_COASTLINE = 3
CF_SOUNDING = 4
CF_BUOY = 5
CF_BEACON = 6
CF_LIGHT = 7
CF_OBSTRUCTION = 8

TYPE_NAMES = {
    CF_DEPTH_AREA: "depth area",
    CF_DEPTH_CONTOUR: "depth contour",
    CF_LAND_AREA: "land area",
    CF_COASTLINE: "coastline",
    CF_SOUNDING: "sounding",
    CF_BUOY: "buoy",
    CF_BEACON: "beacon",
    CF_LIGHT: "light",
    CF_OBSTRUCTION: "obstruction",
}

FLAG_CLOSED = 0x01


def deg_to_i32(deg: float) -> int:
    """Degrees to the on-disk 1e-7 degree fixed point, with range checking."""
    v = int(round(deg * 1e7))
    if not (-2_147_483_648 <= v <= 2_147_483_647):
        raise ValueError(f"coordinate {deg} out of int32 range")
    return v


def i32_to_deg(v: int) -> float:
    return v * 1e-7


@dataclass
class Feature:
    type: int
    attr: int = 0
    scale_min: int = 0            # SCAMIN as a scale denominator; 0 = always draw
    closed: bool = False
    points: List[Tuple[float, float]] = field(default_factory=list)  # (lat, lon) degrees

    @property
    def flags(self) -> int:
        return FLAG_CLOSED if self.closed else 0


def write_cell(path, features: List[Feature], bbox=None):
    """Write a .n2c cell. Features are sorted by type so the device can paint
    back-to-front in one linear pass with no sorting of its own."""
    feats = sorted(features, key=lambda f: f.type)

    if bbox is None:
        lats = [p[0] for f in feats for p in f.points]
        lons = [p[1] for f in feats for p in f.points]
        if not lats:
            raise ValueError("no points to derive a bounding box from")
        bbox = (min(lats), min(lons), max(lats), max(lons))
    min_lat, min_lon, max_lat, max_lon = bbox

    with open(path, "wb") as fh:
        fh.write(MAGIC)
        fh.write(struct.pack("<HH", VERSION, 0))
        fh.write(struct.pack("<iiii",
                             deg_to_i32(min_lat), deg_to_i32(min_lon),
                             deg_to_i32(max_lat), deg_to_i32(max_lon)))
        fh.write(struct.pack("<II", len(feats), 0))

        for f in feats:
            if len(f.points) > 0xFFFF:
                raise ValueError(f"feature has {len(f.points)} points, max 65535")
            if not (-32768 <= f.attr <= 32767):
                raise ValueError(f"attr {f.attr} out of int16 range")
            fh.write(struct.pack("<BBhIH", f.type, f.flags, f.attr,
                                 f.scale_min, len(f.points)))
            for lat, lon in f.points:
                fh.write(struct.pack("<ii", deg_to_i32(lat), deg_to_i32(lon)))

    return sum(len(f.points) for f in feats)


def read_cell(path):
    """Mirror of chartParse() in ../ChartFormat.h. Returns (meta, features)."""
    with open(path, "rb") as fh:
        data = fh.read()

    if len(data) < HDR_BYTES:
        raise ValueError("truncated header")
    if data[:4] != MAGIC:
        raise ValueError("bad magic")
    version, _flags = struct.unpack_from("<HH", data, 4)
    if version != VERSION:
        raise ValueError(f"unsupported version {version}")

    min_lat, min_lon, max_lat, max_lon = struct.unpack_from("<iiii", data, 8)
    feat_count, _reserved = struct.unpack_from("<II", data, 24)

    meta = {
        "min_lat": i32_to_deg(min_lat), "min_lon": i32_to_deg(min_lon),
        "max_lat": i32_to_deg(max_lat), "max_lon": i32_to_deg(max_lon),
        "feature_count": feat_count,
    }

    feats, off = [], HDR_BYTES
    for i in range(feat_count):
        if off + FEAT_BYTES > len(data):
            raise ValueError(f"truncated feature header at {i}")
        ftype, flags, attr, scale_min, npts = struct.unpack_from("<BBhIH", data, off)
        off += FEAT_BYTES
        need = npts * 8
        if off + need > len(data):
            raise ValueError(f"truncated point data in feature {i}")
        pts = []
        for k in range(npts):
            la, lo = struct.unpack_from("<ii", data, off + k * 8)
            pts.append((i32_to_deg(la), i32_to_deg(lo)))
        off += need
        feats.append(Feature(type=ftype, attr=attr, scale_min=scale_min,
                             closed=bool(flags & FLAG_CLOSED), points=pts))

    meta["point_count"] = sum(len(f.points) for f in feats)
    meta["trailing_bytes"] = len(data) - off
    return meta, feats
