"""Write synthetic RoQ material fixtures into an isolated openQ4 game profile.

Pass the profile's baseoq4 directory, then run exec roq_hold.cfg in a loaded
test map. Expect two hold passes and one short-read pass.
"""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile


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


def self_test():
    """Feed generated files through the engine's packet reader and playback loop."""
    from filesystem_case_segments import function_body

    root = Path(__file__).resolve().parents[2]
    source = (root / "src/renderer/Cinematic.cpp").read_text(encoding="utf-8")
    fixture = (root / "tools/tests/native/RoqHoldTest.cpp").read_text(encoding="utf-8")
    constants = source[source.index("const int ROQ_FILE"):source.index("// temporary buffers")]
    methods = [function_body(source, f"void idCinematicLocal::{name}(")
               for name in ("RoQ_init", "RoQReset", "RoQInterrupt", "RoQShutdown", "ResetTime")]
    methods.append(function_body(source, "cinData_t idCinematicLocal::ImageForTime("))
    unit = fixture.replace("// @ROQ_CONSTANTS@", constants).replace("// @ROQ_METHODS@", "\n".join(methods))
    (root / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root / ".tmp") as tmp:
        game = Path(tmp)
        generate(game)
        cpp = game / "hold.cpp"
        exe = cpp.with_suffix(".exe")
        cpp.write_text(unit, encoding="utf-8")
        subprocess.run([shutil.which("clang++") or "c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True)
        for case in ("plain", "packed", "short"):
            subprocess.run([str(exe), str(game / "video" / f"roq_{case}.roq"), case], check=True, timeout=15)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("game", type=Path, nargs="?")
    args = parser.parse_args()
    if args.self_test and args.game is None:
        self_test()
    elif args.game is not None and not args.self_test:
        generate(args.game)
    else:
        parser.error("specify --self-test or the destination baseoq4 directory")
