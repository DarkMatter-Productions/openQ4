#!/usr/bin/env python3
"""Qualify M04 security shutter closing/opening audio and wing alarm coverage.

Verifies the packed 44.1 kHz Ogg Vorbis shutter assets, shader declarations,
closing and opening directional stage choreography on both adjacent shutters
(sec_windowShield_01 and sec_windowShield_02), distinct sample selection via
s_diversity, save-restore migration, and unoccluded alarm wing coverage using
the real OpenAL mixer on its null backend.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time

from campaign_runtime import ROOT, task_path, sha256
from savegame_cross_load import CFG_REL, LOG_NAME, launch_command, stage_input, stop_process
from sound_distance_runtime import fields

SHUTTER_SHADERS = (
    ("oq4_prison_shutter_close_start", "close_start", False),
    ("oq4_prison_shutter_close_move",  "close_move",  True),
    ("oq4_prison_shutter_close_decel", "close_decel", False),
    ("oq4_prison_shutter_close_stop",  "close_stop",  False),
    ("oq4_prison_shutter_open_start",  "open_start",  False),
    ("oq4_prison_shutter_open_move",   "open_move",   True),
    ("oq4_prison_shutter_open_decel",  "open_decel",  False),
    ("oq4_prison_shutter_open_stop",   "open_stop",   False),
)


def check_shutter_pack_contract() -> list[str]:
    failures: list[str] = []
    pak = ROOT / "content/baseoq4/pak3"
    decl_path = pak / "sound/openq4_prison_shutters.sndshd"
    if not decl_path.is_file():
        return ["missing content/baseoq4/pak3/sound/openq4_prison_shutters.sndshd"]
    text = decl_path.read_text(encoding="utf-8")
    decls = dict(re.findall(r"^sound\s+(\w+)\s*\{([^}]*)\}", text, re.M))
    for name, stem, expect_loop in SHUTTER_SHADERS:
        body = decls.get(name)
        if body is None:
            failures.append(f"missing shader declaration {name}")
            continue
        if "minSamples 2" not in body or "no_occlusion" not in body:
            failures.append(f"{name}: requires minSamples 2 and no_occlusion")
        has_loop = bool(re.search(r"\blooping\b", body))
        if has_loop != expect_loop:
            failures.append(f"{name}: unexpected looping flag ({has_loop})")
        for idx in (1, 2):
            rel = f"sound/openq4/awakening/prison/shutter_{stem}_{idx}.ogg"
            if rel not in body:
                failures.append(f"{name}: missing sample reference {rel}")
            ogg_path = pak / rel
            if not ogg_path.is_file():
                failures.append(f"missing audio asset {rel}")
                continue
            ogg = ogg_path.read_bytes()
            hdr = ogg.find(b"\x01vorbis")
            if (not ogg.startswith(b"OggS") or hdr < 0 or ogg[hdr + 11] != 1
                    or int.from_bytes(ogg[hdr + 12:hdr + 16], "little") != 44100):
                failures.append(f"{rel}: expected 44.1 kHz mono Vorbis")
    return failures


def run_probe(args, home: Path, lines: list[str], source: Path | None = None) -> tuple[str, int, float, dict]:
    game = home / "q4xbase"
    game.mkdir(parents=True, exist_ok=False)
    if source is not None:
        stage_input(source.resolve(strict=True), game / "savegames", "shutters_in")
    cfg = game / CFG_REL
    cfg.parent.mkdir(parents=True)
    cfg.write_text("\n".join(lines + ["echo SHUTTER_DONE", "quit"]) + "\n", encoding="ascii")
    runtime = args.runtime.resolve(strict=True)
    exe = runtime / "openQ4-client_x64.exe"
    identity = {
        name: sha256(runtime / name)
        for name in ("openQ4-client_x64.exe", "baseoq4/game_x64.dll", "baseoq4/pak0.pk4", "baseoq4/pak3.pk4")
    }
    for name in ("openQ4-client_x64.exe", "baseoq4/game_x64.dll"):
        assert identity[name] == sha256(ROOT / "builddir" / name), "Stage the current build first"
    options = argparse.Namespace(
        mode="load" if source else "write",
        basepath=args.retail.resolve(strict=True),
        game="q4xbase",
        tag="shutters",
        map="game/m04_prison",
        xvfb=False,
        set=[
            ("fs_awakeningpath", str(args.awakening_root.resolve(strict=True))),
            ("fs_devpath", str(home)),
            ("fs_cachepath", str(task_path(ROOT / ".tmp/awakening-m03-m04/gl/cache"))),
            ("com_gameMode", "SP"),
            ("ui_autoJoin", "0"),
            ("ui_retained", "1"),
            ("r_renderApi", args.renderer),
            ("sys_consoleWindow", "0"),
            ("r_fullscreenDesktop", "0"),
            ("com_fixedTic", "0"),
            ("s_noSound", "0"),
            ("s_muteUnfocused", "0"),
            ("s_useOcclusion", "1"),
            ("s_useEAXReverb", "1"),
            ("s_useEAXOcclusion", "1"),
            ("s_volume", "1"),
            ("s_maxSoundsPerShader", "1"),
        ],
    )
    cmd = launch_command(options, exe, home)
    startup = None
    if os.name == "nt":
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
    env = {**os.environ, "ALSOFT_DRIVERS": "null"}
    logpath = game / "logs" / LOG_NAME
    started = time.monotonic()
    with (home / "stdout.log").open("w") as out:
        proc = subprocess.Popen(
            cmd, cwd=runtime, env=env, stdin=subprocess.DEVNULL,
            stdout=out, stderr=subprocess.STDOUT, startupinfo=startup,
        )
        while proc.poll() is None and time.monotonic() - started < args.timeout:
            time.sleep(0.3)
            log = logpath.read_text(errors="replace") if logpath.exists() else ""
            if re.search(r"ERROR:|Compile failed|script runtime error|Assertion failed", log):
                break
        stop_process(proc)
    log = re.sub(r"\^[0-9]", "", logpath.read_text(errors="replace") if logpath.exists() else "")
    return log, proc.returncode, round(time.monotonic() - started, 2), identity


def parse_samples(log: str) -> dict[str, dict]:
    samples: dict[str, dict] = {}
    for label, block in re.findall(r"(?m)^SHUTTER_(\w+)\s*\n(.*?)^SHUTTER_SAMPLE_END", log, re.S):
        samples[label] = {
            "channels": [fields(line) for line in re.findall(r"(?m)^SOUND_DISTANCE (.+)$", block)],
            "backend": [fields(line) for line in re.findall(r"(?m)^SOUND_DISTANCE_BACKEND (.+)$", block)],
            "raw": block,
        }
    return samples


def check_phase_starts(section: str, mode: str, failures: list[str]) -> None:
    """Verify both distinct takes (_1 and _2) fire for every closing or opening stage."""
    for stage in ("start", "move", "decel", "stop"):
        shader = f"oq4_prison_shutter_{mode}_{stage}"
        hits = re.findall(
            rf"StartSound.*{shader}: .*Playing sound/openq4/awakening/prison/shutter_{mode}_{stage}_([12])",
            section,
        )
        if set(hits) != {"1", "2"}:
            failures.append(f"{mode}/{stage}: expected both distinct takes (1 and 2), saw {hits}")
        if stage == "move" and len(hits) != 2:
            failures.append(f"{mode}/move: expected exactly 2 starts (no accel->linear restart), saw {len(hits)}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retail", type=Path, required=True)
    parser.add_argument("--awakening-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, default=ROOT / ".install")
    parser.add_argument("--renderer", choices=("gl", "vulkan"), default="gl")
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args()

    failures = check_shutter_pack_contract()
    home = task_path(args.output)

    # Phase 1: Fresh map — drive the real authored triggers (welcomeParty ->
    # run_for_alarm -> save -> unlockSecRoomDoors) with zero ad-hoc console scripts
    # so the saved checkpoint restores cleanly in a fresh process.
    lines = [
        'set g_autoExecAfterMapLoad ""',
        "set g_stopTime 0",
        "god", "notarget", "noclip",
        # Observe window 2 from just clear of trigger_once_136
        "setviewpos 1015 -3232 496 5 0 0",
        "wait 30",
        "echo SHUTTER_ARGS",
        "listSpawnArgs sec_windowShield_01",
        "listSpawnArgs sec_windowShield_02",
        "echo SHUTTER_SAMPLE_END",
        "screenshot screenshots/shutters_open.tga",
        "set r_skipRender 1",
        "set s_showStartSound 1",
        "echo PHASE_CLOSE_BEGIN",
        # Spawn tactical_secRoom and run the authored run_for_alarm() choreography.
        "trigger trigger_once_93",
        "wait 15",
        "trigger trigger_once_136",
        # Poll sound distances over ~10 s while tactical_secRoom walks to the console
        # and the two shutters execute their 4.0 s close (accel 1.0, linear 2.5, decel 0.5).
        *[cmd for i in range(44) for cmd in (
            "wait 15",
            f"echo SHUTTER_CLOSE_POLL_{i}",
            "s_soundDistances",
            "echo SHUTTER_SAMPLE_END",
        )],
        "echo PHASE_CLOSE_END",
        # Capture fully closed shutter with rotating red alarm beacons active
        "set r_skipRender 0",
        "wait 12",
        "screenshot screenshots/shutters_closed.tga",
        "set r_skipRender 1",
        # Save closed state before opening so Phase 2 tests save-restore opening too
        "set g_stopTime 1",
        "saveGame shutters_closed",
        "wait 5",
        "set g_stopTime 0",
        # Move into the security room and press the real override relay
        "setviewpos 1368 -3160 510 0 45 0",
        "wait 10",
        "echo PHASE_OPEN_BEGIN",
        "trigger trigger_relay_15",
        *[cmd for i in range(24) for cmd in (
            "wait 15",
            f"echo SHUTTER_OPEN_POLL_{i}",
            "s_soundDistances",
            "echo SHUTTER_SAMPLE_END",
        )],
        "echo PHASE_OPEN_END",
    ]
    fresh_dir = home / "fresh"
    log, rc, sec1, identity = run_probe(args, fresh_dir, lines)
    failures += re.findall(r"(?mi)^.*(?:ERROR:|Compile failed|script runtime error|Assertion failed|Unknown command).*$", log)
    if rc != 0 or "SHUTTER_DONE" not in log:
        failures.append(f"fresh run incomplete / exit {rc}")

    samples = parse_samples(log)
    args_raw = samples.get("ARGS", {}).get("raw", "")
    if len(re.findall(r'"oq4_prisonShutter"\s+"1"', args_raw)) != 2:
        failures.append("both shutters did not spawn with oq4_prisonShutter 1")
    if (not re.search(r'"s_diversity"\s+"0\.15', args_raw)
            or not re.search(r'"s_diversity"\s+"0\.75', args_raw)):
        failures.append("shutters missing opposite s_diversity values (0.15 / 0.75)")

    close_sec = re.search(r"PHASE_CLOSE_BEGIN(.*?)PHASE_CLOSE_END", log, re.S)
    open_sec = re.search(r"PHASE_OPEN_BEGIN(.*?)PHASE_OPEN_END", log, re.S)
    if not close_sec or not open_sec:
        failures.append("missing closing or opening phase markers")
    else:
        check_phase_starts(close_sec.group(1), "close", failures)
        check_phase_starts(open_sec.group(1), "open", failures)

    def check_audible_shader(prefix: str, shader: str, min_gain: float = 0.25) -> None:
        best_count = 0
        saw_no_occ = False
        for key, data in samples.items():
            if not key.startswith(prefix):
                continue
            ch_rows = data["channels"]
            be_rows = data["backend"]
            matching = [
                (ch, be) for ch, be in zip(ch_rows, be_rows)
                if ch.get("shader") == shader
            ]
            audible = [
                (ch, be) for ch, be in matching
                if be.get("playing") == "1" and float(be.get("gain", "0")) >= min_gain
            ]
            if len(audible) > best_count:
                best_count = len(audible)
            if any(int(ch["flags"]) & 4 for ch, _ in matching):
                saw_no_occ = True
        if best_count < 2:
            failures.append(f"{shader}: expected 2 audible shutter voices (>={min_gain} gain), best={best_count}")
        if not saw_no_occ:
            failures.append(f"{shader}: missing SSF_NO_OCCLUSION")

    for shader in (
        "oq4_prison_shutter_close_move",
        "oq4_prison_shutter_close_decel",
        "oq4_prison_shutter_close_stop",
    ):
        check_audible_shader("CLOSE_POLL_", shader)
    for shader in (
        "oq4_prison_shutter_open_move",
        "oq4_prison_shutter_open_decel",
        "oq4_prison_shutter_open_stop",
    ):
        check_audible_shader("OPEN_POLL_", shader)

    # Phase 2: Restore the closed save in a fresh process and verify opening audio works cleanly
    save_file = fresh_dir / "q4xbase/savegames/shutters_closed.save"
    sec2 = 0.0
    if save_file.is_file():
        restore_lines = [
            'set g_autoExecAfterMapLoad ""',
            "set g_stopTime 0",
            "set r_skipRender 1",
            "set s_showStartSound 1",
            "setviewpos 1368 -3160 510 0 45 0",
            "wait 10",
            "echo PHASE_OPEN_BEGIN",
            "trigger trigger_relay_15",
            *[cmd for i in range(24) for cmd in (
                "wait 15",
                f"echo SHUTTER_RESTORE_OPEN_POLL_{i}",
                "s_soundDistances",
                "echo SHUTTER_SAMPLE_END",
            )],
            "echo PHASE_OPEN_END",
        ]
        rlog, rrc, sec2, _ = run_probe(args, home / "restore", restore_lines, source=save_file)
        failures += re.findall(r"(?mi)^.*(?:ERROR:|Compile failed|script runtime error|Assertion failed|Unknown command).*$", rlog)
        if rrc != 0 or "SHUTTER_DONE" not in rlog:
            failures.append(f"restore run incomplete / exit {rrc}")
        ropen = re.search(r"PHASE_OPEN_BEGIN(.*?)PHASE_OPEN_END", rlog, re.S)
        if not ropen:
            failures.append("restore missing opening phase markers")
        else:
            check_phase_starts(ropen.group(1), "open", failures)
        rsamples = parse_samples(rlog)
        best_restore = 0
        for key, data in rsamples.items():
            if not key.startswith("RESTORE_OPEN_POLL_"):
                continue
            audible = [
                be for ch, be in zip(data["channels"], data["backend"])
                if ch.get("shader") == "oq4_prison_shutter_open_move"
                and be.get("playing") == "1" and float(be.get("gain", "0")) >= 0.25
            ]
            best_restore = max(best_restore, len(audible))
        if best_restore < 2:
            failures.append(f"restore open move: expected 2 audible shutter voices, best={best_restore}")
    else:
        failures.append("missing shutters_closed.save for restore check")

    result = {
        "passed": not failures,
        "failures": failures,
        "seconds": round(sec1 + sec2, 2),
        "identity": identity,
        "samples": {k: {"channels": v["channels"], "backend": v["backend"]} for k, v in samples.items() if k != "ARGS"},
    }
    (home / "result.json").write_text(json.dumps(result, indent=2))
    print(json.dumps({k: result[k] for k in ("passed", "failures", "seconds")}))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
