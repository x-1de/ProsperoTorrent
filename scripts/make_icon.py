#!/usr/bin/env python3
"""Draws packaging/icon0.png (512x512). Needs Pillow and numpy; the result is committed."""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

S = 2048
y, x = np.mgrid[0:S, 0:S] / S
a, b, c = np.array([16, 22, 58]), np.array([42, 84, 232]), np.array([134, 72, 236])
t = np.clip((x * .55 + y * .75), 0, 1.2)[..., None] / 1.2
bg = a * (1 - t) ** 1.4 + (b * (1 - x[..., None]) + c * x[..., None]) * t
img = Image.fromarray(np.clip(bg, 0, 255).astype("uint8")).convert("RGBA")
glow = Image.new("RGBA", (S, S))
ImageDraw.Draw(glow).ellipse([S * .2, S * .16, S * .8, S * .76], fill=(120, 160, 255, 90))
img = Image.alpha_composite(img, glow.filter(ImageFilter.GaussianBlur(S * .09)))
d = ImageDraw.Draw(img)
w = int(S * .045)
box = [S * .2, S * .2, S * .8, S * .8]
d.arc(box, 0, 360, fill=(255, 255, 255, 60), width=w)
over = Image.new("RGBA", (S, S))
o = ImageDraw.Draw(over)
o.arc(box, -90, 150, fill=(255, 255, 255, 255), width=w)
for ang in (-90, 150):
    r = S * .3 - w / 2
    cx, cy = S / 2 + r * np.cos(np.radians(ang)), S / 2 + r * np.sin(np.radians(ang))
    o.ellipse([cx - w / 2, cy - w / 2, cx + w / 2, cy + w / 2], fill="white")
o.rounded_rectangle([S * .47, S * .33, S * .53, S * .6], S * .03, fill="white")
o.line([(S * .39, S * .51), (S * .5, S * .62), (S * .61, S * .51)], fill="white", width=int(S * .06), joint="curve")
for px, py in ((.39, .51), (.61, .51)):
    o.ellipse([S * (px - .03), S * (py - .03), S * (px + .03), S * (py + .03)], fill="white")
Image.alpha_composite(img, over).convert("RGB").resize((512, 512), Image.LANCZOS).save(sys.argv[1], optimize=True)
