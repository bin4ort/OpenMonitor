#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
"""
OpenMonitor app-icon generator.

Adapts the OCS Studio logo language (open-cast-software-studio,
assets/generate_logo.py) for the OpenMonitor launcher icon: same 512x512
canvas, same dark-navy squircle tile, same slate ring frame (#7c8ba3) and
drop shadow - but the smooth "chirp" waveform is replaced by a jagged
system-load trace:

  trace  - straight segments (pointy) with slightly rounded crests: every
           peak vertex is filleted with a small quadratic corner, troughs
           stay sharper, like a real CPU/load history graph.
  color  - the trace is colored by load level along its length:
           green (idle) -> yellow -> orange -> red (saturation). Each
           piece's color is interpolated from its height above the
           baseline, so the line itself reads as "system load".
  ring   - the OCS framed-mark ring, slightly thicker per spec
           (12 -> 18 px on the 512 canvas).

Emits (single source of truth; regenerate with
`python3 assets/app-icon/generate_app_icon.py`):

  assets/app-icon/app-icon.svg           master tile mark (512, squircle bg)
  assets/app-icon/app-icon-mark.svg      transparent-background mark (512)
  assets/app-icon/app-icon-round.svg     circular legacy variant (512)
  assets/app-icon/preview-512.png        rendered preview (needs rsvg-convert)
  app/res/drawable/ic_launcher_foreground.xml   adaptive foreground (108dp)
  app/res/drawable/ic_launcher_background.xml   adaptive background (108dp)
  app/res/drawable/ic_launcher_monochrome.xml   themed-icon silhouette (13+)
  app/res/mipmap-anydpi-v26/ic_launcher.xml
  app/res/mipmap-anydpi-v26/ic_launcher_round.xml
  app/res/mipmap-<density>/ic_launcher.png       legacy fallbacks
  app/res/mipmap-<density>/ic_launcher_round.png (48/72/96/144/192;
                                                  needs rsvg-convert)

The adaptive foreground keeps the whole mark (ring + trace + shadow)
inside the 66dp safe zone of the 108dp canvas, so no launcher mask can
clip it.
"""

import math
import os
import shutil
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))

S = 512.0
CX = CY = 256.0

# ---------------------------------------------------------------------------
# ring (OCS framed-mark color scheme, slightly thicker: 12 -> 18)
# ---------------------------------------------------------------------------
RING_R = 224.0
RING_W = 18.0
RING_COLOR = "#7c8ba3"
RING_OPACITY = 0.72  # raised from the framed mark's 0.55: here the ring sits
                     # on the dark tile and needs a bit more presence

# ---------------------------------------------------------------------------
# load trace: keypoints (x, y) on the 512 canvas, y down.
# Narrative left->right: idle ripples, a medium spike, the big load event
# (tallest crest), a bump, a second spike, settling back toward idle.
# ---------------------------------------------------------------------------
TRACE = [
    (72.0, 356.0), (90.0, 340.0), (106.0, 352.0), (122.0, 344.0),
    (138.0, 358.0),
    (158.0, 320.0), (176.0, 264.0), (194.0, 326.0), (210.0, 342.0),
    (230.0, 252.0), (246.0, 152.0), (262.0, 246.0), (278.0, 320.0),
    (292.0, 286.0), (306.0, 332.0),
    (330.0, 234.0), (346.0, 202.0), (362.0, 288.0), (378.0, 328.0),
    (398.0, 312.0), (416.0, 342.0), (440.0, 354.0),
]
TRACE_W = 15.0
PEAK_R = 7.5    # crest fillet: slightly rounded peaks, not razor-sharp
VALLEY_R = 4.5  # troughs stay sharper
BASELINE_Y = 358.0
PEAK_Y = 152.0

# Load palette: cool/low -> hot/high (green -> yellow -> orange -> red).
LOAD_STOPS = [
    (0.00, (0x22, 0xC5, 0x5E)),  # green  - idle
    (0.38, (0xFA, 0xCC, 0x15)),  # yellow - moderate
    (0.72, (0xFB, 0x92, 0x3C)),  # orange - high
    (1.00, (0xEF, 0x44, 0x44)),  # red    - saturation
]
PIECE_PTS = 6  # samples per colored piece (smaller = smoother gradient)

# Tile background (kept from the OCS tile variant).
BG_TOP = "#101426"
BG_BOTTOM = "#1D2440"
TILE_RX = 112.0

SHADOW_DX, SHADOW_DY = 3.0, 4.0
SHADOW_OPACITY_TILE = 0.30
SHADOW_OPACITY_MARK = 0.22

# Adaptive-icon geometry: 108dp canvas, 66dp safe zone.
ADAPTIVE_CANVAS = 108.0
ADAPTIVE_SAFE = 66.0
MARK_EXTENT = 2.0 * (RING_R + RING_W / 2.0)  # 482: ring outer diameter
ADAPTIVE_SCALE = ADAPTIVE_SAFE / MARK_EXTENT

DENSITIES = {  # density directory -> px (legacy fallbacks)
    "mdpi": 48,
    "hdpi": 72,
    "xhdpi": 96,
    "xxhdpi": 144,
    "xxxhdpi": 192,
}


# ---------------------------------------------------------------------------
# trace geometry
# ---------------------------------------------------------------------------

def vertex_radii(pts):
    """Fillet radius per vertex: crests (local minima of y = high load) get
    PEAK_R, troughs VALLEY_R, everything else stays a hard corner."""
    radii = [0.0]
    n = len(pts)
    for i in range(1, n - 1):
        y0, y1, y2 = pts[i - 1][1], pts[i][1], pts[i + 1][1]
        if y1 < y0 and y1 < y2:
            radii.append(PEAK_R)
        elif y1 > y0 and y1 > y2:
            radii.append(VALLEY_R)
        else:
            radii.append(0.0)
    radii.append(0.0)
    return radii


def build_cmds(pts, radii):
    """Path commands: M, then L / (L,Q) per filleted vertex, final L.
    A fillet replaces the sharp corner with a small quadratic through the
    original vertex - the peak stays pointy but stops being razor-sharp."""
    cmds = [("M", pts[0])]
    n = len(pts)
    for i in range(1, n - 1):
        r = radii[i]
        if r <= 0.0:
            cmds.append(("L", pts[i]))
            continue
        A, V, B = pts[i - 1], pts[i], pts[i + 1]

        def toward(P):
            dx, dy = P[0] - V[0], P[1] - V[1]
            length = math.hypot(dx, dy)
            return (dx / length, dy / length), length

        uA, lA = toward(A)
        uB, lB = toward(B)
        r = min(r, 0.45 * lA, 0.45 * lB)  # never eat a whole edge
        P1 = (V[0] + uA[0] * r, V[1] + uA[1] * r)
        P2 = (V[0] + uB[0] * r, V[1] + uB[1] * r)
        cmds.append(("L", P1))
        cmds.append(("Q", V, P2))
    cmds.append(("L", pts[-1]))
    return cmds


def sample_cmds(cmds, step=3.0):
    """Densely sample the filleted path (straight runs + quadratics) so the
    per-piece load coloring has enough resolution."""
    pts = [cmds[0][1]]
    cur = cmds[0][1]
    for c in cmds[1:]:
        if c[0] == "L":
            target = c[1]
            dist = math.hypot(target[0] - cur[0], target[1] - cur[1])
            k = max(1, int(dist / step))
            for j in range(1, k + 1):
                t = j / k
                pts.append((cur[0] + (target[0] - cur[0]) * t,
                            cur[1] + (target[1] - cur[1]) * t))
            cur = target
        else:  # ("Q", control, end)
            ctl, end = c[1], c[2]
            approx = (math.hypot(ctl[0] - cur[0], ctl[1] - cur[1]) +
                      math.hypot(end[0] - ctl[0], end[1] - ctl[1]))
            k = max(2, int(approx / step))
            for j in range(1, k + 1):
                t = j / k
                x = ((1 - t) ** 2 * cur[0] + 2 * (1 - t) * t * ctl[0] +
                     t * t * end[0])
                y = ((1 - t) ** 2 * cur[1] + 2 * (1 - t) * t * ctl[1] +
                     t * t * end[1])
                pts.append((x, y))
            cur = end
    return pts


def split_pieces(samples, n_pts=PIECE_PTS):
    """Cut the sampled path into short overlapping pieces (one sample of
    overlap so round caps blend); each piece gets one load color."""
    out = []
    i, n = 0, len(samples)
    while i < n - 1:
        j = min(i + n_pts, n - 1)
        out.append(samples[i:j + 1])
        i = j
    return out


def load_t(y):
    """Load level 0..1 from height above the baseline."""
    return max(0.0, min(1.0, (BASELINE_Y - y) / (BASELINE_Y - PEAK_Y)))


def load_color(t):
    for k in range(len(LOAD_STOPS) - 1):
        t0, c0 = LOAD_STOPS[k]
        t1, c1 = LOAD_STOPS[k + 1]
        if t <= t1:
            f = (t - t0) / (t1 - t0) if t1 > t0 else 0.0
            return tuple(int(round(c0[i] + (c1[i] - c0[i]) * f))
                         for i in range(3))
    return LOAD_STOPS[-1][1]


def hexcolor(rgb):
    return "#%02X%02X%02X" % rgb


def offset_cmds(cmds, dx, dy):
    out = []
    for c in cmds:
        if c[0] in ("M", "L"):
            out.append((c[0], (c[1][0] + dx, c[1][1] + dy)))
        else:
            out.append(("Q", (c[1][0] + dx, c[1][1] + dy),
                        (c[2][0] + dx, c[2][1] + dy)))
    return out


# ---------------------------------------------------------------------------
# path emission (a coordinate transform + width scale let one geometry serve
# both the 512 SVGs and the 108dp adaptive foreground)
# ---------------------------------------------------------------------------

def make_tf(scale, cx, cy):
    def tf(p):
        return (cx + (p[0] - CX) * scale, cy + (p[1] - CY) * scale)
    return tf


def _identity(p):
    return p


def cmds_to_d(cmds, tf):
    out = []
    for c in cmds:
        if c[0] in ("M", "L"):
            x, y = tf(c[1])
            out.append(f"{c[0]} {x:.2f} {y:.2f}")
        else:
            qx, qy = tf(c[1])
            x, y = tf(c[2])
            out.append(f"Q {qx:.2f} {qy:.2f} {x:.2f} {y:.2f}")
    return " ".join(out)


def poly_d(pts, tf):
    return cmds_to_d([("M", pts[0])] + [("L", p) for p in pts[1:]], tf)


def ring_path_d(tf, scale):
    cx, cy = tf((CX, CY))
    rr = RING_R * scale
    return (f"M {cx - rr:.2f} {cy:.2f} "
            f"A {rr:.2f} {rr:.2f} 0 1 1 {cx + rr:.2f} {cy:.2f} "
            f"A {rr:.2f} {rr:.2f} 0 1 1 {cx - rr:.2f} {cy:.2f} Z")


# ---------------------------------------------------------------------------
# SVG emitters (512 canvas)
# ---------------------------------------------------------------------------

SPDX_SVG = ("<!-- SPDX-License-Identifier: GPL-3.0-only -->\n"
            "<!-- SPDX-FileCopyrightText: 2026 OpenMonitor contributors -->\n")


def svg_header():
    return ('<?xml version="1.0" encoding="UTF-8"?>\n' + SPDX_SVG +
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {S:.0f} '
            f'{S:.0f}" width="{S:.0f}" height="{S:.0f}">\n')


def mark_svg_body(shadow_opacity, bg_block):
    """One mark renderer for tile / transparent-mark / round variants.
    `bg_block` is prepended verbatim (empty for the transparent mark)."""
    radii = vertex_radii(TRACE)
    cmds = build_cmds(TRACE, radii)
    samples = sample_cmds(cmds)

    body = [bg_block]
    # ring
    body.append(f'  <circle cx="{CX:.0f}" cy="{CY:.0f}" r="{RING_R:.0f}" '
                f'fill="none" stroke="{RING_COLOR}"\n'
                f'          stroke-opacity="{RING_OPACITY}" '
                f'stroke-width="{RING_W:.0f}"/>\n')
    # shadow: the same filleted path, offset, translucent
    shadow_d = cmds_to_d(offset_cmds(cmds, SHADOW_DX, SHADOW_DY), _identity)
    body.append(f'  <path d="{shadow_d}" fill="none" stroke="#000000"\n'
                f'        stroke-width="{TRACE_W:.1f}" '
                f'stroke-opacity="{shadow_opacity}"\n'
                '        stroke-linecap="round" stroke-linejoin="round"/>\n')
    # load-colored trace pieces
    for piece in split_pieces(samples):
        t = sum(load_t(p[1]) for p in piece) / len(piece)
        d = poly_d(piece, _identity)
        body.append(f'  <path d="{d}" fill="none" stroke="{hexcolor(load_color(t))}"\n'
                    f'        stroke-width="{TRACE_W:.1f}"\n'
                    '        stroke-linecap="round" stroke-linejoin="round"/>\n')
    return "".join(body)


def write(path, text):
    full = os.path.join(REPO, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w") as f:
        f.write(text)
    print(f"wrote {path}")


# ---------------------------------------------------------------------------
# Android vector-drawable emitter (108dp adaptive layers)
# ---------------------------------------------------------------------------

SPDX_XML = ('<?xml version="1.0" encoding="utf-8"?>\n'
            "<!-- SPDX-License-Identifier: GPL-3.0-only -->\n"
            "<!-- SPDX-FileCopyrightText: 2026 OpenMonitor contributors -->\n")


def vector_header():
    return (SPDX_XML +
            '<vector xmlns:android="http://schemas.android.com/apk/res/android"\n'
            f'    android:width="{ADAPTIVE_CANVAS:.0f}dp"\n'
            f'    android:height="{ADAPTIVE_CANVAS:.0f}dp"\n'
            f'    android:viewportWidth="{ADAPTIVE_CANVAS:.0f}"\n'
            f'    android:viewportHeight="{ADAPTIVE_CANVAS:.0f}">\n')


def foreground_xml():
    """Adaptive foreground: shadow + load trace + ring, whole mark inside
    the 66dp safe zone (scale = 66 / ring outer diameter)."""
    tf = make_tf(ADAPTIVE_SCALE, ADAPTIVE_CANVAS / 2, ADAPTIVE_CANVAS / 2)
    radii = vertex_radii(TRACE)
    cmds = build_cmds(TRACE, radii)
    samples = sample_cmds(cmds)
    w = TRACE_W * ADAPTIVE_SCALE

    out = [vector_header()]
    # shadow (offset baked into coordinates; subtle, part of the mark)
    shadow_d = cmds_to_d(offset_cmds(cmds, SHADOW_DX, SHADOW_DY), tf)
    out.append(f'    <path android:pathData="{shadow_d}"\n'
               '          android:fillColor="#00000000"\n'
               f'          android:strokeColor="#000000"\n'
               f'          android:strokeAlpha="{SHADOW_OPACITY_TILE}"\n'
               f'          android:strokeWidth="{w:.2f}"\n'
               '          android:strokeLineCap="round"\n'
               '          android:strokeLineJoin="round"/>\n')
    # load-colored pieces
    for piece in split_pieces(samples):
        t = sum(load_t(p[1]) for p in piece) / len(piece)
        d = poly_d(piece, tf)
        out.append(f'    <path android:pathData="{d}"\n'
                   '          android:fillColor="#00000000"\n'
                   f'          android:strokeColor="{hexcolor(load_color(t))}"\n'
                   f'          android:strokeWidth="{w:.2f}"\n'
                   '          android:strokeLineCap="round"\n'
                   '          android:strokeLineJoin="round"/>\n')
    # ring on top
    rw = RING_W * ADAPTIVE_SCALE
    out.append(f'    <path android:pathData="{ring_path_d(tf, ADAPTIVE_SCALE)}"\n'
               '          android:fillColor="#00000000"\n'
               f'          android:strokeColor="{RING_COLOR}"\n'
               f'          android:strokeAlpha="{RING_OPACITY}"\n'
               f'          android:strokeWidth="{rw:.2f}"/>\n')
    out.append("</vector>\n")
    return "".join(out)


def background_xml():
    out = [vector_header()]
    out.append('    <path android:pathData="M0,0 L108,0 L108,108 L0,108 Z">\n')
    out.append('      <aapt:attr xmlns:aapt="http://schemas.android.com/aapt"\n'
               '                  name="android:fillColor">\n')
    out.append('        <gradient android:startX="0" android:startY="0"\n'
               '                    android:endX="108" android:endY="108"\n'
               '                    android:type="linear">\n')
    out.append(f'          <item android:offset="0" android:color="#FF{BG_TOP[1:]}"/>\n')
    out.append(f'          <item android:offset="1" android:color="#FF{BG_BOTTOM[1:]}"/>\n')
    out.append("        </gradient>\n")
    out.append("      </aapt:attr>\n")
    out.append("    </path>\n")
    out.append("</vector>\n")
    return "".join(out)


def monochrome_xml():
    """Themed-icon (Android 13+) silhouette: ring + trace in one color, no
    shadow, no per-piece colors - the launcher tints the layer."""
    tf = make_tf(ADAPTIVE_SCALE, ADAPTIVE_CANVAS / 2, ADAPTIVE_CANVAS / 2)
    radii = vertex_radii(TRACE)
    cmds = build_cmds(TRACE, radii)
    out = [vector_header()]
    out.append(f'    <path android:pathData="{cmds_to_d(cmds, tf)}"\n'
               '          android:fillColor="#00000000"\n'
               f'          android:strokeColor="#FFFFFF"\n'
               f'          android:strokeWidth="{TRACE_W * ADAPTIVE_SCALE:.2f}"\n'
               '          android:strokeLineCap="round"\n'
               '          android:strokeLineJoin="round"/>\n')
    out.append(f'    <path android:pathData="{ring_path_d(tf, ADAPTIVE_SCALE)}"\n'
               '          android:fillColor="#00000000"\n'
               f'          android:strokeColor="#FFFFFF"\n'
               f'          android:strokeWidth="{RING_W * ADAPTIVE_SCALE:.2f}"/>\n')
    out.append("</vector>\n")
    return "".join(out)


def adaptive_xml():
    return (SPDX_XML +
            '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android"\n'
            f'    android:width="{ADAPTIVE_CANVAS:.0f}dp"\n'
            f'    android:height="{ADAPTIVE_CANVAS:.0f}dp">\n'
            '    <background android:drawable="@drawable/ic_launcher_background"/>\n'
            '    <foreground android:drawable="@drawable/ic_launcher_foreground"/>\n'
            '    <monochrome android:drawable="@drawable/ic_launcher_monochrome"/>\n'
            "</adaptive-icon>\n")


# ---------------------------------------------------------------------------
# PNG rendering (legacy fallbacks + preview) via rsvg-convert
# ---------------------------------------------------------------------------

def render_png(svg_abs, png_abs, size):
    rsvg = shutil.which("rsvg-convert")
    if not rsvg:
        print(f"  SKIP {os.path.relpath(png_abs, REPO)} (rsvg-convert not found)")
        return False
    os.makedirs(os.path.dirname(png_abs), exist_ok=True)
    subprocess.run([rsvg, "-w", str(size), "-h", str(size),
                    svg_abs, "-o", png_abs], check=True)
    print(f"  rendered {os.path.relpath(png_abs, REPO)} ({size}px)")
    return True


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main():
    tile_svg = svg_header() + mark_svg_body(
        SHADOW_OPACITY_TILE,
        '  <defs>\n'
        '    <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1">\n'
        f'      <stop offset="0" stop-color="{BG_TOP}"/>\n'
        f'      <stop offset="1" stop-color="{BG_BOTTOM}"/>\n'
        "    </linearGradient>\n"
        "  </defs>\n"
        f'  <rect x="16" y="16" width="480" height="480" rx="{TILE_RX:.0f}"\n'
        '        fill="url(#bg)"/>\n'
        '  <rect x="16" y="16" width="480" height="480" rx="112" fill="none"\n'
        '        stroke="#ffffff" stroke-opacity="0.08" stroke-width="3"/>\n') + "</svg>\n"
    write("assets/app-icon/app-icon.svg", tile_svg)

    mark_svg = svg_header() + mark_svg_body(SHADOW_OPACITY_MARK, "") + "</svg>\n"
    write("assets/app-icon/app-icon-mark.svg", mark_svg)

    round_svg = svg_header() + mark_svg_body(
        SHADOW_OPACITY_TILE,
        '  <defs>\n'
        '    <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1">\n'
        f'      <stop offset="0" stop-color="{BG_TOP}"/>\n'
        f'      <stop offset="1" stop-color="{BG_BOTTOM}"/>\n'
        "    </linearGradient>\n"
        "  </defs>\n"
        f'  <circle cx="{CX:.0f}" cy="{CY:.0f}" r="{S / 2:.0f}" fill="url(#bg)"/>\n') + "</svg>\n"
    write("assets/app-icon/app-icon-round.svg", round_svg)

    # Android resources
    write("app/res/drawable/ic_launcher_foreground.xml", foreground_xml())
    write("app/res/drawable/ic_launcher_background.xml", background_xml())
    write("app/res/drawable/ic_launcher_monochrome.xml", monochrome_xml())
    write("app/res/mipmap-anydpi-v26/ic_launcher.xml", adaptive_xml())
    write("app/res/mipmap-anydpi-v26/ic_launcher_round.xml", adaptive_xml())

    # PNGs
    print("rendering PNGs:")
    render_png(os.path.join(HERE, "app-icon.svg"),
               os.path.join(HERE, "preview-512.png"), 512)
    for dens, px in DENSITIES.items():
        render_png(os.path.join(HERE, "app-icon.svg"),
                   os.path.join(REPO, f"app/res/mipmap-{dens}/ic_launcher.png"), px)
        render_png(os.path.join(HERE, "app-icon-round.svg"),
                   os.path.join(REPO, f"app/res/mipmap-{dens}/ic_launcher_round.png"), px)

    print("done")


if __name__ == "__main__":
    main()