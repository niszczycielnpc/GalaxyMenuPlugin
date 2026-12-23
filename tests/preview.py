"""Draws the tabs listed by tests/preview.c. Usage: preview.py <list> <skin dir> <out dir> [background image]"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

FONT = os.environ.get("PREVIEW_FONT", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
pages, page = {}, None
for line in open(sys.argv[1], encoding="utf-8"):
    line = line.rstrip("\n")
    if line.startswith("PAGE "):
        page = pages.setdefault(int(line[5:]), [])
    elif page is not None:
        page.append(line.split("|", 11))

images, fonts = {}, {}
for number, items in pages.items():
    if len(sys.argv) > 4:
        canvas = Image.open(sys.argv[4]).convert("RGBA").resize((1920, 1080))
    else:
        canvas = Image.new("RGBA", (1920, 1080), (26, 34, 58, 255))
    clipped = []
    for kind, image, x, y, w, h, r, g, b, a, size, text in items:
        x, y, w, h = float(x), float(y), float(w), float(h)
        color = (int(r), int(g), int(b), int(a))
        layer = Image.new("RGBA", canvas.size)
        if kind == "0":
            key = (image, round(w), round(h))
            if key not in images:
                images[key] = Image.open(f"{sys.argv[2]}/{int(image):02d}.png").convert("RGBA").resize(key[1:], Image.LANCZOS)
            layer.paste(images[key], (round(x), round(y)))
        elif kind == "1":
            ImageDraw.Draw(layer).rectangle((x, y, x + w, y + h), fill=color)
        else:
            size = int(float(size))
            font = fonts.setdefault(size, ImageFont.truetype(FONT, size))
            shown = text
            while shown and font.getlength(shown) > w:
                shown = shown[:-1]
            if shown != text:
                clipped.append(text)
            ImageDraw.Draw(layer).text((x, y), shown, font=font, fill=color)
        canvas = Image.alpha_composite(canvas, layer)
    canvas.convert("RGB").save(f"{sys.argv[3]}/tab{number}.png")
    print("tab", number, "too long:", clipped)
