# SPDX-FileCopyrightText: (C) 2026 MKF
# SPDX-License-Identifier: MIT
"""Generates the MKF icon and installer images.

Usage: python make_brand.py <repo root>
The same geometry (64x64 units) is written as SVG for Qt and drawn with
Pillow for the .ico, .icns and installer images.
"""

import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(sys.argv[1])
C1 = (79, 70, 229)  # indigo
C2 = (6, 182, 212)  # cyan
WHITE = (255, 255, 255)

# glyph geometry, 64 x 64 units
LAPTOP = (8, 32, 27, 45)  # screen rect
LAPTOP_BASE = ((6, 49), (29, 49))
MONITOR = (32, 22, 57, 41)
STAND = ((44.5, 41), (44.5, 48))
FOOT = ((38, 49), (51, 49))
ARROW = "M 15 26 C 17 17 26 15 33 16"  # svg only, pillow draws a polyline
ARROW_HEAD = ((29.5, 12.5), (34, 16), (29.5, 19.5))
STROKE = 3.2


def svg(colorful: bool, text_color: str = "") -> str:
    if colorful:
        defs = (
            '<defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1">'
            '<stop offset="0" stop-color="#4f46e5"/><stop offset="1" stop-color="#06b6d4"/>'
            "</linearGradient></defs>"
            '<rect x="2" y="2" width="60" height="60" rx="14" fill="url(#g)"/>'
        )
        color = "#ffffff"
        group = f'<g fill="none" stroke="{color}" stroke-width="{STROKE}" stroke-linecap="round" stroke-linejoin="round">'
    else:
        defs = (
            '<style type="text/css" id="current-color-scheme">.ColorScheme-Text { color: %s; } </style>' % text_color
        )
        group = (
            f'<g class="ColorScheme-Text" fill="none" stroke="currentColor" stroke-width="{STROKE + 0.6:g}" '
            'stroke-linecap="round" stroke-linejoin="round">'
        )
    lx0, ly0, lx1, ly1 = LAPTOP
    mx0, my0, mx1, my1 = MONITOR
    (bx0, by0), (bx1, by1) = LAPTOP_BASE
    (sx0, sy0), (sx1, sy1) = STAND
    (fx0, fy0), (fx1, fy1) = FOOT
    head = " L ".join(f"{x} {y}" for x, y in ARROW_HEAD)
    return (
        '<svg version="1.1" viewBox="0 0 64 64" xmlns="http://www.w3.org/2000/svg">'
        f"{defs}{group}"
        f'<rect x="{lx0}" y="{ly0}" width="{lx1 - lx0}" height="{ly1 - ly0}" rx="2"/>'
        f'<path d="M {bx0} {by0} L {bx1} {by1}"/>'
        f'<rect x="{mx0}" y="{my0}" width="{mx1 - mx0}" height="{my1 - my0}" rx="2"/>'
        f'<path d="M {sx0} {sy0} L {sx1} {sy1} M {fx0} {fy0} L {fx1} {fy1}"/>'
        f'<path d="{ARROW}"/>'
        f'<path d="M {head}"/>'
        "</g></svg>\n"
    )


def bezier(p0, p1, p2, p3, steps=40):
    pts = []
    for i in range(steps + 1):
        t = i / steps
        a = (1 - t) ** 3
        b = 3 * (1 - t) ** 2 * t
        c = 3 * (1 - t) * t**2
        d = t**3
        pts.append((a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0], a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1]))
    return pts


def gradient(size):
    img = Image.new("RGB", (size, size))
    px = img.load()
    for y in range(size):
        for x in range(size):
            t = (x + y) / (2 * (size - 1))
            px[x, y] = tuple(int(C1[i] + (C2[i] - C1[i]) * t) for i in range(3))
    return img


def draw_icon(size: int) -> Image.Image:
    big = size * 4
    s = big / 64
    grad = gradient(256).resize((big, big))
    mask = Image.new("L", (big, big), 0)
    ImageDraw.Draw(mask).rounded_rectangle([2 * s, 2 * s, 62 * s, 62 * s], radius=14 * s, fill=255)
    img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    img.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(img)
    w = round(STROKE * s)

    def line(points):
        pts = [(x * s, y * s) for x, y in points]
        d.line(pts, fill=WHITE, width=w, joint="curve")
        r = w / 2
        for x, y in (pts[0], pts[-1]):
            d.ellipse([x - r, y - r, x + r, y + r], fill=WHITE)

    for rect in (LAPTOP, MONITOR):
        x0, y0, x1, y1 = (v * s for v in rect)
        d.rounded_rectangle([x0, y0, x1, y1], radius=2 * s, outline=WHITE, width=w)
    line(LAPTOP_BASE)
    line(STAND)
    line(FOOT)
    line(bezier((15, 26), (17, 17), (26, 15), (33, 16)))
    line(ARROW_HEAD)
    return img.resize((size, size), Image.LANCZOS)


def font(size, bold=True):
    name = "segoeuib.ttf" if bold else "segoeui.ttf"
    return ImageFont.truetype(f"C:/Windows/Fonts/{name}", size)


def main():
    icons = ROOT / "src/apps/res/icons"
    fqdn = "io.github.denysformiga.mkf"
    for theme, text in (("mkf-dark", "#fcfcfc"), ("mkf-light", "#232629")):
        folder = icons / theme / "apps/64"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / f"{fqdn}.svg").write_text(svg(True), encoding="utf-8", newline="\n")
        (folder / f"{fqdn}-symbolic.svg").write_text(svg(False, text), encoding="utf-8", newline="\n")

    master = draw_icon(1024)
    res = ROOT / "src/apps/res"
    master.save(res / "deskflow.ico", sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (256, 256)])
    # the macOS .icns is made from this PNG at build time with iconutil
    master.save(res / "mkf-icon-1024.png")
    master.save(Path(sys.argv[2]) / "mkf-1024.png") if len(sys.argv) > 2 else None

    # WiX banner 493x58: logo on the right, like the original
    banner = Image.new("RGBA", (493, 58), WHITE + (255,))
    logo = draw_icon(46)
    banner.paste(logo, (493 - 46 - 8, 6), logo)
    banner.save(ROOT / "deploy/windows/wix-banner.png")

    # WiX dialog 493x312: coloured strip of 164 px on the left with the name
    dialog = Image.new("RGBA", (493, 312), WHITE + (255,))
    strip = gradient(256).resize((164, 312))
    dialog.paste(strip, (0, 0))
    logo = draw_icon(72)
    dialog.paste(logo, ((164 - 72) // 2, 70), logo)
    d = ImageDraw.Draw(dialog)
    f = font(34)
    tw = d.textlength("MKF", font=f)
    d.text(((164 - tw) / 2, 160), "MKF", font=f, fill=WHITE)
    f2 = font(12, bold=False)
    for i, line_text in enumerate(("Mouse, Keyboard", "& Files")):
        tw = d.textlength(line_text, font=f2)
        d.text(((164 - tw) / 2, 210 + i * 17), line_text, font=f2, fill=WHITE)
    dialog.save(ROOT / "deploy/windows/wix-dialog.png")

    # DMG background 600x400: app on the left, Applications on the right
    bg = Image.new("RGB", (600, 400), WHITE)
    bg.paste(gradient(256).resize((300, 400)), (0, 0))
    d = ImageDraw.Draw(bg)
    logo = draw_icon(40)
    bg.paste(logo, (24, 22), logo)
    d.text((74, 26), "MKF", font=font(26), fill=WHITE)
    d.rounded_rectangle([67, 117, 227, 277], radius=14, fill=(244, 244, 246))
    d.rounded_rectangle([373, 117, 533, 277], radius=14, fill=(244, 244, 246), outline=(220, 220, 224))
    text = "Arraste para Aplicativos para instalar."
    f3 = font(13, bold=False)
    tw = d.textlength(text, font=f3)
    d.text(((300 - tw) / 2, 305), text, font=f3, fill=WHITE)
    # arrow between the two boxes
    d.line([(240, 197), (355, 197)], fill=(79, 70, 229), width=6)
    d.polygon([(362, 197), (346, 186), (346, 208)], fill=(79, 70, 229))
    bg.save(ROOT / "deploy/mac/dmg-background.tiff")


if __name__ == "__main__":
    main()
