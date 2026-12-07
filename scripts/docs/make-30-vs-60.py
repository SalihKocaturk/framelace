#!/usr/bin/env python3
# Draws docs/images/30-vs-60.svg: the same motion at 30 fps and at 60 fps,
# in the Framelace look (ink background, Geist, cobalt accent).
#
# An animated SVG, not a GIF/WebP: the browser animates it in step with the
# display, so the 60 fps row is really smooth and the 30 fps row really steps
# every 33 ms. GIF/WebP frame timers are not tied to the display and judder.
#
# Usage: python3 scripts/docs/make-30-vs-60.py   (needs fontTools for the font subset)
import base64
import io
import math
import os

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT = os.path.join(ROOT, "gui/res/fonts/Geist-Variable.ttf")
OUT = os.path.join(ROOT, "docs/images/30-vs-60.svg")

W, H = 960, 340
SECONDS = 2.4
INK, CARD, HAIR = "#07080d", "#11141c", "#242832"
TEXT, SECOND, ACCENT = "#eef0f5", "#a3a9b8", "#6ea8ff"
LEFT, RIGHT = 80, W - 80


def font_face(weight, text):
    """A subset of Geist at one weight, as a base64 @font-face source."""
    f = instancer.instantiateVariableFont(TTFont(FONT), {"wght": weight})
    opts = subset.Options()
    opts.layout_features = ["kern"]
    sub = subset.Subsetter(opts)
    sub.populate(text=text)
    sub.subset(f)
    buf = io.BytesIO()
    f.save(buf)
    return base64.b64encode(buf.getvalue()).decode()


def position(t):
    return 0.5 - 0.5 * math.cos(2 * math.pi * t / SECONDS)


def x_at(t):
    return LEFT + position(t) * (RIGHT - LEFT)


def row(y, title, caption, color, fps, smooth):
    n = int(fps * SECONDS)
    xs = [x_at(k / fps) for k in range(n)]
    if smooth:
        # 60 samples a second, interpolated by the browser at the display's refresh
        values = ";".join(f"{v:.2f}" for v in xs + [xs[0]])
        times = ";".join(f"{k / n:.5f}" for k in range(n + 1))
        mode = "linear"
    else:
        # a new position only every 1/30 s: what a 30 fps stream shows
        values = ";".join(f"{v:.2f}" for v in xs)
        times = ";".join(f"{k / n:.5f}" for k in range(n))
        mode = "discrete"
    anim = (f'<animate attributeName="cx" dur="{SECONDS}s" repeatCount="indefinite" '
            f'calcMode="{mode}" values="{values}" keyTimes="{times}"/>')
    return f'''
  <text x="{LEFT}" y="{y - 34}" class="title" fill="{color}">{title}</text>
  <text x="{RIGHT}" y="{y - 36}" class="caption" text-anchor="end">{caption}</text>
  <rect x="{LEFT}" y="{y - 2}" width="{RIGHT - LEFT}" height="4" rx="2" fill="{HAIR}"/>
  <circle cx="{xs[0]:.2f}" cy="{y}" r="14" fill="{color}">{anim}</circle>'''


def main():
    medium = font_face(500, "30 fps60 fps")
    regular = font_face(400, "Stream from the consoleWith frame generation")
    svg = f'''<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">
  <title>The same motion at 30 fps and at 60 fps with frame generation</title>
  <style>
    @font-face {{ font-family: "GeistM"; src: url(data:font/ttf;base64,{medium}) format("truetype"); }}
    @font-face {{ font-family: "GeistR"; src: url(data:font/ttf;base64,{regular}) format("truetype"); }}
    .title {{ font-family: "GeistM", -apple-system, "Segoe UI", sans-serif; font-size: 30px; }}
    .caption {{ font-family: "GeistR", -apple-system, "Segoe UI", sans-serif; font-size: 15px; fill: {SECOND}; }}
  </style>
  <rect width="{W}" height="{H}" fill="{INK}"/>
  <rect x="24.5" y="24.5" width="{W - 49}" height="{H - 49}" rx="16" fill="{CARD}" stroke="{HAIR}"/>
  {row(130, "30 fps", "Stream from the console", TEXT, 30, False)}
  {row(250, "60 fps", "With frame generation", ACCENT, 60, True)}
</svg>
'''
    with open(OUT, "w") as f:
        f.write(svg)
    print(OUT, len(svg), "bytes")


if __name__ == "__main__":
    main()
