"""Write synthetic RoQ material fixtures into an isolated openQ4 game profile.

Pass the profile's baseoq4 directory, then run exec roq_hold.cfg in a loaded
test map. Expect two hold passes and one short-read pass.
"""
from pathlib import Path
import struct
import sys


def chunk(kind, payload, flags=0):
    return struct.pack("<HIH", kind, len(payload), flags) + payload


def generate(game):
    header = struct.pack("<HIH", 0x1084, 0xFFFFFFFF, 30)
    info = chunk(0x1001, struct.pack("<4H", 16, 16, 8, 4))
    frame = chunk(0x1011, bytes(2))
    prefix = header + info + frame * 11
    materials, commands = [], []
    for case, tail in (("plain", frame), ("packed", chunk(0x1030, frame, 1)), ("short", frame[:-1])):
        name = "test/roq_" + case
        video = "video/roq_" + case + ".roq"
        materials.append(f"{name}\n{{\n {{\n  videoMap hold {video}\n }}\n}}\n")
        expected = "11 truncated" if case == "short" else "12"
        commands.append(f"rendererRoQHoldSelfTest {name} {video} 600 {expected}\n")
        (game / "video").mkdir(exist_ok=True)
        (game / video).write_bytes(prefix + tail)
    (game / "materials").mkdir(exist_ok=True)
    (game / "materials/roq_hold.mtr").write_text("".join(materials))
    (game / "roq_hold.cfg").write_text("".join(commands))


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
