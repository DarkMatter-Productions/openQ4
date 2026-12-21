"""Build the original turret nose in the expansion's muzzle joint space.

The hexagonal muzzle is the spindle. Its axis is 0.04 left and 0.17 up
from the joint, its corners are 1.55 units out and its end is at +0.04.
The socket keys into the receiver and the cage revolves about local X.
"""
from math import cos, sin, tau
from pathlib import Path
from struct import pack


MATERIAL = "models/openq4/awakening/turret_strogg/rotary"
OUTPUT = Path(__file__).resolve().parents[3] / "content/baseoq4/pak3" / Path(MATERIAL).parent
STEEL, TUBE, BLACK, EDGE, PAINT, BRONZE, SOOT, OCHRE = range(8)


class Part:
    def __init__(self):
        self.points = []
        self.uv = []
        self.faces = []

    def turn(self, profile, sides=24, centre=(0, 0), start=0, sweep=tau):
        """Revolve (axial position, radius, finish to next ring) clockwise in section."""
        for (x, r, finish), (end, radius, _) in zip(profile, profile[1:]):
            base = len(self.points)
            for i in range(sides + 1):
                t = i / sides
                a = start + sweep * t
                u = 0.02 + 0.96 * t * min(1, max(r, radius) * sweep / 16)
                for at, size, v in ((x, r, 0.10), (end, radius, 0.90)):
                    self.points.append((at, centre[0] + size * cos(a), centre[1] + size * sin(a)))
                    self.uv.append((u, 1 - (finish + v) / 8))
                if i:
                    j = base + 2 * (i - 1)
                    if r:
                        self.faces.append((j, j + 2, j + 1))
                    if radius:
                        self.faces.append((j + 1, j + 2, j + 3))
        if sweep < tau:
            # Close both cheeks of the raised keys down to the housing.
            for angle, reverse in ((start, False), (start + sweep, True)):
                base = len(self.points)
                for x, r, _ in profile:
                    self.points.append((x, r * cos(angle), r * sin(angle)))
                    self.uv.append((0.5 + x / 24, 1 - (SOOT + r - 2.40) / 8))
                for i in range(1, len(profile) - 1):
                    tri = (base, base + i, base + i + 1)
                    self.faces.append(tri[::-1] if reverse else tri)

    def lwo(self):
        """One triangulated LightWave layer, with one UV set and one material."""
        def chunk(tag, data):
            return tag + pack(">I", len(data)) + data + bytes(len(data) % 2)

        name = MATERIAL.encode("ascii") + b"\0"
        name += bytes(len(name) % 2)
        # LightWave swaps Y/Z. Reverse winding so the normals stay outside.
        points = b"".join(pack(">fff", x, z, y) for x, y, z in self.points)
        polys = b"".join(pack(">4H", 3, a, c, b) for a, b, c in self.faces)
        uv = b"".join(pack(">Hff", i, u, v) for i, (u, v) in enumerate(self.uv))
        tags = b"".join(pack(">HH", i, 0) for i in range(len(self.faces)))
        return chunk(b"FORM", b"LWO2"
                     + chunk(b"TAGS", name)
                     + chunk(b"LAYR", pack(">HHfff", 0, 0, 0, 0, 0) + b"Nose\0\0")
                     + chunk(b"PNTS", points)
                     + chunk(b"POLS", b"FACE" + polys)
                     + chunk(b"PTAG", b"SURF" + tags)
                     + chunk(b"VMAP", b"TXUV\0\x02UV\0\0" + uv)
                     + chunk(b"SURF", name + b"\0\0SMAN" + pack(">Hf", 4, 0.65)))


def socket():
    part = Part()
    # A faceted shoulder, red armour and a narrow bearing race.
    part.turn([(-11.65, 1.42, BLACK), (-11.65, 2.68, STEEL), (-11.28, 3.00, EDGE),
               (-11.14, 3.00, STEEL), (-10.77, 3.00, BLACK), (-10.60, 2.83, PAINT),
               (-8.08, 2.83, EDGE), (-7.92, 2.71, BLACK), (-7.92, 2.48, BRONZE),
               (-7.53, 2.48, BLACK), (-7.53, 1.42, None)], 12, start=tau / 24)
    # Raised keys leave dark cooling channels between them. Their skirts
    # terminate inside the shoulder, clear of the moving rear plate.
    for i in range(12):
        a = i * tau / 12
        part.turn([(-10.59, 2.65, BLACK), (-10.43, 3.04, PAINT),
                   (-8.58, 3.04, EDGE), (-8.22, 2.65, None)], 2,
                  start=a - 0.19, sweep=0.38)
    return part


def rotor():
    part = Part()
    # Backplate, sleeve over the old hexagonal tube and recessed spindle cap.
    part.turn([(-7.65, 1.59, BLACK), (-7.65, 2.42, STEEL), (-7.31, 2.93, EDGE),
               (-7.17, 2.93, STEEL), (-6.25, 2.93, EDGE), (-6.09, 2.77, BLACK),
               (-6.09, 1.61, SOOT), (0.24, 1.61, STEEL), (0.44, 1.40, SOOT),
               (0.44, 0.91, EDGE), (0.55, 0.80, STEEL), (0.55, 0.49, BLACK),
               (0.36, 0.49, BLACK), (0.36, 0, None)])
    part.turn([(0.34, 0.35, BRONZE), (0.47, 0.35, EDGE), (0.51, 0.29, SOOT),
               (0.51, 0, None)], 6)
    for i in range(6):
        a = i * tau / 6
        centre = (2.23 * cos(a), 2.23 * sin(a))
        # Each barrel has a thick root, turned tube, heat-darkened tip,
        # chamfered crown and a real recessed bore.
        part.turn([(-6.18, 0.61, STEEL), (-5.47, 0.61, EDGE), (-5.33, 0.51, TUBE),
                   (-0.06, 0.51, SOOT), (0.52, 0.51, STEEL), (0.63, 0.59, SOOT),
                   (1.36, 0.59, EDGE), (1.46, 0.51, STEEL), (1.46, 0.37, TUBE),
                   (1.35, 0.32, BLACK), (-0.44, 0.32, BLACK), (-0.44, 0, None)],
                  12, centre, start=a)
        # One ochre witness mark breaks the sixfold symmetry in motion.
        part.turn([(-1.92, 2.91, BLACK), (-1.81, 3.04, OCHRE if i == 0 else PAINT),
                   (-1.02, 3.04, STEEL), (-0.91, 2.91, None)],
                  3, start=a - 0.31, sweep=0.62)
    part.turn([(-2.20, 1.60, BLACK), (-2.20, 2.84, EDGE), (-2.03, 2.99, STEEL),
               (-0.79, 2.99, EDGE), (-0.65, 2.84, SOOT), (-0.65, 1.60, None)])
    return part


def finishes():
    """Small tiling strips of brushed metal, enamel and worn edge highlights."""
    import numpy as np
    from PIL import Image

    rng = np.random.default_rng(473)
    diffuse, specular = [], []
    for colour, gloss in [((77, 79, 80), 114), ((86, 82, 76), 127), ((13, 12, 12), 14),
                          ((149, 144, 132), 159), ((128, 53, 35), 70), ((151, 96, 44), 130),
                          ((45, 41, 39), 66), ((192, 137, 57), 83)]:
        y = np.linspace(-1, 1, 64)[:, None]
        noise = rng.normal(0, 0.045, (64, 512)) + rng.normal(0, 0.028, (64, 1))
        grain = Image.fromarray(rng.normal(0, 0.095, (8, 78)).astype("f"))
        noise += np.asarray(grain.resize((512, 64), Image.Resampling.BICUBIC))
        value = (1 + noise - 0.29 * np.abs(y) ** 4)[:, :, None]
        diffuse.append(value * colour)
        specular.append(value * gloss)
    for suffix, strips in (("d", diffuse), ("s", specular)):
        field = np.vstack(strips).clip(0, 255).astype("uint8").squeeze()
        Image.fromarray(field).convert("RGB").save(OUTPUT / f"rotary_{suffix}.jpg", quality=96)


if __name__ == "__main__":
    for name, part in (("socket", socket()), ("rotor", rotor())):
        (OUTPUT / f"{name}.lwo").write_bytes(part.lwo())
    finishes()
