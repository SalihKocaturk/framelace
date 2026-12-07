#!/usr/bin/env python3
# Draws docs/images/30-vs-60.webp in the Framelace app style: two cards like the
# status cards on the home screen, each with a small "screen" where the same
# object moves, at 30 fps (left) and with frame generation at 60 fps (right).
# Under each screen a lace strip shows the frames: filled = real, outlined = generated.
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

W, H, SS = 960, 440, 3
FPS, SECONDS = 60, 2.4               # the file itself plays at a true 60 fps
INK, CARD = (7, 8, 13), (17, 20, 28)
HAIR = (34, 38, 48)
TEXT, SECOND, MUTED = (238, 240, 245), (163, 169, 184), (122, 130, 150)
ACCENT = (110, 168, 255)


def s(v):
    return int(round(v * SS))


def font(path, size, weight):
    f = ImageFont.truetype(path, s(size))
    try:
        f.set_variation_by_axes([weight])
    except Exception:
        pass
    return f


def position(t):
    return 0.5 - 0.5 * math.cos(2 * math.pi * t / SECONDS)


def bar(d, x, y, filled, color, h=22):
    w = 6
    box = [s(x - w / 2), s(y - h / 2), s(x + w / 2), s(y + h / 2)]
    if filled:
        d.rounded_rectangle(box, s(2), fill=color)
    else:
        d.rounded_rectangle(box, s(2), outline=color, width=s(1.5))


def card(d, i, x0, fg, fonts):
    big, label, mono = fonts
    cw, y0, ch = 420, 32, 376
    d.rounded_rectangle([s(x0), s(y0), s(x0 + cw), s(y0 + ch)], s(14), fill=CARD, outline=HAIR, width=s(1))

    # the "screen": the stream picture
    sx0, sy0, sx1, sy1 = x0 + 18, y0 + 18, x0 + cw - 18, y0 + 196
    d.rounded_rectangle([s(sx0), s(sy0), s(sx1), s(sy1)], s(10), fill=INK, outline=HAIR, width=s(1))
    for gx in range(1, 8):                       # a faint grid so the motion reads
        x = sx0 + gx * (sx1 - sx0) / 8
        d.line([s(x), s(sy0 + 1), s(x), s(sy1 - 1)], fill=(16, 18, 26), width=s(1))
    t = i / FPS if fg else (i // 2) * 2 / FPS    # 30 fps: a new picture every other slot
    r = 16
    x = sx0 + 24 + r + position(t) * (sx1 - sx0 - 48 - 2 * r)
    y = (sy0 + sy1) / 2
    d.ellipse([s(x - r), s(y - r), s(x + r), s(y + r)], fill=ACCENT if fg else TEXT)

    # lace strip (static): what reaches the screen in each display slot
    ly = sy1 + 34
    n = 24
    for k in range(n):
        slot = k
        bx = sx0 + 8 + k * (sx1 - sx0 - 16) / (n - 1)
        if fg:
            bar(d, bx, ly, slot % 2 == 0, ACCENT)
        elif slot % 2 == 0:
            bar(d, bx, ly, True, TEXT)
        else:
            d.ellipse([s(bx - 1.5), s(ly - 1.5), s(bx + 1.5), s(ly + 1.5)], fill=HAIR)  # no new frame

    # the status block, as on the home screen cards
    tx, ty = x0 + 20, ly + 30
    d.text((s(tx), s(ty)), "Frame generation" if fg else "Stream", font=label, fill=SECOND)
    d.text((s(tx), s(ty + 22)), "60 fps" if fg else "30 fps", font=big, fill=ACCENT if fg else TEXT)
    d.text((s(tx), s(ty + 60)), "30 → 60 fps" if fg else "from the console", font=mono, fill=MUTED)


def frame(i, fonts):
    img = Image.new("RGB", (s(W), s(H)), INK)
    d = ImageDraw.Draw(img)
    card(d, i, 40, False, fonts)
    card(d, i, 500, True, fonts)
    return img.resize((W, H), Image.LANCZOS)


def main():
    fonts = (font(FONT, 28, 500), font(FONT, 14, 400), font(MONO, 12, 400))
    n = int(FPS * SECONDS)
    with tempfile.TemporaryDirectory() as tmp:
        args = ["img2webp", "-loop", "0", "-lossy", "-q", "82", "-m", "6"]
        for i in range(n):
            p = os.path.join(tmp, f"{i:04d}.png")
            frame(i, fonts).save(p)
            # 17, 17, 16 ms repeating averages exactly 16.67 ms (60 fps)
            args += ["-d", "16" if i % 3 == 2 else "17", p]
        subprocess.run(args + ["-o", OUT], check=True, capture_output=True)
    print(OUT)


if __name__ == "__main__":
    main()
