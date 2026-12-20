#!/usr/bin/env python3
"""Bound entity teleports convert world coordinates to bind-local space (#282),
and retained VectorElement includes <cstring> for std::memcpy (#281).

This contract checks:

* idPlayer::Teleport converts both the teleport destination and the SP
  GetFloorPos result through GetLocalCoordinates() before calling SetOrigin(),
  so a player who is still bound (for example on game/mcc_landing when
  gunChairDone triggers $gunExitPoint right after $player1.exitVehicle(1)
  without a waitFrame) lands at the intended world origin instead of treating
  world coordinates as a bind-local offset;
* idPlayer::Event_ExitTeleporter and idPlayerStart::Teleport likewise convert
  world destinations through GetLocalCoordinates() before calling SetOrigin();
* the bind-local round-trip math reproduces gunExitPoint (6128, 2000, 144.25)
  on gunChair (6080, 2107, 144, yaw -90 deg) without drifting out of bounds;
* src/ui/retained/VectorElement.cpp explicitly includes <cstring> when using
  std::memcpy/std::memmove/std::memset, keeping strict libstdc++ Linux builds
  compiling cleanly.
"""

from __future__ import annotations

import math
import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PLAYER_CPP = ROOT / "src" / "game" / "Player.cpp"
MISC_CPP = ROOT / "src" / "game" / "Misc.cpp"
VECTOR_ELEMENT_CPP = ROOT / "src" / "ui" / "retained" / "VectorElement.cpp"


def read(path: Path) -> str:
    if not path.is_file():
        raise AssertionError(f"Required source file not found: {path}")
    return path.read_text(encoding="latin-1")


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", "", text)


def body(source: str, signature: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"Missing {signature}")
    depth = 0
    for index in range(source.index("{", start), len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start:index + 1]
    raise AssertionError(f"Unbalanced body for {signature}")


def check_player_teleport() -> None:
    player = strip_comments(read(PLAYER_CPP))

    teleport = body(
        player,
        "void idPlayer::Teleport( const idVec3 &origin, const idAngles &angles, idEntity *destination )",
    )
    set_origin_calls = re.findall(r"SetOrigin\s*\(([^;]+)\);", teleport)
    if len(set_origin_calls) < 2:
        raise AssertionError(
            f"Expected initial and floor-snapped SetOrigin calls in idPlayer::Teleport, found {len(set_origin_calls)}"
        )
    for call in set_origin_calls:
        if "GetLocalCoordinates(" not in call:
            raise AssertionError(
                f"idPlayer::Teleport calls SetOrigin without GetLocalCoordinates: SetOrigin({call.strip()})"
            )

    exit_teleporter = body(player, "void idPlayer::Event_ExitTeleporter( void )")
    exit_calls = re.findall(r"SetOrigin\s*\(([^;]+)\);", exit_teleporter)
    if not exit_calls:
        raise AssertionError("Expected SetOrigin call in idPlayer::Event_ExitTeleporter")
    for call in exit_calls:
        if "GetLocalCoordinates(" not in call:
            raise AssertionError(
                f"idPlayer::Event_ExitTeleporter calls SetOrigin without GetLocalCoordinates: SetOrigin({call.strip()})"
            )


def check_playerstart_teleport() -> None:
    misc = strip_comments(read(MISC_CPP))
    teleport = body(misc, "void idPlayerStart::Teleport( idEntity* other )")
    if "other->SetOrigin( other->GetLocalCoordinates( GetPhysics()->GetOrigin() ) );" not in teleport:
        raise AssertionError(
            "idPlayerStart::Teleport must convert destination origin via other->GetLocalCoordinates()"
        )


def check_gunchair_roundtrip_math() -> None:
    # Reproduce mcc_landing gunChairDone():
    # gunChair masterOrigin = (6080, 2107, 144), yaw = -90 deg
    # gunExitPoint world destination = (6128, 2000, 144.25)
    master_origin = (6080.0, 2107.0, 144.0)
    yaw = math.radians(-90.0)
    cy, sy = math.cos(yaw), math.sin(yaw)
    # idAngles::ToMat3 rows for (pitch=0, yaw=-90, roll=0)
    master_axis = (
        (cy, sy, 0.0),
        (-sy, cy, 0.0),
        (0.0, 0.0, 1.0),
    )

    def dot(a: tuple[float, float, float], b: tuple[float, float, float]) -> float:
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]

    def vec_mul_mat(v: tuple[float, float, float], m: tuple[tuple[float, float, float], ...]) -> tuple[float, float, float]:
        return (
            m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2],
            m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2],
            m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2],
        )

    target_world = (6128.0, 2000.0, 144.25)

    # Unconverted (buggy): SetOrigin(target_world) treats world coords as localOrigin
    buggy_offset = vec_mul_mat(target_world, master_axis)
    buggy_world = tuple(master_origin[i] + buggy_offset[i] for i in range(3))
    assert abs(buggy_world[0] - 8080.0) < 1e-3 and abs(buggy_world[1] - (-4021.0)) < 1e-3, buggy_world

    # Converted via GetLocalCoordinates: masterAxis.ProjectVector(target_world - master_origin)
    rel = tuple(target_world[i] - master_origin[i] for i in range(3))
    local_origin = (dot(rel, master_axis[0]), dot(rel, master_axis[1]), dot(rel, master_axis[2]))
    world_offset = vec_mul_mat(local_origin, master_axis)
    resolved_world = tuple(master_origin[i] + world_offset[i] for i in range(3))
    for i in range(3):
        if abs(resolved_world[i] - target_world[i]) > 1e-4:
            raise AssertionError(
                f"Bound teleport round-trip mismatch on axis {i}: got {resolved_world}, expected {target_world}"
            )


def check_vector_element_cstring_header() -> None:
    src = strip_comments(read(VECTOR_ELEMENT_CPP))
    if re.search(r"\bstd::(memcpy|memmove|memset|memcmp)\b", src):
        if not re.search(r"^\s*#\s*include\s*<cstring>\s*$", src, flags=re.MULTILINE):
            raise AssertionError(
                "src/ui/retained/VectorElement.cpp uses std::mem* without #include <cstring>"
            )


def main() -> int:
    check_player_teleport()
    check_playerstart_teleport()
    check_gunchair_roundtrip_math()
    check_vector_element_cstring_header()
    print("bound_teleport_coordinates_contract: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
