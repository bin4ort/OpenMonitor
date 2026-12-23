#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
"""Generate the OpenMonitor icon font from the SVG sources in assets/icons/.

Project icon rule (SPEC section 6): NO emoji / Unicode symbols as icons —
every icon is a custom SVG source (committed, single source of truth) rendered
through an embedded icon font.

Pipeline chosen (and why):
    assets/icons/<name>.svg
      -> parse <path> data (M/L/H/V/C/Q/Z, absolute + relative)
      -> map into font units (y-down SVG -> y-up font space, em square)
      -> normalize contour winding (outer clockwise, holes counter-clockwise,
         TrueType non-zero fill)
      -> draw via Cu2QuPen -> TTGlyphPen (cubics -> quadratics)
      -> assemble a minimal TrueType font (fontTools FontBuilder)
      -> embed the TTF bytes in ui/icons/icon_font_data.h

FONT, not a bitmap texture: the UI layer is pure Dear ImGui (no GL), so an
SVG->PNG->texture pipeline would need PNG decoding + GL upload plumbing across
the app/UI boundary. A font glyph tints with the text color (accent/dim states)
and scales with the UI font scale for free. rsvg-convert exists on the build
desktop for QA previews of the SVG sources but is NOT part of this pipeline.

Usage:  python3 scripts/make_icon_font.py      (requires: fonttools)
Outputs:
    ui/icons/icon_font_data.h        generated, committed — the build embeds it
    build/icon-font/icon_font.ttf    inspectable copy, not committed

Icon sources must be geometric/line-based, square viewBox, <path d="...">
subpaths. Holes are supported (subpaths wound opposite the outer contour;
winding is normalized here, so SVG fill-rule is irrelevant).
"""

import re
import sys
from pathlib import Path

try:
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.cu2quPen import Cu2QuPen
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.ttLib import TTFont
except ImportError:
    sys.exit("make_icon_font: fonttools is required (pip install --user fonttools)")

REPO = Path(__file__).resolve().parent.parent
ICONS_DIR = REPO / "assets" / "icons"
OUT_HEADER = REPO / "ui" / "icons" / "icon_font_data.h"
OUT_TTF = REPO / "build" / "icon-font" / "icon_font.ttf"

UNITS_PER_EM = 2048
FIRST_CODEPOINT = 0xE000  # Unicode Private Use Area (start)
LAST_CODEPOINT = 0xF8FF   # PUA end — the glyph range baked into the atlas

# Fixed timestamp so regeneration is byte-reproducible. fontTools stores the
# TTF head.created/modified fields as Mac-epoch seconds (since 1904-01-01);
# 3850070400 == unix 1767225600 (2026-01-01T00:00:00Z) + 2082844800. Writing
# the Mac-epoch value avoids fontTools' "timestamp seems very low" warning.
_FIXED_TIMESTAMP = 3850070400


# --------------------------------------------------------------------------
# SVG path parsing
# --------------------------------------------------------------------------

_NUM = r"[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?"
_CMD = r"[MmLlHhVvCcQqZz]"
_TOKEN = re.compile(rf"({_CMD})|({_NUM})")


def _tokenize(data: str):
    """Yield ('cmd', letter) / ('num', float) tokens from an SVG path."""
    pos = 0
    while pos < len(data):
        m = _TOKEN.match(data, pos)
        if not m:
            if data[pos].isspace() or data[pos] == ",":
                pos += 1
                continue
            raise ValueError(f"unparseable path data at {pos}: {data[pos:pos+24]!r}")
        pos = m.end()
        if m.group(1):
            yield ("cmd", m.group(1))
        else:
            yield ("num", float(m.group(2)))


def parse_contours(data: str):
    """Parse a path `d` string into contours (SVG user units, y-down).

    Each contour is a list of segments: ('move', [pt]) followed by
    ('line'|'quad'|'cubic', [pts...]) segments; every segment ends at an
    on-curve point (its last point). A contour is explicitly closed with a
    final line segment back to the subpath start when the source `Z` demands
    it (TrueType contours are always closed anyway).
    """
    contours = []
    cur = None
    x = y = 0.0
    start_x = start_y = 0.0
    toks = list(_tokenize(data))
    i = 0

    def next_num():
        nonlocal i
        if i >= len(toks) or toks[i][0] != "num":
            raise ValueError("unexpected end of path data")
        v = toks[i][1]
        i += 1
        return v

    def next_cmd():
        nonlocal i
        if i >= len(toks) or toks[i][0] != "cmd":
            raise ValueError("unexpected end of path data")
        c = toks[i][1]
        i += 1
        return c

    def close():
        nonlocal cur, x, y
        if cur is not None and len(cur) > 1:
            last = cur[-1][1][-1]
            if last != (start_x, start_y):
                cur.append(("line", [(start_x, start_y)]))
            contours.append(cur)
        cur = None
        x, y = start_x, start_y

    while i < len(toks):
        c = next_cmd()
        rel = c.islower()
        up = c.upper()
        if up == "M":
            close()
            px, py = next_num(), next_num()
            if rel:
                px += x
                py += y
            x, y = px, py
            start_x, start_y = x, y
            cur = [("move", [(x, y)])]
            # Subsequent bare pairs are implicit linetos.
            while i < len(toks) and toks[i][0] == "num":
                lx, ly = next_num(), next_num()
                if rel:
                    lx += x
                    ly += y
                x, y = lx, ly
                cur.append(("line", [(x, y)]))
        elif up == "L":
            if cur is None:
                raise ValueError("lineto without moveto")
            lx, ly = next_num(), next_num()
            if rel:
                lx += x
                ly += y
            x, y = lx, ly
            cur.append(("line", [(x, y)]))
        elif up == "H":
            if cur is None:
                raise ValueError("horizontal lineto without moveto")
            lx = next_num()
            x = lx + x if rel else lx
            cur.append(("line", [(x, y)]))
        elif up == "V":
            if cur is None:
                raise ValueError("vertical lineto without moveto")
            ly = next_num()
            y = ly + y if rel else ly
            cur.append(("line", [(x, y)]))
        elif up == "C":
            if cur is None:
                raise ValueError("curveto without moveto")
            pts = [next_num() for _ in range(6)]
            for k in range(0, 6, 2):
                if rel:
                    pts[k] += x
                    pts[k + 1] += y
            x, y = pts[4], pts[5]
            cur.append(("cubic", [(pts[0], pts[1]), (pts[2], pts[3]), (x, y)]))
        elif up == "Q":
            if cur is None:
                raise ValueError("quadratic curveto without moveto")
            pts = [next_num() for _ in range(4)]
            for k in range(0, 4, 2):
                if rel:
                    pts[k] += x
                    pts[k + 1] += y
            x, y = pts[2], pts[3]
            cur.append(("quad", [(pts[0], pts[1]), (x, y)]))
        elif up == "Z":
            close()
        else:  # S/T not used by our icon sources
            raise ValueError(f"unsupported path command {c!r}")
    close()
    return [c for c in contours if len(c) > 1]


# --------------------------------------------------------------------------
# Font-space geometry
# --------------------------------------------------------------------------

def to_font_space(contour, scale, vb_h):
    """Map an SVG contour (y-down) into font units (y-up)."""

    def pt(p):
        return (p[0] * scale, (vb_h - p[1]) * scale)

    return [(kind, [pt(p) for p in points]) for kind, points in contour]


def _on_curve_points(contour):
    """On-curve polygon: move point + each segment's end point."""
    pts = [contour[0][1][0]]
    for _kind, points in contour[1:]:
        pts.append(points[-1])
    return pts


def signed_area(contour):
    """Shoelace area of the on-curve polygon (font space: y-up.
    Positive = counter-clockwise, negative = clockwise)."""
    pts = _on_curve_points(contour)
    a = 0.0
    n = len(pts)
    for i in range(n):
        x0, y0 = pts[i]
        x1, y1 = pts[(i + 1) % n]
        a += x0 * y1 - x1 * y0
    return a / 2.0


def reverse_contour(contour):
    """Reverse a contour's direction, keeping a valid pen sequence.

    Segment k (1-based) runs pts[k-1] -> pts[k]; the reversed contour runs
    pts[N] -> ... -> pts[0] with each segment's control points mirrored
    (cubic c1,c2,end -> c2,c1,start; quad c,end -> c,start)."""
    pts = _on_curve_points(contour)
    segs = contour[1:]
    out = [("move", [pts[-1]])]
    for k in range(len(segs), 0, -1):
        kind, points = segs[k - 1]
        start = pts[k - 1]  # original segment start = reversed segment end
        if kind == "line":
            out.append(("line", [start]))
        elif kind == "quad":
            out.append(("quad", [points[0], start]))
        else:  # cubic
            out.append(("cubic", [points[1], points[0], start]))
    return out


def normalize_windings(contours):
    """TrueType non-zero fill: holes must wind opposite the outer contour.

    Convention (TrueType spec): outer = clockwise (negative signed area in
    y-up font space), holes = counter-clockwise (positive). Heuristic for
    identifying the outer contour: largest |area|. Disjoint same-level shapes
    are unaffected by direction under non-zero fill, so the heuristic is safe
    for icon fonts."""
    if not contours:
        return contours
    order = sorted(range(len(contours)), key=lambda k: -abs(signed_area(contours[k])))
    outer = order[0]
    out = []
    for k, c in enumerate(contours):
        area = signed_area(c)
        want_negative = k == outer
        if area != 0 and (area < 0) != want_negative:
            c = reverse_contour(c)
        out.append(c)
    return out


def draw_contour(pen, contour):
    """Draw one font-space contour into a (Cu2Qu)Pen."""
    for kind, points in contour:
        if kind == "move":
            pen.moveTo(points[0])
        elif kind == "line":
            pen.lineTo(points[-1])
        elif kind == "quad":
            pen.qCurveTo(points[0], points[-1])
        else:  # cubic
            pen.curveTo(points[0], points[1], points[-1])
    pen.closePath()


# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------

def _camel(name: str) -> str:
    return "".join(p.capitalize() for p in re.split(r"[^a-zA-Z0-9]+", name) if p)


def _utf8(cp: int) -> str:
    return chr(cp).encode("utf-8").decode("latin-1")  # raw bytes as chars


def main():
    # UI glyph sources only. The app-icon*.svg files are launcher-icon sources
    # (the full 512px tile / round / mark variants emitted by
    # assets/icons/generate_app_icon.py), not monochrome UI glyphs — keep them
    # out of the font atlas.
    svg_files = sorted(f for f in ICONS_DIR.glob("*.svg")
                       if not f.name.startswith("app-icon"))
    if not svg_files:
        sys.exit(f"make_icon_font: no SVG sources in {ICONS_DIR}")

    icon_specs = []  # (glyph_name, font-space contours)
    for svg_path in svg_files:
        text = svg_path.read_text(encoding="utf-8")
        m = re.search(r'viewBox\s*=\s*"([^"]+)"', text)
        if not m:
            sys.exit(f"{svg_path.name}: missing viewBox")
        vb = [float(v) for v in re.split(r"[\s,]+", m.group(1).strip())]
        if len(vb) != 4 or vb[2] != vb[3]:
            sys.exit(f"{svg_path.name}: need a square viewBox, got {vb}")
        scale = UNITS_PER_EM / vb[2]
        d_attrs = re.findall(r'\bd\s*=\s*"([^"]*)"', text, re.DOTALL)
        if not d_attrs:
            sys.exit(f"{svg_path.name}: no <path d=...> found")
        contours = []
        for d in d_attrs:
            contours.extend(parse_contours(d))
        if not contours:
            sys.exit(f"{svg_path.name}: empty path data")
        # Font space FIRST, then winding (the y-flip inverts signs).
        contours = [to_font_space(c, scale, vb[3]) for c in contours]
        contours = normalize_windings(contours)
        name = _camel(svg_path.stem) or f"icon{len(icon_specs)}"
        icon_specs.append((name, contours))

    # --- assemble the font -------------------------------------------------
    fb = FontBuilder(UNITS_PER_EM, isTTF=True)
    glyph_names = [".notdef"] + [s[0] for s in icon_specs]
    fb.setupGlyphOrder(glyph_names)
    fb.setupCharacterMap(
        {FIRST_CODEPOINT + i: s[0] for i, s in enumerate(icon_specs)}
    )

    glyphs = {".notdef": TTGlyphPen(None).glyph()}
    for name, contours in icon_specs:
        tt_pen = TTGlyphPen(None)
        cu_pen = Cu2QuPen(tt_pen, max_err=UNITS_PER_EM / 1000.0,
                          reverse_direction=False)
        for contour in contours:
            draw_contour(cu_pen, contour)
        glyphs[name] = tt_pen.glyph()

    fb.setupGlyf(glyphs)
    metrics = {}
    for name in glyph_names:
        g = glyphs[name]
        lsb = int(getattr(g, "xMin", 0) or 0)
        metrics[name] = (UNITS_PER_EM, lsb)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=UNITS_PER_EM, descent=0, lineGap=0)
    fb.setupNameTable(
        {
            "familyName": "OpenMonitor Icons",
            "styleName": "Regular",
            "uniqueFontIdentifier": "OpenMonitorIcons;Regular;1.000",
            "fullName": "OpenMonitor Icons Regular",
            "version": "Version 1.000",
            "psName": "OpenMonitorIcons-Regular",
            "copyright": "Copyright 2026 OpenMonitor contributors. "
            "SPDX-License-Identifier: GPL-3.0-only",
        }
    )
    fb.setupOS2(
        sTypoAscender=UNITS_PER_EM,
        sTypoDescender=0,
        sTypoLineGap=0,
        usWinAscent=UNITS_PER_EM,
        usWinDescent=0,
        achVendID="OM  ",
    )
    fb.setupPost()
    fb.font["head"].modified = _FIXED_TIMESTAMP
    fb.font["head"].created = _FIXED_TIMESTAMP

    OUT_TTF.parent.mkdir(parents=True, exist_ok=True)
    fb.font.save(OUT_TTF)

    # --- self-check: reload and validate -----------------------------------
    rt = TTFont(OUT_TTF)
    cmap = rt.getBestCmap()
    for i, (name, contours) in enumerate(icon_specs):
        assert cmap.get(FIRST_CODEPOINT + i) == name, f"cmap mismatch for {name}"
        g = rt["glyf"][name]
        assert g.numberOfContours == len(contours), (
            f"{name}: expected {len(contours)} contours, got {g.numberOfContours}")
        # Winding check (non-zero fill): the outer contour (largest |area|)
        # must be clockwise (negative area in y-up font space); every other
        # contour (hole) counter-clockwise (positive). Order-independent.
        pts_all = list(getattr(g, "coordinates", []) or [])
        flags = list(getattr(g, "flags", []) or [])
        ends = list(getattr(g, "endPtsOfContours", []) or [])
        assert len(ends) == len(contours), f"{name}: endPts/contour count mismatch"
        polys = []
        start = 0
        for end in ends:
            poly = []
            for p_i in range(start, end + 1):
                if flags[p_i] & 0x01:  # on-curve
                    poly.append(tuple(pts_all[p_i]))
            polys.append(poly)
            start = end + 1

        def _area(poly):
            a = 0.0
            n = len(poly)
            for k in range(n):
                x0, y0 = poly[k]
                x1, y1 = poly[(k + 1) % n]
                a += x0 * y1 - x1 * y0
            return a / 2.0

        areas = [_area(p) for p in polys]
        outer = max(range(len(areas)), key=lambda k: abs(areas[k]))
        for k, a in enumerate(areas):
            want_negative = k == outer
            assert (a < 0) == want_negative or a == 0, (
                f"{name}: contour {k} winds wrong way (area {a:.1f})")
    ttf_bytes = OUT_TTF.read_bytes()

    # --- emit the C++ header ------------------------------------------------
    lines = []
    lines.append("// SPDX-License-Identifier: GPL-3.0-only")
    lines.append("// SPDX-FileCopyrightText: 2026 OpenMonitor contributors")
    lines.append("//")
    lines.append("// GENERATED FILE — DO NOT EDIT.")
    lines.append("// Regenerate: python3 scripts/make_icon_font.py")
    lines.append("// Source of truth: assets/icons/*.svg (pipeline rationale in")
    lines.append("// that script's docstring).")
    lines.append("#pragma once")
    lines.append("")
    lines.append("namespace om::ui::icons {")
    lines.append("")
    lines.append("// Icon codepoints (Unicode Private Use Area) + UTF-8 encodings")
    lines.append("// for ImDrawList::AddText / ImGui::TextUnformatted.")
    for i, (name, _contours) in enumerate(icon_specs):
        cp = FIRST_CODEPOINT + i
        esc = "".join(f"\\x{b:02X}" for b in _utf8(cp).encode("latin-1"))
        cn = _camel(name)
        lines.append(f"constexpr unsigned int k{cn}Codepoint = 0x{cp:04X};")
        lines.append(f'constexpr char k{cn}Utf8[] = "{esc}";')
    lines.append("")
    lines.append("// Minimal TrueType font carrying the icon glyphs, embedded in the")
    lines.append("// binary (the v1 app is pure native with no asset pipeline).")
    lines.append("inline constexpr unsigned char kIconFontTtf[] = {")
    for i in range(0, len(ttf_bytes), 16):
        chunk = ttf_bytes[i : i + 16]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    lines.append("constexpr int kIconFontTtfSize = sizeof(kIconFontTtf);")
    lines.append("")
    lines.append("// Glyph range baked into the ImGui atlas (inclusive, zero-terminated).")
    lines.append("inline constexpr unsigned short kIconGlyphRanges[] = {")
    lines.append(f"    0x{FIRST_CODEPOINT:04X}, 0x{LAST_CODEPOINT:04X}, 0")
    lines.append("};")
    lines.append("")
    lines.append("} // namespace om::ui::icons")
    lines.append("")

    OUT_HEADER.parent.mkdir(parents=True, exist_ok=True)
    OUT_HEADER.write_text("\n".join(lines), encoding="utf-8")

    print(f"make_icon_font: {len(icon_specs)} icon(s):")
    for i, (name, contours) in enumerate(icon_specs):
        segs = sum(len(c) for c in contours)
        print(f"  U+{FIRST_CODEPOINT + i:04X}  {name:12s} "
              f"{len(contours)} contour(s), {segs} segments")
    print(f"make_icon_font: TTF {len(ttf_bytes)} bytes -> {OUT_TTF.relative_to(REPO)}")
    print(f"make_icon_font: header -> {OUT_HEADER.relative_to(REPO)}")


if __name__ == "__main__":
    main()