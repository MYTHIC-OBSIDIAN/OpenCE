"""Fit the high-res flashlight meter to the Xbox's: its place and fill order.

Run: python tools/hud_meter_fit.py <an Xbox map, e.g. a10.map>
The Xbox maps' high-res unit meters (hud_unit_meters__0.png) drew the
campaign's flashlight meter (cyborg's auxiliary meter: sequence 4, the cell
0,79-130,89) with two differences from the Xbox's:

- its place: it began three quarters of an Xbox texel left of its frame's
  left line (hud_unit_backgrounds__4), where the multiplayer HUD's meter
  (cyborg_mp's, sequence 5, the cell 122,48-252,58, and Halo PC's sheet's,
  laid out from the same redraw) begins on it. It is moved right by 6 of
  the picture's pixels; its size is the redraw's.
- its fill order (blue, which the meter shader compares with the meter's
  value): an even ramp, where the Xbox's (its Y) falls fast over the first
  third of the bar and slowly over the rest, so that the bar's end moved at
  another pace from the stock HUD's. Each covered texel takes the Xbox's
  value at the same place, read from the map given.

Edge colours and coverage are made again as hud_assets.build_asset makes
them. Nothing outside the cell changes. Run again, it does nothing.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

import hud_assets

PICTURE = "hud_unit_meters__0"
SCALE = 8
TAG = "ui\\hud\\bitmaps\\combined\\hud_unit_meters"
# (the cell, in Xbox texels; the redraw's shape's bounds as drawn, in the
# picture's pixels within the cell; and the move right, in pixels)
CELL = (0, 79, 130, 89)
DRAWN = (132, 16, 922, 56)
MOVE = 6


def bounds(alpha: np.ndarray, threshold: int = 127) -> tuple:
    ys, xs = np.where(alpha > threshold)
    return (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1)


def xbox_fill_order(xbox_map: Path) -> np.ndarray:
    """The Xbox's cell, as Y (fill order) and alpha, in its texels."""
    group = hud_assets.XboxMap(xbox_map).bitmap_group(TAG)
    sheet = hud_assets.decode_bitmap(group["bitmaps"][0])
    left, top, right, bottom = CELL
    return sheet[top:bottom, left:right]


def fit(part: np.ndarray, xbox: np.ndarray) -> np.ndarray:
    moved = np.zeros_like(part)
    moved[:, MOVE:] = part[:, :-MOVE]
    alpha = moved[..., 3]
    blue = moved[..., 2].copy()
    for row in range(alpha.shape[0]):
        covered = np.where(alpha[row] > 0)[0]
        if not len(covered):
            continue
        xbox_row = xbox[row // SCALE]
        texels = np.where(xbox_row[:, 3] > 0)[0]
        if not len(texels):
            raise SystemExit(f"row {row}: no Xbox meter there to take the fill order from")
        # (the Xbox's value at the same place: its texels' centres, held
        # past its ends)
        blue[row, covered] = np.round(np.interp((covered + 0.5) / SCALE, texels + 0.5,
                                                xbox_row[texels, 0].astype(float))).astype(np.uint8)
    result = moved.copy()
    result[..., 2] = np.where(alpha > 0, blue, 0)
    result[..., 1] = 0
    result = hud_assets.bleed(result)
    result[..., 1] = hud_assets.coverage(result[..., 3])
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("map", type=Path, help="an Xbox map, for its hud_unit_meters")
    arguments = parser.parse_args()
    path = hud_assets.ASSETS / f"{PICTURE}.png"
    image = np.asarray(Image.open(path).convert("RGBA")).copy()
    left, top, right, bottom = [value * SCALE for value in CELL]
    part = image[top:bottom, left:right]
    now = bounds(part[..., 3])
    if now == (DRAWN[0] + MOVE, DRAWN[1], DRAWN[2] + MOVE, DRAWN[3]):
        print(f"{PICTURE} {CELL}: fitted already")
        return
    if now != DRAWN:
        raise SystemExit(f"{PICTURE} {CELL}: drawn at {now}, not {DRAWN}: look again")
    image[top:bottom, left:right] = fit(part, xbox_fill_order(arguments.map))
    print(f"{PICTURE} {CELL}: moved {MOVE} pixels right, the Xbox's fill order; now "
          f"{bounds(image[top:bottom, left:right, 3])}")
    Image.fromarray(image, "RGBA").save(path, optimize=True)


if __name__ == "__main__":
    main()
