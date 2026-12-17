#!/usr/bin/env python3
"""Contracts and executable invariants for UI-driven Advanced Map Cycles (MP-13).

Validates the shared zero-dependency playlist core (src/idlib/MapCycle.h/.cpp),
the live server runtime integration (MapDatabaseHost, Game_local, MultiplayerGame),
the Start Server Cycle Manager (Session_menu.cpp), localization across all 12
language tables (#str_234300..#str_234348), and desktop/touch retained UI screens.
"""
from __future__ import annotations

import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "src/idlib/MapCycle.h"
SOURCE = ROOT / "src/idlib/MapCycle.cpp"
HOST_H = ROOT / "src/game/mp/MapDatabaseHost.h"
HOST_CPP = ROOT / "src/game/mp/MapDatabaseHost.cpp"
GAME_LOCAL = ROOT / "src/game/Game_local.cpp"
MP_GAME = ROOT / "src/game/MultiplayerGame.cpp"
SESSION_MENU = ROOT / "src/framework/Session_menu.cpp"
LANGUAGES = ("english", "brazilian", "czech", "french", "german", "hungarian",
             "italian", "polish", "russian", "spanish", "turkish", "ukrainian")
STRING_IDS = range(234300, 234349)


def read(path: Path) -> str:
    if not path.is_file():
        raise AssertionError(f"required file not found: {path}")
    return path.read_text(encoding="utf-8", errors="replace")


def require(text: str, token: str, context: str) -> int:
    pos = text.find(token)
    if pos < 0:
        raise AssertionError(f"missing {token!r} in {context}")
    return pos


def validate_core_purity() -> None:
    combined = read(HEADER) + read(SOURCE)
    for token in (
        "MP_MAPCYCLE_MAX_ENTRIES",
        "MP_MAPCYCLE_MAX_CUSTOM_SETTINGS",
        "MP_MAPCYCLE_ACTIVE_SLUG",
        "IsSafeSlug",
        "SanitizeSlug",
        "NormalizeMapToken",
        "Parse(",
        "Serialize(",
        "ImportLegacyList(",
        "ExportLegacyList(",
        "Move(",
        "Duplicate(",
        "Shuffle(",
        "ValidateInvariants(",
    ):
        require(combined, token, "MapCycle core")
    for forbidden in ("idStr", "idDict", "idCVar", "idBitMsg", "idFile", "idList<",
                      "cmdSystem", "cvarSystem", "fileSystem", "gameLocal", "common->", "declManager"):
        if re.search(r"(?<![A-Za-z_])" + re.escape(forbidden), combined):
            raise AssertionError(f"MapCycle core contains engine dependency {forbidden!r}")


def validate_runtime_integration() -> None:
    host_h = read(HOST_H)
    host_cpp = read(HOST_CPP)
    for cvar in ("g_mapCycleFile", "si_nextMapInfo", "si_mapPickVotes",
                 "si_mapQueue", "si_mapQueueOpen", "si_cycleMeta"):
        require(host_cpp, f'"{cvar}"', "MapDatabaseHost.cpp")
    host_combined = host_h + "\n" + host_cpp
    for token in (
        "LoadCycleFile(",
        "ChooseNextCycleStep(",
        "ApplyCycleStep(",
        "RevertCycleSettings(",
        "PendingGameType(",
        "HasPendingCycleChange(",
        "PrintCycle(",
        "ClientQueueMap(",
        "ClientQueueClear(",
        "ClientPickVote(",
    ):
        require(host_combined, token, "MapDatabaseHost")
    # PrepareMap must revert previous cycle overrides before applying the new step.
    prepare_pos = require(host_cpp, "void mpMapDatabaseHost::ServerPrepareMap(", "MapDatabaseHost.cpp")
    prepare_end = host_cpp.find("\n/*\n", prepare_pos)
    prepare = host_cpp[prepare_pos:prepare_end if prepare_end > 0 else len(host_cpp)]
    if prepare.index("RevertCycleSettings()") >= prepare.index("ApplyCycleStep("):
        raise AssertionError("ServerPrepareMap must revert cycle overrides before applying the next step")

    gl = read(GAME_LOCAL)
    require(gl, "mpMapHost.PendingGameType()", "Game_local.cpp")
    require(gl, "mpMapHost.HasPendingCycleChange()", "Game_local.cpp")

    mp = read(MP_GAME)
    for token in ("mp.summary.pick_open", "mp.queue.enabled", "mp.rotation%d.meta",
                  "adminNextMap", "queueMap", "queueClear", "summaryPick"):
        require(mp, token, "MultiplayerGame.cpp")

    menu = read(SESSION_MENU)
    for token in ("LoadRetainedCreateCycle", "ScanRetainedCreateCyclePresets",
                  "SaveRetainedCreateCycle", "PublishRetainedCreateCycle",
                  "HandleRetainedCreateCycleRequest", "mpAdminNextMap",
                  "mpQueueMap", "mpQueueClear", "mpSummaryPick"):
        require(menu, token, "Session_menu.cpp")


def validate_localization() -> None:
    strings_dir = ROOT / "content/baseoq4/pak0/strings"
    for lang in LANGUAGES:
        path = strings_dir / f"{lang}_openq4.lang"
        text = read(path)
        for sid in STRING_IDS:
            key = f'"#str_{sid}"'
            if key not in text:
                raise AssertionError(f"{path.name} missing {key}")


def validate_ui_documents() -> None:
    def load_rui(rel: str) -> dict:
        raw = read(ROOT / rel)
        return json.loads(re.sub(r"^\s*//.*$", "", raw, flags=re.M))

    def collect_ids(node: dict) -> set[str]:
        out = {node["id"]}
        for child in node.get("children", ()):
            out |= collect_ids(child)
        return out

    for rel in ("content/baseoq4/pak0/guis/menu/createserver.rui",
                "content/baseoq4/pak0/guis/menu/touch/createserver.rui"):
        doc = load_rui(rel)
        ids = collect_ids(doc["root"])
        for ident in ("create-cycle-preset", "create-cycle-rot", "cycle_chip_bounds",
                      "cycle_chip_queue", "cycle_chip_pick", "cycle-row-0",
                      "cycleStepModal", "cycleSaveModal", "cycleDeleteModal",
                      "create_map_all_modes", "create_hero_cycle_add"):
            if ident not in ids:
                raise AssertionError(f"{rel} missing node {ident!r}")
        for action in ("createCycleAddSelected", "createCycleMoveUp", "createCycleMoveDown",
                       "createCycleRemove", "createCycleDuplicate", "createCycleSave",
                       "createCycleDeleteSaved", "createCycleStepGameType", "createCycleStepPreset"):
            if action not in doc["actions"]:
                raise AssertionError(f"{rel} missing action {action!r}")

    for rel in ("content/baseoq4/pak0/guis/menu/mp_escape.rui",
                "content/baseoq4/pak0/guis/menu/mp_welcome.rui",
                "content/baseoq4/pak0/guis/menu/touch/mp_escape.rui",
                "content/baseoq4/pak0/guis/menu/touch/mp_welcome.rui"):
        doc = load_rui(rel)
        ids = collect_ids(doc["root"])
        for ident in ("server-queue-bar", "server-queue-clear", "server-rotation-chip-0"):
            if ident not in ids:
                raise AssertionError(f"{rel} missing node {ident!r}")
        for action in ("mpQueueMap", "mpQueueClear"):
            if action not in doc["actions"]:
                raise AssertionError(f"{rel} missing action {action!r}")

    for rel in ("content/baseoq4/pak0/guis/menu/mp_escape.rui",
                "content/baseoq4/pak0/guis/menu/touch/mp_escape.rui"):
        doc = load_rui(rel)
        ids = collect_ids(doc["root"])
        if "admin-nextmap" not in ids or "mpAdminNextMap" not in doc["actions"]:
            raise AssertionError(f"{rel} missing admin-nextmap / mpAdminNextMap")

    for rel in ("content/baseoq4/pak0/guis/menu/mp_summary.rui",
                "content/baseoq4/pak0/guis/menu/touch/mp_summary.rui"):
        doc = load_rui(rel)
        ids = collect_ids(doc["root"])
        for ident in ("summary-pick-0", "summary-pick-1", "summary-pick-2"):
            if ident not in ids:
                raise AssertionError(f"{rel} missing node {ident!r}")
        if "mpSummaryPick" not in doc["actions"]:
            raise AssertionError(f"{rel} missing action mpSummaryPick")


DRIVER = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include "src/idlib/MapCycle.h"

int main() {
    // 1. Slug safety & sanitization
    assert(mpMapCycle::IsSafeSlug("_active"));
    assert(mpMapCycle::IsSafeSlug("friday_night-2026"));
    assert(!mpMapCycle::IsSafeSlug(""));
    assert(!mpMapCycle::IsSafeSlug("../escape"));
    assert(!mpMapCycle::IsSafeSlug("sub/dir"));
    assert(!mpMapCycle::IsSafeSlug("sub\\dir"));
    assert(!mpMapCycle::IsSafeSlug("has space"));

    char slug[MP_MAPCYCLE_NAME_BYTES];
    assert(mpMapCycle::SanitizeSlug("Friday Night!! Mix #1", slug));
    assert(std::strcmp(slug, "friday_night_mix_1") == 0);
    assert(mpMapCycle::IsSafeSlug(slug));

    // 2. Parse rich multi-mode cycle with repeated map, presets, limits, bounds, disabled step, custom CVars
    const char *sample =
        "// comment line\n"
        "version 1\n"
        "title \"Friday Arena Mix\"\n"
        "bounds 1\n"
        "entry {\n"
        "  map mp/q4dm1\n"
        "  gametype DM\n"
        "  scorelimit 25\n"
        "  timelimit 12\n"
        "  players 2 8\n"
        "  set si_weaponStay 0\n"
        "}\n"
        "entry {\n"
        "  map mp/q4ctf1\n"
        "  gametype CTF\n"
        "  preset instactf\n"
        "  scorelimit 8\n"
        "}\n"
        "entry {\n"
        "  map maps/mp/q4dm1.map\n"
        "  gametype \"Team DM\"\n"
        "  preset rocketarena\n"
        "  scorelimit 40\n"
        "  enabled 0\n"
        "}\n"
        "entry {\n"
        "  map mp/q4dm5\n"
        "  gametype Duel\n"
        "}\n";

    mpMapCycle c;
    mpMapCycleReport report;
    assert(c.Parse(sample, static_cast<int>(std::strlen(sample)), report));
    assert(report.entriesLoaded == 4 && report.settingsDropped == 0);
    assert(std::strcmp(c.Title(), "Friday Arena Mix") == 0);
    assert(c.RespectPlayerBounds());
    assert(c.Count() == 4);
    assert(c.EnabledCount() == 3);
    int firstStep = -1;
    assert(c.CountOccurrences("mp/q4dm1", &firstStep) == 2 && firstStep == 0);
    assert(c.FindFirst("maps/mp/q4dm1.map") == 0);
    assert(std::strcmp(c.Entry(0)->map, "mp/q4dm1") == 0);
    assert(std::strcmp(c.Entry(0)->gameType, "DM") == 0);
    assert(c.Entry(0)->scoreLimit == 25 && c.Entry(0)->timeLimit == 12);
    assert(c.Entry(0)->minPlayers == 2 && c.Entry(0)->maxPlayers == 8);
    assert(c.Entry(0)->customSettingCount == 1);
    assert(std::strcmp(c.Entry(1)->preset, "instactf") == 0);
    assert(!c.Entry(2)->enabled);
    assert(std::strcmp(c.Entry(2)->gameType, "Team DM") == 0);
    assert(std::strcmp(c.Entry(3)->map, "mp/q4dm5") == 0);
    assert(c.ValidateInvariants());

    // 3. Serialize -> Parse round-trip must preserve every field identically
    char text[MP_MAPCYCLE_MAX_TEXT_BYTES];
    const int written = c.Serialize(text, sizeof(text));
    assert(written > 0);
    mpMapCycle rt;
    mpMapCycleReport rtReport;
    assert(rt.Parse(text, written, rtReport));
    assert(rtReport.entriesLoaded == c.Count() && rtReport.settingsDropped == 0);
    assert(rt.Count() == c.Count());
    assert(std::strcmp(rt.Title(), c.Title()) == 0);
    assert(rt.RespectPlayerBounds() == c.RespectPlayerBounds());
    for (int i = 0; i < c.Count(); ++i) {
        assert(std::strcmp(rt.Entry(i)->map, c.Entry(i)->map) == 0);
        assert(std::strcmp(rt.Entry(i)->gameType, c.Entry(i)->gameType) == 0);
        assert(std::strcmp(rt.Entry(i)->preset, c.Entry(i)->preset) == 0);
        assert(rt.Entry(i)->scoreLimit == c.Entry(i)->scoreLimit);
        assert(rt.Entry(i)->timeLimit == c.Entry(i)->timeLimit);
        assert(rt.Entry(i)->minPlayers == c.Entry(i)->minPlayers);
        assert(rt.Entry(i)->maxPlayers == c.Entry(i)->maxPlayers);
        assert(rt.Entry(i)->enabled == c.Entry(i)->enabled);
        assert(rt.Entry(i)->customSettingCount == c.Entry(i)->customSettingCount);
    }

    // 4. Legacy export skips disabled entries and preserves repeat maps
    char legacy[512];
    assert(rt.ExportLegacyList(legacy, sizeof(legacy)) > 0);
    assert(std::strcmp(legacy, "mp/q4dm1;mp/q4ctf1;mp/q4dm5") == 0);

    // 5. Legacy import + mutation operations (Move, Duplicate, Remove, Shuffle)
    mpMapCycle imp;
    assert(imp.ImportLegacyList("mp/q4dm1;mp/q4dm5 mp/q4dm1") == 3);
    assert(imp.Count() == 3);
    assert(std::strcmp(imp.Entry(1)->map, "mp/q4dm5") == 0);
    assert(imp.Move(1, 0));
    assert(std::strcmp(imp.Entry(0)->map, "mp/q4dm5") == 0);
    assert(imp.Duplicate(0) == 1);
    assert(imp.Count() == 4);
    assert(std::strcmp(imp.Entry(1)->map, "mp/q4dm5") == 0);
    assert(imp.Remove(1));
    assert(imp.Count() == 3);
    imp.Shuffle(1337u);
    assert(imp.Count() == 3);
    assert(imp.ValidateInvariants());

    // 6. Malformed tokens are rejected or clamped safely without breaking invariants
    mpMapCycle bad;
    mpMapCycleReport badReport;
    const char *badText = "version 1\nentry {\n  map ../evil\n}\nentry {\n  map mp/q4dm1\n  scorelimit 99999\n}\n";
    assert(!bad.Parse(badText, static_cast<int>(std::strlen(badText)), badReport));
    assert(bad.ValidateInvariants());

    std::printf("mp_map_cycle_core: ok\n");
    return 0;
}
'''


def run_core_tests() -> None:
    compiler = next((found for name in ("clang++", "g++", "c++") if (found := shutil.which(name))), None)
    if not compiler:
        raise RuntimeError("C++ compiler required to run mp_map_cycle_contract")
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mp-map-cycle-", dir=ROOT / ".tmp") as tmp:
        driver = Path(tmp) / "driver.cpp"
        binary = Path(tmp) / "driver.exe"
        driver.write_text(DRIVER, encoding="utf-8")
        subprocess.run([
            compiler, "-std=c++17", "-DMP_MAP_CYCLE_STANDALONE_TEST",
            "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
            str(driver), str(SOURCE), "-o", str(binary),
        ], check=True)
        res = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
        if res.returncode != 0 or "mp_map_cycle_core: ok" not in res.stdout:
            raise AssertionError(f"driver failed (rc={res.returncode}): stdout={res.stdout!r} stderr={res.stderr!r}")


def main() -> int:
    validate_core_purity()
    validate_runtime_integration()
    validate_localization()
    validate_ui_documents()
    run_core_tests()
    print("mp_map_cycle_contract: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
