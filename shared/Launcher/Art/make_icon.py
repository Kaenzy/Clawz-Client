"""Draws clawz.ico: the client's logo (Ui::CatHead), a white cat head on the accent tile.
Usage: python -P shared/Launcher/Art/make_icon.py
       ... make_icon.py square <file.png>   1024 x 1024, color up to the edges, for sites that cut the corners themselves (Discord)"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

SQUARE = sys.argv[1:2] == ["square"]
N = 4096 if SQUARE else 1024
im = Image.new("RGBA", (N, N), (163, 135, 255, 255) if SQUARE else (0, 0, 0, 0))
d = ImageDraw.Draw(im)
if not SQUARE:
    d.rounded_rectangle((24, 24, N - 24, N - 24), 230, fill=(163, 135, 255, 255))
P = lambda x, y: (N / 2 + x * N * 0.86, N / 2 + y * N * 0.86)
head, face = (255, 255, 255, 255), (43, 31, 74, 255)
for side in (-1, 1):
    d.polygon([P(side * .40, .02), P(side * .34, -.40), P(side * .06, -.17)], fill=head)
d.ellipse((*P(-.42, -.24), *P(.42, .42)), fill=head)
for side in (-1, 1):
    d.ellipse((*P(side * .17 - .058, .022), *P(side * .17 + .058, .138)), fill=face)
d.polygon([P(-.05, .165), P(.05, .165), P(0, .215)], fill=face)
if SQUARE:
    im.convert("RGB").resize((1024, 1024), Image.LANCZOS).save(sys.argv[2])
else:
    im.save(Path(__file__).resolve().parent / "clawz.ico", sizes=[(s, s) for s in (16, 20, 24, 32, 48, 64, 128, 256)])
