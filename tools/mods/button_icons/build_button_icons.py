#!/usr/bin/env python3
"""Build the "button-icons" mod for the PoR port: the game's GameCube button glyphs redrawn as
Xbox, PlayStation or Nintendo Switch glyphs (Kenney "Input Prompts", CC0), 4x the original size,
or as the keys of the keyboard. One mod with four variants (subfolders Keyboard/, Xbox/,
PlayStation/, Switch/), switched live in the mod menu (F1 -> Textures -> Button icons). Model: the
FE10 port's tools/mods/button_icons.

Keyboard/ is a kit, not finished textures: keys/ (draw_keys.py), sheet.png (the icon sheet without
its buttons) and cells.tsv (where they go). The game puts the keys the player has bound into it
(port/dol-extra/keyicons.cpp).

    build_button_icons.py --kenney DIR --keys texkeys.tsv --src PNG [--hd PNG] --out MODDIR

--kenney  the unpacked Kenney "Input Prompts" folder (contains "<set>/Vector/*.svg"), or a
          folder of PNG glyphs (draw_glyphs.py, prerender_glyphs.py; then no swiftc is needed)
--keys    tools/mods/texkeys.py output (source, index, w, h, fmt, key, png)
--src     folder with the decoded original textures (upscale/work/src, searched recursively,
          names as the texkeys "png" column)
--key-pictures  draw_keys.py's folder; without it there is no Keyboard variant
--hd      optional textures folder of the HD pack (searched for <key>.png); the button cells
          are pasted into the HD icon sheet so the other icons on it stay HD. Without it the
          originals are enlarged with nearest-neighbour.
--out     mod folder; writes <style>/textures/icons/<key>.png, <style>/ctrlinfo.tsv (layouts.tsv),
          mod.ini, LICENSE.txt

SVGs are rendered with svg2png (svg2png.swift next to this file, macOS AppKit; built on first
use into a temp folder), so no Python SVG library is needed; pre-rendered PNG glyphs are used
where present. Needs Pillow.
No game data is stored in the repo; everything game-derived is written to --out only.
"""
import argparse
import csv
import math
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

from PIL import Image, ImageChops, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
SCALE = 4
PANEL = 8                # the controller help: fewer, larger pictures
CELL = 24
OUTLINE = (20, 22, 30)  # dark backing behind letters and around the glyph
STYLES = ("Xbox", "PlayStation", "Switch")
KEYBOARD = "Keyboard"
# pictures for the port's own prompts (gamemenu.cpp): fe9menu_<role>.png, found by name
PROMPTS = ("south", "east", "west", "north", "start", "back", "lb", "rb", "lt", "rt", "ls", "rs", "ls_press", "rs_press", "dpad")
KENNEY_SET = {"Xbox": "Xbox Series", "PlayStation": "PlayStation Series", "Switch": "Nintendo Switch"}
SHEET = "window/icon.tpl"
CTRL = "window/ctrlinfo.tpl"


def find(root, name):
    for d, _, files in os.walk(root):
        if name in files:
            return os.path.join(d, name)
    return None


def read_tsv(name, ncols):
    rows = []
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                p = line.rstrip("\n").split("\t")
                rows.append(p + [""] * (ncols - len(p)))
    return rows


class Renderer:
    """SVG -> PNG with svg2png (swiftc, macOS), or pre-rendered PNG glyphs (prerender_glyphs.py:
    <glyphs>/<Kenney set>/<name>.png and <glyphs>/own/<name>.png, 512 px) resized with Pillow,
    so a package needs no compiler"""
    def __init__(self):
        self.tool = None
        self.tmp = tempfile.mkdtemp(prefix="fe9-glyphs-")

    def svg(self, path, size):
        if not self.tool:
            self.tool = os.path.join(self.tmp, "svg2png")
            subprocess.run(["swiftc", "-O", os.path.join(HERE, "svg2png.swift"), "-o", self.tool], check=True)
        out = os.path.join(self.tmp, "g.png")
        subprocess.run([self.tool, path, out, str(size)], check=True)
        im = Image.open(out).convert("RGBA")
        im.load()
        return im

    def png(self, path, size):
        """fits into size x size like svg2png (longer side = size), transparent"""
        im = Image.open(path).convert("RGBA")
        k = size / max(im.size)
        return im.resize((max(1, round(im.width * k)), max(1, round(im.height * k))), Image.LANCZOS)

    def glyph(self, kenney, style, name, size):
        own = name.startswith("own:")
        base = name[4:] if own else name
        pre = os.path.join(kenney, "own" if own else KENNEY_SET[style], base + ".png")
        if os.path.isfile(pre):
            return self.png(pre, size)
        if own:
            return self.svg(os.path.join(HERE, "glyphs", base + ".svg"), size)
        return self.svg(os.path.join(kenney, KENNEY_SET[style], "Vector", base + ".svg"), size)


def render_glyph(r, kenney, style, names, size):
    """names: "a+b" = union (first wins colour); "own:NAME" = glyphs/NAME.svg"""
    out = None
    for name in names.split("+"):
        im = r.glyph(kenney, style, name, size)
        if out is None:
            out = im
        else:
            if im.size != out.size:
                im = im.resize(out.size, Image.LANCZOS)
            out = Image.alpha_composite(im, out)
    return out


def with_backing(im, ring):
    """Fill the glyph's holes and a ring of `ring` px around it with a dark colour, so the glyph
    reads on any window background like the game's own icons."""
    a = im.getchannel("A").point(lambda v: 255 if v > 40 else 0)
    w, h = a.size
    pad = Image.new("L", (w + 2, h + 2), 0)
    pad.paste(a, (1, 1))
    ImageDraw.floodfill(pad, (0, 0), 128)
    inside = pad.crop((1, 1, w + 1, h + 1)).point(lambda v: 0 if v == 128 else 255)
    if ring > 0:
        inside = inside.filter(ImageFilter.MaxFilter(2 * ring + 1))
    inside = inside.filter(ImageFilter.GaussianBlur(0.6))
    back = Image.new("RGBA", im.size, OUTLINE + (0,))
    back.putalpha(inside.point(lambda v: v * 235 // 255))
    return Image.alpha_composite(back, im)


def fit_glyph(r, kenney, style, names, box_w, box_h, ring):
    big = render_glyph(r, kenney, style, names, 1024)
    bbox = big.getchannel("A").getbbox()
    gw, gh = bbox[2] - bbox[0], bbox[3] - bbox[1]
    s = min((box_w - 2 * ring) / gw, (box_h - 2 * ring) / gh)
    im = render_glyph(r, kenney, style, names, max(8, round(1024 * s)))
    im = im.crop(im.getchannel("A").getbbox())
    canvas = Image.new("RGBA", (box_w, box_h), (0, 0, 0, 0))
    canvas.alpha_composite(im, ((box_w - im.width) // 2, (box_h - im.height) // 2))
    return with_backing(canvas, ring)


def panel(rows):
    """The panel of the controller help with this layout, in the way of the game's own: one value for
    colour and alpha (the game tints it), a frame with two cut corners, darker behind the buttons."""
    s = PANEL
    w, h = (float(v) for v in rows["panel"][:2])
    cx, cy, dia = (float(v) for v in rows["ring"][:3])
    W, H = round(w * s), round(h * s)

    def shape(inset, value, line=0):
        im = Image.new("L", (W, H), 0)
        i, j = inset + 0.5, inset * 0.42 + 0.5      # a cut corner keeps its distance too
        pts = [(15 + j, i), (w - 4 - j, i), (w - i, 4 + j), (w - i, h - 15 - j), (w - 15 - j, h - i), (4 + j, h - i),
               (i, h - 4 - j), (i, 15 + j)]
        pts = [(x * s, y * s) for x, y in pts]
        d = ImageDraw.Draw(im)
        if line:
            d.line(pts + pts[:2], fill=value, width=round(line * s), joint="curve")
        else:
            d.polygon(pts, fill=value)
        return im

    def disc(x, y, dw, dh, value, line=0):
        im = Image.new("L", (W, H), 0)
        b = [(x - dw / 2) * s, (y - dh / 2) * s, (x + dw / 2) * s, (y + dh / 2) * s]
        ImageDraw.Draw(im).ellipse(b, **({"outline": value, "width": round(line * s)} if line else {"fill": value}))
        return im

    fill = Image.new("L", (W, 1))
    fill.putdata([round(24 + 122 * math.exp(-((x / s - cx) ** 2) / 2850)) for x in range(W)])
    fill = fill.resize((W, H))
    fill = ImageChops.add(fill, disc(cx, cy, dia, dia, 14).filter(ImageFilter.GaussianBlur(0.6 * s)))
    for item, r in rows.items():
        if item not in ("panel", "ring"):
            bw, bh = float(r[2]), float(r[3]) * (0.6 if item in ("lb", "rb", "lt", "rt") else 1)
            shadow = disc(float(r[0]) + 0.4, float(r[1]) + 1.6, bw + 5, bh + 5, 205).filter(ImageFilter.GaussianBlur(2.2 * s))
            fill = ImageChops.lighter(fill, shadow)
    im = ImageChops.multiply(fill, shape(0, 255))
    im = ImageChops.lighter(im, disc(cx, cy, dia, dia, 120, 0.8))
    im = Image.composite(Image.new("L", (W, H), 14), im, shape(5, 255, 0.9))
    im = ImageChops.lighter(im, shape(0, 187, 1))
    return Image.merge("RGBA", (im, im, im, im))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kenney", required=True)
    ap.add_argument("--keys", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--key-pictures")
    ap.add_argument("--hd")
    ap.add_argument("--out", required=True)
    ap.add_argument("--preview")
    args = ap.parse_args()

    keys, pngs = {}, {}   # (source, index) -> row; key -> every png name of that key
    with open(args.keys, encoding="utf-8") as f:
        for row in csv.DictReader(f, delimiter="\t"):
            keys.setdefault((row["source"], int(row["index"])), row)
            pngs.setdefault(row["key"], []).append(row["png"])

    def load(source, index):
        """(key, original, 4x base, kind)"""
        row = keys.get((source, index))
        if not row:
            sys.exit(f"{source} image {index} not in {args.keys}")
        w, h = int(row["w"]), int(row["h"])
        path = None
        for name in pngs[row["key"]]:   # the same image may be decoded under another source
            path = path or find(args.src, name)
        if not path:
            sys.exit(f"missing decoded texture {row['png']} under {args.src}")
        orig = Image.open(path).convert("RGBA")
        hd = find(args.hd, row["key"] + ".png") if args.hd and os.path.isdir(args.hd) else None
        if hd and Image.open(hd).size == (w * SCALE, h * SCALE):
            return row["key"], orig, Image.open(hd).convert("RGBA"), "hd"
        return row["key"], orig, orig.resize((w * SCALE, h * SCALE), Image.NEAREST), "original"

    key, orig, base, kind = load(SHEET, 0)

    mapping = read_tsv("mapping.tsv", 6)
    styles = {p[0]: dict(zip(STYLES, p[1:4])) for p in read_tsv("styles.tsv", 4)}
    layouts = {}          # style -> item -> x, y, w, h, label x, label y, align
    for p in read_tsv("layouts.tsv", 9):
        layouts.setdefault(p[0], {})[p[1]] = p[2:]
    r = Renderer()
    ring = 3
    previews = [("Original", orig.crop((168, CELL, 624, 2 * CELL)).resize((456 * SCALE, CELL * SCALE), Image.NEAREST))]
    def one(style):
        tex = os.path.join(args.out, style, "textures", "icons")
        if os.path.isdir(tex):
            shutil.rmtree(tex)
        os.makedirs(tex)
        im = base.copy()
        for sheet, row, col, span, role, _ in mapping:
            if sheet != "icon":
                continue
            row, col, span = int(row), int(col), int(span)
            x0, y0 = col * CELL * SCALE, row * CELL * SCALE
            bw, bh = span * CELL * SCALE, CELL * SCALE
            g = fit_glyph(r, args.kenney, style, styles[role][style], bw, bh, ring)
            im.paste(Image.new("RGBA", (bw, bh), (0, 0, 0, 0)), (x0, y0))
            im.alpha_composite(g, (x0, y0))
        im.save(os.path.join(tex, key + ".png"), optimize=True)
        print(f"{style}: {SHEET}[0] -> {key}.png (base {kind})")
        # ctrlinfo: the controller help in the map corner (whole small textures)
        for sheet, _, _, _, role, _ in mapping:
            if not sheet.startswith("ctrl"):
                continue
            idx = int(sheet[4:])
            ckey, _, cim, ckind = load(CTRL, idx)
            W, H = cim.size
            names = styles[role][style]
            if style in layouts:   # the game draws it at the size the layout says
                W, H = (round(float(v) * PANEL) for v in layouts[style][role][2:4])
                cim = fit_glyph(r, args.kenney, style, names, W, H, ring)
            elif idx == 2:   # big A on its dish: keep the dish, cover the green ball (about 44 of 64 px)
                d = round(44 * SCALE * 0.98)
                g = fit_glyph(r, args.kenney, style, names, d, d, ring)
                cim.alpha_composite(g, ((W - d) // 2, (H - d) // 2))
            else:
                wide = role in ("lb", "rb", "lt", "rt")
                sz = min(W, H)
                g = fit_glyph(r, args.kenney, style, names, W if wide else sz, sz, ring)
                cim = Image.new("RGBA", (W, H), (0, 0, 0, 0))
                cim.alpha_composite(g, ((W - g.width) // 2, (H - g.height) // 2))
            cim.save(os.path.join(tex, ckey + ".png"), optimize=True)
            print(f"{style}: {CTRL}[{idx}] -> {ckey}.png (base {ckind})")
        if style in layouts:
            panel(layouts[style]).save(os.path.join(tex, load(CTRL, 0)[0] + ".png"), optimize=True)
            with open(os.path.join(args.out, style, "ctrlinfo.tsv"), "w", encoding="utf-8") as f:
                f.write("# from tools/mods/button_icons/layouts.tsv, which explains the columns\n")
                f.writelines("\t".join([item] + [v for v in p if v]) + "\n" for item, p in layouts[style].items())
        for role in PROMPTS:
            wide = role in ("lb", "rb", "lt", "rt")
            g = fit_glyph(r, args.kenney, style, styles[role][style], CELL * SCALE * (2 if wide else 1), CELL * SCALE, ring)
            g.crop(g.getchannel("A").getbbox()).save(os.path.join(tex, f"fe9menu_{role}.png"), optimize=True)
        print(f"{style}: {len(PROMPTS)} prompt pictures")
        return style, im.crop((168 * SCALE, CELL * SCALE, 624 * SCALE, 2 * CELL * SCALE))

    def keyboard():
        kit = os.path.join(args.out, KEYBOARD)
        if os.path.isdir(kit):
            shutil.rmtree(kit)
        shutil.copytree(args.key_pictures, os.path.join(kit, "keys"))
        im = base.copy()
        with open(os.path.join(kit, "cells.tsv"), "w", encoding="utf-8", newline="\n") as f:
            f.write("# sheet.png replaces this texture; x, y, w, h (its pixels) and the button that goes there\n")
            f.write(key + "\n")
            for sheet, row, col, span, role, _ in mapping:
                if sheet != "icon":
                    continue
                x0, y0, bw, bh = (int(v) * CELL * SCALE for v in (col, row, span, 1))
                im.paste(Image.new("RGBA", (bw, bh), (0, 0, 0, 0)), (x0, y0))
                f.write("%d\t%d\t%d\t%d\t%s\n" % (x0, y0, bw, bh, role))
        im.save(os.path.join(kit, "sheet.png"), optimize=True)
        print(f"{KEYBOARD}: kit of {key}.png (base {kind})")

    with ThreadPoolExecutor(len(STYLES) + 1) as pool:      # Pillow works outside the interpreter lock
        jobs = [pool.submit(one, style) for style in STYLES]
        if args.key_pictures:
            pool.submit(keyboard).result()
        previews += [j.result() for j in jobs]

    with open(os.path.join(args.out, "mod.ini"), "w", encoding="utf-8") as f:
        f.write("[mod]\nname = Button Icons\n"
                "description = GameCube button icons shown as Xbox, PlayStation or Switch icons or as your keys, "
                "4x\n"
                "priority = 10\ncategories = ignore\nvariants = "
                + ", ".join(((KEYBOARD,) if args.key_pictures else ()) + STYLES) + "\n")
    for name, mark in (("LICENSE.txt", "\n(generated by tools/mods/button_icons)\n"),
                       ("mapping.tsv", "# generated by tools/mods/button_icons\n"),
                       ("styles.tsv", "# generated by tools/mods/button_icons\n")):
        with open(os.path.join(HERE, name), encoding="utf-8") as f:
            text = f.read()
        with open(os.path.join(args.out, name), "w", encoding="utf-8") as f:
            f.write(text + mark)
    if args.preview:
        W = max(p.width for _, p in previews)
        sheet = Image.new("RGBA", (W, sum(p.height + 24 for _, p in previews)), (58, 64, 96, 255))
        dr = ImageDraw.Draw(sheet)
        y = 0
        for name, p in previews:
            dr.text((4, y + 2), name, fill=(255, 255, 0, 255))
            sheet.alpha_composite(p, (0, y + 20))
            y += p.height + 24
        sheet.save(args.preview)


if __name__ == "__main__":
    main()
