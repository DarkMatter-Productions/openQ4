"""Generate the shoulder patches for The Awakening's squads that Quake 4 never drew.

python tools/assets/awakening_squad_patches.py [--out DIR] [--preview FILE]

The armoured marine carries two squad patches: decal_rhino on the chest and
decal_rhino2, a squeezed copy laid out for the shoulder. Quake 4 ships patches
for nine squads; The Awakening renamed its own squad from Viper to Falcon and
adds Fox, Atlas, Hades and Razor, none of which has one.

All five patches are rasterised deterministically from their flat-color vector
layers in docs/dev/ui/atlas/scripts/squad-patches.js (one source of truth for
both the UI design atlas and the marine armor decals): a light-gray outer rim,
bold black inner frame, two-tone field and high-contrast graphic squad emblem.

The materials modulate the armour at double strength, so the 128 grey around
each badge leaves the armour unchanged. Output is deterministic: rerunning
reproduces the committed files.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
ATLAS = ROOT / "docs/dev/ui/atlas/scripts/squad-patches.js"
OUT = ROOT / "content/baseoq4/pak3/models/openq4/awakening/marine"
SQUADS = ("falcon", "fox", "atlas", "hades", "razor")
SIZE = 256
SS = 8  # supersampling factor
NEUTRAL = (128, 128, 128)

# The second patch: the first squeezed and turned to fit the shoulder.
# Averaged from the affine fits of Quake 4's raven, wolf and badger pairs; maps
# a point of the first patch to the second.
SECOND = ((0.414, -0.069, 0.0), (0.080, 0.616, 0.0))
SECOND_CENTRE = (127.0, 147.0)


def load_atlas_squads(atlas_path: Path = ATLAS) -> dict:
    """Read the A.SQUADS registry JSON from the design atlas script."""
    text = atlas_path.read_text(encoding="utf-8")
    match = re.search(r"A\.SQUADS\s*=\s*(\{.*?\});", text, re.S)
    if match is None:
        raise ValueError(f"A.SQUADS registry not found in {atlas_path}")
    return json.loads(match.group(1))


def hex_to_rgb(color: str) -> tuple[int, int, int]:
    color = color.lstrip("#")
    return int(color[0:2], 16), int(color[2:4], 16), int(color[4:6], 16)


def parse_evenodd_path(d: str) -> list[list[tuple[float, float]]]:
    """Parse flat polygon subpaths of the form 'M x0 y0 x1 y1 ... Z'."""
    polys: list[list[tuple[float, float]]] = []
    for seg in d.split("Z"):
        seg = seg.strip()
        if not seg:
            continue
        if not seg.startswith("M"):
            raise ValueError(f"Unsupported SVG path segment: {seg[:24]!r}")
        nums = [float(tok) for tok in seg[1:].split()]
        pts = [(nums[i], nums[i + 1]) for i in range(0, len(nums), 2)]
        if len(pts) >= 3:
            polys.append(pts)
    return polys


def render_layers(layers: list[list[str]], size: int = SIZE, ss: int = SS) -> Image.Image:
    """Rasterise flat-color SVG evenodd layers at ss x supersampling over NEUTRAL."""
    dim = size * ss
    img = Image.new("RGB", (dim, dim), NEUTRAL)
    for hex_color, path_data in layers:
        if not path_data:
            continue
        color = hex_to_rgb(hex_color)
        mask = Image.new("1", (dim, dim), 0)
        for pts in parse_evenodd_path(path_data):
            scaled = [(x * ss, y * ss) for x, y in pts]
            sub = Image.new("1", (dim, dim), 0)
            ImageDraw.Draw(sub).polygon(scaled, fill=1)
            mask = ImageChops.logical_xor(mask, sub)
        img.paste(color, (0, 0), mask)
    return img.resize((size, size), Image.LANCZOS)


def second(img: Image.Image) -> Image.Image:
    """The squeezed patch for the shoulder."""
    (a, b, _), (d, e, _) = SECOND
    # Place the badge centre at SECOND_CENTRE: x' = A (x - 128) + centre.
    det = a * e - b * d
    ia, ib = e / det, -b / det
    id_, ie = -d / det, a / det
    cx, cy = SECOND_CENTRE
    # PIL wants the inverse map: output (u, v) -> input (x, y).
    coeffs = (ia, ib, 128 - ia * cx - ib * cy, id_, ie, 128 - id_ * cx - ie * cy)
    big = img.resize((SIZE * 4, SIZE * 4), Image.LANCZOS)
    scaled = (coeffs[0], coeffs[1], coeffs[2] * 4, coeffs[3], coeffs[4], coeffs[5] * 4)
    out = big.transform((SIZE * 4, SIZE * 4), Image.AFFINE, scaled, resample=Image.BICUBIC, fillcolor=NEUTRAL)
    return out.resize((SIZE, SIZE), Image.LANCZOS)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, default=OUT)
    parser.add_argument("--preview", type=Path, help="also write a contact sheet (PNG) of every patch")
    args = parser.parse_args()

    squads = load_atlas_squads()
    args.out.mkdir(parents=True, exist_ok=True)
    sheet = Image.new("RGB", (SIZE * len(SQUADS), SIZE * 2), NEUTRAL)
    for i, name in enumerate(SQUADS):
        entry = squads.get(name)
        if not entry or "layers" not in entry:
            raise ValueError(f"Squad {name!r} has no vector layers in {ATLAS}")
        first = render_layers(entry["layers"])
        other = second(first)
        first.save(args.out / f"decal_{name}.tga", compression="tga_rle")
        other.save(args.out / f"decal_{name}2.tga", compression="tga_rle")
        sheet.paste(first, (i * SIZE, 0))
        sheet.paste(other, (i * SIZE, SIZE))
    if args.preview:
        sheet.save(args.preview)


if __name__ == "__main__":
    main()
