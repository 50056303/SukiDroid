# SPDX-License-Identifier: GPL-3.0-or-later

# /// script
# requires-python = ">=3.11"
# ///
"""Writes SukiDroid's picture, a white cat's head with pink ears, a heart for a nose and
blushing cheeks, in the forms it is used in:

  app/res/drawable/ic_launcher_foreground.xml   the launcher icon (on @color/ic_launcher_background)
  app/res/drawable/ic_launcher_monochrome.xml   one colour for themed icons: the eyes, the nose
                                                and the insides of the ears are holes
  assets/sukidroid-logo.svg                     the same picture for the web
  assets/sukidroid-boot.svg                     the boot animation's idle for the web: an animated
                                                SVG (SMIL, no script, so it also runs in an <img>)

The shapes and numbers are those of
app/src/io/github/castorifet/sukidroid/BootAnimation.java, in its units (the head 204 wide,
x = 0 its middle, y grows downwards); change them there and here together.

usage: uv run tools/gen_logo.py      (from anywhere; writes into the repository)
"""
import os

WHITE, EAR, DARK, NOSE, CHEEK, HEART = "#FFF8FB", "#FFA6C9", "#4A2C3D", "#E8508A", "#FFC9DC", "#FF7EB0"
BACKGROUND = "#E8508A"  # the launcher icon's, @color/ic_launcher_background

# The picture reaches from TOP to BOTTOM.
TOP, BOTTOM = -132, 84
# The head: round, wider at the cheeks.
HEAD = ("M0,-72C56,-72 100,-40 102,6C104,52 60,84 0,84"
        "C-60,84 -104,52 -102,6C-100,-40 -56,-72 0,-72Z")
# The left ear, and its pink inside; the right ones are these mirrored.
EAR_OUT = [(-98, -10), (-90, -112), ((-89, -128), (-78, -132), (-68, -122)), (-24, -66)]
EAR_IN = [(-82, -44), (-78, -98), ((-77, -108), (-70, -110), (-64, -104)), (-40, -72)]
EYE_X, EYE_Y, EYE_W, EYE_H = 40, 2, 11, 14
SPARKLE_X, SPARKLE_Y, SPARKLE = 4, -5, 3.6  # from the eye's middle
NOSE_Y, NOSE_SIZE = 28, 10
MOUTH = "M0,36L0,43M-15,42C-12,51 -3,52 0,43C3,52 12,51 15,42"
MOUTH_WIDTH = 4
CHEEK_X, CHEEK_Y, CHEEK_W, CHEEK_H = 64, 30, 13, 8
# A heart two units wide around its middle, clockwise from the dip at the top.
HEART_PATH = [(0, -0.3), ((-0.1, -0.75), (-0.95, -0.85), (-0.95, -0.2)), ((-0.95, 0.25), (-0.4, 0.5), (0, 0.9)),
              ((0.4, 0.5), (0.95, 0.25), (0.95, -0.2)), ((0.95, -0.85), (0.1, -0.75), (0, -0.3))]

# In the icon's 108 x 108 canvas (the launcher shows its middle 72 x 72, masked): the
# picture's middle at the canvas's, 0.24 dp to a unit.
UNIT = 0.24
MIDDLE_Y = (TOP + BOTTOM) / 2


def n(v):
    """A number as short as it can be written."""
    return f"{round(v, 3):g}"


def pt(p, mirror=False, dx=0, dy=0, s=1):
    return f"{n((-p[0] if mirror else p[0]) * s + dx)},{n(p[1] * s + dy)}"


def path(points, mirror=False, dx=0, dy=0, s=1):
    """A closed path: a start, then lines to points and cubics to (control, control, end) triples."""
    out = "M" + pt(points[0], mirror, dx, dy, s)
    for p in points[1:]:
        if isinstance(p[0], tuple):
            out += "C" + " ".join(pt(q, mirror, dx, dy, s) for q in p)
        else:
            out += "L" + pt(p, mirror, dx, dy, s)
    return out + "Z"


def ears(points):
    return path(points) + path(points, mirror=True)


def ellipse(cx, cy, rx, ry):
    return (f"M{n(cx - rx)},{n(cy)}A{n(rx)},{n(ry)} 0 1 0 {n(cx + rx)},{n(cy)}"
            f"A{n(rx)},{n(ry)} 0 1 0 {n(cx - rx)},{n(cy)}Z")


def pair(x, y, rx, ry):
    return ellipse(-x, y, rx, ry) + ellipse(x, y, rx, ry)


EYES = pair(EYE_X, EYE_Y, EYE_W, EYE_H)
SPARKLES = ellipse(-EYE_X + SPARKLE_X, EYE_Y + SPARKLE_Y, SPARKLE, SPARKLE) + \
    ellipse(EYE_X + SPARKLE_X, EYE_Y + SPARKLE_Y, SPARKLE, SPARKLE)
CHEEKS = pair(CHEEK_X, CHEEK_Y, CHEEK_W, CHEEK_H)
NOSE_PATH = path(HEART_PATH, dy=NOSE_Y, s=NOSE_SIZE)


# ---- Android vector drawables ----

def fill(color, d, even_odd=False):
    rule = ' android:fillType="evenOdd"' if even_odd else ""
    return f'<path android:fillColor="{color}"{rule} android:pathData="{d}" />'


def stroke(color, d, width):
    return (f'<path android:strokeColor="{color}" android:strokeWidth="{n(width)}" android:strokeLineCap="round" '
            f'android:strokeLineJoin="round" android:pathData="{d}" />')


def drawable(what, paths):
    body = "\n".join("        " + p for p in paths)
    return f"""<?xml version="1.0" encoding="utf-8"?>
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Written by tools/gen_logo.py: SukiDroid's cat, {what}. -->
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="108dp"
    android:height="108dp"
    android:viewportWidth="108"
    android:viewportHeight="108">
    <group
        android:translateX="54"
        android:translateY="{n(54 - MIDDLE_Y * UNIT)}"
        android:scaleX="{n(UNIT)}"
        android:scaleY="{n(UNIT)}">
{body}
    </group>
</vector>
"""


def foreground():
    return drawable("in its colours", [
        fill(WHITE, ears(EAR_OUT)), fill(EAR, ears(EAR_IN)), fill(WHITE, HEAD), fill(CHEEK, CHEEKS),
        fill(DARK, EYES), fill(WHITE, SPARKLES), fill(NOSE, NOSE_PATH), stroke(DARK, MOUTH, MOUTH_WIDTH),
    ])


def monochrome():
    # The insides of the ears are holes in the ears, the eyes and the nose holes in the head.
    return drawable("in one colour", [
        fill(WHITE, ears(EAR_OUT) + ears(EAR_IN), True), fill(WHITE, HEAD + EYES + NOSE_PATH, True),
    ])


# ---- SVG ----

def svg_fill(color, d):
    return f'<path fill="{color}" d="{d}"/>'


def svg(label, background, body):
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="-200 -200 400 400" width="400" height="400" role="img" aria-label="{label}">
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Written by tools/gen_logo.py. -->
<title>{label}</title>
<rect x="-200" y="-200" width="400" height="400" rx="88" fill="{background}"/>
<g transform="translate(0 {n(-MIDDLE_Y)}) scale(1.3)">
{body}
</g>
</svg>
"""


def face(eyes=None, nose=None):
    return "\n".join([
        svg_fill(WHITE, ears(EAR_OUT)), svg_fill(EAR, ears(EAR_IN)), svg_fill(WHITE, HEAD), svg_fill(CHEEK, CHEEKS),
        eyes or (svg_fill(DARK, EYES) + svg_fill(WHITE, SPARKLES)),
        nose or svg_fill(NOSE, NOSE_PATH),
        f'<path fill="none" stroke="{DARK}" stroke-width="{MOUTH_WIDTH}" stroke-linecap="round" '
        f'stroke-linejoin="round" d="{MOUTH}"/>',
    ])


def logo_svg():
    return svg("SukiDroid: a white cat's head with pink ears and a heart for a nose", BACKGROUND, face())


def boot_svg():
    """The cat as the boot animation leaves it, blinking and sending up a heart, in a loop of four seconds."""
    blink = ('<animateTransform attributeName="transform" type="scale" dur="4s" repeatCount="indefinite" '
             'keyTimes="0;0.7;0.725;0.75;1" values="1 1;1 1;1 0.08;1 1;1 1"/>')
    eyes = (f'<g transform="translate(0 {EYE_Y})"><g>{blink}<g transform="translate(0 {-EYE_Y})">'
            f'{svg_fill(DARK, EYES)}{svg_fill(WHITE, SPARKLES)}</g></g></g>')
    beat = ('<animateTransform attributeName="transform" type="scale" dur="4s" repeatCount="indefinite" '
            'keyTimes="0;0.05;0.1;0.15;1" values="1;1.3;1;1.15;1"/>')
    nose = (f'<g transform="translate(0 {NOSE_Y})"><g>{beat}<g transform="translate(0 {-NOSE_Y})">'
            f'{svg_fill(NOSE, NOSE_PATH)}</g></g></g>')
    heart = (f'<g opacity="0"><animate attributeName="opacity" dur="4s" repeatCount="indefinite" '
             f'keyTimes="0;0.05;0.12;0.3;0.45;1" values="0;0;1;1;0;0"/>'
             f'<g><animateTransform attributeName="transform" type="translate" dur="4s" repeatCount="indefinite" '
             f'keyTimes="0;0.05;0.45;1" values="0 -70;0 -70;8 -175;8 -175"/>'
             f'{svg_fill(HEART, path(HEART_PATH, s=24))}</g></g>')
    return svg("SukiDroid boot animation: a cat blinks and sends up a heart", "#000000", face(eyes, nose) + "\n" + heart)


def shortcut_settings():
    """The settings shortcut's icon: a gear in the cat's white on the icon's pink."""
    return f"""<?xml version="1.0" encoding="utf-8"?>
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Written by tools/gen_logo.py: the settings shortcut's icon, a gear on the launcher icon's pink. -->
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="48dp"
    android:height="48dp"
    android:viewportWidth="24"
    android:viewportHeight="24">
    <path
        android:fillColor="{BACKGROUND}"
        android:pathData="M0,12a12,12 0 1,0 24,0a12,12 0 1,0 -24,0z" />
    <group
        android:pivotX="12"
        android:pivotY="12"
        android:scaleX="0.75"
        android:scaleY="0.75">
        <path
            android:fillColor="{WHITE}"
            android:pathData="{GEAR}" />
    </group>
</vector>
"""


# Material's settings gear (Apache-2.0), 24 x 24.
GEAR = ("M19.14,12.94c0.04,-0.3 0.06,-0.61 0.06,-0.94c0,-0.32 -0.02,-0.64 -0.07,-0.94l2.03,-1.58c0.18,-0.14 0.23,-0.41 "
        "0.12,-0.61l-1.92,-3.32c-0.12,-0.22 -0.37,-0.29 -0.59,-0.22l-2.39,0.96c-0.5,-0.38 -1.03,-0.7 -1.62,-0.94L14.4,2.81"
        "c-0.04,-0.24 -0.24,-0.41 -0.48,-0.41h-3.84c-0.24,0 -0.43,0.17 -0.47,0.41L9.25,5.35C8.66,5.59 8.12,5.92 7.63,6.29"
        "L5.24,5.33c-0.22,-0.08 -0.47,0 -0.59,0.22L2.74,8.87C2.62,9.08 2.66,9.34 2.86,9.48l2.03,1.58C4.84,11.36 4.8,11.69 "
        "4.8,12s0.02,0.64 0.07,0.94l-2.03,1.58c-0.18,0.14 -0.23,0.41 -0.12,0.61l1.92,3.32c0.12,0.22 0.37,0.29 0.59,0.22"
        "l2.39,-0.96c0.5,0.38 1.03,0.7 1.62,0.94l0.36,2.54c0.05,0.24 0.24,0.41 0.48,0.41h3.84c0.24,0 0.44,-0.17 0.47,-0.41"
        "l0.36,-2.54c0.59,-0.24 1.13,-0.56 1.62,-0.94l2.39,0.96c0.22,0.08 0.47,0 0.59,-0.22l1.92,-3.32c0.12,-0.22 "
        "0.07,-0.47 -0.12,-0.61L19.14,12.94zM12,15.6c-1.98,0 -3.6,-1.62 -3.6,-3.6s1.62,-3.6 3.6,-3.6s3.6,1.62 3.6,3.6"
        "S13.98,15.6 12,15.6z")


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    os.makedirs(os.path.join(root, "assets"), exist_ok=True)
    for name, text in [
        ("assets/sukidroid-logo.svg", logo_svg()),
        ("assets/sukidroid-boot.svg", boot_svg()),
        ("app/res/drawable/ic_launcher_foreground.xml", foreground()),
        ("app/res/drawable/ic_launcher_monochrome.xml", monochrome()),
        ("app/res/drawable/ic_shortcut_settings.xml", shortcut_settings()),
    ]:
        with open(os.path.join(root, name), "w") as f:
            f.write(text)


if __name__ == "__main__":
    main()
