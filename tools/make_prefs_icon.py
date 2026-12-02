#!/usr/bin/env python3
"""
make_prefs_icon -- icons/radeonglprefs.info, the tool icon of the RadeonGL
preferences editor (SYS:Prefs/RadeonGL, 2026-12-01).

A raised panel with a graphics card (the board, its chip, the edge
connector) above a slider, in the four stock Workbench pens (0 grey,
1 black, 2 white, 3 blue), drawn as make_radeonstat_icon.py draws
RadeonStat's: "the card, set". Workbench highlights it by complementing.
No Tool Types shipped; the Installer adds GUIDE (where RadeonGL.guide went).

SUPERSEDED 2026-12-02: icons/radeonglprefs.info is now Mason's artwork
(GlowIcon, stack 16384, no Tool Types); this placeholder generator refuses
to overwrite it without --force.

    python3 -I tools/make_prefs_icon.py [out.info]
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from amiga_icon import Canvas, write_info, WBTOOL

GREY, BLACK, WHITE, BLUE = 0, 1, 2, 3
W, H = 46, 28


def recessed(c, x0, y0, x1, y1):
    """A recessed frame, as the system draws them."""
    c.hline(x0, x1 - 1, y0, BLACK)
    c.vline(x0, y0, y1, BLACK)
    c.hline(x0 + 1, x1, y1, WHITE)
    c.vline(x1, y0, y1, WHITE)


def raised(c, x0, y0, x1, y1):
    c.hline(x0, x1 - 1, y0, WHITE)
    c.vline(x0, y0, y1 - 1, WHITE)
    c.hline(x0, x1, y1, BLACK)
    c.vline(x1, y0, y1, BLACK)


def make():
    c = Canvas(W, H, bg=GREY)
    # the panel, raised (two-pixel sides, as RadeonStat's)
    c.hline(0, W - 2, 0, WHITE)
    c.vline(0, 0, H - 1, WHITE)
    c.vline(1, 0, H - 2, WHITE)
    c.hline(1, W - 1, H - 1, BLACK)
    c.vline(W - 1, 0, H - 1, BLACK)
    c.vline(W - 2, 1, H - 1, BLACK)
    # the card: a blue board, the chip in black with a white edge, the
    # edge connector's fingers along the bottom, the bracket at the left
    bx0, by0, bx1, by1 = 8, 3, 39, 15
    c.fill_rect(bx0, by0, bx1, by1, BLUE)
    c.vline(bx0 - 2, by0 - 1, by1 + 2, BLACK)          # the bracket
    c.vline(bx0 - 3, by0 - 1, by1 + 2, WHITE)
    c.fill_rect(20, 5, 29, 12, BLACK)                  # the chip
    c.hline(20, 29, 5, WHITE)
    c.vline(20, 5, 12, WHITE)
    for x in range(12, 37, 2):                         # the fingers
        c.vline(x, by1 + 1, by1 + 2, WHITE)
    c.fill_rect(32, 6, 36, 8, GREY)                    # two small parts
    c.fill_rect(11, 6, 15, 8, GREY)
    # the slider: a recessed track, the knob raised
    recessed(c, 5, 20, W - 6, 23)
    c.fill_rect(6, 21, 27, 22, BLUE)
    raised(c, 28, 19, 33, 24)
    c.fill_rect(29, 20, 32, 23, GREY)
    return c


def keep_artwork(path):
    """2026-12-02: the committed icon is Mason's artwork (GlowIcon images in
    a FORM tail), not this generator's placeholder. Refuse to overwrite it
    without --force."""
    try:
        data = open(path, "rb").read()
    except OSError:
        return False
    if b"FORM" in data and "--force" not in sys.argv:
        print("%s is Mason's artwork (it has GlowIcon images): not overwritten "
              "(--force to replace it with the placeholder)" % path)
        return True
    return False


def main():
    args = [a for a in sys.argv[1:] if a != "--force"]
    out = args[0] if args else "icons/radeonglprefs.info"
    if keep_artwork(out):
        sys.exit(1)
    write_info(out, make(), do_type=WBTOOL, stack=16384)
    print("wrote %s" % out)


if __name__ == "__main__":
    main()
