#!/usr/bin/env python3
"""CORE-20 & TOOL-06 multi-threading parity, timeline export, and scaling gate.

Default mode (no flags):
  Fast, deterministic source & Meson contract verification suitable for every
  CI lane without retail assets.

Runtime mode (--runtime):
  Qualifies the staged .install/ binaries against retail Quake 4 assets:
    1. SP game/hub2 paired parity across jobs_enable=1, jobs_deterministic=1,
       and jobs_enable=0 (exact SIM_DIGEST + PHYSICS_DIGEST, jobsSelfTest PASS,
       jobsShutdown PASS) plus Chrome/Perfetto JSON export validation.
    2. Dedicated server mp/q4dm1 paired parity (default deterministic vs
       opt-in multi-core jobs_enable=1 jobs_deterministic=0).
    3. Optional --scaling sweep across power profiles (powersave / balanced /
       performance) and core counts (serial / 4 / 8 / auto) on game/airdefense1.
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
LANGUAGES = (
    "english",
    "german",
    "french",
    "italian",
    "spanish",
    "brazilian",
    "czech",
    "hungarian",
    "polish",
    "russian",
    "turkish",
    "ukrainian",
)
TOOL06_KEYS = tuple(f"#str_{i}" for i in range(234430, 234442))


def read_text(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def validate_contracts() -> None:
    job_types = read_text("src/framework/JobTypes.h")
    for token in (
        "jobPowerProfile_t",
        "JOB_POWER_PROFILE_AUTO",
        "JOB_POWER_PROFILE_POWERSAVE",
        "jobTraceCategory_t",
        "JOB_TRACE_CAT_VULKAN",
        "JOB_TRACE_CAT_SIM",
        "JOB_TRACE_CAT_BSE",
        "jobTraceFlags_t",
        "JOB_TRACE_FLAG_STOLEN",
        "jobTimelineEvent_t",
    ):
        require(job_types, token, "JobTypes.h CORE-20 POD ABI")

    pjs_h = read_text("src/framework/ParallelJobSystem.h")
    for token in (
        "idJobPowerProfile",
        "SetTimelineEnabled",
        "IsTimelineEnabled",
        "ClearTimeline",
        "SnapshotTimelineEvents",
        "FormatTimelineChromeTraceJson",
        "ResolvePowerProfileConfig",
        "ParsePowerProfileName",
    ):
        require(pjs_h, token, "ParallelJobSystem.h CORE-20 API")

    pjs_cpp = read_text("src/framework/ParallelJobSystem.cpp")
    for token in (
        "struct alignas( 64 ) TimelineCell",
        "struct alignas( 64 ) TimelineSlotBuffer",
        "timelineEnabledAtomic",
        "timelineReadyAtomic",
        "FormatTimelineChromeTraceJson",
        "core20-timeline-v1",
        "ResolvePowerProfileConfig",
        "config.frameSpinMicroseconds = 0u;",
    ):
        require(pjs_cpp, token, "ParallelJobSystem.cpp lock-free timeline & power profiles")

    common_h = read_text("src/framework/Common.h")
    for token in (
        "IsJobTimelineEnabled",
        "GetJobTimelineClockMicroseconds",
        "RecordJobTimelineSpan",
        "SetCurrentThreadTimelineName",
        "RunFrameParallelForNamed",
        "class idScopedJobTimeline",
        "com_showProfiler",
        "Com_GetProfilerFrameHistory",
        "Com_GetWarningSummarySnapshot",
    ):
        require(common_h, token, "Common.h CORE-20/TOOL-06 ABI")

    common_cpp = read_text("src/framework/Common.cpp")
    for token in (
        'jobs_powerProfile( "jobs_powerProfile", "auto"',
        'jobs_trace( "jobs_trace", "0"',
        'com_showProfiler( "com_showProfiler", "0"',
        'com_profilerTimelineWindowMs( "com_profilerTimelineWindowMs"',
        'com_profilerWarningFilter( "com_profilerWarningFilter"',
        'com_profilerPause( "com_profilerPause", "0"',
        'AddCommand( "jobsTraceClear"',
        'AddCommand( "jobsTraceExport"',
        "Common_JobTracePathOk",
        "Com_RefreshJobTimelineEnabled",
    ):
        require(common_cpp, token, "Common.cpp CORE-20/TOOL-06 cvars & commands")

    render_h = read_text("src/renderer/RenderSystem.h")
    for token in (
        "struct renderProfilerSnapshot_t",
        "GetProfilerSnapshot( renderProfilerSnapshot_t &out ) const",
    ):
        require(render_h, token, "RenderSystem.h TOOL-06 profiler snapshot")

    render_cpp = read_text("src/renderer/RenderSystem.cpp")
    require(render_cpp, "idRenderSystemLocal::GetProfilerSnapshot", "RenderSystem.cpp profiler snapshot")
    require(render_cpp, "R_GetAssetResidencySnapshot", "RenderSystem.cpp CORE-13 residency integration")

    console_cpp = read_text("src/framework/Console.cpp")
    require(console_cpp, "if ( com_showProfiler.GetInteger() > 0 )", "Console.cpp off-by-default profiler gate")
    require(console_cpp, "idConsoleLocal::DrawDeveloperProfiler", "Console.cpp TOOL-06 overlay renderer")

    for lang in LANGUAGES:
        lang_text = read_text(f"content/baseoq4/pak0/strings/{lang}_openq4.lang")
        for key in TOOL06_KEYS:
            require(lang_text, f'"{key}"', f"{lang}_openq4.lang TOOL-06 localization")

    meson = read_text("meson.build")
    for target in (
        "'openq4-job-system'",
        "'openq4-timeline-profiler'",
        "'openq4-simd-blend-joints'",
        "'openq4-frame-memory-arena'",
        "'openq4-bse-parallel-emit'",
        "'openq4-collision-parallel'",
        "'openq4-cm-real-parallel'",
        "'openq4-ai-visibility-cache'",
        "'openq4-physics-island-solver'",
        "'openq4-vulkan-parallel-record'",
    ):
        require(meson, target, "meson.build permanent multithreading native tests")

    commit_wf = read_text(".github/workflows/commit-validation.yml")
    for token in (
        "Run ThreadSanitizer multithreading native tests",
        "-Db_sanitize=thread",
        "openq4-cm-real-parallel",
        "openq4-timeline-profiler",
        "openq4-job-system",
        "openq4-vulkan-parallel-record",
    ):
        require(commit_wf, token, "commit-validation.yml TSan multithreading lane")


def check_stage_freshness(install_dir: Path, build_dir: Path) -> None:
    if os.environ.get("OPENQ4_ALLOW_STALE_RUNTIME") == "1":
        return
    client_exe = install_dir / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")
    game_dll = install_dir / "baseoq4" / ("game_x64.dll" if os.name == "nt" else "game_x64.so")
    if not client_exe.is_file() or not game_dll.is_file():
        raise RuntimeError(f"Staged runtime incomplete under {install_dir} (missing client or unified game module)")
    if build_dir.is_dir():
        built_game = build_dir / "baseoq4" / game_dll.name
        if built_game.is_file() and built_game.stat().st_mtime > game_dll.stat().st_mtime + 2.0:
            raise RuntimeError(
                f"Staged {game_dll} is older than {built_game}; re-stage .install/ or set OPENQ4_ALLOW_STALE_RUNTIME=1"
            )


def run_engine(exe: Path, cwd: Path, savepath: Path, args: list[str], timeout_s: int) -> tuple[int, str, float]:
    savepath.mkdir(parents=True, exist_ok=True)
    log_rel = "logs/openq4.log"
    full_args = [
        str(exe),
        "+set", "fs_savepath", str(savepath),
        "+set", "logFile", "2",
        "+set", "logFileName", log_rel,
        *args,
    ]
    t0 = time.perf_counter()
    proc = subprocess.run(
        full_args,
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout_s,
    )
    elapsed = time.perf_counter() - t0
    log_path = savepath / "baseoq4" / log_rel
    log_text = log_path.read_text(encoding="utf-8", errors="replace") if log_path.is_file() else ""
    if not log_text:
        log_text = proc.stdout.decode("utf-8", errors="replace")
    return proc.returncode, log_text, elapsed


def parse_digest(log_text: str, prefix: str) -> str:
    m = re.findall(rf"{re.escape(prefix)}\s+.*?\b(?:hash|digest)=([0-9a-fA-F]+)", log_text)
    if not m:
        m = re.findall(rf"{re.escape(prefix)}[^\r\n]*?([0-9a-fA-F]{{16}})", log_text)
    if not m:
        raise AssertionError(f"Could not find {prefix} in engine log")
    return m[-1].lower()


def validate_chrome_trace_json(trace_path: Path) -> dict[str, int]:
    if not trace_path.is_file():
        raise AssertionError(f"Expected exported Chrome trace JSON at {trace_path}")
    data = json.loads(trace_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or "traceEvents" not in data:
        raise AssertionError(f"Invalid Chrome trace JSON root object in {trace_path}")
    meta = data.get("metadata", {})
    if meta.get("schema") != "core20-timeline-v1":
        raise AssertionError(f"Unexpected timeline schema: {meta!r}")
    events = data["traceEvents"]
    if not isinstance(events, list) or len(events) < 5:
        raise AssertionError(f"Expected >= 5 trace events, got {len(events) if isinstance(events, list) else type(events)}")
    x_events = [e for e in events if e.get("ph") == "X"]
    m_events = [e for e in events if e.get("ph") == "M"]
    if len(x_events) < 5:
        raise AssertionError(f"Expected >= 5 complete 'X' duration events, got {len(x_events)}")
    thread_names = {
        e.get("args", {}).get("name", "")
        for e in m_events
        if e.get("name") == "thread_name"
    }
    if "Main" not in thread_names:
        raise AssertionError(f"Missing 'Main' thread metadata in exported trace (found {sorted(thread_names)})")
    for e in x_events:
        if int(e.get("dur", -1)) < 0 or int(e.get("ts", -1)) < 0:
            raise AssertionError(f"Negative ts/dur in trace event: {e!r}")
    return {
        "totalEvents": len(events),
        "durationEvents": len(x_events),
        "threads": len(thread_names),
    }


def parse_framework_csv(csv_path: Path) -> dict[str, float]:
    if not csv_path.is_file():
        return {}
    totals: list[float] = []
    actives: list[float] = []
    sessions: list[float] = []
    draws: list[float] = []
    waits: list[float] = []
    with csv_path.open("r", encoding="utf-8", newline="") as fh:
        reader = csv.DictReader(fh)
        for row in reader:
            try:
                tot = float(row["totalMs"])
                sess = float(row["sessionMs"])
                drw = float(row["drawMs"])
                wt = float(row.get("waitMs", "0") or 0.0)
                totals.append(tot)
                sessions.append(sess)
                draws.append(drw)
                waits.append(wt)
                actives.append(max(0.0, tot - wt))
            except (KeyError, ValueError):
                continue
    if not totals:
        return {}
    totals_sorted = sorted(totals)
    actives_sorted = sorted(actives)
    p50 = totals_sorted[len(totals_sorted) // 2]
    p95 = totals_sorted[max(0, int(len(totals_sorted) * 0.95) - 1)]
    active_p50 = actives_sorted[len(actives_sorted) // 2]
    active_p95 = actives_sorted[max(0, int(len(actives_sorted) * 0.95) - 1)]
    return {
        "frames": float(len(totals)),
        "meanMs": statistics.fmean(totals),
        "p50Ms": p50,
        "p95Ms": p95,
        "activeMeanMs": statistics.fmean(actives),
        "activeP50Ms": active_p50,
        "activeP95Ms": active_p95,
        "sessionMeanMs": statistics.fmean(sessions),
        "drawMeanMs": statistics.fmean(draws),
        "waitMeanMs": statistics.fmean(waits),
    }


def run_runtime_suite(install_dir: Path, build_dir: Path, render_api: str, run_scaling: bool) -> None:
    check_stage_freshness(install_dir, build_dir)
    client_exe = install_dir / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64")
    ded_exe = install_dir / ("openQ4-ded_x64.exe" if os.name == "nt" else "openQ4-ded_x64")
    work_root = ROOT / ".tmp" / "core20-parity"
    if work_root.exists():
        shutil.rmtree(work_root, ignore_errors=True)
    work_root.mkdir(parents=True, exist_ok=True)

    sp_hygiene = [
        "+set", "r_renderApi", render_api,
        "+set", "r_hiddenWindow", "1",
        "+set", "r_fullscreen", "0",
        "+set", "r_mode", "-1",
        "+set", "r_customWidth", "1280",
        "+set", "r_customHeight", "720",
        "+set", "r_swapInterval", "0",
        "+set", "com_maxfps", "0",
        "+set", "com_skipLoadingContinue", "1",
        "+set", "com_loadingContinueAutoAdvance", "1",
        "+set", "g_autoSkipCinematics", "1",
        "+set", "s_noSound", "1",
    ]

    # 1. SP game/hub2 3-way parity + Chrome trace export validation
    hub2_digests: dict[str, tuple[str, str]] = {}
    for label, job_flags, export_trace in (
        ("threaded", ["+set", "jobs_enable", "1", "+set", "jobs_deterministic", "0", "+set", "jobs_trace", "1"], True),
        ("deterministic", ["+set", "jobs_enable", "1", "+set", "jobs_deterministic", "1"], False),
        ("serial", ["+set", "jobs_enable", "0", "+set", "jobs_deterministic", "0"], False),
    ):
        sp_dir = work_root / f"hub2-{label}"
        cmd_seq = [
            *sp_hygiene,
            "+set", "com_fixedTic", "1",
            *job_flags,
            "+jobsSelfTest",
            "+map", "game/hub2",
            "+wait", "120",
            "+simDigest",
            "+physicsDigest",
            "+parallelSimStats",
            "+jobsStats",
        ]
        if export_trace:
            cmd_seq += ["+jobsTraceExport", "diagnostics/core20-hub2-trace.json"]
        cmd_seq += ["+quit"]

        rc, log_text, elapsed = run_engine(client_exe, install_dir, sp_dir, cmd_seq, timeout_s=120)
        if rc != 0:
            raise AssertionError(f"hub2-{label} exited with code {rc}")
        require(log_text, "jobsSelfTest PASS v1", f"hub2-{label} log")
        require(log_text, "jobsShutdown PASS v1", f"hub2-{label} log")
        sim_d = parse_digest(log_text, "SIM_DIGEST")
        phys_d = parse_digest(log_text, "PHYSICS_DIGEST")
        hub2_digests[label] = (sim_d, phys_d)
        extra = ""
        if export_trace:
            trace_stats = validate_chrome_trace_json(sp_dir / "baseoq4" / "diagnostics" / "core20-hub2-trace.json")
            extra = (
                f" trace(events={trace_stats['durationEvents']} threads={trace_stats['threads']})"
            )
        print(f"  [PASS] SP hub2 ({label:13s}): sim={sim_d} phys={phys_d} wall={elapsed:.2f}s{extra}")

    if len(set(hub2_digests.values())) != 1:
        raise AssertionError(f"SP hub2 digest mismatch across job modes: {hub2_digests}")
    print("  [PASS] SP hub2 3-way deterministic parity (threaded == deterministic == serial)")

    # 2. Dedicated server mp/q4dm1 paired parity (default deterministic vs opt-in multi-core)
    if ded_exe.is_file():
        ded_entities: dict[str, int] = {}
        for label, job_flags in (
            ("det-default", ["+set", "jobs_enable", "1", "+set", "jobs_deterministic", "1"]),
            ("multicore", ["+set", "jobs_enable", "1", "+set", "jobs_deterministic", "0"]),
        ):
            ded_dir = work_root / f"ded-{label}"
            rc, log_text, elapsed = run_engine(
                ded_exe,
                install_dir,
                ded_dir,
                [
                    "+set", "net_serverDedicated", "1",
                    "+set", "in_tty", "0",
                    "+set", "sys_consoleWindow", "0",
                    "+set", "s_noSound", "1",
                    "+set", "ui_autoJoin", "1",
                    "+set", "si_gameType", "DM",
                    *job_flags,
                    "+jobsSelfTest",
                    "+spawnServer", "mp/q4dm1",
                    "+wait", "60",
                    "+jobsStats",
                    "+quit",
                ],
                timeout_s=90,
            )
            if rc != 0:
                raise AssertionError(f"ded-{label} exited with code {rc}")
            require(log_text, "jobsSelfTest PASS v1", f"ded-{label} log")
            require(log_text, "jobsShutdown PASS v1", f"ded-{label} log")
            m = re.findall(r"(\d+)\s+entities spawned", log_text)
            if not m:
                raise AssertionError(f"Missing spawned entity count in ded-{label} log")
            ded_entities[label] = int(m[-1])
            print(f"  [PASS] Dedicated q4dm1 ({label:11s}): entities={ded_entities[label]} wall={elapsed:.2f}s")
        if len(set(ded_entities.values())) != 1:
            raise AssertionError(f"Dedicated entity mismatch: {ded_entities}")
        print("  [PASS] Dedicated q4dm1 parity (deterministic == multi-core)")

    # 3. Optional cross-profile & core-count scaling telemetry on SP game/airdefense1
    if run_scaling:
        scaling_results = []
        profiles = (
            ("serial-0", ["+set", "jobs_enable", "0", "+set", "jobs_powerProfile", "auto"]),
            ("powersave-cap", ["+set", "jobs_enable", "1", "+set", "jobs_powerProfile", "powersave"]),
            ("threads-4", ["+set", "jobs_enable", "1", "+set", "jobs_powerProfile", "performance", "+set", "jobs_numThreads", "4"]),
            ("threads-8", ["+set", "jobs_enable", "1", "+set", "jobs_powerProfile", "performance", "+set", "jobs_numThreads", "8"]),
            ("balanced", ["+set", "jobs_enable", "1", "+set", "jobs_powerProfile", "balanced"]),
            ("perf-auto", ["+set", "jobs_enable", "1", "+set", "jobs_powerProfile", "performance"]),
        )
        for label, flags in profiles:
            run_dir = work_root / f"scale-{label}"
            rc, log_text, elapsed = run_engine(
                client_exe,
                install_dir,
                run_dir,
                [
                    *sp_hygiene,
                    "+set", "com_maxfps", "240",
                    *flags,
                    "+set", "com_showLevelLoadTimes", "1",
                    "+map", "game/airdefense1",
                    "+wait", "60",
                    "+profileFrameWork", "180", "diagnostics/scale.csv",
                    "+wait", "220",
                    "+profileFrameWork", "0",
                    "+jobsStats",
                    "+quit",
                ],
                timeout_s=150,
            )
            if rc != 0:
                raise AssertionError(f"scaling run {label} failed with exit code {rc}")
            require(log_text, "jobsShutdown PASS v1", f"scaling {label} log")
            load_m = re.findall(r"Map load phases:[^\r\n]*?\btotal=(\d+)\s*msec", log_text)
            load_ms = int(load_m[-1]) if load_m else 0
            init_m = re.findall(r"Job system(?: initialized)?:([^\r\n]+)", log_text)
            job_summary = init_m[-1].strip() if init_m else ""
            fw = parse_framework_csv(run_dir / "baseoq4" / "diagnostics" / "scale.csv")
            entry = {
                "profile": label,
                "wallSec": round(elapsed, 3),
                "loadMs": load_ms,
                "jobInit": job_summary,
                "frameWork": fw,
            }
            if label == "powersave-cap":
                require(entry["jobInit"], "powerProfile=powersave(powersave)", "powersave init")
                require(entry["jobInit"], "spinUs=0", "powersave zero idle spin")
            scaling_results.append(entry)
            print(
                f"  [SCALE] airdefense1 {label:13s}: load={load_ms:4d}ms wall={elapsed:5.2f}s "
                f"activeMean={fw.get('activeMeanMs', 0.0):5.2f}ms (sim={fw.get('sessionMeanMs', 0.0):4.2f} "
                f"draw={fw.get('drawMeanMs', 0.0):4.2f}) | {entry['jobInit']}"
            )
        report_path = work_root / "scaling-telemetry.json"
        report_path.write_text(json.dumps(scaling_results, indent=2) + "\n", encoding="utf-8")
        print(f"  [PASS] Scaling telemetry saved -> {report_path}")


def main() -> None:
    parser = argparse.ArgumentParser(description="CORE-20 / TOOL-06 multi-threading parity & scaling gate")
    parser.add_argument("--runtime", action="store_true", help="run live staged .install/ parity & trace checks")
    parser.add_argument("--scaling", action="store_true", help="include multi-profile airdefense1 scaling sweep (requires --runtime)")
    parser.add_argument("--install-dir", type=Path, default=ROOT / ".install")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "builddir-perf")
    parser.add_argument("--render-api", default="vulkan", choices=("vulkan", "gl"))
    args = parser.parse_args()

    validate_contracts()
    print("multithreading_parity_gate: contracts ok")
    if args.runtime:
        run_runtime_suite(args.install_dir, args.build_dir, args.render_api, args.scaling)
        print("multithreading_parity_gate: runtime ok")


if __name__ == "__main__":
    main()
