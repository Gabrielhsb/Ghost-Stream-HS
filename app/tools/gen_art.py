#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""Bake Ghost Stream's brand art.

Ghost Stream is Ghost Play's, Ghost VR's and Ghost Store's sibling: the theghostonline.dev ghost with
a glyph cut through its body, here a broadcast signal, on a rose to violet plate. Outputs:

  app/ps5-stream/assets/*.png   splash plate, ghost, corner mask, marks, wordmark parts, icons
  app/ps5-stream/art.js         splash placement and sizes (render px), generated
  app/ps5-stream/sce_sys/*.png  icon0 (512), pic0 and pic1 (1920x1080)

  gen_art.py [--plate signal|violet] [--glyph signal|dot] [--preview <png>]

Needs Pillow.
"""
import argparse
import json
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

HERE = Path(__file__).resolve().parent
APP = HERE.parent / "ps5-stream"
SS = 8

BG = (13, 12, 22)
SOFT = (206, 202, 224)
GHOST_TOP = (252, 251, 255)
GHOST_BOTTOM = (233, 230, 248)
SHADOW = (20, 12, 50)
TILE_RADIUS = 15 / 64
BRAND = (132, 102, 255)
ROSE = (255, 77, 125)      # Ghost Stream's wash: rose to violet
VIOLET = (122, 77, 255)

# Project colours (catalog wash), for the aurora plate: everything in one store.
PROJECTS = {
    "hitman": (208, 35, 43), "hla": (242, 140, 40), "bond": (201, 162, 76), "lz4": (47, 168, 98),
    "ps5vr": (47, 127, 224), "updater": (20, 184, 166), "ghost": (132, 102, 255),
}

RENDER = {"width": 1920, "height": 1080}
SPLASH_PLATE = 216
SPLASH_LEFT = (RENDER["width"] - SPLASH_PLATE) // 2
SPLASH_TOP = 354
SMALL_MARK = 48


def down(img, size):
    return img.resize(size, Image.Resampling.BOX)


def rounded_mask(size, radius):
    m = Image.new("L", size, 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, size[0] - 1, size[1] - 1), radius=radius, fill=255)
    return m


def lerp(a, b, k):
    return tuple(round(x + (y - x) * k) for x, y in zip(a, b))


def glow_layer(s, cx, cy, r, rgb, alpha=1.0):
    g = Image.new("L", (s, s), 0)
    rr = r * s
    ImageDraw.Draw(g).ellipse((cx * s - rr, cy * s - rr, cx * s + rr, cy * s + rr), fill=round(255 * alpha))
    g = g.filter(ImageFilter.GaussianBlur(rr * 0.5))
    layer = Image.new("RGBA", (s, s), rgb + (255,))
    layer.putalpha(g)
    return layer


def plate_violet(s):
    """Ghost Play's plate: light violet top left to deep violet bottom right."""
    small = 256
    img = Image.new("RGB", (small, small))
    px = img.load()
    stops = [(176, 154, 255), (132, 102, 255), (88, 56, 228), (60, 34, 180)]
    for y in range(small):
        for x in range(small):
            t = (x + y) / (2 * (small - 1)) * (len(stops) - 1)
            i = min(int(t), len(stops) - 2)
            px[x, y] = lerp(stops[i], stops[i + 1], t - i)
    return img.resize((s, s), Image.Resampling.BICUBIC).convert("RGBA")


def plate_signal(s):
    """Ghost Stream's plate: rose top left through violet to deep indigo bottom right, with a warm
    glow where the signal leaves."""
    small = 256
    img = Image.new("RGB", (small, small))
    px = img.load()
    stops = [(255, 120, 150), ROSE, (178, 70, 220), VIOLET, (64, 38, 178)]
    for y in range(small):
        for x in range(small):
            t = (x * 0.9 + y * 1.1) / (2 * (small - 1)) * (len(stops) - 1)
            i = min(int(t), len(stops) - 2)
            px[x, y] = lerp(stops[i], stops[i + 1], min(1.0, t - i))
    img = img.resize((s, s), Image.Resampling.BICUBIC).convert("RGBA")
    return Image.alpha_composite(img, glow_layer(s, 0.18, 0.12, 0.42, (255, 170, 190), 0.55))


PLATES = {"signal": plate_signal, "violet": plate_violet}


def sign(body, s):
    """The signature, in the plate's bottom right corner under the ghost's hem: HS with a small
    Edition right against it, on one baseline."""
    layer = Image.new("RGBA", body.size, (255, 255, 255, 0))
    d = ImageDraw.Draw(layer)
    x, y = s * 59.4 / 64, s * 57.8 / 64
    for text, size in (("Edition", 2.9), ("HS", 5.0)):
        f = font("Archivo-ExtraBold", round(s * size / 64))
        d.text((x, y), text, font=f, anchor="rs", fill=(255, 255, 255, 235))
        x -= d.textlength(text, font=f)
    return Image.alpha_composite(body, layer)


def plate_layer(s, style, radius_k=TILE_RADIUS, signed=True):
    body = PLATES[style](s)
    light = Image.new("L", (s, s), 0)
    ImageDraw.Draw(light).ellipse((-0.25 * s, -0.55 * s, 0.85 * s, 0.45 * s), fill=46)
    light = light.filter(ImageFilter.GaussianBlur(s * 0.12))
    body = Image.composite(Image.new("RGBA", (s, s), (255, 255, 255, 255)), body, light)
    if signed:
        body = sign(body, s)
    mask = rounded_mask((s, s), round(s * radius_k)) if radius_k else Image.new("L", (s, s), 255)
    body.putalpha(mask)
    return body, mask


# theghostonline.dev's ghost in its 64-unit tile: a domed head over a zig-zag hem.
GHOST_HEAD = (32, 31, 16)
GHOST_HEM = [(48, 52.5), (42.67, 48.5), (37.33, 52.5), (32, 48.5), (26.67, 52.5), (21.33, 48.5), (16, 52.5)]


def font(name, px):
    return ImageFont.truetype(str(APP / "assets" / f"{name}.ttf"), px)


def glyph_signal(d, k):
    """A broadcast: a dot with two arcs on each side, ((·))."""
    cx, cy = 32, 35.2
    r = 2.9
    d.ellipse(((cx - r) * k, (cy - r) * k, (cx + r) * k, (cy + r) * k), fill=255)
    t = 2.5
    for radius in (7.0, 12.2):
        box = ((cx - radius) * k, (cy - radius) * k, (cx + radius) * k, (cy + radius) * k)
        d.arc(box, 140, 220, fill=255, width=round(t * k))
        d.arc(box, -40, 40, fill=255, width=round(t * k))


def glyph_dot(d, k):
    """Just the live dot."""
    r = 5.2
    d.ellipse(((32 - r) * k, (35 - r) * k, (32 + r) * k, (35 + r) * k), fill=255)


GLYPHS = {"signal": glyph_signal, "dot": glyph_dot}


def glyph_mask(s, glyph):
    m = Image.new("L", (s, s), 0)
    GLYPHS[glyph](ImageDraw.Draw(m), s / 64)
    return m


def ghost_mask(s, glyph=None):
    k = s / 64
    cx, cy, r = GHOST_HEAD
    head = [(cx + r * math.cos(a), cy + r * math.sin(a)) for a in (math.pi + math.pi * i / 96 for i in range(97))]
    m = Image.new("L", (s, s), 0)
    ImageDraw.Draw(m).polygon([(x * k, y * k) for x, y in head + GHOST_HEM], fill=255)
    return ImageChops.subtract(m, glyph_mask(s, glyph)) if glyph else m


def vertical(size, top, bottom):
    w, h = size
    col = Image.new("RGBA", (1, h))
    for y in range(h):
        col.putpixel((0, y), lerp(top, bottom, y / max(1, h - 1)) + (255,))
    return col.resize((w, h))


def shape_layer(s, mask, shadow=True):
    out = Image.new("RGBA", (s, s), SHADOW + (0,))
    if shadow:
        sh = mask.filter(ImageFilter.GaussianBlur(s * 0.022))
        out.putalpha(ImageChops.offset(sh, 0, round(s * 0.016)).point(lambda v: int(v * 0.45)))
    fill = vertical((s, s), GHOST_TOP, GHOST_BOTTOM)
    fill.putalpha(mask)
    return Image.alpha_composite(out, fill)


def mark(size, style, glyph, radius_k=TILE_RADIUS):
    s = size * SS
    body, _ = plate_layer(s, style, radius_k, signed=size > SMALL_MARK)  # too small to read there
    body = Image.alpha_composite(body, shape_layer(s, ghost_mask(s, glyph)))
    return down(body, (size, size))


def glow(size, center, radius, rgb, alpha):
    g = Image.new("L", size, 0)
    cx, cy = center
    ImageDraw.Draw(g).ellipse((cx - radius, cy - radius, cx + radius, cy + radius), fill=round(255 * alpha))
    g = g.filter(ImageFilter.GaussianBlur(radius * 0.45))
    layer = Image.new("RGBA", size, rgb + (255,))
    layer.putalpha(g)
    return layer


def mask_png(mask):
    out = Image.new("RGBA", mask.size, (255, 255, 255, 0))
    out.putalpha(mask)
    return out


def wordmark_parts(px_size):
    """"Ghost" in white, and "Stream" as two white masks (solid, and fading out to the right) the app
    tints in its two colours. Then "-HS", a little smaller, with a small "Edition" against it."""
    s = 4
    f = font("Inter-Bold", px_size * s)
    probe = ImageDraw.Draw(Image.new("L", (1, 1)))
    ghost_w = probe.textlength("Ghost ", font=f)
    asc, desc = f.getmetrics()
    h = asc + desc

    def mask(*runs):
        """Runs of (text, font) end to end on the wordmark's baseline."""
        w = round(sum(probe.textlength(text, font=face) for text, face in runs)) + 2 * s
        m = Image.new("L", (w, h), 0)
        x = 0
        for text, face in runs:
            ImageDraw.Draw(m).text((x, asc), text, font=face, anchor="ls", fill=255)
            x += probe.textlength(text, font=face)
        return m

    ghost, store = mask(("Ghost", f)), mask(("Stream", f))
    hs = mask(("-HS", font("Inter-Bold", round(px_size * 0.8) * s)), ("Edition", font("Inter-Bold", round(px_size * 0.5) * s)))
    ramp = Image.new("L", store.size)
    for x in range(store.width):
        v = round(255 * (1 - x / max(1, store.width - 1)))
        for y in range(store.height):
            ramp.putpixel((x, y), v)
    fade = ImageChops.multiply(store, ramp)

    def png(m):
        m = m.resize((round(m.width / s), round(m.height / s)), Image.Resampling.BOX)
        return mask_png(m)

    images = {"word-ghost": png(ghost), "word-stream": png(store), "word-stream-fade": png(fade), "word-hs": png(hs)}
    layout = {"ghost": list(images["word-ghost"].size), "stream": list(images["word-stream"].size),
              "hs": list(images["word-hs"].size), "streamLeft": round(ghost_w / s),
              "hsLeft": round((ghost_w + probe.textlength("Stream", font=f)) / s)}
    return {"images": images, "layout": layout}


# --- extra icon masks (36 px and 60 px, like Ghost Play's set) -----------------------------------

def icon_canvas(size):
    s = size * SS
    return Image.new("L", (s, s), 0), s


def icon_signal(size):
    m, s = icon_canvas(size)
    d = ImageDraw.Draw(m)
    u = s / 24
    d.ellipse((9.6 * u, 9.6 * u, 14.4 * u, 14.4 * u), fill=255)
    for r in (6.0, 10.2):
        box = ((12 - r) * u, (12 - r) * u, (12 + r) * u, (12 + r) * u)
        d.arc(box, 135, 225, fill=255, width=round(2.2 * u))
        d.arc(box, -45, 45, fill=255, width=round(2.2 * u))
    return down(m, (size, size))


def icon_laptop(size):
    m, s = icon_canvas(size)
    d = ImageDraw.Draw(m)
    u = s / 24
    d.rounded_rectangle((4 * u, 4.5 * u, 20 * u, 16 * u), radius=1.6 * u, outline=255, width=round(2.2 * u))
    d.rounded_rectangle((1.5 * u, 17.6 * u, 22.5 * u, 20.2 * u), radius=1.3 * u, fill=255)
    return down(m, (size, size))


def icon_gauge(size):
    m, s = icon_canvas(size)
    d = ImageDraw.Draw(m)
    u = s / 24
    d.arc((2.5 * u, 4 * u, 21.5 * u, 23 * u), 160, 380, fill=255, width=round(2.3 * u))
    a = math.radians(-50)
    cx, cy = 12 * u, 13.5 * u
    d.line([(cx, cy), (cx + 7 * u * math.cos(a), cy + 7 * u * math.sin(a))], fill=255, width=round(2.3 * u))
    d.ellipse((cx - 2 * u, cy - 2 * u, cx + 2 * u, cy + 2 * u), fill=255)
    return down(m, (size, size))


def icon_record(size):
    m, s = icon_canvas(size)
    d = ImageDraw.Draw(m)
    u = s / 24
    d.ellipse((3 * u, 3 * u, 21 * u, 21 * u), outline=255, width=round(2.2 * u))
    d.ellipse((7.5 * u, 7.5 * u, 16.5 * u, 16.5 * u), fill=255)
    return down(m, (size, size))


def icon_ethernet(size):
    m, s = icon_canvas(size)
    d = ImageDraw.Draw(m)
    u = s / 24
    d.rounded_rectangle((4 * u, 6 * u, 20 * u, 19 * u), radius=1.8 * u, outline=255, width=round(2.2 * u))
    for x in (8.2, 11, 13.8):
        d.rectangle((x * u, 9.5 * u, (x + 1.6) * u, 12.5 * u), fill=255)
    d.rectangle((9 * u, 2.8 * u, 15 * u, 6.2 * u), fill=255)
    return down(m, (size, size))


EXTRA_ICONS = {"signal": icon_signal, "laptop": icon_laptop, "gauge": icon_gauge, "record": icon_record,
               "ethernet": icon_ethernet}


def backdrop(path):
    """The stage's art behind every screen: ribbons of rose and violet light crossing a dark field,
    and rings going out from where the signal leaves. The stage blurs and dims it."""
    W, H, k = 1920, 1080, 2
    img = Image.new("RGBA", (W // k, H // k), BG + (255,))
    w, h = img.size
    for (cx, cy), rgb, r, a in (((0.80, 0.28), ROSE, 0.30, 0.34), ((0.95, 0.85), VIOLET, 0.36, 0.40),
                               ((0.10, 1.00), (64, 38, 178), 0.34, 0.30), ((0.50, 0.00), (178, 70, 220), 0.22, 0.18)):
        g = Image.new("L", (w, h), 0)
        rr = r * w
        ImageDraw.Draw(g).ellipse((cx * w - rr, cy * h - rr, cx * w + rr, cy * h + rr), fill=round(255 * a))
        g = g.filter(ImageFilter.GaussianBlur(rr * 0.5))
        layer = Image.new("RGBA", (w, h), rgb + (255,))
        layer.putalpha(g)
        img = Image.alpha_composite(img, layer)
    ribbons = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(ribbons)
    for i, (rgb, amp, phase, y0, width) in enumerate(((ROSE, 70, 0.0, 0.58, 10), (VIOLET, 90, 1.7, 0.66, 14),
                                                      ((255, 160, 190), 50, 3.1, 0.52, 4), ((160, 130, 255), 60, 4.4, 0.72, 6))):
        pts = [(x, y0 * h + amp * math.sin(x / w * math.pi * 2.2 + phase) * (0.4 + 0.6 * x / w)) for x in range(-20, w + 20, 6)]
        d.line(pts, fill=rgb + (120,), width=width, joint="curve")
    ribbons = ribbons.filter(ImageFilter.GaussianBlur(6))
    img = Image.alpha_composite(img, ribbons)
    rings = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(rings)
    cx, cy = 0.80 * w, 0.42 * h
    for i, r in enumerate((60, 120, 190, 270, 360, 460)):
        d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(255, 210, 225, max(18, 90 - i * 14)), width=3)
    img = Image.alpha_composite(img, rings.filter(ImageFilter.GaussianBlur(2)))
    img = img.resize((W, H), Image.Resampling.BICUBIC)
    path.parent.mkdir(parents=True, exist_ok=True)
    img.convert("RGB").save(path, quality=88)


def qr_card(url, path, size=360):
    """The viewer's download page as a QR code on a white card (dark modules scan best)."""
    import qrcode
    q = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, border=2, box_size=1)
    q.add_data(url)
    q.make(fit=True)
    m = q.get_matrix()
    n = len(m)
    cell = size // n
    side = cell * n
    card = Image.new("RGBA", (side, side), (255, 255, 255, 255))
    d = ImageDraw.Draw(card)
    for y, row in enumerate(m):
        for x, on in enumerate(row):
            if on:
                d.rectangle((x * cell, y * cell, (x + 1) * cell - 1, (y + 1) * cell - 1), fill=BG + (255,))
    card.putalpha(rounded_mask((side, side), round(side * 0.06)))
    card.save(path)
    return side


VIEWER_URL = "https://github.com/theghostonline1/Ghost-Stream/releases/latest"


def preview(path):
    pairs = [(p, g) for p in PLATES for g in GLYPHS]
    sheet = Image.new("RGBA", (120 + 300 * len(pairs), 470), (24, 24, 30, 255))
    d = ImageDraw.Draw(sheet)
    f = font("Inter-SemiBold", 24)
    for i, (plate, glyph) in enumerate(pairs):
        x = 60 + i * 300
        icon = mark(256, plate, glyph, radius_k=0)
        icon.putalpha(ImageChops.multiply(icon.getchannel("A"), rounded_mask((256, 256), 30)))
        sheet.alpha_composite(icon, (x, 60))
        small = mark(96, plate, glyph, radius_k=0)
        small.putalpha(ImageChops.multiply(small.getchannel("A"), rounded_mask((96, 96), 12)))
        sheet.alpha_composite(small, (x + 80, 340))
        label = f"{chr(65 + i)}  {plate} {glyph}"
        d.text((x + 128 - d.textlength(label, font=f) / 2, 14), label, font=f, fill=SOFT)
    sheet.convert("RGB").save(path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--plate", default="signal", choices=list(PLATES))
    parser.add_argument("--glyph", default="signal", choices=list(GLYPHS))
    parser.add_argument("--preview", type=Path)
    args = parser.parse_args()
    if args.preview:
        preview(args.preview)
        return
    style, glyph = args.plate, args.glyph
    assets, sce = APP / "assets", APP / "sce_sys"
    sce.mkdir(exist_ok=True)

    s = SPLASH_PLATE * SS
    body, cover = plate_layer(s, style)
    down(body, (SPLASH_PLATE,) * 2).save(assets / "splash-plate.png")
    ghost = down(shape_layer(s, ghost_mask(s, glyph)), (SPLASH_PLATE,) * 2)
    box = ghost.getchannel("A").getbbox()
    ghost.crop(box).save(assets / "splash-ghost.png")
    corners = Image.new("RGBA", (SPLASH_PLATE,) * 2, BG + (255,))
    corners.putalpha(ImageChops.invert(down(cover, (SPLASH_PLATE,) * 2)))
    corners.save(assets / "splash-corners.png")
    mark(SMALL_MARK, style, glyph).save(assets / "mark-small.png")
    down(shape_layer(SMALL_MARK * SS, ghost_mask(SMALL_MARK * SS, glyph)), (SMALL_MARK, SMALL_MARK)).save(assets / "mark-ghost.png")
    mark(160, style, glyph).save(assets / "mark-large.png")

    backdrop(APP / "data" / "backdrop.jpg")
    qr_side = qr_card(VIEWER_URL, assets / "qr-viewer.png")

    parts = wordmark_parts(30)
    for name, img in parts["images"].items():
        img.save(assets / f"{name}.png")
    for name, fn in EXTRA_ICONS.items():
        mask_png(fn(36)).save(assets / "i" / f"{name}.png")
        mask_png(fn(60)).save(assets / "ib" / f"{name}.png")

    (APP / "art.js").write_text(
        "// Generated by tools/art/gen_art.py - do not edit. Render px at the 1920x1080 render.\n"
        f"export const SPLASH = {{plate: {{left: {SPLASH_LEFT}, top: {SPLASH_TOP}, size: {SPLASH_PLATE}}}, "
        f"ghost: {{left: {box[0]}, top: {box[1]}, width: {box[2] - box[0]}, height: {box[3] - box[1]}}}}};\n"
        f"export const SMALL_MARK = {SMALL_MARK};\n"
        f"export const WORD_PARTS = {json.dumps(parts['layout'])};\n"
        "export const BUTTON = 33;\n"
        f"export const BRAND = {{plate: '{style}', glyph: '{glyph}'}};\n"
        f"export const QR = {{size: {qr_side}, url: '{VIEWER_URL}'}};\n")

    icon0 = mark(512, style, glyph, radius_k=0)
    icon0.convert("RGB").save(sce / "icon0.png")
    W, H = 1920, 1080
    pic0 = Image.new("RGBA", (W, H), BG + (255,))
    for (x, y), rgb, a in (((1220, 380), ROSE, 0.20), ((1560, 700), VIOLET, 0.22), ((900, 900), (64, 38, 178), 0.18)):
        pic0 = Image.alpha_composite(pic0, glow((W, H), (x, y), 520, rgb, a))
    pic0.alpha_composite(mark(420, style, glyph), (1380 - 210, 470 - 210))
    pic0.convert("RGB").save(sce / "pic0.png")
    pic1 = Image.new("RGBA", (W, H), BG + (255,))
    pic1.alpha_composite(Image.open(assets / "splash-plate.png"), (SPLASH_LEFT, SPLASH_TOP))
    pic1.convert("RGB").save(sce / "pic1.png")
    print("plate", style, "glyph", glyph, "splash ghost box", box)


if __name__ == "__main__":
    main()
