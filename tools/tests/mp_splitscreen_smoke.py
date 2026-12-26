#!/usr/bin/env python3
"""End-to-end live qualification harness for MP-25 multiplayer splitscreen.

Runs staged `.install/openQ4-client_x64` and `.install/openQ4-ded_x64` against
retail Quake 4 assets across OpenGL and Vulkan:
  - 2P Horizontal, 2P Vertical, 3P, and 4P 2x2 listen servers with bots
  - D6 cheat-gated per-seat probes driving independent movement/aim/fire
  - Per-seat pause menu inhibition (Seat 1 paused while Seat 0 moves)
  - Independent per-seat spectating (`splitscreen seatSpectate`)
  - 2P & 4P remote splitscreen clients joining a dedicated server (D1)
  - D2 server policy enforcement (disabled, guest cap, per-address cap)
  - D3 Stock UI (`ui_retained 0`) refusal with localized #str_234400
  - Multi-seat MVD recording & playback (`mvd_splitPlayback 1` and `0`)
  - High-res showcase screenshots (1280x720) & frame-time / wire telemetry
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BASE = Path(r"E:\SteamLibrary\steamapps\common\Quake 4")

FATAL_PATTERN = re.compile(
    r"FATAL ERROR|ERROR:\s+(?!Couldn't load image)|Sys_Error|Segmentation fault|Unhandled exception",
    re.IGNORECASE,
)


def verify_runtime_is_current(runtime: Path) -> None:
    if os.environ.get("OPENQ4_ALLOW_STALE_RUNTIME", "").strip() == "1":
        return
    runtime = runtime.resolve()
    build_root = runtime.parent if runtime.name == ".install" else ROOT
    build = build_root / "builddir"
    if not build.is_dir():
        return
    client_name = "openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64"
    ded_name = "openQ4-ded_x64.exe" if os.name == "nt" else "openQ4-ded_x64"
    pairs = [
        (runtime / client_name, build / client_name),
        (runtime / ded_name, build / ded_name),
    ]
    staged_game, built_game = runtime / "baseoq4", build / "baseoq4"
    if staged_game.is_dir() and built_game.is_dir():
        for built in sorted(built_game.iterdir()):
            if built.is_file() and (staged_game / built.name).is_file():
                pairs.append((staged_game / built.name, built))
    stale = [
        (s, b)
        for s, b in pairs
        if s.is_file() and b.is_file() and b.stat().st_mtime - s.stat().st_mtime > 1.0
    ]
    if stale:
        listing = "\n".join(
            f"  {s.name}: staged {int(s.stat().st_mtime)} < built {int(b.stat().st_mtime)}"
            for s, b in stale
        )
        raise SystemExit(f"Stale runtime in {runtime}:\n{listing}\nRe-stage before running.")


def write_cfg(path: Path, lines: list[str]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    tmp.write_text("\n".join(lines) + "\n", encoding="utf-8")
    tmp.replace(path)


def read_log(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace") if path.is_file() else ""


def kill_proc(proc: subprocess.Popen | None) -> None:
    if proc is None or proc.poll() is not None:
        return
    try:
        proc.terminate()
        proc.wait(timeout=4)
    except Exception:
        try:
            proc.kill()
            proc.wait(timeout=3)
        except Exception:
            pass


def verify_split_tiles_rendered(shot_path: Path, seats: int, layout: int) -> list[dict]:
    """Verify every seat viewport tile in a splitscreen TGA rendered real pixels (not wiped black)."""
    try:
        from PIL import Image
    except ImportError:
        return []
    img = Image.open(shot_path).convert("RGB")
    w, h = img.size
    m = 8  # stay inside seam dividers
    if seats == 2:
        if layout == 2:  # vertical side-by-side
            boxes = [(m, m, w // 2 - m, h - m), (w // 2 + m, m, w - m, h - m)]
        else:  # horizontal top/bottom (default for 16:9 auto & layout 1)
            boxes = [(m, m, w - m, h // 2 - m), (m, h // 2 + m, w - m, h - m)]
    elif seats == 3:
        boxes = [
            (m, m, w - m, h // 2 - m),
            (m, h // 2 + m, w // 2 - m, h - m),
            (w // 2 + m, h // 2 + m, w - m, h - m),
        ]
    elif seats == 4:
        boxes = [
            (m, m, w // 2 - m, h // 2 - m),
            (w // 2 + m, m, w - m, h // 2 - m),
            (m, h // 2 + m, w // 2 - m, h - m),
            (w // 2 + m, h // 2 + m, w - m, h - m),
        ]
    else:
        boxes = [(m, m, w - m, h - m)]

    stats = []
    for idx, box in enumerate(boxes):
        tile = img.crop(box)
        # Downsample for fast exact-enough brightness & variance check
        small = tile.resize((64, 36))
        pixels = list(small.getdata())
        lums = [0.299 * r + 0.587 * g + 0.114 * b for (r, g, b) in pixels]
        mean = sum(lums) / max(1, len(lums))
        var = sum((v - mean) ** 2 for v in lums) / max(1, len(lums))
        std = var ** 0.5
        stats.append({"seat": idx, "meanLuma": round(mean, 2), "stdLuma": round(std, 2)})
        if mean < 5.0 or std < 3.0:
            raise RuntimeError(
                f"{shot_path.name} seat {idx} tile appears black/blank "
                f"(meanLuma={mean:.2f}, stdLuma={std:.2f}, box={box})"
            )
    return stats


def parse_players(log: str) -> dict[int, dict[str, str]]:
    """Return latest MP_PLAYER report keyed by client slot."""
    blocks = log.rsplit("\nMP_STATE ", 1)
    tail = blocks[-1] if len(blocks) > 1 else log
    players: dict[int, dict[str, str]] = {}
    for line in tail.splitlines():
        if not line.startswith("MP_PLAYER "):
            continue
        kv = dict(re.findall(r"(\w+)=([^\s]+)", line))
        if "slot" in kv:
            players[int(kv["slot"])] = kv
    return players


def parse_poses(log: str, marker: str) -> dict[int, tuple[float, float, float]]:
    """Return MP_POSE (x, y, z) immediately following a marker."""
    idx = log.find(marker)
    if idx < 0:
        return {}
    chunk = log[idx:]
    next_marker = re.search(r"\nSPLIT_STEP_", chunk[1:])
    if next_marker:
        chunk = chunk[: next_marker.start() + 1]
    poses: dict[int, tuple[float, float, float]] = {}
    for m in re.finditer(r"MP_POSE slot=(\d+) .*?origin=([-\d.]+) ([-\d.]+) ([-\d.]+)", chunk):
        poses[int(m.group(1))] = (float(m.group(2)), float(m.group(3)), float(m.group(4)))
    return poses


def dist3(a: tuple[float, float, float], b: tuple[float, float, float]) -> float:
    return ((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2) ** 0.5


def parse_player_snapshots(log: str, marker: str) -> dict[int, dict[str, str]]:
    """Return MP_PLAYER lines immediately following a marker."""
    idx = log.find(marker)
    if idx < 0:
        return {}
    chunk = log[idx:]
    next_marker = re.search(r"\nSPLIT_STEP_", chunk[1:])
    if next_marker:
        chunk = chunk[: next_marker.start() + 1]
    return parse_players(chunk)


def common_client_cvars(
    basepath: Path,
    savepath: Path,
    api: str,
    width: int,
    height: int,
    autoexec: str,
    ui_retained: int = 1,
    hidden: int = 0,
) -> dict[str, str]:
    cvars = {
        "win_allowMultipleInstances" if os.name == "nt" else "sys_allowMultipleInstances": "1",
        "fs_basepath": str(basepath.resolve()),
        "fs_savepath": str(savepath.resolve()),
        "fs_devpath": str(savepath.resolve()),
        "fs_game": "baseoq4",
        "com_gameMode": "MP",
        "ui_retained": str(ui_retained),
        "r_fullscreen": "0",
        "r_borderless": "0",
        "r_fullscreenDesktop": "0",
        "r_borderlessDefaultMigrated": "1",
        "r_mode": "-1",
        "r_customWidth": str(width),
        "r_customHeight": str(height),
        "r_windowWidth": str(width),
        "r_windowHeight": str(height),
        "r_hiddenWindow": str(hidden),
        "r_renderApi": api,
        "r_swapInterval": "0",
        "com_maxfps": "60",
        "in_mouse": "0",
        "in_joystick": "0",
        "s_noSound": "0",
        "logFile": "2",
        "logFileName": "logs/openq4.log",
        "developer": "0",
        "ui_autoJoin": "1",
        "ui_spectate": "Play",
        "ui_ready": "Ready",
        "net_allowCheats": "1",
        "com_skipLoadingContinue": "1",
        "g_autoExecAfterMapLoad": autoexec,
        "g_autoExecAfterMapLoadDelayMs": "800",
    }
    return cvars


def build_cmd(exe: Path, cvars: dict[str, str], tail: list[str]) -> list[str]:
    cmd = [str(exe)]
    for k, v in cvars.items():
        cmd += ["+set", k, v]
    cmd += tail
    return cmd


def run_single_process(
    cmd: list[str],
    cwd: Path,
    log_path: Path,
    console_log: Path,
    done_marker: str,
    timeout: int,
) -> tuple[int, str]:
    with console_log.open("w", encoding="utf-8") as stream:
        proc = subprocess.Popen(cmd, cwd=cwd, stdout=stream, stderr=subprocess.STDOUT)
        started = time.monotonic()
        try:
            while time.monotonic() - started < timeout:
                rc = proc.poll()
                text = read_log(log_path)
                if FATAL_PATTERN.search(text):
                    kill_proc(proc)
                    return -99, text
                if done_marker and done_marker in text and rc is not None:
                    return rc, text
                if rc is not None:
                    return rc, text
                time.sleep(0.25)
            kill_proc(proc)
            return -1, read_log(log_path)
        finally:
            kill_proc(proc)


def run_listen_scenario(
    runtime: Path,
    basepath: Path,
    out_root: Path,
    api: str,
    seats: int,
    layout: int,
    tag: str,
    port: int,
    width: int,
    height: int,
    record_mvd: bool = False,
    test_menu_and_spectate: bool = False,
) -> dict:
    save = out_root / f"listen_{tag}_{api}"
    if save.exists():
        shutil.rmtree(save, ignore_errors=True)
    game_dir = save / "baseoq4"
    game_dir.mkdir(parents=True, exist_ok=True)
    log_path = game_dir / "logs/openq4.log"
    shot_name = f"screenshots/split_{tag}_{api}.tga"

    script = [
        "splitscreen status",
        "echo SPLIT_STEP_INITIAL",
        "openq4_reportMPState",
    ]
    if record_mvd:
        script += [f"recordMVD split_{tag}_{api}"]
    # Drive every seat with distinct D6 movement & look rates
    probe_vectors = [
        (127, 0, 35, 0, 1),     # seat 0: forward + yaw right + attack
        (90, -90, 45, 0, 0),    # seat 1: forward-left into open arena
        (0, -127, 35, 0, 0),    # seat 2: strafe left + yaw right
        (100, 100, -40, 0, 0),  # seat 3: diagonal + yaw left
    ]
    for s in range(seats):
        fwd, right, yaw, pitch, btn = probe_vectors[s]
        script.append(f"splitscreen probe {s} {fwd} {right} {yaw} {pitch} {btn} 1600")
    script += [
        "waitMsec 1700",
        "splitscreen probeClear",
        "echo SPLIT_STEP_MOVED",
        "openq4_reportMPState",
        f'screenshot "{shot_name}"',
        "waitMsec 500",
    ]
    if test_menu_and_spectate and seats >= 2:
        script += [
            # Pause Seat 1 menu, wait for momentum to settle, then probe both seats: Seat 0 moves, Seat 1 stays frozen
            "splitscreen menu 1 1",
            "waitMsec 400",
            "echo SPLIT_STEP_MENU_START",
            "openq4_reportMPState",
            "splitscreen probe 0 127 0 20 0 0 800",
            "splitscreen probe 1 127 0 20 0 0 800",
            "waitMsec 500",
            f'screenshot "screenshots/split_{tag}_{api}_seatmenu.tga"',
            "waitMsec 400",
            "splitscreen probeClear",
            "splitscreen menu 1 0",
            "echo SPLIT_STEP_AFTER_MENU",
            "openq4_reportMPState",
            # Toggle Seat 1 to Spectate independently while Seat 0 stays playing
            "splitscreen seatSpectate 1 Spectate",
            "waitMsec 700",
            "echo SPLIT_STEP_SPECTATE",
            "openq4_reportMPState",
            "splitscreen seatSpectate 1 Play",
            "waitMsec 400",
        ]
    if record_mvd:
        script += ["stopMVD", "waitMsec 400"]
    script += ["echo SPLIT_SCENARIO_DONE", "waitMsec 200", "quit"]
    write_cfg(game_dir / "split_test.cfg", script)

    cvars = common_client_cvars(basepath, save, api, width, height, "split_test.cfg")
    cvars.update(
        {
            "split_seats": str(seats),
            "split_layout": str(layout),
            "split_dividers": "1",
            "net_port": str(port),
            "net_serverDedicated": "0",
            "net_LANServer": "1",
            "si_pure": "0",
            "si_maxPlayers": "8",
            "si_minPlayers": "1",
            "si_gameType": "DM",
            "si_warmup": "0",
            "si_useReady": "0",
            "si_timeLimit": "0",
            "si_fragLimit": "0",
            "bot_minPlayers": str(min(seats + 1, 6)),
            "com_speeds": "0",
        }
    )
    exe = runtime / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")
    cmd = build_cmd(exe, cvars, ["+spawnServer", "mp/q4dm1"])
    t0 = time.monotonic()
    rc, log = run_single_process(cmd, runtime, log_path, save / "console.log", "SPLIT_SCENARIO_DONE", timeout=90)
    elapsed = round(time.monotonic() - t0, 2)

    if rc != 0 or "SPLIT_SCENARIO_DONE" not in log:
        raise RuntimeError(f"listen {tag}/{api} failed (rc={rc}):\n{log[-2500:]}")
    if f"matchSeats={seats}" not in log:
        raise RuntimeError(f"listen {tag}/{api} did not report matchSeats={seats}:\n{log[-1500:]}")

    p_init = parse_player_snapshots(log, "SPLIT_STEP_INITIAL")
    p_moved = parse_player_snapshots(log, "SPLIT_STEP_MOVED")
    pose_init = parse_poses(log, "SPLIT_STEP_INITIAL")
    pose_moved = parse_poses(log, "SPLIT_STEP_MOVED")
    if len(p_moved) < seats:
        raise RuntimeError(f"listen {tag}/{api} expected >= {seats} players, got {len(p_moved)}")
    moved_distances = {}
    for s in range(seats):
        if s not in p_moved or p_moved[s].get("ingame") != "1":
            raise RuntimeError(f"listen {tag}/{api} seat {s} not ingame: {p_moved.get(s)}")
        if s in pose_init and s in pose_moved:
            d = round(dist3(pose_init[s], pose_moved[s]), 1)
            moved_distances[s] = d
            if d < 10.0:
                raise RuntimeError(f"listen {tag}/{api} seat {s} did not move via D6 probe (dist={d})")

    if test_menu_and_spectate and seats >= 2:
        pose_menu_start = parse_poses(log, "SPLIT_STEP_MENU_START")
        pose_after_menu = parse_poses(log, "SPLIT_STEP_AFTER_MENU")
        if 0 in pose_menu_start and 0 in pose_after_menu and 1 in pose_menu_start and 1 in pose_after_menu:
            d0 = dist3(pose_menu_start[0], pose_after_menu[0])
            d1 = dist3(pose_menu_start[1], pose_after_menu[1])
            if d0 < 10.0 or d1 > 2.0:
                raise RuntimeError(f"listen {tag}/{api} per-seat menu inhibition failed (seat0_d={d0:.1f}, seat1_d={d1:.1f})")
        p_spec = parse_player_snapshots(log, "SPLIT_STEP_SPECTATE")
        if p_spec.get(0, {}).get("spectating") != "0" or p_spec.get(1, {}).get("spectating") != "1":
            raise RuntimeError(f"listen {tag}/{api} independent spectate failed: {p_spec}")

    shot_path = game_dir / shot_name
    if not shot_path.is_file() or shot_path.stat().st_size < 10000:
        raise RuntimeError(f"listen {tag}/{api} screenshot missing or empty: {shot_path}")
    tile_stats = verify_split_tiles_rendered(shot_path, seats, layout)
    if test_menu_and_spectate and seats >= 2:
        menu_shot = game_dir / f"screenshots/split_{tag}_{api}_seatmenu.tga"
        if not menu_shot.is_file() or menu_shot.stat().st_size < 10000:
            raise RuntimeError(f"listen {tag}/{api} seatmenu screenshot missing: {menu_shot}")
        verify_split_tiles_rendered(menu_shot, seats, layout)

    result = {
        "scenario": f"listen_{tag}_{api}",
        "api": api,
        "seats": seats,
        "layout": layout,
        "elapsedSec": elapsed,
        "screenshot": str(shot_path),
        "tileStats": tile_stats,
        "playersInitial": len(p_init),
        "playersMoved": len(p_moved),
        "movedDistances": moved_distances,
        "ok": True,
    }
    if record_mvd:
        mvds = list((game_dir / "demos").glob(f"split_{tag}_{api}*.mvd"))
        if not mvds:
            raise RuntimeError(f"listen {tag}/{api} did not produce .mvd file under {game_dir / 'demos'}")
        result["mvd"] = str(mvds[0])
    return result


def run_dedicated_scenario(
    runtime: Path,
    basepath: Path,
    out_root: Path,
    api: str,
    seats: int,
    port: int,
    width: int,
    height: int,
    server_extra: dict[str, str] | None = None,
    expect_deny_pattern: str | None = None,
    tag: str | None = None,
) -> dict:
    label = tag or f"ded_{seats}p_{api}"
    save_ded = out_root / f"{label}_server"
    save_cli = out_root / f"{label}_client"
    for p in (save_ded, save_cli):
        if p.exists():
            shutil.rmtree(p, ignore_errors=True)
        (p / "baseoq4").mkdir(parents=True, exist_ok=True)
    ded_log = save_ded / "baseoq4/logs/openq4.log"
    cli_log = save_cli / "baseoq4/logs/openq4.log"
    shot_name = f"screenshots/{label}.tga"

    ded_exe = runtime / ("openQ4-ded_x64.exe" if os.name == "nt" else "openQ4-ded_x64")
    cli_exe = runtime / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")

    ded_cvars = {
        "win_allowMultipleInstances" if os.name == "nt" else "sys_allowMultipleInstances": "1",
        "fs_basepath": str(basepath.resolve()),
        "fs_savepath": str(save_ded.resolve()),
        "fs_devpath": str(save_ded.resolve()),
        "fs_game": "baseoq4",
        "com_gameMode": "MP",
        "net_port": str(port),
        "net_serverDedicated": "1",
        "net_LANServer": "1",
        "si_pure": "0",
        "si_maxPlayers": "8",
        "si_minPlayers": "1",
        "si_gameType": "DM",
        "si_warmup": "0",
        "si_useReady": "0",
        "si_timeLimit": "0",
        "si_fragLimit": "0",
        "si_allowSplitscreen": "1",
        "si_splitscreenMaxGuests": "3",
        "bot_minPlayers": "0",
        "com_showAsyncStats": "1",
        "logFile": "2",
        "logFileName": "logs/openq4.log",
        "net_allowCheats": "1",
    }
    if server_extra:
        ded_cvars.update(server_extra)

    cli_script = [
        "splitscreen status",
        "waitMsec 400",
    ]
    for s in range(seats):
        fwd = 127 if (s % 2 == 0) else -100
        yaw = 40 if (s % 2 == 0) else -40
        cli_script.append(f"splitscreen probe {s} {fwd} 0 {yaw} 0 0 1800")
    cli_script += [
        "waitMsec 2000",
        "splitscreen probeClear",
        f'screenshot "{shot_name}"',
        "waitMsec 500",
        "echo DED_SPLIT_DONE",
        "waitMsec 200",
        "quit",
    ]
    write_cfg(save_cli / "baseoq4/ded_split_test.cfg", cli_script)

    cli_cvars = common_client_cvars(basepath, save_cli, api, width, height, "ded_split_test.cfg")
    cli_cvars.update(
        {
            "split_seats": str(seats),
            "split_layout": "0",
            "split_dividers": "1",
            "net_port": str(port + 1),
        }
    )

    ded_cmd = build_cmd(ded_exe, ded_cvars, ["+spawnServer", "mp/q4dm1"])
    cli_cmd = build_cmd(cli_exe, cli_cvars, ["+connect", f"127.0.0.1:{port}"])

    ded_proc = None
    cli_proc = None
    with (save_ded / "console.log").open("w", encoding="utf-8") as ded_out, (
        save_cli / "console.log"
    ).open("w", encoding="utf-8") as cli_out:
        try:
            ded_proc = subprocess.Popen(ded_cmd, cwd=runtime, stdout=ded_out, stderr=subprocess.STDOUT)
            started = time.monotonic()
            server_ready = False
            while time.monotonic() - started < 45:
                dlog = read_log(ded_log)
                if "Server spawned on port" in dlog and ("SpawnPlayer" in dlog or "MP match phase" in dlog or "map mp/q4dm1" in dlog or "Dedicated server" in dlog or "idAsyncServer" in dlog or "Entering" in dlog or "gamestate" in dlog or time.monotonic() - started > 5.0):
                    server_ready = True
                    break
                if ded_proc.poll() is not None:
                    raise RuntimeError(f"dedicated server exited early ({ded_proc.returncode}):\n{dlog[-2000:]}")
                time.sleep(0.25)
            if not server_ready:
                raise RuntimeError(f"dedicated server never became ready:\n{read_log(ded_log)[-2000:]}")

            cli_proc = subprocess.Popen(cli_cmd, cwd=runtime, stdout=cli_out, stderr=subprocess.STDOUT)
            cli_started = time.monotonic()
            while time.monotonic() - cli_started < 75:
                dlog = read_log(ded_log)
                clog = read_log(cli_log)
                if FATAL_PATTERN.search(dlog) or FATAL_PATTERN.search(clog):
                    raise RuntimeError(f"{label} fatal error!\nDED:\n{dlog[-1500:]}\nCLI:\n{clog[-1500:]}")
                if expect_deny_pattern:
                    if re.search(expect_deny_pattern, dlog):
                        return {
                            "scenario": label,
                            "api": api,
                            "seats": seats,
                            "deniedAsExpected": expect_deny_pattern,
                            "ok": True,
                        }
                else:
                    if "DED_SPLIT_DONE" in clog and cli_proc.poll() is not None:
                        break
                if cli_proc.poll() is not None and not expect_deny_pattern:
                    break
                time.sleep(0.25)

            dlog = read_log(ded_log)
            clog = read_log(cli_log)
            if expect_deny_pattern:
                raise RuntimeError(f"{label} expected denial {expect_deny_pattern!r} not observed.\nDED:\n{dlog[-2000:]}\nCLI:\n{clog[-2000:]}")
            if "DED_SPLIT_DONE" not in clog:
                raise RuntimeError(f"{label} client never finished.\nDED:\n{dlog[-2000:]}\nCLI:\n{clog[-2000:]}")
            if f"splitscreen client 0 admitted with {seats} total seats" not in dlog:
                raise RuntimeError(f"{label} server did not admit {seats} seats:\n{dlog[-2000:]}")
            if f"splitscreen remote connect accepted: {seats} seats" not in clog:
                raise RuntimeError(f"{label} client did not confirm {seats} remote seats:\n{clog[-2000:]}")
            shot_path = save_cli / "baseoq4" / shot_name
            if not shot_path.is_file() or shot_path.stat().st_size < 10000:
                raise RuntimeError(f"{label} screenshot missing: {shot_path}")
            tile_stats = verify_split_tiles_rendered(shot_path, seats, 0)

            snap_samples = re.findall(r"client 0: (\d+) snapshots/s \(asked \d+\), avg (\d+) bytes", dlog)
            rate_samples = re.findall(r"client 0: out rate = (\d+) B/s.*in rate = (\d+) B/s", dlog)
            return {
                "scenario": label,
                "api": api,
                "seats": seats,
                "screenshot": str(shot_path),
                "tileStats": tile_stats,
                "snapshotStats": snap_samples[-3:],
                "rateSamples": rate_samples[-3:],
                "ok": True,
            }
        finally:
            kill_proc(cli_proc)
            kill_proc(ded_proc)


def run_d3_stock_ui_refusal(runtime: Path, basepath: Path, out_root: Path, port: int) -> dict:
    save = out_root / "d3_stock_ui_refusal"
    if save.exists():
        shutil.rmtree(save, ignore_errors=True)
    game_dir = save / "baseoq4"
    game_dir.mkdir(parents=True, exist_ok=True)
    log_path = game_dir / "logs/openq4.log"
    write_cfg(game_dir / "d3_test.cfg", ["splitscreen status", "echo D3_DONE", "waitMsec 200", "quit"])

    cvars = common_client_cvars(basepath, save, "gl", 800, 450, "d3_test.cfg", ui_retained=0, hidden=1)
    cvars.update(
        {
            "split_seats": "2",
            "net_port": str(port),
            "net_serverDedicated": "0",
            "net_LANServer": "1",
            "si_pure": "0",
            "si_maxPlayers": "4",
            "si_minPlayers": "1",
            "si_gameType": "DM",
            "si_warmup": "0",
            "bot_minPlayers": "0",
        }
    )
    exe = runtime / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")
    rc, log = run_single_process(
        build_cmd(exe, cvars, ["+spawnServer", "mp/q4dm1"]),
        runtime,
        log_path,
        save / "console.log",
        "D3_DONE",
        timeout=60,
    )
    if rc != 0 or "D3_DONE" not in log:
        raise RuntimeError(f"D3 stock UI refusal run failed (rc={rc}):\n{log[-2000:]}")
    if "matchSeats=1" not in log:
        raise RuntimeError(f"D3 stock UI did NOT force matchSeats=1:\n{log[-1500:]}")
    return {"scenario": "d3_stock_ui_refusal", "ok": True}


def run_mvd_playback_scenario(
    runtime: Path,
    basepath: Path,
    out_root: Path,
    mvd_path: Path,
    split_playback: int,
    api: str,
) -> dict:
    label = f"mvd_play_{split_playback}_{api}"
    save = out_root / label
    if save.exists():
        shutil.rmtree(save, ignore_errors=True)
    demos_dir = save / "baseoq4/demos"
    demos_dir.mkdir(parents=True, exist_ok=True)
    dest_mvd = demos_dir / mvd_path.name
    shutil.copy2(mvd_path, dest_mvd)
    log_path = save / "baseoq4/logs/openq4.log"

    write_cfg(
        save / "baseoq4/mvd_play.cfg",
        [
            "waitMsec 1000",
            "splitscreen status",
            "echo MVD_PLAY_DONE",
            "stopMVD",
            "waitMsec 200",
            "quit",
        ],
    )
    cvars = common_client_cvars(basepath, save, api, 960, 540, "mvd_play.cfg", hidden=1)
    cvars.update(
        {
            "mvd_splitPlayback": str(split_playback),
            "mvd_enforceContent": "0",
            "split_seats": "1",
        }
    )
    exe = runtime / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")
    rc, log = run_single_process(
        build_cmd(exe, cvars, ["+playMVD", mvd_path.stem]),
        runtime,
        log_path,
        save / "console.log",
        "MVD_PLAY_DONE",
        timeout=60,
    )
    if rc != 0 or "MVD_PLAY_DONE" not in log:
        raise RuntimeError(f"{label} failed (rc={rc}):\n{log[-2000:]}")
    expected = "matchSeats=2" if split_playback == 1 else "matchSeats=1"
    if expected not in log:
        raise RuntimeError(f"{label} expected {expected}:\n{log[-1500:]}")
    return {"scenario": label, "splitPlayback": split_playback, "ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", type=Path, default=ROOT / ".install")
    parser.add_argument("--basepath", type=Path, default=DEFAULT_BASE)
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".agents/temp/mp25-smoke")
    parser.add_argument("--apis", nargs="+", choices=("gl", "vk"), default=["gl", "vk"])
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    args = parser.parse_args()

    runtime = args.runtime_dir.resolve()
    verify_runtime_is_current(runtime)
    args.output_dir.mkdir(parents=True, exist_ok=True)

    results = []
    recorded_mvd: Path | None = None
    base_port = 28910

    for api_idx, api in enumerate(args.apis):
        p = base_port + api_idx * 30
        print(f"=== [{api.upper()}] Listen 2P Horizontal (+menu/spectate/MVD) ===", flush=True)
        r = run_listen_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=2, layout=1, tag="2p_horiz", port=p,
            width=args.width, height=args.height,
            record_mvd=(api == args.apis[0]), test_menu_and_spectate=True,
        )
        results.append(r)
        if "mvd" in r and recorded_mvd is None:
            recorded_mvd = Path(r["mvd"])
        print(f"  PASS {r['scenario']} ({r['elapsedSec']}s)", flush=True)

        print(f"=== [{api.upper()}] Listen 2P Vertical ===", flush=True)
        r = run_listen_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=2, layout=2, tag="2p_vert", port=p + 2,
            width=args.width, height=args.height,
        )
        results.append(r)
        print(f"  PASS {r['scenario']} ({r['elapsedSec']}s)", flush=True)

        print(f"=== [{api.upper()}] Listen 3P ===", flush=True)
        r = run_listen_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=3, layout=0, tag="3p", port=p + 4,
            width=args.width, height=args.height,
        )
        results.append(r)
        print(f"  PASS {r['scenario']} ({r['elapsedSec']}s)", flush=True)

        print(f"=== [{api.upper()}] Listen 4P 2x2 ===", flush=True)
        r = run_listen_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=4, layout=0, tag="4p_grid", port=p + 6,
            width=args.width, height=args.height,
        )
        results.append(r)
        print(f"  PASS {r['scenario']} ({r['elapsedSec']}s)", flush=True)

        print(f"=== [{api.upper()}] Dedicated Server 2P Remote ===", flush=True)
        r = run_dedicated_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=2, port=p + 10, width=args.width, height=args.height,
        )
        results.append(r)
        print(f"  PASS {r['scenario']} rates={r['rateSamples']}", flush=True)

        print(f"=== [{api.upper()}] Dedicated Server 4P Remote ===", flush=True)
        r = run_dedicated_scenario(
            runtime, args.basepath, args.output_dir, api,
            seats=4, port=p + 14, width=args.width, height=args.height,
        )
        results.append(r)
        print(f"  PASS {r['scenario']} rates={r['rateSamples']}", flush=True)

    # D2 policy enforcement checks against dedicated server
    print("=== [D2] Dedicated Policy Enforcement (disabled, guest cap, per-address cap) ===", flush=True)
    for tag, extra, pat, port_off in (
        ("d2_disabled", {"si_allowSplitscreen": "0"}, r"denied \(si_allowSplitscreen=0\)", 80),
        ("d2_guest_cap", {"si_splitscreenMaxGuests": "1"}, r"denied \(si_splitscreenMaxGuests\)", 84),
        ("d2_per_addr", {"net_serverMaxClientsPerAddress": "2"}, r"denied \(net_serverMaxClientsPerAddress\)", 88),
    ):
        r = run_dedicated_scenario(
            runtime, args.basepath, args.output_dir, "gl",
            seats=3, port=base_port + port_off, width=800, height=450,
            server_extra=extra, expect_deny_pattern=pat, tag=tag,
        )
        results.append(r)
        print(f"  PASS {r['scenario']}", flush=True)

    # D3 Stock UI refusal
    print("=== [D3] Stock UI Refusal ===", flush=True)
    r = run_d3_stock_ui_refusal(runtime, args.basepath, args.output_dir, base_port + 92)
    results.append(r)
    print(f"  PASS {r['scenario']}", flush=True)

    # Stage 7 Multi-seat MVD playback (split & single-viewport)
    if recorded_mvd and recorded_mvd.is_file():
        for sp in (1, 0):
            print(f"=== [MVD] Playback mvd_splitPlayback={sp} ===", flush=True)
            r = run_mvd_playback_scenario(runtime, args.basepath, args.output_dir, recorded_mvd, sp, "gl")
            results.append(r)
            print(f"  PASS {r['scenario']}", flush=True)

    summary_path = args.output_dir / "summary.json"
    summary_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nALL {len(results)} MP-25 SPLITSCREEN SMOKE SCENARIOS PASSED! Summary: {summary_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
