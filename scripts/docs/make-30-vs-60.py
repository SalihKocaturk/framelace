#!/usr/bin/env python3
# Draws docs/images/30-vs-60.webp: the same motion at 30 fps and at 60 fps,
# in the Framelace look (ink background, Geist, cobalt accent).
# Usage: python3 scripts/docs/make-30-vs-60.py   (needs Pillow and img2webp)
import math
import os
import subprocess
import tempfile

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT = os.path.join(ROOT, "gui/res/fonts/Geist-Variable.ttf")
MONO = os.path.join(ROOT, "gui/res/fonts/GeistMono-Variable.ttf")
OUT = os.path.join(ROOT, "docs/images/30-vs-60.webp")

W, H, SS = 960, 400, 3           # output size and supersampling
FPS, SECONDS = 60, 2.4           # the animation runs at a true 60 fps
INK, CARD = (7, 8, 13), (17, 20, 28)
HAIR = (36, 40, 50)
TEXT, SECOND, MUTED = (238, 240, 245), (163, 169, 184), (122, 130, 150)
ACCENT = (110, 168, 255)


def font(path, size, weight):
    f = ImageFont.truetype(path, size * SS)
    try:
        f.set_variation_by_axes([weight])
    except Exception:
        pass
    return f


def position(t):
    # one smooth back-and-forth sweep per loop
    return 0.5 - 0.5 * math.cos(2 * math.pi * t / SECONDS)


def lace(d, x, y, filled):
    # the Framelace mark: a real frame is a filled bar, a generated one is outlined
    w, h, r = 6 * SS, 18 * SS, 2 * SS
    box = [x - w // 2, y - h // 2, x + w // 2, y + h // 2]
    if filled:
        d.rounded_rectangle(box, r, fill=ACCENT)
    else:
        d.rounded_rectangle(box, r, outline=ACCENT, width=int(1.5 * SS))


def frame(i, fonts):
    s = lambda v: int(v * SS)
    img = Image.new("RGB", (s(W), s(H)), INK)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([s(24), s(24), s(W - 24), s(H - 24)], s(16), fill=CARD, outline=HAIR, width=s(1))

    t60 = i / FPS
    t30 = (i // 2) * 2 / FPS     # the 30 fps row only gets a new picture every other slot
    left, right = s(80), s(W - 80)
    rows = [
        (s(140), "30 fps", "Stream from the console", t30, TEXT, False),
        (s(290), "60 fps", "With frame generation", t60, ACCENT, True),
    ]
    big, small, mono = fonts
    for y, title, caption, t, dot, fg in rows:
        d.text((left, y - s(62)), title, font=big, fill=dot if fg else TEXT)
        d.text((right, y - s(52)), caption, font=small, fill=SECOND, anchor="ra")
        d.rounded_rectangle([left, y - s(2), right, y + s(2)], s(2), fill=HAIR)
        if fg:
            # the last few slots behind the dot: filled = real frame, outlined = generated
            for k in range(1, 5):
                pk = position((i - k) / FPS)
                lace(d, left + int(pk * (right - left)), y, (i - k) % 2 == 0)
        x = left + int(position(t) * (right - left))
        r = s(14)
        d.ellipse([x - r, y - r, x + r, y + r], fill=dot)

    d.text((left, s(H - 60)), "real frame", font=mono, fill=MUTED)
    lace(d, left + s(100), s(H - 52), True)
    d.text((left + s(124), s(H - 60)), "generated frame", font=mono, fill=MUTED)
    lace(d, left + s(256), s(H - 52), False)
    return img.resize((W, H), Image.LANCZOS)


def main():
    fonts = (font(FONT, 30, 500), font(FONT, 15, 400), font(MONO, 12, 400))
    n = int(FPS * SECONDS)
    with tempfile.TemporaryDirectory() as tmp:
        paths = []
        for i in range(n):
            p = os.path.join(tmp, f"{i:04d}.png")
            frame(i, fonts).save(p)
            paths.append(p)
        # 17, 17, 16 ms repeating averages exactly 16.67 ms (60 fps)
        args = ["img2webp", "-loop", "0", "-lossy", "-q", "82", "-m", "6"]
        for i, p in enumerate(paths):
            args += ["-d", "16" if i % 3 == 2 else "17", p]
        subprocess.run(args + ["-o", OUT], check=True)
    print(OUT)


if __name__ == "__main__":
    main()
