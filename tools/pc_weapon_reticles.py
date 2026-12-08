#!/usr/bin/env python3
"""Makes the high-res reticles of Halo PC's own weapons' (the fuel rod gun's
reticle and its zoomed one: hud_reticles bitmaps 12 and 13, which the Xbox's
sheet has not got) from their hand-made vector redraws in port/assets/hud/svg,
for the Custom Edition maps' stock sheet (64 texels a reticle: ce_layout.json,
custom_edition.json) and Halo PC's own maps' (256: pc_layout.json).

    python tools/pc_weapon_reticles.py --ce-map digsite_maps/swampthing.map \\
        --pc-bitmaps <Halo PC>/maps/bitmaps.map

--ce-map: a Custom Edition map that holds the stock sheet itself (one of
a Digsite map converted from MCC), or a Custom Edition bitmaps.map; --pc-bitmaps: Halo PC's
bitmaps.map. Only their pixels' fingerprints are kept (the CRCs the game
checks a Custom Edition map's sheet against), never the pixels.

Needs rsvg-convert, Pillow and NumPy.
"""

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ce_hud_signatures  # noqa: E402
import hud_assets  # noqa: E402

ASSETS = hud_assets.ASSETS
TAG = "ui\\hud\\bitmaps\\combined\\hud_reticles"
# the bitmaps: each its redraw (in port/assets/hud/svg, 64 units square)
RETICLES = {12: "pc_weapons__hud_reticles__12.svg", 13: "pc_weapons__hud_reticles__13.svg"}
# the textures' size: 8x the Custom Edition sheet's 64, twice Halo PC's 256
TEXTURE = 512


def tag_item(path: Path) -> tuple:
    """The file's bytes and the sheet's tag data, with its bitmaps' block
    made relative to it (as ce_hud_signatures.fingerprint reads it)."""
    data = path.read_bytes()
    kind = struct.unpack_from("<I", data, 0)[0]
    if kind in (1, 2, 3):
        # (a resource map: bitmaps.map)
        _, names, index, count = struct.unpack_from("<4I", data, 0)
        for entry in range(count):
            name, size, offset = struct.unpack_from("<3I", data, index + entry * 12)
            end = data.index(b"\0", names + name)
            if data[names + name:end].decode("latin1") == TAG:
                return data, data[offset:offset + size]
        raise SystemExit(f"{path}: no {TAG}")
    # (a Custom Edition map, version 609, its tags in place)
    base = 0x40440000
    offset, size = struct.unpack_from("<II", data, 0x10)
    tags = data[offset:offset + size]
    array, _, _, count = struct.unpack_from("<4I", tags, 0)
    for entry in range(count):
        record = tags[array - base + entry * 32:array - base + entry * 32 + 32]
        name_pointer, data_pointer, external = struct.unpack_from("<III", record, 16)
        end = tags.index(b"\0", name_pointer - base)
        if record[:4][::-1] == b"bitm" and tags[name_pointer - base:end].decode("latin1") == TAG:
            if external:
                raise SystemExit(f"{path}: its {TAG} is in bitmaps.map: give that instead")
            item = bytearray(tags[data_pointer - base:])
            bitmaps = struct.unpack_from("<I", item, 0x64)[0]
            # (the bitmaps' block, at its address in the tags: copied after a
            # header whose block pointer is relative)
            count_ = struct.unpack_from("<I", item, 0x60)[0]
            block = tags[bitmaps - base:bitmaps - base + count_ * 48]
            header = bytearray(0x68)
            struct.pack_into("<II", header, 0x60, count_, 0x68)
            return data, bytes(header) + block
    raise SystemExit(f"{path}: no {TAG}")


def render(svg: Path) -> np.ndarray:
    """The redraw at the texture's size, premultiplied white (the reticles'
    recipe: their color their coverage)."""
    texels = hud_assets.render_svg(svg, TEXTURE / 64)
    if texels.shape[:2] != (TEXTURE, TEXTURE):
        raise SystemExit(f"{svg.name}: rendered {texels.shape[1]}x{texels.shape[0]}")
    return hud_assets.recipe(texels, "alpha")


def write_listing(path: Path, value: dict) -> None:
    """custom_edition.json as it is written (an entry a line)."""
    path.write_text("{\n" + ",\n".join(" " + json.dumps(key) + ": " + (
        "[\n" + ",\n".join("  " + json.dumps(entry) for entry in item) + "\n ]" if isinstance(item, list)
        else json.dumps(item)) for key, item in value.items()) + "\n}\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--ce-map", required=True)
    parser.add_argument("--pc-bitmaps", required=True)
    arguments = parser.parse_args()
    ce_data, ce_item = tag_item(Path(arguments.ce_map))
    pc_data, pc_item = tag_item(Path(arguments.pc_bitmaps))
    ce_layout = json.loads((ASSETS / "ce_layout.json").read_text())
    pc_layout = json.loads((ASSETS / "pc_layout.json").read_text())
    listing = json.loads((ASSETS / "custom_edition.json").read_text())
    for bitmap, svg in RETICLES.items():
        ce = ce_hud_signatures.fingerprint(ce_data, ce_item, bitmap)
        pc = ce_hud_signatures.fingerprint(pc_data, pc_item, bitmap)
        if (ce["width"], ce["height"]) != (64, 64) or (pc["width"], pc["height"]) != (256, 256):
            raise SystemExit(f"bitmap {bitmap}: {ce['width']}x{ce['height']} and {pc['width']}x{pc['height']}, "
                             "not the stock 64 and 256")
        image = render(ASSETS / "svg" / svg)
        cell = {"svg": svg, "kind": "alpha", "to": [0, 0, 64, 64]}
        ce_name, pc_name = f"ce_hud_reticles__{bitmap}", f"pc_hud_reticles__{bitmap}"
        ce_entry = dict(name=ce_name, tag=TAG, bitmap=bitmap, width=64, height=64, scale=TEXTURE // 64,
                        format="a8r8g8b8", ce_only=True, size=ce["size"], crc=ce["crc"], cells=[cell])
        pc_entry = dict(name=pc_name, tag=TAG, bitmap=bitmap, width=256, height=256, scale=TEXTURE // 256,
                        crc=pc["crc"], halo_pc_only=True, cells=[cell])
        ce_layout["assets"] = [entry for entry in ce_layout["assets"] if entry["name"] != ce_name] + [ce_entry]
        pc_layout["assets"] = [entry for entry in pc_layout["assets"] if entry["name"] != pc_name] + [pc_entry]
        listing["assets"] = [entry for entry in listing["assets"]
                             if (entry["tag"], entry["bitmap"]) != (TAG, bitmap)] + [
            {"tag": TAG, "bitmap": bitmap} | {key: ce[key] for key in ("width", "height", "size", "crc")} |
            {"replacement": ce_name}]
        for name in (ce_name, pc_name):
            Image.fromarray(image, "RGBA").save(ASSETS / f"{name}.png", optimize=True)
            print(f"{name}.png: {TEXTURE}x{TEXTURE}")
    (ASSETS / "ce_layout.json").write_text(json.dumps(ce_layout, indent=1) + "\n")
    write_listing(ASSETS / "pc_layout.json", pc_layout)
    write_listing(ASSETS / "custom_edition.json", listing)


if __name__ == "__main__":
    main()
