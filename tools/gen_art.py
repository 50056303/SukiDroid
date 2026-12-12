# SPDX-License-Identifier: GPL-3.0-or-later

# /// script
# requires-python = ">=3.11"
# dependencies = ["pillow"]
# ///
"""Writes SukiDroid's picture (the silver-haired cat girl of assets/sukidroid-art-source.jpg)
in the forms the app and the web use:

  app/res/drawable-nodpi/ic_launcher_art.jpg   the launcher icon's layer, 108 dp of which the
                                               launcher shows the middle 72 dp: the face and
                                               the ears there, the rest the picture blurred
  app/res/drawable-nodpi/sukidroid_art.jpg     the same square, for the boot screen
                                               (BootAnimation.java draws it in a circle)
  assets/sukidroid-logo.png                    the square in a circle, for the README

The themed icon (one colour) stays the cat's head of tools/gen_logo.py.

usage: uv run tools/gen_art.py      (from anywhere; writes into the repository)
"""
import os

from PIL import Image, ImageDraw, ImageFilter

# The square shown, in the source's pixels: its middle and its side.
MIDDLE_X, MIDDLE_Y, SIDE = 245, 200, 470


def square(im, side, size):
    """The square of `side` source pixels around the middle, `size` pixels wide. Where it
    reaches past the picture, the picture scaled to cover it and blurred shows."""
    w, h = im.size
    k = max(side / w, side / h)
    cover = im.resize((round(w * k) + 2, round(h * k) + 2), Image.LANCZOS).filter(ImageFilter.GaussianBlur(side / 25))
    canvas = Image.new("RGB", (round(side), round(side)))
    canvas.paste(cover, (round((side - cover.width) / 2), round((side - cover.height) / 2)))
    left, top = round(MIDDLE_X - side / 2), round(MIDDLE_Y - side / 2)
    box = (max(0, left), max(0, top), min(w, left + round(side)), min(h, top + round(side)))
    canvas.paste(im.crop(box), (box[0] - left, box[1] - top))
    return canvas.resize((size, size), Image.LANCZOS)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    im = Image.open(os.path.join(root, "assets/sukidroid-art-source.jpg")).convert("RGB")
    nodpi = os.path.join(root, "app/res/drawable-nodpi")
    os.makedirs(nodpi, exist_ok=True)
    # 108 dp at xxxhdpi, the square in its middle 72.
    square(im, SIDE * 1.5, 432).save(os.path.join(nodpi, "ic_launcher_art.jpg"), quality=90, optimize=True)
    square(im, SIDE, 512).save(os.path.join(nodpi, "sukidroid_art.jpg"), quality=90, optimize=True)
    logo = square(im, SIDE, 256).convert("RGBA")
    mask = Image.new("L", (1024, 1024), 0)
    ImageDraw.Draw(mask).ellipse((0, 0, 1023, 1023), fill=255)
    logo.putalpha(mask.resize(logo.size, Image.LANCZOS))
    logo.save(os.path.join(root, "assets/sukidroid-logo.png"), optimize=True)


if __name__ == "__main__":
    main()
