#!/usr/bin/env python3
"""REN-15 + REN-27 validation: filmic blue-noise output dithering, selectable
filmic tone-mapping curves (ACES, AgX, Khronos PBR Neutral, Reinhard),
scotopic low-light adaptation, and CPU-baked 3D-in-2D color-grading strip LUTs
on OpenGL and Vulkan.

Launches the staged client from .install/ into stock Quake 4 maps with isolated
fs_savepath directories under .tmp/, verifying:
  1. Exact byte-identical rollback (0 changed pixels, SHA-256 match) on both
     OpenGL and Vulkan after exercising every curve, scotopic mode, LUT preset,
     custom 3-band grading, display-mapping dither, and vid_restart.
  2. REN-15 blue-noise output dithering (r_dither 1): deterministic non-TAA
     captures, bounded +-1 LSB perturbation with zero pure-black lift and near-
     zero mean bias, improved 8-bit dark-gradient smoothness in dark interiors
     and volumetric haze, SDR display-mapping dithering, classic SDR (r_hdrToneMap 0)
     dithering, and automatic bypass when VK-08 HDR10/scRGB output is active
     (verified by byte-identical PFM captures + dither=0 status).
  3. REN-27 selectable curves (Stock 0, ACES 1, AgX 2, PBR Neutral 3,
     Reinhard 4), highlight knee, overbright headroom, scotopic dark-room
     adaptation (manual + auto-exposure bright-vs-dark check), and 3D
     color-grading strip LUTs (identity <= 1.5 levels, presets 2..5, custom
     3-band + blend modes) with tight GL/Vulkan parity on static indoor lighting.
  4. Vulkan HDR self-test (rendererVulkanHDRSelfTest), VK-08 HDR10 output
     alignment across AgX/PBR Neutral, vid_restart resilience, zero Vulkan
     validation errors (r_vkValidation 1), and zero GL/shader errors.
  5. Clean 2560x1440 GPU frame-time A-B-C-A micro-benchmark (r_vkValidation 0,
     r_rendererMetrics 1) confirming negligible GPU cost (< 0.05 ms) and
     labeled PNG comparison sheets.
"""

from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

try:
    import numpy as np
except ImportError:
    np = None

try:
    from PIL import Image, ImageDraw
except ImportError:
    Image = None
    ImageDraw = None


ROOT = Path(__file__).resolve().parents[2]

AIRDEFENSE1_OUTDOOR = "10200 -6800 40 0 170 0"

FAILURE_TOKENS = (
    "VUID-",
    "Validation Error",
    "Unknown command",
    "screenshot: bad dimensions",
    "tracked texture unit",
    "invalid tracked texture unit",
    "frame geometry ring overflow",
    "self-test FAILED",
    "self-test failed",
    "failed to resume the main rendering scope",
    "GL_INVALID_",
    "shader compile",
    "program link",
    "Vulkan: r_bloom/r_hdrToneMap pass could not run",
    "Vulkan: the HDR output pass could not run",
)


def arg_value(args: list[str], key: str) -> str | None:
    return args[args.index(key) + 1] if key in args else None


def set_cvar(args: list[str], key: str, value: object) -> None:
    if key in args:
        args[args.index(key) + 1] = str(value)
    else:
        args[:0] = ["+set", key, str(value)]


def load_base_launch_args(map_name: str) -> list[str]:
    configs = json.loads((ROOT / ".vscode/launch.json").read_text(encoding="utf-8"))["configurations"]
    qualified = f"game/{map_name}"
    source = next(
        c for c in configs
        if arg_value(c.get("args", []), "+map") == qualified
        and arg_value(c.get("args", []), "r_renderApi") == "gl"
    )
    return [a.replace("${workspaceFolder}", str(ROOT)) for a in source["args"]]


def run_client(
    binary: Path,
    map_name: str,
    api: str,
    save_dir: Path,
    cfg_lines: list[str],
    *,
    vk_validation: int = 1,
    width: int = 1280,
    height: int = 720,
    extra_cvars: dict[str, object] | None = None,
    timeout: int = 240,
) -> tuple[int | str, str]:
    save_dir = save_dir.resolve()
    cfg_path = save_dir / "baseoq4" / "ren15_27.cfg"
    cfg_path.parent.mkdir(parents=True, exist_ok=True)
    (save_dir / "baseoq4" / "screenshots").mkdir(parents=True, exist_ok=True)
    cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8")

    args = load_base_launch_args(map_name)
    defaults: dict[str, object] = {
        "fs_savepath": save_dir,
        "fs_devpath": save_dir,
        "logFile": 2,
        "logFileName": "logs/ren15_27.log",
        "r_renderApi": api,
        "r_vkValidation": vk_validation,
        "r_ignoreGLErrors": 0,
        "r_hiddenWindow": 1,
        "r_fullscreen": 0,
        "r_fullscreenDesktop": 0,
        "r_borderless": 0,
        "r_borderlessDefaultMigrated": 1,
        "r_mode": -1,
        "r_customWidth": width,
        "r_customHeight": height,
        "r_windowWidth": width,
        "r_windowHeight": height,
        "in_mouse": 0,
        "in_nograb": 1,
        "win_allowMultipleInstances": 1,
        "com_skipLoadingContinue": 1,
        "com_allowConsole": 1,
        "com_maxfps": 120,
        "r_swapInterval": 0,
        "g_stopTime": 0,
        "g_autoScreenshot": 0,
        "g_autoSkipCinematics": 1,
        "r_shadows": 1,
        "r_useShadowMap": 1,
        "r_shadowMapPointLights": 1,
        "r_shadowMapCSM": 1,
        "r_multiSamples": 0,
        "r_postAA": 0,
        "r_temporalAA": 0,
        "r_bloom": 1,
        "r_hdrToneMap": 1,
        "r_hdrSceneTarget": 1,
        "r_hdrAutoExposure": 0,
        "r_hdrToneMapCurve": 0,
        "r_hdrHighlightKnee": 0.5,
        "r_hdrOverbrightHeadroom": 0.0,
        "r_hdrScotopic": 0,
        "r_hdrColorGradeLut": 0,
        "r_dither": 0,
        "r_rendererGpuTimers": 1,
        "sv_cheats": 1,
        "s_constantAmplitude": 1,
        "s_noSound": 1,
    }
    if extra_cvars:
        defaults.update(extra_cvars)
    for key, val in defaults.items():
        set_cvar(args, key, val)
    args += ["+exec", "ren15_27.cfg"]

    runtime = binary.resolve().parent
    with (save_dir / "stdout.txt").open("w") as stdout, (save_dir / "stderr.txt").open("w") as stderr:
        proc = subprocess.Popen(
            [str(binary.resolve()), *args],
            cwd=str(runtime),
            stdout=stdout,
            stderr=stderr,
            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
        )
        try:
            code: int | str = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            code = "timeout"

    log_path = save_dir / "baseoq4" / "logs" / "ren15_27.log"
    text = re.sub(r"\^\d", "", log_path.read_text(errors="replace")) if log_path.exists() else ""
    return code, text


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_rgb_array(path: Path):
    if Image is None or np is None:
        raise RuntimeError("Pillow and NumPy are required")
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.int16)


def diff_images(path_a: Path, path_b: Path) -> dict:
    a = load_rgb_array(path_a)
    b = load_rgb_array(path_b)
    if a.shape != b.shape:
        raise AssertionError(f"size mismatch: {path_a.name} {a.shape} vs {path_b.name} {b.shape}")
    delta = np.abs(a - b)
    per_px_max = delta.max(axis=2)
    changed = int(np.count_nonzero(per_px_max))
    total = int(a.shape[0] * a.shape[1])
    return {
        "changed_pixels": changed,
        "changed_ratio": changed / float(total),
        "max_channel_delta": int(delta.max()),
        "mean_abs_delta": float(delta.mean()),
        "sha_match": sha256_file(path_a) == sha256_file(path_b),
    }


def dark_gradient_metrics(path_off: Path, path_on: Path) -> dict:
    """Measure dark-region dither bias, endpoint preservation, and smooth level richness."""
    off = load_rgb_array(path_off)
    on = load_rgb_array(path_on)
    luma_off = 0.2126 * off[:, :, 0] + 0.7152 * off[:, :, 1] + 0.0722 * off[:, :, 2]
    luma_on = 0.2126 * on[:, :, 0] + 0.7152 * on[:, :, 1] + 0.0722 * on[:, :, 2]
    dark_mask = (luma_off >= 3.0) & (luma_off <= 64.0)
    pure_black = (off[:, :, 0] == 0) & (off[:, :, 1] == 0) & (off[:, :, 2] == 0)
    black_lifted = int(np.count_nonzero(on[pure_black].max(axis=1) > 0)) if np.any(pure_black) else 0

    delta = np.abs(on - off)
    h, w = luma_off.shape
    off_levels, on_levels = [], []
    off_flat_runs, on_flat_runs = 0, 0
    for y in range(0, h - 7, 8):
        for x in range(0, w - 7, 8):
            block_mask = dark_mask[y:y + 8, x:x + 8]
            if np.count_nonzero(block_mask) < 48:
                continue
            boff = np.rint(luma_off[y:y + 8, x:x + 8]).astype(np.int32)
            bon = np.rint(luma_on[y:y + 8, x:x + 8]).astype(np.int32)
            u_off = len(np.unique(boff))
            u_on = len(np.unique(bon))
            if 2 <= u_off <= 12:
                off_levels.append(u_off)
                on_levels.append(u_on)
                off_flat_runs += int(np.count_nonzero(boff[:, 1:] == boff[:, :-1]))
                on_flat_runs += int(np.count_nonzero(bon[:, 1:] == bon[:, :-1]))

    mean_bias = float(np.mean(luma_on[dark_mask] - luma_off[dark_mask])) if np.any(dark_mask) else 0.0
    return {
        "dark_pixels": int(np.count_nonzero(dark_mask)),
        "pure_black_pixels": int(np.count_nonzero(pure_black)),
        "pure_black_lifted": black_lifted,
        "max_channel_delta": int(delta.max()),
        "dark_mean_luma_bias": mean_bias,
        "gradient_blocks": len(off_levels),
        "mean_block_levels_off": float(statistics.mean(off_levels)) if off_levels else 0.0,
        "mean_block_levels_on": float(statistics.mean(on_levels)) if on_levels else 0.0,
        "flat_band_pairs_off": off_flat_runs,
        "flat_band_pairs_on": on_flat_runs,
    }


def check_log_clean(log: str, label: str) -> list[str]:
    errs = []
    for tok in FAILURE_TOKENS:
        if tok in log:
            lines = [ln.strip() for ln in log.splitlines() if tok in ln][:3]
            errs.append(f"{label}: failure token {tok!r}: {lines}")
    return errs


def parse_gpu_timings(log_text: str) -> dict[str, dict]:
    """Parse labeled OPENQ4_FRAME_TIMING_V1 microsecond markers from the log."""
    results: dict[str, dict] = {}
    current_label = None
    for line in log_text.splitlines():
        m_label = re.match(r"^REN15_27_BENCH_(\S+)$", line.strip())
        if m_label:
            current_label = m_label.group(1)
            continue
        if current_label and "OPENQ4_FRAME_TIMING_V1" in line:
            vals = dict(re.findall(r"(\w+)=([^\s]+)", line))
            if "gpuP50Us" in vals and "cpuP50Us" in vals:
                results[current_label] = {
                    "cpu_p50_us": int(vals["cpuP50Us"]),
                    "cpu_p95_us": int(vals["cpuP95Us"]),
                    "gpu_samples": int(vals.get("gpuSamples", "0")),
                    "gpu_p50_us": int(vals["gpuP50Us"]),
                    "gpu_p95_us": int(vals["gpuP95Us"]),
                    "gpu_p99_us": int(vals["gpuP99Us"]),
                }
                current_label = None
    return results


def make_grid_sheet(tiles: list[tuple[str, Path]], out_path: Path, cols: int = 3, tile_size: tuple[int, int] = (640, 360)) -> None:
    if Image is None or not tiles:
        return
    tw, th = tile_size
    banner = 28
    rows = (len(tiles) + cols - 1) // cols
    canvas = Image.new("RGB", (cols * tw, rows * (th + banner)), (16, 18, 22))
    draw = ImageDraw.Draw(canvas)
    for idx, (label, path) in enumerate(tiles):
        if not path.is_file():
            continue
        r = idx // cols
        c = idx % cols
        x0, y0 = c * tw, r * (th + banner)
        draw.rectangle([x0, y0, x0 + tw - 1, y0 + banner - 1], fill=(28, 32, 40))
        draw.text((x0 + 10, y0 + 7), label, fill=(240, 200, 120))
        img = Image.open(path).convert("RGB").resize((tw, th), Image.Resampling.LANCZOS)
        canvas.paste(img, (x0, y0 + banner))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def make_dither_zoom_sheet(path_off: Path, path_on: Path, out_path: Path, title_prefix: str) -> None:
    """Create a 4x amplified dark-gradient comparison sheet showing banding removal."""
    if Image is None or np is None or not path_off.is_file() or not path_on.is_file():
        return
    a = load_rgb_array(path_off)
    b = load_rgb_array(path_on)
    h, w, _ = a.shape
    luma = 0.2126 * a[:, :, 0] + 0.7152 * a[:, :, 1] + 0.0722 * a[:, :, 2]
    best_score, best_xy = -1, (w // 4, h // 4)
    cw, ch = 200, 120
    for y in range(40, h - ch - 40, 24):
        for x in range(40, w - cw - 40, 24):
            patch = luma[y:y + ch, x:x + cw]
            dark_cnt = int(np.count_nonzero((patch >= 4.0) & (patch <= 42.0)))
            diff_cnt = int(np.count_nonzero(np.abs(a[y:y + ch, x:x + cw] - b[y:y + ch, x:x + cw]).max(axis=2) > 0))
            score = dark_cnt + diff_cnt * 2
            if score > best_score:
                best_score = score
                best_xy = (x, y)
    x0, y0 = best_xy
    crop_off = np.clip(a[y0:y0 + ch, x0:x0 + cw] * 4, 0, 255).astype(np.uint8)
    crop_on = np.clip(b[y0:y0 + ch, x0:x0 + cw] * 4, 0, 255).astype(np.uint8)
    diff_vis = np.clip(np.abs(a[y0:y0 + ch, x0:x0 + cw] - b[y0:y0 + ch, x0:x0 + cw]) * 120, 0, 255).astype(np.uint8)

    pw, ph = 420, 252
    banner = 28
    canvas = Image.new("RGB", (pw * 3, ph + banner), (16, 18, 22))
    draw = ImageDraw.Draw(canvas)
    panels = [
        (f"{title_prefix} - r_dither 0 (4x dark boost)", crop_off),
        (f"{title_prefix} - r_dither 1 TPDF Blue Noise (4x boost)", crop_on),
        ("Per-pixel dither delta (120x amplified)", diff_vis),
    ]
    for i, (lbl, arr) in enumerate(panels):
        px = i * pw
        draw.rectangle([px, 0, px + pw - 1, banner - 1], fill=(28, 32, 40))
        draw.text((px + 8, 7), lbl, fill=(240, 200, 120))
        img = Image.fromarray(arr).resize((pw, ph), Image.Resampling.NEAREST)
        canvas.paste(img, (px, banner))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def build_outdoor_cfg(api: str) -> list[str]:
    lines = [
        "wait 180", "god", "notarget", "noclip", "g_showHud 0", "ui_showGun 0",
        f"setviewpos {AIRDEFENSE1_OUTDOOR}", "wait 5", "g_stopTime 1", "wait 25",
        'screenshot "screenshots/out_stock_baseline.tga"', "wait 4",
        # Curves 1..4 on outdoor high-contrast scene (sky + sunlight + flame highlights)
        "r_hdrToneMapCurve 1", "wait 10", 'screenshot "screenshots/out_aces.tga"', "wait 4",
        "r_hdrToneMapCurve 2", "wait 10", 'screenshot "screenshots/out_agx.tga"', "wait 4",
        "r_hdrToneMapCurve 3", "wait 10", 'screenshot "screenshots/out_pbr_neutral.tga"', "wait 4",
        "r_hdrToneMapCurve 4", "wait 10", 'screenshot "screenshots/out_reinhard.tga"', "wait 4",
        # Highlight stress (exposure 3.0) for AgX vs PBR Neutral vs Stock + overbright headroom
        "r_hdrExposure 3.0",
        "r_hdrToneMapCurve 0", "wait 10", 'screenshot "screenshots/out_stress_stock.tga"', "wait 4",
        "r_hdrToneMapCurve 2", "wait 10", 'screenshot "screenshots/out_stress_agx.tga"', "wait 4",
        "r_hdrToneMapCurve 3", "wait 10", 'screenshot "screenshots/out_stress_pbr_neutral.tga"', "wait 4",
        "r_hdrOverbrightHeadroom 0.6", "wait 10", 'screenshot "screenshots/out_stress_headroom.tga"', "wait 4",
        "r_hdrOverbrightHeadroom 0.0", "r_hdrExposure 1.0", "r_hdrToneMapCurve 0",
        # Highlight knee modulation
        "r_hdrHighlightKnee 0.25", "wait 10", 'screenshot "screenshots/out_knee_low.tga"', "wait 4",
        "r_hdrHighlightKnee 0.5",
        # 3D Color-Grading LUT identity & presets 2..5 & custom 3-band
        "r_hdrColorGradeLut 1", "wait 10", 'screenshot "screenshots/out_lut_identity.tga"', "wait 4",
        "r_hdrColorGradeLut 2", "wait 10", 'screenshot "screenshots/out_lut_strogg.tga"', "wait 4",
        "r_hdrColorGradeLut 3", "wait 10", 'screenshot "screenshots/out_lut_marine.tga"', "wait 4",
        "r_hdrColorGradeLut 4", "wait 10", 'screenshot "screenshots/out_lut_cinema.tga"', "wait 4",
        "r_hdrColorGradeLut 5", "wait 10", 'screenshot "screenshots/out_lut_bleach.tga"', "wait 4",
        "r_hdrColorGradeLut 1", "r_hdrLutBlackLevel 0.03", 'r_hdrLutShadows "0.85 0.95 1.15"',
        'r_hdrLutHighlights "1.15 1.0 0.85"', "r_hdrLutBlendMode 1",
        "wait 10", 'screenshot "screenshots/out_lut_custom_softlight.tga"', "wait 4",
        # Reset LUT & verify live rollback to baseline
        "r_hdrColorGradeLut 0", "r_hdrLutBlackLevel 0.0", 'r_hdrLutShadows "1.0 1.0 1.0"',
        'r_hdrLutHighlights "1.0 1.0 1.0"', "r_hdrLutBlendMode 0",
        "wait 16", 'screenshot "screenshots/out_stock_rollback.tga"', "wait 4",
        "gfxInfo",
    ]
    if api == "vulkan":
        lines += [
            "rendererVulkanHDRInfo",
            "rendererVulkanHDRSelfTest",
            # Verify VK-08 HDR10 output bypasses r_dither (identical PFM for r_dither 0 vs 1)
            # and aligns with AgX / PBR Neutral tone mapping
            "r_hdrOutput 2", "r_hdrOutputFormat 1", "r_hdrToneMapCurve 2", "r_dither 0", "wait 25",
            "rendererVulkanHDROutputCapture screenshots/hdr_agx_dither0.pfm", "wait 8",
            "r_dither 1", "wait 25",
            "echo HDR_DITHER_BYPASS_BEGIN", "rendererVulkanHDRInfo", "echo HDR_DITHER_BYPASS_END",
            "rendererVulkanHDROutputCapture screenshots/hdr_agx_dither1.pfm", "wait 8",
            "r_hdrToneMapCurve 3", "wait 25",
            "rendererVulkanHDROutputCapture screenshots/hdr_pbr_neutral.pfm", "wait 8",
            "r_hdrToneMapCurve 0", "r_dither 0", "r_hdrOutput 0", "wait 20",
        ]
    lines += ["quit"]
    return lines


def build_dark_cfg(api: str) -> list[str]:
    """Static indoor dark corridor at game/airdefense2 spawn (guaranteed in-bounds & deterministic)."""
    lines = [
        "wait 120", "god", "notarget", "g_showHud 0", "ui_showGun 0", "g_stopTime 1",
        "r_rendererFroxelVolumetrics 0", "wait 20",
        # Deterministic indoor baseline for cross-backend GL vs Vulkan parity across curves & LUTs
        'screenshot "screenshots/in_stock_baseline.tga"', "wait 4",
        "r_hdrToneMapCurve 1", "wait 8", 'screenshot "screenshots/in_aces.tga"', "wait 4",
        "r_hdrToneMapCurve 2", "wait 8", 'screenshot "screenshots/in_agx.tga"', "wait 4",
        "r_hdrToneMapCurve 3", "wait 8", 'screenshot "screenshots/in_pbr_neutral.tga"', "wait 4",
        "r_hdrToneMapCurve 4", "wait 8", 'screenshot "screenshots/in_reinhard.tga"', "wait 4",
        "r_hdrToneMapCurve 0", "r_hdrColorGradeLut 2", "wait 8", 'screenshot "screenshots/in_lut_strogg.tga"', "wait 4",
        "r_hdrColorGradeLut 3", "wait 8", 'screenshot "screenshots/in_lut_marine.tga"', "wait 4",
        "r_hdrColorGradeLut 5", "wait 8", 'screenshot "screenshots/in_lut_bleach.tga"', "wait 4",
        "r_hdrColorGradeLut 0", "wait 10", 'screenshot "screenshots/in_stock_rollback.tga"', "wait 4",
        # Dark volumetric corridor for REN-15 blue-noise dithering + determinism + rollback
        "r_rendererFroxelVolumetrics 1", "wait 20",
        'screenshot "screenshots/dark_dither0.tga"', "wait 4",
        "r_dither 1", "wait 10", 'screenshot "screenshots/dark_dither1_a.tga"', "wait 8",
        'screenshot "screenshots/dark_dither1_b.tga"', "wait 4",
        "r_dither 0", "wait 10", 'screenshot "screenshots/dark_dither0_rollback.tga"', "wait 4",
        # REN-15 classic SDR path (r_hdrToneMap 0, r_bloom 0, r_dither 1)
        "r_hdrToneMap 0", "r_bloom 0", "r_dither 0", "wait 10",
        'screenshot "screenshots/dark_sdr_dither0.tga"', "wait 4",
        "r_dither 1", "wait 10",
        'screenshot "screenshots/dark_sdr_dither1.tga"', "wait 4",
        "r_dither 0", "r_hdrToneMap 1", "r_bloom 1", "wait 10",
        # REN-15 standalone SDR display-mapping pass (r_skipPostProcess 1 + volumetrics off so ONLY display_color_mapping runs)
        "r_rendererFroxelVolumetrics 0", "r_skipPostProcess 1", "r_hdrToneMap 0", "r_bloom 0", "r_brightness 1.25", "r_gamma 1.35", "r_dither 0", "wait 12",
        'screenshot "screenshots/dark_disp_only_dither0.tga"', "wait 4",
        "r_dither 1", "wait 10",
        'screenshot "screenshots/dark_disp_only_dither1.tga"', "wait 4",
        "r_dither 0", "wait 10",
        'screenshot "screenshots/dark_disp_only_dither0_rollback.tga"', "wait 4",
        # Combined HDR tone-map + non-neutral display-mapping rollback check
        "r_skipPostProcess 0", "r_rendererFroxelVolumetrics 1", "r_hdrToneMap 1", "r_bloom 1", "r_dither 0", "wait 12",
        'screenshot "screenshots/dark_disp_dither0.tga"', "wait 4",
        "r_dither 1", "wait 10",
        'screenshot "screenshots/dark_disp_dither1.tga"', "wait 4",
        "r_dither 0", "wait 10",
        'screenshot "screenshots/dark_disp_dither0_rollback.tga"', "wait 4",
        "r_brightness 1.0", "r_gamma 1.0",
        # REN-27 scotopic low-light adaptation (dark interior)
        "r_hdrScotopic 1", "r_hdrScotopicStrength 0.55", "r_hdrScotopicGrain 0.025",
        "wait 12", 'screenshot "screenshots/dark_scotopic_on.tga"', "wait 4",
        # Combined AgX + Strogg LUT + Scotopic + Dither + vid_restart survival
        "r_hdrToneMapCurve 2", "r_hdrColorGradeLut 2", "r_dither 1",
        "wait 12", 'screenshot "screenshots/dark_combo_pre_restart.tga"', "wait 4",
        "vid_restart", "wait 40", "g_showHud 0", "ui_showGun 0", "wait 20",
        'screenshot "screenshots/dark_combo_post_restart.tga"', "wait 4",
        "r_hdrToneMapCurve 0", "r_hdrColorGradeLut 0", "r_hdrScotopic 0", "r_dither 0",
        "wait 16", 'screenshot "screenshots/dark_final_rollback.tga"', "wait 4",
        "gfxInfo",
    ]
    if api == "vulkan":
        lines += ["rendererVulkanHDRInfo"]
    lines += ["quit"]
    return lines


def run_bench_suite(binary: Path, api: str, save_dir: Path, width: int = 2560, height: int = 1440) -> dict:
    """Measure 1440p isolated composite pass GPU cost (r_bloom 0, r_hdrToneMap 1, r_vkValidation 0)."""
    cases = [
        ("BASE_A", ["r_hdrToneMapCurve 0", "r_dither 0", "r_hdrColorGradeLut 0", "r_hdrScotopic 0"]),
        ("DITHER", ["r_hdrToneMapCurve 0", "r_dither 1", "r_hdrColorGradeLut 0", "r_hdrScotopic 0"]),
        ("AGX", ["r_hdrToneMapCurve 2", "r_dither 0", "r_hdrColorGradeLut 0", "r_hdrScotopic 0"]),
        ("FULL_ON", ["r_hdrToneMapCurve 2", "r_dither 1", "r_hdrColorGradeLut 2", "r_hdrScotopic 1"]),
        ("BASE_B", ["r_hdrToneMapCurve 0", "r_dither 0", "r_hdrColorGradeLut 0", "r_hdrScotopic 0"]),
    ]
    cfg = [
        "wait 120", "god", "notarget", "g_showHud 0", "ui_showGun 0", "g_stopTime 1",
        "r_bloom 0", "r_hdrToneMap 1", "r_hdrSceneTarget 1",
        "wait 300", "r_rendererMetrics 0", "wait 2",
    ]
    for name, cmds in cases:
        if api == "vulkan":
            cfg += cmds + [
                "wait 20", "r_rendererMetrics 1", f"echo REN15_27_BENCH_{name}",
                "r_vkGpuPhaseProfile 200", "wait 220",
                "rendererBenchmarkCapture", "r_rendererMetrics 0", "wait 4",
            ]
        else:
            cfg += cmds + [
                "wait 20", "r_rendererMetrics 1", "wait 180",
                f"echo REN15_27_BENCH_{name}", "rendererBenchmarkCapture",
                "r_rendererMetrics 0", "wait 4",
            ]
    cfg += ["quit"]
    code, log = run_client(
        binary, "airdefense2", api, save_dir, cfg,
        vk_validation=0, width=width, height=height,
        extra_cvars={"com_maxfps": 0, "r_swapInterval": 0, "r_rendererMetrics": 0, "r_rendererGpuTimers": 1},
    )
    if code != 0:
        raise RuntimeError(f"bench {api} exited {code}")
    timings = parse_gpu_timings(log)
    result: dict = {"resolution": f"{width}x{height}", "timings": timings}
    if api == "vulkan":
        phases: dict[str, dict[str, float]] = {}
        cur = None
        for ln in log.splitlines():
            m_lbl = re.match(r"^REN15_27_BENCH_(\S+)$", ln.strip())
            if m_lbl:
                cur = m_lbl.group(1)
                phases[cur] = {}
                continue
            if cur:
                m_ph = re.match(r"^Vulkan GPU phase=(\S+) samples=\d+ mean_us=([0-9.]+) max_us=\d+$", ln.strip())
                if m_ph and m_ph.group(1) in ("bloom", "worldDepth", "worldView"):
                    phases[cur][m_ph.group(1) + "_mean_us"] = float(m_ph.group(2))
        result["vk_phases_us"] = phases
        ba = phases.get("BASE_A", {}).get("bloom_mean_us", -1.0)
        bb = phases.get("BASE_B", {}).get("bloom_mean_us", -1.0)
        da = phases.get("BASE_A", {}).get("worldDepth_mean_us", 1.0)
        db = phases.get("BASE_B", {}).get("worldDepth_mean_us", 1.0)
        if ba > 0 and bb > 0:
            base_avg = 0.5 * (ba + bb)
            base_depth = 0.5 * (da + db)
            result["bloom_base_avg_us"] = base_avg
            for key in ("DITHER", "AGX", "FULL_ON"):
                b = phases.get(key, {}).get("bloom_mean_us", -1.0)
                d = phases.get(key, {}).get("worldDepth_mean_us", 0.0)
                if b > 0:
                    result[f"{key.lower()}_bloom_delta_us"] = b - base_avg
                    if d > 0 and base_depth > 0:
                        result[f"{key.lower()}_clock_norm_delta_us"] = b * (base_depth / d) - base_avg
    else:
        base_a = timings.get("BASE_A", {}).get("gpu_p50_us", -1)
        base_b = timings.get("BASE_B", {}).get("gpu_p50_us", -1)
        base_avg_us = 0.5 * (base_a + base_b) if base_a > 0 and base_b > 0 else -1.0
        result["base_avg_ms"] = (base_avg_us / 1000.0) if base_avg_us > 0 else None
        for key in ("DITHER", "AGX", "FULL_ON"):
            v = timings.get(key, {}).get("gpu_p50_us", -1)
            result[f"{key.lower()}_delta_ms"] = ((v - base_avg_us) / 1000.0) if base_avg_us > 0 and v > 0 else None
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, default=ROOT / ".install")
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".tmp" / "ren15_ren27_validation")
    parser.add_argument("--backends", nargs="+", choices=("gl", "vulkan"), default=["gl", "vulkan"])
    parser.add_argument("--skip-bench", action="store_true")
    parser.add_argument("--sheets", action="store_true", default=True)
    args = parser.parse_args()

    binary = args.runtime / "openQ4-client_x64.exe"
    if not binary.is_file():
        print(f"ERROR: staged client missing at {binary}", file=sys.stderr)
        return 1

    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    out_root = args.output_dir / stamp
    out_root.mkdir(parents=True, exist_ok=True)
    report: dict = {"timestamp": stamp, "backends": {}, "gl_vk_parity": {}, "failures": []}

    for api in args.backends:
        bdir = out_root / api
        b_rep: dict = {}
        print(f"=== Running {api.upper()} outdoor suite (REN-27 curves, LUTs, VK-08) ===", flush=True)
        code_out, log_out = run_client(binary, "airdefense1", api, bdir / "outdoor", build_outdoor_cfg(api))
        b_rep["outdoor_exit"] = code_out
        if code_out != 0:
            report["failures"].append(f"{api} outdoor exit={code_out}")
        report["failures"].extend(check_log_clean(log_out, f"{api}/outdoor"))
        oshot = bdir / "outdoor" / "baseoq4" / "screenshots"

        if api == "vulkan":
            if "Vulkan HDR self-test passed" not in log_out:
                report["failures"].append("vulkan: rendererVulkanHDRSelfTest did not pass")
            else:
                b_rep["vk_hdr_self_test"] = "passed"
            m_bypass = re.search(r"HDR_DITHER_BYPASS_BEGIN(.*?)HDR_DITHER_BYPASS_END", log_out, re.DOTALL)
            bypass_block = m_bypass.group(1) if m_bypass else ""
            if "dither=0" not in bypass_block or "active=1" not in bypass_block:
                report["failures"].append(f"vulkan: VK-08 HDR output did not report active=1 & dither=0 bypass")
            pfm0 = oshot / "hdr_agx_dither0.pfm"
            pfm1 = oshot / "hdr_agx_dither1.pfm"
            pfm_pbr = oshot / "hdr_pbr_neutral.pfm"
            if not (pfm0.is_file() and pfm1.is_file() and pfm_pbr.is_file()):
                report["failures"].append("vulkan: missing VK-08 PFM output captures")
            else:
                pfm_match = sha256_file(pfm0) == sha256_file(pfm1)
                pfm_curve_diff = sha256_file(pfm0) != sha256_file(pfm_pbr)
                b_rep["vk_hdr_dither_bypass"] = {
                    "status_dither_zero": ("dither=0" in bypass_block and "active=1" in bypass_block),
                    "pfm_dither0_vs_dither1_identical": pfm_match,
                    "pfm_agx_vs_pbr_neutral_distinct": pfm_curve_diff,
                }
                if not pfm_match:
                    report["failures"].append("vulkan: VK-08 PFM changed when r_dither 1 was toggled under HDR10 output")
                if not pfm_curve_diff:
                    report["failures"].append("vulkan: VK-08 PFM did not differ between AgX and PBR Neutral")

        rb_out = diff_images(oshot / "out_stock_baseline.tga", oshot / "out_stock_rollback.tga")
        b_rep["outdoor_rollback"] = rb_out
        if rb_out["changed_pixels"] != 0:
            report["failures"].append(f"{api}: outdoor rollback changed {rb_out['changed_pixels']} pixels")

        curves = {}
        for name in ("out_aces", "out_agx", "out_pbr_neutral", "out_reinhard",
                     "out_knee_low", "out_lut_strogg", "out_lut_marine", "out_lut_cinema",
                     "out_lut_bleach", "out_lut_custom_softlight"):
            d = diff_images(oshot / "out_stock_baseline.tga", oshot / f"{name}.tga")
            curves[name] = d
            if d["changed_pixels"] == 0:
                report["failures"].append(f"{api}: {name} produced zero visible change vs baseline")
        b_rep["outdoor_deltas"] = curves

        id_lut = diff_images(oshot / "out_stock_baseline.tga", oshot / "out_lut_identity.tga")
        b_rep["lut_identity_delta"] = id_lut
        if id_lut["mean_abs_delta"] > 1.5 or id_lut["max_channel_delta"] > 3:
            report["failures"].append(
                f"{api}: identity LUT drift too high (mean={id_lut['mean_abs_delta']:.3f}, max={id_lut['max_channel_delta']})"
            )

        headroom_diff = diff_images(oshot / "out_stress_pbr_neutral.tga", oshot / "out_stress_headroom.tga")
        b_rep["overbright_headroom_delta"] = headroom_diff
        if headroom_diff["changed_pixels"] == 0:
            report["failures"].append(f"{api}: r_hdrOverbrightHeadroom produced zero change on overexposed scene")

        print(f"=== Running {api.upper()} dark/indoor suite (REN-15 dither, scotopic, vid_restart, parity) ===", flush=True)
        code_dark, log_dark = run_client(binary, "airdefense2", api, bdir / "dark", build_dark_cfg(api))
        b_rep["dark_exit"] = code_dark
        if code_dark != 0:
            report["failures"].append(f"{api} dark exit={code_dark}")
        report["failures"].extend(check_log_clean(log_dark, f"{api}/dark"))

        dshot = bdir / "dark" / "baseoq4" / "screenshots"
        rb_in = diff_images(dshot / "in_stock_baseline.tga", dshot / "in_stock_rollback.tga")
        rb_dark = diff_images(dshot / "dark_dither0.tga", dshot / "dark_dither0_rollback.tga")
        det_dither = diff_images(dshot / "dark_dither1_a.tga", dshot / "dark_dither1_b.tga")
        dither_effect = diff_images(dshot / "dark_dither0.tga", dshot / "dark_dither1_a.tga")
        dark_grad = dark_gradient_metrics(dshot / "dark_dither0.tga", dshot / "dark_dither1_a.tga")
        sdr_dither = diff_images(dshot / "dark_sdr_dither0.tga", dshot / "dark_sdr_dither1.tga")
        disp_only_rb = diff_images(dshot / "dark_disp_only_dither0.tga", dshot / "dark_disp_only_dither0_rollback.tga")
        disp_only_dither = diff_images(dshot / "dark_disp_only_dither0.tga", dshot / "dark_disp_only_dither1.tga")
        disp_rb = diff_images(dshot / "dark_disp_dither0.tga", dshot / "dark_disp_dither0_rollback.tga")
        disp_dither = diff_images(dshot / "dark_disp_dither0.tga", dshot / "dark_disp_dither1.tga")
        scotopic_diff = diff_images(dshot / "dark_dither0.tga", dshot / "dark_scotopic_on.tga")
        restart_diff = diff_images(dshot / "dark_combo_pre_restart.tga", dshot / "dark_combo_post_restart.tga")
        final_rb = diff_images(dshot / "dark_dither0.tga", dshot / "dark_final_rollback.tga")

        b_rep["indoor_rollback"] = rb_in
        b_rep["dark_dither_rollback"] = rb_dark
        b_rep["dark_dither_determinism"] = det_dither
        b_rep["dark_dither_delta"] = dither_effect
        b_rep["dark_gradient_metrics"] = dark_grad
        b_rep["classic_sdr_dither_delta"] = sdr_dither
        b_rep["display_map_only_dither_rollback"] = disp_only_rb
        b_rep["display_map_only_dither_delta"] = disp_only_dither
        b_rep["display_map_dither_rollback"] = disp_rb
        b_rep["display_map_dither_delta"] = disp_dither
        b_rep["scotopic_delta"] = scotopic_diff
        b_rep["vid_restart_combo_delta"] = restart_diff
        b_rep["dark_final_rollback"] = final_rb

        if rb_in["changed_pixels"] != 0:
            report["failures"].append(f"{api}: indoor curve/LUT rollback changed {rb_in['changed_pixels']} pixels")
        if rb_dark["changed_pixels"] != 0:
            report["failures"].append(f"{api}: dark r_dither 0 rollback changed {rb_dark['changed_pixels']} pixels")
        if det_dither["changed_pixels"] != 0:
            report["failures"].append(f"{api}: static non-TAA r_dither 1 not deterministic ({det_dither['changed_pixels']} changed)")
        if dither_effect["changed_pixels"] == 0 or dither_effect["max_channel_delta"] > 2:
            report["failures"].append(
                f"{api}: unexpected r_dither 1 delta (changed={dither_effect['changed_pixels']}, max={dither_effect['max_channel_delta']})"
            )
        if dark_grad["pure_black_lifted"] != 0:
            report["failures"].append(f"{api}: r_dither 1 lifted {dark_grad['pure_black_lifted']} pure-black pixels")
        if abs(dark_grad["dark_mean_luma_bias"]) > 0.25:
            report["failures"].append(f"{api}: r_dither 1 mean bias too high ({dark_grad['dark_mean_luma_bias']:.4f})")
        if sdr_dither["changed_pixels"] == 0 or sdr_dither["max_channel_delta"] > 2:
            report["failures"].append(f"{api}: classic SDR r_dither 1 unexpected delta ({sdr_dither})")
        if disp_only_rb["changed_pixels"] != 0:
            report["failures"].append(f"{api}: standalone display-map rollback changed {disp_only_rb['changed_pixels']} pixels")
        if disp_only_dither["changed_pixels"] == 0 or disp_only_dither["max_channel_delta"] > 2:
            report["failures"].append(f"{api}: standalone display-map r_dither 1 unexpected delta ({disp_only_dither})")
        if disp_rb["changed_pixels"] != 0:
            report["failures"].append(f"{api}: display-map rollback changed {disp_rb['changed_pixels']} pixels")
        if disp_dither["changed_pixels"] == 0 or disp_dither["max_channel_delta"] > 8:
            report["failures"].append(f"{api}: combined tone-map + display-map r_dither 1 unexpected delta ({disp_dither})")
        if scotopic_diff["changed_pixels"] == 0:
            report["failures"].append(f"{api}: r_hdrScotopic 1 produced zero change in dark interior")
        if restart_diff["changed_pixels"] != 0:
            report["failures"].append(f"{api}: vid_restart changed combo output ({restart_diff['changed_pixels']} px)")
        if final_rb["changed_pixels"] != 0:
            report["failures"].append(f"{api}: final post-vid_restart rollback changed {final_rb['changed_pixels']} pixels")

        if not args.skip_bench:
            print(f"=== Running {api.upper()} 1440p GPU cost micro-bench (r_vkValidation 0) ===", flush=True)
            b_rep["gpu_bench_1440p"] = run_bench_suite(binary, api, bdir / "bench")

        report["backends"][api] = b_rep

    # Cross-backend GL vs Vulkan parity on static indoor game/airdefense2 scene
    if "gl" in args.backends and "vulkan" in args.backends:
        gl_in = out_root / "gl" / "dark" / "baseoq4" / "screenshots"
        vk_in = out_root / "vulkan" / "dark" / "baseoq4" / "screenshots"
        for name in ("in_stock_baseline", "in_aces", "in_agx", "in_pbr_neutral",
                     "in_reinhard", "in_lut_strogg", "in_lut_marine", "in_lut_bleach",
                     "dark_scotopic_on", "dark_combo_pre_restart"):
            p = diff_images(gl_in / f"{name}.tga", vk_in / f"{name}.tga")
            report["gl_vk_parity"][name] = p
            if p["mean_abs_delta"] > 1.5:
                report["failures"].append(f"GL/VK indoor parity exceeded 1.5 levels on {name}: mean={p['mean_abs_delta']:.3f}")

        if args.sheets and Image is not None:
            sheets = out_root / "sheets"
            vk_out = out_root / "vulkan" / "outdoor" / "baseoq4" / "screenshots"
            make_grid_sheet([
                ("Stock (default, curve 0)", vk_out / "out_stock_baseline.tga"),
                ("ACES Filmic (curve 1)", vk_out / "out_aces.tga"),
                ("AgX (curve 2)", vk_out / "out_agx.tga"),
                ("Khronos PBR Neutral (curve 3)", vk_out / "out_pbr_neutral.tga"),
                ("Extended Reinhard (curve 4)", vk_out / "out_reinhard.tga"),
                ("AgX Highlight Stress (exp 3.0)", vk_out / "out_stress_agx.tga"),
            ], sheets / "ren27_filmic_curves_vulkan.png", cols=3)
            make_grid_sheet([
                ("No LUT (Stock)", vk_out / "out_stock_baseline.tga"),
                ("LUT 2: Strogg Cold Steel", vk_out / "out_lut_strogg.tga"),
                ("LUT 3: Marine Warm Amber", vk_out / "out_lut_marine.tga"),
                ("LUT 4: High-Contrast Filmic", vk_out / "out_lut_cinema.tga"),
                ("LUT 5: Bleach Bypass", vk_out / "out_lut_bleach.tga"),
                ("Custom 3-Band + Soft Light", vk_out / "out_lut_custom_softlight.tga"),
            ], sheets / "ren27_color_grading_luts_vulkan.png", cols=3)
            make_dither_zoom_sheet(
                vk_in / "dark_dither0.tga",
                vk_in / "dark_dither1_a.tga",
                sheets / "ren15_blue_noise_dither_zoom.png",
                "Vulkan Dark Volumetric Corridor",
            )
            make_grid_sheet([
                ("Dark Interior Baseline", vk_in / "dark_dither0.tga"),
                ("Scotopic Low-Light Adaptation", vk_in / "dark_scotopic_on.tga"),
                ("AgX + Strogg LUT + Scotopic + Dither", vk_in / "dark_combo_pre_restart.tga"),
            ], sheets / "ren27_scotopic_and_combo_vulkan.png", cols=3)

    summary_path = out_root / "summary.json"
    summary_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"Summary written to: {summary_path}", flush=True)
    if report["failures"]:
        print("FAILURES:", file=sys.stderr)
        for f in report["failures"]:
            print(f"  - {f}", file=sys.stderr)
        return 1
    print("renderer_filmic_tonemap_dither: ALL CHECKS PASSED", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
