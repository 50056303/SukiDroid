# SPDX-License-Identifier: GPL-3.0-or-later

# /// script
# requires-python = ">=3.11"
# ///
"""Writes the icons SukiDroid draws as shapes, a cat's head with a heart for a nose:

  app/res/drawable/ic_launcher_monochrome.xml   the launcher icon in one colour, for themed
                                                icons (the picture itself, tools/gen_art.py, is
                                                the icon in colour): the eyes, the nose and the
                                                insides of the ears are holes
  app/res/drawable/ic_shortcut_settings.xml     the settings shortcut's icon

The cat's units: the head 204 wide, x = 0 its middle, y grows downwards.

usage: uv run tools/gen_logo.py      (from anywhere; writes into the repository)
"""
import os

WHITE = "#FFF8FB"
BACKGROUND = "#E8508A"  # the shortcut's, as @color/ic_launcher_background

# The picture reaches from TOP to BOTTOM.
TOP, BOTTOM = -132, 84
# The head: round, wider at the cheeks.
HEAD = ("M0,-72C56,-72 100,-40 102,6C104,52 60,84 0,84"
        "C-60,84 -104,52 -102,6C-100,-40 -56,-72 0,-72Z")
# The left ear, and its inside; the right ones are these mirrored.
EAR_OUT = [(-98, -10), (-90, -112), ((-89, -128), (-78, -132), (-68, -122)), (-24, -66)]
EAR_IN = [(-82, -44), (-78, -98), ((-77, -108), (-70, -110), (-64, -104)), (-40, -72)]
EYE_X, EYE_Y, EYE_W, EYE_H = 40, 2, 11, 14
NOSE_Y, NOSE_SIZE = 28, 10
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
NOSE_PATH = path(HEART_PATH, dy=NOSE_Y, s=NOSE_SIZE)


# ---- Android vector drawables ----

def fill(color, d, even_odd=False):
    rule = ' android:fillType="evenOdd"' if even_odd else ""
    return f'<path android:fillColor="{color}"{rule} android:pathData="{d}" />'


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


def monochrome():
    # The insides of the ears are holes in the ears, the eyes and the nose holes in the head.
    return drawable("in one colour", [
        fill(WHITE, ears(EAR_OUT) + ears(EAR_IN), True), fill(WHITE, HEAD + EYES + NOSE_PATH, True),
    ])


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
        ("app/res/drawable/ic_launcher_monochrome.xml", monochrome()),
        ("app/res/drawable/ic_shortcut_settings.xml", shortcut_settings()),
    ]:
        with open(os.path.join(root, name), "w") as f:
            f.write(text)


if __name__ == "__main__":
    main()
