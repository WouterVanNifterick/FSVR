# Draws the browser's flat art for FSVR's skin at every scale, then pngpack.py packs it:
#   python blender/scripts/browse_art.py plugin/skin
#   buttons/step_prev, buttons/step_next  32x32, tiles: at rest, pressed, disabled (dark_up's look, wider)
#   library/star_cell   the star column: 0 off, 1 on
#   library/mark_dots   the mark column and the views list: 0 none, 1..7 the colours, 8 junk, 9 starred
#   library/filter_lamps the Filters column's lamps: 0 none, 1 2 a choice off and on, 3 4 a switch, 5 6 a section folded and open
#   library/bank_kinds   the Banks column's icons: 0 built in (a ROM chip), 1 a folder of patch files, 2 a .syx file,
#                        3 a .synpack pack (a box); 4 to 7 the same, read only (a lock over it)
#   library/none        1x1 transparent, the list's hidden id column
import sys
from PIL import Image, ImageDraw

SKIN = sys.argv[1]
SCALES = {1: "images", 0.5: "scales/0.5", 0.75: "scales/0.75", 1.5: "scales/1.5", 2: "scales/2"}


def lround(x):   # the runtime's rounding of a sprite's size (std::lround), not Python's round half to even
    import math
    return int(math.floor(x + 0.5))
# The colour marks 1 to 7 as synp's spec/browse.md names them (red, orange, yellow, green, cyan, blue, purple), in the
# values the FS1x editor's browser draws them with, so a mark looks the same in both.
MARKS = ["#e5484d", "#f76b15", "#ffc53d", "#46a758", "#00a2c7", "#3e63dd", "#8e4ec6"]


def rgba(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4)) + ((int(h[6:8], 16),) if len(h) == 8 else (255,))


def plate(d, s, w, h):
    r = round(4 * s)
    d.rounded_rectangle([0, 0, w - 1, h - 1], r, fill=rgba("#252b31"), outline=rgba("#3d464d"), width=max(1, round(s)))


def step_button(s, left):
    n = lround(32 * s)
    big = 4
    tiles = []
    for colour in ("#e9eef0", "#73c992", "#5d676c"):
        im = Image.new("RGBA", (n * big, n * big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        plate(d, s * big, n * big, n * big)
        c, a = n * big / 2, n * big * 0.2
        pts = [(c + a * 0.8, c - a), (c + a * 0.8, c + a), (c - a * 0.9, c)] if left else [(c - a * 0.8, c - a), (c - a * 0.8, c + a), (c + a * 0.9, c)]
        d.polygon(pts, fill=rgba(colour))
        tiles.append(im.resize((n, n), Image.LANCZOS))
    out = Image.new("RGBA", (n, n * 3), (0, 0, 0, 0))
    for i, t in enumerate(tiles):
        out.paste(t, (0, i * n))
    return out


def star(d, cx, cy, r, colour):
    import math
    pts = []
    for k in range(10):
        rr = r if k % 2 == 0 else r * 0.45
        a = -math.pi / 2 + k * math.pi / 5
        pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
    d.polygon(pts, fill=rgba(colour))


def star_cell(s):
    w, h = lround(16 * s), lround(18 * s)
    big = 4
    out = Image.new("RGBA", (w, h * 2), (0, 0, 0, 0))
    for i, colour in enumerate(("#2e3b3e", "#f2c94c")):
        im = Image.new("RGBA", (w * big, h * big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        if i == 0:   # off: a dark star with a light edge
            star(d, w * big / 2, h * big / 2 + big, w * big * 0.46, "#5f6a6c")
        star(d, w * big / 2, h * big / 2 + big, w * big * 0.40, colour)
        out.paste(im.resize((w, h), Image.LANCZOS), (0, i * h))
    return out


def mark_dots(s):
    n = lround(14 * s)
    big = 4
    out = Image.new("RGBA", (n, n * 10), (0, 0, 0, 0))
    for i in range(10):
        im = Image.new("RGBA", (n * big, n * big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        c, r = n * big / 2, n * big * 0.33
        if 1 <= i <= 7:
            d.ellipse([c - r, c - r, c + r, c + r], fill=rgba(MARKS[i - 1]), outline=rgba("#1c2225"), width=max(1, round(s * big * 0.6)))
        elif i == 8:   # junk: a cross, grey
            w = max(2, round(s * big * 1.6))
            d.line([c - r, c - r, c + r, c + r], fill=rgba("#9aa4a8"), width=w)
            d.line([c - r, c + r, c + r, c - r], fill=rgba("#9aa4a8"), width=w)
        elif i == 9:
            star(d, c, c + big * s * 0.3, r * 1.35, "#f2c94c")
        out.paste(im.resize((n, n), Image.LANCZOS), (0, i * n))
    return out


def filter_lamps(s):   # 0 none; 1 2 a choice off, on; 3 4 a switch off, on; 5 a section folded, 6 open
    n = lround(14 * s)
    big = 4
    out = Image.new("RGBA", (n, n * 7), (0, 0, 0, 0))
    edge, lit, mark = rgba("#8a9698"), rgba("#82ca9c"), rgba("#1c2225")
    for i in range(7):
        im = Image.new("RGBA", (n * big, n * big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        c, r, w = n * big / 2, n * big * 0.34, max(2, round(s * big * 1.2))
        if i in (1, 2):
            d.ellipse([c - r, c - r, c + r, c + r], outline=edge if i == 1 else lit, width=w)
            if i == 2:
                d.ellipse([c - r * 0.5, c - r * 0.5, c + r * 0.5, c + r * 0.5], fill=lit)
        elif i in (3, 4):
            if i == 3:
                d.rounded_rectangle([c - r, c - r, c + r, c + r], r * 0.3, outline=edge, width=w)
            else:
                d.rounded_rectangle([c - r, c - r, c + r, c + r], r * 0.3, fill=lit)
                d.line([c - r * 0.55, c, c - r * 0.1, c + r * 0.45, c + r * 0.6, c - r * 0.45], fill=mark, width=w, joint="curve")
        elif i == 5:
            d.polygon([(c - r * 0.45, c - r * 0.8), (c - r * 0.45, c + r * 0.8), (c + r * 0.65, c)], fill=rgba("#c9d3d5"))
        elif i == 6:
            d.polygon([(c - r * 0.8, c - r * 0.45), (c + r * 0.8, c - r * 0.45), (c, c + r * 0.65)], fill=rgba("#c9d3d5"))
        out.paste(im.resize((n, n), Image.LANCZOS), (0, i * n))
    return out


def bank_kinds(s):   # 16x16 tiles, drawn 4 times larger and brought down
    n = lround(16 * s)
    big = 4
    k = n * big / 16   # a 1x pixel at the big size
    out = Image.new("RGBA", (n, n * 8), (0, 0, 0, 0))
    light, dark, gold = rgba("#e8f3ef"), rgba("#2c3536"), rgba("#e5b84d")
    w = max(2, round(k))
    for i in range(8):
        im = Image.new("RGBA", (n * big, n * big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        P = lambda x, y: (x * k, y * k)
        def box(x0, y0, x1, y1, r=0.0, fill=light):
            d.rounded_rectangle([*P(x0, y0), *P(x1, y1)], r * k, fill=fill, outline=dark, width=w)
        kind = i % 4
        if kind == 0:   # a ROM chip: three pins a side, the mark of pin 1
            for y in (4.5, 7.5, 10.5):
                box(1, y, 4, y + 2)
                box(12, y, 15, y + 2)
            box(3.5, 2.5, 12.5, 13.5, 1)
            d.ellipse([*P(5, 4), *P(7, 6)], fill=dark)
        elif kind == 1:   # a folder
            box(1.5, 3, 7, 6, 0.8)
            box(1.5, 4.5, 14.5, 13.5, 0.8)
        elif kind == 2:   # a page, its corner turned, two lines
            d.polygon([P(3.5, 1.5), P(10, 1.5), P(12.5, 4), P(12.5, 14.5), P(3.5, 14.5)], fill=light, outline=dark, width=w)
            d.line([P(10, 1.5), P(10, 4), P(12.5, 4)], fill=dark, width=w)
            for y in (8.5, 11):
                d.line([P(5.5, y), P(10.5, y)], fill=dark, width=w)
        else:   # a box, its lid and its tape
            box(2, 6, 14, 14.5, 0.6)
            box(1, 3.5, 15, 6.5, 0.6)
            d.line([P(8, 3.5), P(8, 14.5)], fill=dark, width=w)
        if i >= 4:   # a lock in the bottom right corner, edged in the dark so it reads over the icon
            d.arc([*P(9.2, 6.6), *P(14.2, 12.4)], 180, 360, fill=dark, width=round(w * 2.6))
            d.arc([*P(9.2, 6.6), *P(14.2, 12.4)], 180, 360, fill=gold, width=w)
            d.rounded_rectangle([*P(7.8, 9.2), *P(15.6, 15.6)], 1.2 * k, fill=gold, outline=dark, width=round(w * 1.4))
            d.rectangle([*P(11.2, 11.4), *P(12.2, 13.4)], fill=dark)
        out.paste(im.resize((n, n), Image.LANCZOS), (0, i * n))
    return out


for s, folder in SCALES.items():
    base = f"{SKIN}/{folder}"
    bank_kinds(s).save(f"{base}/library/bank_kinds.png")
    step_button(s, True).save(f"{base}/buttons/step_prev.png")
    step_button(s, False).save(f"{base}/buttons/step_next.png")
    star_cell(s).save(f"{base}/library/star_cell.png")
    mark_dots(s).save(f"{base}/library/mark_dots.png")
    filter_lamps(s).save(f"{base}/library/filter_lamps.png")
Image.new("RGBA", (1, 1), (0, 0, 0, 0)).save(f"{SKIN}/images/library/none.png")
import os, subprocess
subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "pngpack.py")] +
               [f"{SKIN}/{folder}/{f}.png" for folder in SCALES.values() for f in ("buttons/step_prev", "buttons/step_next", "library/star_cell", "library/mark_dots", "library/filter_lamps", "library/bank_kinds")] +
               [f"{SKIN}/images/library/none.png"], check=True)
