#!/usr/bin/env python3
"""
check_glyphs.py — find characters the built-in font cannot draw.

LVGL's Montserrat fonts carry ASCII plus a very short list of extras. Anything
else renders as a hollow box, and it is invisible in source review because the
escape looks deliberate. This has bitten twice: an em dash in the chart status,
then a middle dot between source address and instance.

Run from the project root:  python3 tools/check_glyphs.py
"""
import re, sys, glob, os

FONT_DIR = os.path.expanduser(
    "~/Documents/Arduino/libraries/lvgl/src/font")


def font_codepoints(size=14):
    src = open(f"{FONT_DIR}/lv_font_montserrat_{size}.c").read()
    cps = set(range(0x20, 0x7F))                       # the ASCII range
    m = re.search(r'unicode_list_1\[\]\s*=\s*\{(.*?)\}', src, re.S)
    if m:
        for v in re.findall(r'0x[0-9a-fA-F]+|\d+', m.group(1)):
            cps.add(176 + int(v, 0))
    return cps


def literals(path):
    """Yield (line_no, string literal) for C string literals, skipping comments."""
    out = []
    for n, line in enumerate(open(path, encoding="utf-8", errors="replace"), 1):
        s = line.lstrip()
        if s.startswith("//") or s.startswith("*") or s.startswith("/*"):
            continue
        for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', line):
            out.append((n, lit))
    return out


def decode(lit):
    """Turn a C literal's \\xNN escapes into the bytes they represent."""
    b = bytearray()
    i = 0
    while i < len(lit):
        if lit[i] == "\\" and i + 1 < len(lit):
            c = lit[i + 1]
            if c == "x":
                j = i + 2
                h = ""
                while j < len(lit) and len(h) < 2 and lit[j] in "0123456789abcdefABCDEF":
                    h += lit[j]; j += 1
                if h:
                    b.append(int(h, 16)); i = j; continue
            i += 2; continue                            # \n, \" etc: not glyphs
        b.extend(lit[i].encode("utf-8")); i += 1
    return bytes(b)


def main():
    cps = font_codepoints()
    bad = []
    for path in sorted(glob.glob("*.h") + glob.glob("*.ino")):
        for n, lit in literals(path):
            raw = decode(lit)
            try:
                text = raw.decode("utf-8")
            except UnicodeDecodeError:
                continue
            for ch in text:
                o = ord(ch)
                if o < 0x20 or o in cps or 0xF000 <= o <= 0xF8FF:
                    continue                            # ok, or an LV_SYMBOL
                bad.append((path, n, ch, o, lit[:60]))

    if not bad:
        print("no unsupported glyphs in any UI string")
        return 0
    print(f"{len(bad)} unsupported glyph(s) — these draw as hollow boxes:\n")
    for path, n, ch, o, lit in bad:
        print(f"  {path}:{n}  U+{o:04X} {ch!r}   in \"{lit}\"")
    return 1


if __name__ == "__main__":
    sys.exit(main())
