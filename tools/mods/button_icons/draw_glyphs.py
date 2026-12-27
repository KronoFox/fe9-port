#!/usr/bin/env python3
"""Draw every glyph styles.tsv names, so the button-icons mod builds from a checkout alone (no
download, no SVG renderer, only Pillow and numpy). Our own drawings, CC0, no artwork by Microsoft,
Sony or Nintendo.

    draw_glyphs.py OUT [--preview PNG]

Writes the layout of prerender_glyphs.py (OUT/<Kenney set>/<name>.png, OUT/own/<name>.png, 512 px):
build_button_icons.py --kenney OUT. build_all.py runs it when it gets no --glyphs.

To change a button: edit its function below (coordinates on a 64 x 64 grid, centre 32,32) and look
at --preview. A role of styles.tsv is drawn by the function of the same name. A shape is a distance
field in grid units (negative inside); body() turns any shape into a moulded, lit button.
"""
import argparse
import os
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from build_button_icons import KENNEY_SET, STYLES, read_tsv  # noqa: E402

SIZE = 512
K = SIZE / 64              # grid unit -> pixel
Y, X = (np.mgrid[0:SIZE, 0:SIZE].astype(np.float32) + 0.5) / K
LIGHT = (-0.32, -0.95)     # from the top, a little left

WHITE = (244, 246, 250)
BLACK = (33, 35, 41)       # the plastic of the face buttons
SHELL = (52, 55, 64)       # shoulders, d-pad, small buttons
LETTER = {"south": "A", "east": "B", "west": "X", "north": "Y"}
XBOX = {"south": (112, 214, 78), "east": (250, 82, 70), "west": (72, 160, 255), "north": (255, 200, 40)}
PS = {"south": (120, 174, 250), "east": (255, 100, 104), "west": (240, 140, 208), "north": (64, 220, 176)}
SHOULDER = {
    "Xbox": {"lb": "LB", "rb": "RB", "lt": "LT", "rt": "RT"},
    "PlayStation": {"lb": "L1", "rb": "R1", "lt": "L2", "rt": "R2"},
    "Switch": {"lb": "L", "rb": "R", "lt": "ZL", "rt": "ZR"},
}
FONTS = ("segoeuib.ttf", "arialbd.ttf", "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
         "DejaVuSans-Bold.ttf", "LiberationSans-Bold.ttf")


# --- shapes ---

def circle(r, x=32, y=32):
    return np.hypot(X - x, Y - y) - r


def box(x0, y0, x1, y1, r=0.0):
    """r: one radius, or (top left, top right, bottom right, bottom left)"""
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    px, py = X - cx, Y - cy
    if isinstance(r, tuple):
        r = np.where(py < 0, np.where(px < 0, r[0], r[1]), np.where(px < 0, r[3], r[2]))
    qx, qy = np.abs(px) - (x1 - x0) / 2 + r, np.abs(py) - (y1 - y0) / 2 + r
    return np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r


def segment(a, b, r):
    (ax, ay), (bx, by) = a, b
    dx, dy = bx - ax, by - ay
    t = np.clip(((X - ax) * dx + (Y - ay) * dy) / (dx * dx + dy * dy), 0, 1)
    return np.hypot(X - ax - t * dx, Y - ay - t * dy) - r


def polygon(pts, r=0.0):
    """r: round corners (the shape grows by r)"""
    d, s = np.full_like(X, 1e9), np.ones_like(X)
    for i, (ax, ay) in enumerate(pts):
        bx, by = pts[i - 1]
        ex, ey, wx, wy = bx - ax, by - ay, X - ax, Y - ay
        t = np.clip((wx * ex + wy * ey) / (ex * ex + ey * ey), 0, 1)
        d = np.minimum(d, (wx - ex * t) ** 2 + (wy - ey * t) ** 2)
        c1, c2, c3 = Y >= ay, Y < by, ex * wy > ey * wx
        s = np.where((c1 & c2 & c3) | (~c1 & ~c2 & ~c3), -s, s)
    return s * np.sqrt(d) - r


def union(*d):
    return np.minimum.reduce(d)


def cover(d):
    return np.clip(0.5 - d * K, 0, 1)


def blur(m, r):
    im = Image.fromarray((np.clip(m, 0, 1) * 255).astype(np.uint8))
    return np.asarray(im.filter(ImageFilter.GaussianBlur(r * K)), np.float32) / 255


# --- painting ---

class Pen:
    def __init__(self):
        self.rgb = np.zeros((SIZE, SIZE, 3), np.float32)   # premultiplied
        self.a = np.zeros((SIZE, SIZE), np.float32)

    def paint(self, m, colour):
        """colour: (r, g, b) 0..255, or one per pixel"""
        ys, xs = np.flatnonzero(m.any(1)), np.flatnonzero(m.any(0))
        if not len(ys):
            return
        w = np.s_[ys[0]:ys[-1] + 1, xs[0]:xs[-1] + 1]      # only where there is something to paint
        c, m = np.broadcast_to(np.asarray(colour, np.float32), self.rgb.shape)[w], m[w]
        self.rgb[w] = c * m[..., None] + self.rgb[w] * (1 - m[..., None])
        self.a[w] = m + self.a[w] * (1 - m)

    def body(self, d, base, rim=1.5, dome=1.0):
        """a moulded button: metal rim, dark groove, domed face with a gloss on its upper half"""
        gy, gx = np.gradient(d)
        n = np.hypot(gx, gy) + 1e-6
        lit = (gx * LIGHT[0] + gy * LIGHT[1]) / n          # -1 edge away from the light, 1 towards it
        ys = Y[cover(d) > 0.5]
        top, bottom = float(ys.min()), float(ys.max())
        v = np.clip((Y - top) / (bottom - top), 0, 1)
        r = np.clip(0.5 + 0.5 * lit, 0, 1) ** 1.5
        self.paint(cover(d), np.stack([72 + 168 * r, 76 + 168 * r, 88 + 162 * r], -1))
        self.paint(cover(d + rim), (8, 9, 12))
        f = d + rim + 0.55
        face = cover(f)
        shade = 1.35 - 0.62 * v
        edge = np.clip(1 + f / 4.5, 0, 1) ** 2             # the bevel, strongest at the edge
        shade = shade + edge * (0.95 * lit - 0.12) * dome
        self.paint(face, np.clip(np.asarray(base, np.float32) * shade[..., None], 0, 255))
        w = float((X[cover(d) > 0.5]).max() - X[cover(d) > 0.5].min())
        gloss = cover(f + 1.3) * np.clip(1 - np.hypot((X - 32) / (w * 0.62), (Y - top) / ((bottom - top) * 0.56)), 0, 1)
        self.paint(np.clip(gloss * 0.62 * dome, 0, 0.42), (255, 255, 255))

    def ink(self, m, colour, glow=0.0):
        """a symbol printed on a button: shadow below it, a little lighter at its top"""
        if glow:
            self.paint(blur(m, 2.2) * glow * self.a, colour)
        self.paint(np.roll(blur(m, 0.5), round(0.8 * K), 0) * 0.75 * self.a, (0, 0, 0))
        ys = Y[m > 0.5]
        v = np.clip((Y - ys.min()) / (ys.max() - ys.min() + 1e-6), 0, 1)
        c = np.asarray(colour, np.float32)
        light = c + (255 - c) * 0.28
        self.paint(m, light + (c - light) * v[..., None])

    def text(self, s, h, colour, x=32, y=32, glow=0.0):
        """capitals h grid units high, centred on what is really drawn"""
        f = font(200)
        t, b = f.getbbox("H")[1::2]
        f = font(round(200 * h * K / (b - t)))
        x0, y0, x1, y1 = f.getbbox(s)
        im = Image.new("L", (SIZE, SIZE))
        ImageDraw.Draw(im).text((x * K - (x0 + x1) / 2, y * K - (y0 + y1) / 2), s, font=f, fill=255)
        self.ink(np.asarray(im, np.float32) / 255, colour, glow)

    def arrow(self, x, y, way, size=5.0):
        """a small solid triangle that points up, down, left or right"""
        pts = [(0, -size * 0.62), (size, size * 0.62), (-size, size * 0.62)]
        for _ in range({"up": 0, "right": 1, "down": 2, "left": 3}[way]):
            pts = [(-b, a) for a, b in pts]
        d = polygon([(x + a, y + b) for a, b in pts], 0.7)
        self.paint(cover(d - 1.5), (10, 11, 15))
        self.paint(cover(d), WHITE)

    def done(self):
        a = np.maximum(self.a, 1e-6)[..., None]
        out = np.concatenate([np.clip(self.rgb / a, 0, 255), np.clip(self.a, 0, 1)[..., None] * 255], -1)
        return Image.fromarray((out + 0.5).astype(np.uint8), "RGBA")


def font(px):
    for f in FONTS:
        try:
            return ImageFont.truetype(f, px)
        except OSError:
            pass
    return ImageFont.load_default(px)


# --- the buttons: f(pen, style, role) ---

def face(p, style, role):
    p.body(circle(26), BLACK)
    if style != "PlayStation":
        p.text(LETTER[role], 27, XBOX[role] if style == "Xbox" else WHITE, glow=0.3 if style == "Xbox" else 0)
        return
    if role == "south":
        d = union(segment((22.5, 22.5), (41.5, 41.5), 2.6), segment((41.5, 22.5), (22.5, 41.5), 2.6))
    elif role == "east":
        d = np.abs(circle(12.2)) - 2.5
    elif role == "west":
        d = np.abs(box(21.5, 21.5, 42.5, 42.5, 1)) - 2.5
    else:
        d = np.abs(polygon([(32, 18.5), (44.6, 39.5), (19.4, 39.5)], 0.6)) - 2.4
    p.ink(cover(d), PS[role], 0.3)


def shoulder(p, style, role):
    """bumpers are flat, triggers tall; the outer corner is the round one"""
    left, trigger = role[0] == "l", role[1] == "t"
    big, y0 = (22, 10) if trigger else (15, 17)
    inner = 9 if trigger else 6
    p.body(box(2, y0, 62, 49, (big, inner, 6, 7) if left else (inner, big, 7, 6)), SHELL)
    p.text(SHOULDER[style][role], 18.5, WHITE, 32.5 if left else 31.5, 33 if trigger else 33.5)


def stick(p, style, role):
    letter, way = role[0].upper(), role[3:]
    press = way == "press"
    r = 26 if not way or press else 17
    p.body(circle(r), SHELL, dome=0.6)
    p.body(circle(r * 0.74), BLACK, rim=0.9, dome=-0.7)      # the hollow for the thumb
    p.text(letter + ("3" if style == "PlayStation" else "S") if press else letter, r * (0.56 if press else 0.72), WHITE)
    if press:
        return
    if way == "v":
        p.arrow(32, 8, "up", 7)
        p.arrow(32, 56, "down", 7)
    elif way:
        p.arrow(8, 32, "left", 7)
        p.arrow(56, 32, "right", 7)


def dpad(p, style, role):
    way = role[5:]     # "" and "all": the whole cross
    if style == "PlayStation":     # four keys that point at the centre
        keys = []
        for turn in range(4):
            pts = [(-6, -24), (6, -24), (6, -11.5), (0, -5), (-6, -11.5)]
            for _ in range(turn):
                pts = [(-b, a) for a, b in pts]
            keys.append(polygon([(32 + a, 32 + b) for a, b in pts], 1.8))
        for d in keys:
            p.body(d, SHELL, rim=1.2)
        at = 15
    else:
        p.body(union(box(6, 23, 58, 41, 3.5), box(23, 6, 41, 58, 3.5)), SHELL)
        p.body(circle(6), BLACK, rim=0.6, dome=-0.6)
        at = 14
    for name, x, y in (("up", 32, at), ("down", 32, 64 - at), ("left", at, 32), ("right", 64 - at, 32)):
        if way in ("", "all") or (way == "v") == (name in ("up", "down")):
            p.arrow(x, y, name, 4.2)


def start(p, style, role):
    p.body(circle(26), SHELL)
    if style == "Switch":
        d = union(segment((32, 19.5), (32, 44.5), 3.4), segment((19.5, 32), (44.5, 32), 3.4))
    else:
        d = union(*[segment((21.5, y), (42.5, y), 2.3) for y in (23, 32, 41)])
    p.ink(cover(d), WHITE)


def back(p, style, role):
    p.body(circle(26), SHELL)
    if style == "Switch":
        d = segment((19.5, 32), (44.5, 32), 3.4)
    elif style == "PlayStation":   # Create: three rays
        d = union(segment((32, 19), (32, 31), 2.3), segment((19.5, 25), (25.5, 35), 2.3),
                  segment((44.5, 25), (38.5, 35), 2.3))
    else:                          # View: one window in front of another
        d = np.abs(box(27, 28, 45, 44, 2)) - 1.7
        d = union(d, np.maximum(np.abs(box(19, 20, 37, 36, 2)) - 1.7, -(box(27, 28, 45, 44, 2) - 3.4)))
    p.ink(cover(d), WHITE)


def guide(p, style, role):
    p.body(circle(26), SHELL)
    if style == "PlayStation":
        p.text("PS", 17, WHITE)
        return
    d = union(polygon([(32, 18), (46, 31), (18, 31)], 1.2), box(22.5, 29, 41.5, 45, 1.5))
    p.ink(cover(np.maximum(d, -box(29, 36, 35, 47))), WHITE)


DRAW = {"start": start, "back": back, "guide": guide}
DRAW.update(dict.fromkeys(LETTER, face))
DRAW.update(dict.fromkeys(("lb", "rb", "lt", "rt"), shoulder))


def render(style, role):
    p = Pen()
    (DRAW.get(role) or (dpad if role.startswith("dpad") else stick))(p, style, role)
    return p.done()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--preview", help="all glyphs on one picture")
    a = ap.parse_args()
    rows = [(p[0], dict(zip(STYLES, p[1:4]))) for p in read_tsv("styles.tsv", 4)]
    done, need, jobs = {}, set(), {}
    pool = ThreadPoolExecutor(min(8, os.cpu_count() or 1))     # numpy works outside the interpreter lock
    for role, names in rows:
        for style in STYLES:
            name = names[style]
            for n in name.split("+"):
                need.add((style, n))
            if "+" in name:    # a union of glyphs that have their own rows
                continue
            same = (role[:2] in ("ls", "rs") and (style == "Switch" or not role.endswith("_press"))) or (role[:4] == "dpad" and style == "Switch")   # as on Xbox
            key = ("Xbox" if same else style, role)
            if key not in jobs:
                jobs[key] = pool.submit(render, *key)
            done[style, name] = jobs[key]

    def save(style, name):
        own = name.startswith("own:")
        d = os.path.join(a.out, "own" if own else KENNEY_SET[style])
        os.makedirs(d, exist_ok=True)
        im = done[style, name].result().copy()      # some share one, and Pillow keeps the options of a save in it
        im.save(os.path.join(d, (name[4:] if own else name) + ".png"), compress_level=1)
        return im
    done = dict(zip(done, pool.map(save, *zip(*done))))
    if need - set(done):
        sys.exit("styles.tsv names glyphs without a row: %s" % sorted(need - set(done)))
    if a.preview:
        big, small, per = 150, 48, 11
        lines = [rows[i:i + per] for i in range(0, len(rows), per)]
        sheet = Image.new("RGBA", ((big + 8) * per, (big + small + 22) * len(STYLES) * len(lines)), (58, 74, 66, 255))
        for k, line in enumerate(lines):
            for y, style in enumerate(STYLES):
                top = (k * len(STYLES) + y) * (big + small + 22)
                for x, (role, names) in enumerate(line):
                    for n in names[style].split("+"):
                        sheet.alpha_composite(done[style, n].resize((big, big), Image.LANCZOS), (x * (big + 8) + 4, top + 4))
                        sheet.alpha_composite(done[style, n].resize((small, small), Image.LANCZOS),
                                              (x * (big + 8) + 4 + (big - small) // 2, top + big + 10))
        sheet.save(a.preview)
    print("%d glyphs -> %s" % (len(done), a.out))


if __name__ == "__main__":
    main()
