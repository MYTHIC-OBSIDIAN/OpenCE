"""Fit HUD meters of a committed redraw to the Xbox's bounds.

Run: python tools/hud_meter_fit.py
Two of hud_unit_meters' redrawn meters (the flashlight's, and the thin bar
beside the shield's) were drawn about a texel short of the Xbox's at each
end and edge, so that in game they sat inside their frames off centre
(their frames' redraws fill the Xbox's frames). Each one's shape is
stretched to the Xbox meter's bounds within its own cell, its fill order
(the grey) with it; its edge colours and coverage are made again as
hud_assets.build_asset makes them. Nothing else of the picture changes.
The bounds are the Xbox's (ui\\hud\\bitmaps\\combined\\hud_unit_meters of
any map: the same texels on every Xbox map), in its texels.
"""
import numpy as np
from PIL import Image

import hud_assets

# (the picture, its scale, and per meter: its cell, the redraw's shape's
# bounds as drawn, in the picture's pixels, and the Xbox's, in its texels)
FITS = {
    "hud_unit_meters__0": (8, [
        # (the flashlight's)
        ((0, 79, 130, 89), (132, 16, 922, 56), (16, 1, 117, 8)),
        ((122, 48, 252, 58), (109, 16, 826, 32), (13, 1, 106, 5)),
    ]),
}


def fit(image: np.ndarray, scale: int, cell: tuple, drawn: tuple, xbox: tuple) -> np.ndarray:
    left, top, right, bottom = [value * scale for value in cell]
    part = image[top:bottom, left:right].astype(float)
    target = [value * scale for value in xbox]
    # (the cell's pixel (x, y) is taken from the drawn shape's, its bounds
    # mapped onto the Xbox's)
    sx = (drawn[2] - drawn[0]) / (target[2] - target[0])
    sy = (drawn[3] - drawn[1]) / (target[3] - target[1])
    ox, oy = drawn[0] - target[0] * sx, drawn[1] - target[1] * sy
    picture = Image.fromarray(np.ascontiguousarray(part[..., 3]).astype(np.uint8), "L")
    alpha = np.asarray(picture.transform(picture.size, Image.Transform.AFFINE, (sx, 0, ox, 0, sy, oy),
                                         resample=Image.Resampling.BICUBIC)).astype(np.uint8)
    result = np.zeros(part.shape, np.uint8)
    # (red and blue as they were: the meter's fill order is its blue, which
    # the meter shader reads with alpha; green, its coverage, made again)
    for channel in (0, 2):
        values = Image.fromarray(np.ascontiguousarray(part[..., channel]).astype(np.uint8), "L")
        values = np.asarray(values.transform(values.size, Image.Transform.AFFINE, (sx, 0, ox, 0, sy, oy),
                                             resample=Image.Resampling.NEAREST)).astype(np.uint8)
        result[..., channel] = np.where(alpha > 0, values, 0)
    result[..., 3] = alpha
    result = hud_assets.bleed(result)
    result[..., 1] = hud_assets.coverage(result[..., 3])
    out = image.copy()
    out[top:bottom, left:right] = result
    return out


def bounds(alpha: np.ndarray, threshold: int = 127) -> tuple:
    ys, xs = np.where(alpha > threshold)
    return (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1)


def main() -> None:
    for name, (scale, meters) in FITS.items():
        path = hud_assets.ASSETS / f"{name}.png"
        image = np.asarray(Image.open(path).convert("RGBA")).copy()
        for cell, drawn, xbox in meters:
            left, top, right, bottom = [value * scale for value in cell]
            now = bounds(image[top:bottom, left:right, 3])
            wanted = tuple(value * scale for value in xbox)
            if all(abs(a - b) <= 1 for a, b in zip(now, wanted)):
                print(f"{name} {cell}: fitted already")
                continue
            if now != drawn:
                raise SystemExit(f"{name} {cell}: drawn at {now}, not {drawn}: look again")
            image = fit(image, scale, cell, drawn, xbox)
            print(f"{name} {cell}: {drawn} -> {wanted}, now {bounds(image[top:bottom, left:right, 3])}")
        Image.fromarray(image, "RGBA").save(path, optimize=True)


if __name__ == "__main__":
    main()
