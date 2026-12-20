#!/usr/bin/env python3
"""REN-25 validation: auto-synthesized emissive-surface and in-world GUI fill
lights (r_emissiveFillLights) on OpenGL and Vulkan.

Launches the staged client from .install/ into stock Quake 4 maps with isolated
fs_savepath directories under .tmp/, verifying:
  1. Exact byte-identical rollback (0 changed pixels, SHA-256 match) on both
     OpenGL and Vulkan after exercising every emitter category, shaping CVar,
     live falloff LUT regeneration, debug bounds overlay, and vid_restart.
  2. Independent and combined synthesis for all three emitter sources:
     - In-world GUI consoles/screens (r_emissiveFillGui 1, game/airdefense2
       Strogg terminal + game/airdefense1 vidcomm1 console).
     - Emissive world/prop surfaces (r_emissiveFillSurfaces 1, game/airdefense2
       corridor/room, game/airdefense1 hall, game/hub2 Strogg blue conduits).
     - Short-range view-weapon emissive fill (r_emissiveFillWeapon 1, close to
       a dark corridor wall with the Hyperblaster).
  3. Live shaping and budget controls:
     - r_emissiveFillMaxLights (1 vs 8), r_emissiveFillRadius (48 vs 192),
       r_emissiveFillCone (60 vs 145), r_emissiveFillFalloff (0.8 vs 3.5),
       r_emissiveFillIntensity (0.3 vs 1.2), r_emissiveFillSaturation
       (0.0 vs 1.6), and r_emissiveFillSpecular (0 diffuse-only vs 1 specular).
  4. Portal/wall containment: no behind-wall bleed across closed doors or
     solid walls separating adjacent rooms/areas.
  5. Cross-backend GL vs Vulkan visual parity on static indoor lighting,
     bit-identical Vulkan r_vkRenderThread 2 parity, render-demo neutrality
     (recording with r_emissiveFillLights 1 never bakes synthetic lights into
     the demo; playback toggles cleanly), zero Vulkan validation errors
     (r_vkValidation 1), zero GL/shader errors, and zero non-precached decl
     warnings.
  6. Clean 2560x1440 GPU & CPU A-B-A micro-benchmark (r_vkValidation 0,
     r_rendererMetrics 1) plus labeled PNG comparison sheets with 6x amplified
     contribution maps.
"""

from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import re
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

FAILURE_TOKENS = (
    "VUID-",
    "Validation Error",
    "Unknown command",
    "screenshot: bad dimensions",
    "tracked texture unit",
    "invalid tracked texture unit",
    "frame geometry ring overflow",
    "failed to resume the main rendering scope",
    "GL_INVALID_",
    "shader compile",
    "program link",
    "non pre-cached material decl _emissivefilllight",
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
    for cfg in configs:
        if (
            arg_value(cfg.get("args", []), "+map") == qualified
            and arg_value(cfg.get("args", []), "r_renderApi") == "gl"
        ):
            return [a.replace("${workspaceFolder}", str(ROOT)) for a in cfg["args"]]
    src = next(
        c for c in configs
        if arg_value(c.get("args", []), "+map") == "game/airdefense1"
        and arg_value(c.get("args", []), "r_renderApi") == "gl"
    )
    args = [a.replace("${workspaceFolder}", str(ROOT)) for a in src["args"]]
    args[args.index("+map") + 1] = qualified
    return args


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
    cfg_path = save_dir / "baseoq4" / "ren25.cfg"
    cfg_path.parent.mkdir(parents=True, exist_ok=True)
    (save_dir / "baseoq4" / "screenshots").mkdir(parents=True, exist_ok=True)
    cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8")

    args = load_base_launch_args(map_name)
    defaults: dict[str, object] = {
        "fs_savepath": save_dir,
        "fs_devpath": save_dir,
        "logFile": 2,
        "logFileName": "logs/ren25.log",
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
        "r_emissiveFillLights": 0,
        "r_rendererGpuTimers": 1,
        "sv_cheats": 1,
        "s_constantAmplitude": 1,
        "s_noSound": 1,
    }
    if extra_cvars:
        defaults.update(extra_cvars)
    for key, val in defaults.items():
        set_cvar(args, key, val)
    args += ["+exec", "ren25.cfg"]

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

    log_path = save_dir / "baseoq4" / "logs" / "ren25.log"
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
    signed = b - a
    delta = np.abs(signed)
    per_px_max = delta.max(axis=2)
    changed = int(np.count_nonzero(per_px_max))
    total = int(a.shape[0] * a.shape[1])
    mean_rgb_delta = [round(float(signed[:, :, c].mean()), 4) for c in range(3)]
    return {
        "changed_pixels": changed,
        "changed_ratio": round(changed / float(total), 6),
        "brighter_pixels": int(np.count_nonzero(signed.max(axis=2) > 0)),
        "darker_pixels": int(np.count_nonzero(signed.min(axis=2) < 0)),
        "max_channel_delta": int(delta.max()),
        "mean_signed_delta": round(float(signed.mean()), 4),
        "mean_abs_delta": round(float(delta.mean()), 4),
        "mean_rgb_delta": mean_rgb_delta,
        "sha_match": sha256_file(path_a) == sha256_file(path_b),
    }


def chroma_spread(path_base: Path, path_lit: Path) -> float:
    """Measure mean RGB chromatic spread (max-min channel delta) of added fill light."""
    a = load_rgb_array(path_base).astype(np.float32)
    b = load_rgb_array(path_lit).astype(np.float32)
    pos = np.maximum(b - a, 0.0)
    mask = pos.max(axis=2) >= 2.0
    if not np.any(mask):
        return 0.0
    p = pos[mask]
    return float(np.mean(p.max(axis=1) - p.min(axis=1)))


def check_log_clean(log: str, label: str) -> list[str]:
    errs = []
    for tok in FAILURE_TOKENS:
        if tok in log:
            lines = [ln.strip() for ln in log.splitlines() if tok in ln][:3]
            errs.append(f"{label}: failure token {tok!r}: {lines}")
    return errs


def parse_emissive_status(log: str) -> dict[str, dict]:
    """Parse labeled emissiveFill status blocks preceded by `echo REN25_TAG_<NAME>`."""
    out: dict[str, dict] = {}
    tag = None
    for line in log.splitlines():
        s = line.strip()
        m_tag = re.match(r"^REN25_TAG_(\S+)$", s)
        if m_tag:
            tag = m_tag.group(1)
            continue
        if tag and s.startswith("emissiveFill:"):
            kv = dict(re.findall(r"(\w+)=([^\s]+)", s))
            out[tag] = {
                "enabled": int(kv.get("enabled", "0")),
                "rtBypass": int(kv.get("rtBypass", "0")),
                "candGui": int(kv.get("candGui", "0")),
                "candSurf": int(kv.get("candSurf", "0")),
                "candWeapon": int(kv.get("candWeapon", "0")),
                "merged": int(kv.get("merged", "0")),
                "lights": int(kv.get("lights", "0")),
                "receivers": int(kv.get("receivers", "0")),
                "cpuUs": float(kv.get("cpuUs", "0.0")),
            }
            tag = None
    return out


def parse_gpu_timings(log_text: str) -> dict[str, dict]:
    results: dict[str, dict] = {}
    current_label = None
    for line in log_text.splitlines():
        m_label = re.match(r"^REN25_BENCH_(\S+)$", line.strip())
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


def make_comparison_sheet(
    rows: list[tuple[str, Path, Path, float]],
    out_path: Path,
    tile_size: tuple[int, int] = (560, 315),
) -> None:
    """Create a 3-column sheet: OFF baseline | ON emissive fill | Amplified contribution map."""
    if Image is None or np is None or not rows:
        return
    tw, th = tile_size
    bh = 28
    canvas = Image.new("RGB", (tw * 3, len(rows) * (th + bh)), (16, 18, 22))
    draw = ImageDraw.Draw(canvas)
    for r_idx, (title, p_off, p_on, amp) in enumerate(rows):
        if not (p_off.is_file() and p_on.is_file()):
            continue
        y0 = r_idx * (th + bh)
        off_arr = load_rgb_array(p_off)
        on_arr = load_rgb_array(p_on)
        pos_diff = np.clip(np.maximum(on_arr - off_arr, 0) * amp, 0, 255).astype(np.uint8)
        panels = [
            (f"{title} - OFF (Baseline)", Image.open(p_off).convert("RGB")),
            (f"{title} - ON (r_emissiveFillLights 1)", Image.open(p_on).convert("RGB")),
            (f"Added Fill Light ({amp:.0f}x amplified)", Image.fromarray(pos_diff)),
        ]
        for c_idx, (lbl, img) in enumerate(panels):
            x0 = c_idx * tw
            draw.rectangle([x0, y0, x0 + tw - 1, y0 + bh - 1], fill=(28, 32, 40))
            draw.text((x0 + 8, y0 + 7), lbl, fill=(240, 200, 120))
            canvas.paste(img.resize((tw, th), Image.Resampling.LANCZOS), (x0, y0 + bh))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def make_grid_sheet(
    tiles: list[tuple[str, Path]],
    out_path: Path,
    cols: int = 3,
    tile_size: tuple[int, int] = (560, 315),
) -> None:
    if Image is None or not tiles:
        return
    tw, th = tile_size
    bh = 28
    rows = (len(tiles) + cols - 1) // cols
    canvas = Image.new("RGB", (cols * tw, rows * (th + bh)), (16, 18, 22))
    draw = ImageDraw.Draw(canvas)
    for idx, (lbl, p) in enumerate(tiles):
        if not p.is_file():
            continue
        r, c = idx // cols, idx % cols
        x0, y0 = c * tw, r * (th + bh)
        draw.rectangle([x0, y0, x0 + tw - 1, y0 + bh - 1], fill=(28, 32, 40))
        draw.text((x0 + 8, y0 + 7), lbl, fill=(240, 200, 120))
        img = Image.open(p).convert("RGB").resize((tw, th), Image.Resampling.LANCZOS)
        canvas.paste(img, (x0, y0 + bh))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def build_ad2_corridor_cfg(api: str) -> list[str]:
    """Comprehensive airdefense2 suite: GUI console, surfaces, shaping CVars, specular, weapon, vid_restart, rollback."""
    lines = [
        "wait 120", "god", "notarget", "g_showHud 0", "ui_showGun 0", "g_stopTime 1", "wait 20",
        # Baseline OFF
        'screenshot "screenshots/corridor_off.png"', "wait 4",
        # Default ON (GUI + surfaces)
        "r_emissiveFillLights 1", "wait 8",
        "echo REN25_TAG_CORRIDOR_ON", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/corridor_on.png"', "wait 4",
        # GUI-only (in-world Strogg terminal)
        "r_emissiveFillGui 1", "r_emissiveFillSurfaces 0", "r_emissiveFillWeapon 0", "wait 8",
        "echo REN25_TAG_GUI_ONLY", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/corridor_gui_only.png"', "wait 4",
        # Surfaces-only (glowing panels & amber floor strips)
        "r_emissiveFillGui 0", "r_emissiveFillSurfaces 1", "r_emissiveFillWeapon 0", "wait 8",
        "echo REN25_TAG_SURF_ONLY", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/corridor_surf_only.png"', "wait 4",
        # Restore both & test specular toggle
        "r_emissiveFillGui 1", "r_emissiveFillSurfaces 1", "r_emissiveFillWeapon 1",
        "r_emissiveFillSpecular 0", "wait 8",
        'screenshot "screenshots/corridor_nospec.png"', "wait 4",
        "r_emissiveFillSpecular 1",
        # Budget cap (maxLights 1 vs default 8)
        "r_emissiveFillMaxLights 1", "wait 8",
        "echo REN25_TAG_MAX1", "rendererEmissiveFillStatus",
        'screenshot "screenshots/corridor_max1.png"', "wait 4",
        "r_emissiveFillMaxLights 8",
        # Radius cap (48 vs 192)
        "r_emissiveFillRadius 48", "wait 8",
        'screenshot "screenshots/corridor_rad48.png"', "wait 4",
        "r_emissiveFillRadius 192", "wait 8",
        'screenshot "screenshots/corridor_rad192.png"', "wait 4",
        "r_emissiveFillRadius 128",
        # Cone spread (60 vs 145)
        "r_emissiveFillCone 60", "wait 8",
        'screenshot "screenshots/corridor_cone60.png"', "wait 4",
        "r_emissiveFillCone 145", "wait 8",
        'screenshot "screenshots/corridor_cone145.png"', "wait 4",
        "r_emissiveFillCone 120",
        # Falloff exponent (0.8 vs 3.5 -> live LUT rebuild)
        "r_emissiveFillFalloff 0.8", "wait 8",
        'screenshot "screenshots/corridor_falloff08.png"', "wait 4",
        "r_emissiveFillFalloff 3.5", "wait 8",
        'screenshot "screenshots/corridor_falloff35.png"', "wait 4",
        "r_emissiveFillFalloff 2.0",
        # Intensity (0.3 vs 1.2)
        "r_emissiveFillIntensity 0.3", "wait 8",
        'screenshot "screenshots/corridor_int03.png"', "wait 4",
        "r_emissiveFillIntensity 1.2", "wait 8",
        'screenshot "screenshots/corridor_int12.png"', "wait 4",
        "r_emissiveFillIntensity 0.65",
        # Saturation (0.0 grayscale vs 1.6 vivid on GUI console)
        "r_emissiveFillGui 1", "r_emissiveFillSurfaces 0",
        "r_emissiveFillSaturation 0.0", "wait 8",
        'screenshot "screenshots/corridor_sat00.png"', "wait 4",
        "r_emissiveFillSaturation 1.6", "wait 8",
        'screenshot "screenshots/corridor_sat16.png"', "wait 4",
        "r_emissiveFillSaturation 1.15", "r_emissiveFillSurfaces 1",
        # Debug overlay
        "r_showEmissiveFillLights 1", "wait 6",
        'screenshot "screenshots/corridor_debug.png"', "wait 4",
        "r_showEmissiveFillLights 0",
    ]
    if api == "vulkan":
        # Same-frozen-frame Vulkan render-thread mode 2 parity check
        lines += [
            "r_vkRenderThread 2", "wait 12",
            'screenshot "screenshots/corridor_on_rt2.png"', "wait 4",
            "r_emissiveFillSpecular 0", "wait 8",
            'screenshot "screenshots/corridor_nospec_rt2.png"', "wait 4",
            "r_emissiveFillSpecular 1", "r_vkRenderThread 0", "wait 8",
        ]
    lines += [
        # vid_restart survival + exact rollback
        "vid_restart", "wait 40", "g_showHud 0", "ui_showGun 0", "wait 16",
        'screenshot "screenshots/corridor_post_restart_on.png"', "wait 4",
        "r_emissiveFillLights 0", "wait 12",
        "echo REN25_TAG_ROLLBACK", "rendererEmissiveFillStatus",
        'screenshot "screenshots/corridor_rollback.png"', "wait 4",
        # View-weapon short-range emissive fill close to dark corridor wall (Hyperblaster)
        "g_stopTime 0", "noclip", "setviewpos -956 1390 68 0 0 0",
        "ui_showGun 1", "give weapon_hyperblaster", "wait 35", "g_stopTime 1", "wait 12",
        'screenshot "screenshots/weapon_off.png"', "wait 4",
        "r_emissiveFillLights 1", "r_emissiveFillGui 0", "r_emissiveFillSurfaces 0", "r_emissiveFillWeapon 1",
        "wait 8",
        "echo REN25_TAG_WEAPON_ONLY", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/weapon_on.png"', "wait 4",
        "r_emissiveFillLights 0", "wait 8",
        'screenshot "screenshots/weapon_rollback.png"', "wait 4",
        # Dark Strogg elevator bay with two bright orange in-world GUI consoles
        "ui_showGun 0", "setviewpos -820 1472 68 0 0 0", "wait 16",
        'screenshot "screenshots/elev_gui_off.png"', "wait 4",
        "r_emissiveFillLights 1", "r_emissiveFillGui 1", "r_emissiveFillSurfaces 0", "r_emissiveFillWeapon 0",
        "wait 8",
        "echo REN25_TAG_ELEV_GUI", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/elev_gui_on.png"', "wait 4",
        "r_emissiveFillLights 0", "wait 8",
        'screenshot "screenshots/elev_gui_rollback.png"', "wait 4",
        # Behind-wall containment check: stand 58 units east of the spawn corridor's
        # glowing yellow GUI console (-928.1, 1472.0, 80.0) on the opposite side of
        # the solid partition wall, facing the wall with maxDist 140 (so the spawn
        # console is strictly in range if it could leak, while distant elevator GUIs
        # behind the camera are out of range). Must yield exact 0 changed pixels.
        "setviewpos -870 1472 68 0 180 0", "r_emissiveFillMaxDist 140", "wait 16",
        'screenshot "screenshots/behind_wall_off.png"', "wait 4",
        "r_emissiveFillLights 1", "r_emissiveFillGui 1", "r_emissiveFillSurfaces 0", "r_emissiveFillWeapon 0",
        "wait 8",
        "echo REN25_TAG_BEHIND_WALL", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/behind_wall_on.png"', "wait 4",
        "r_emissiveFillLights 0", "r_emissiveFillMaxDist 768", "r_emissiveFillSurfaces 1", "r_emissiveFillWeapon 1",
        "quit",
    ]
    return lines


def build_hub2_cfg() -> list[str]:
    return [
        "wait 140", "god", "notarget", "noclip", "g_showHud 0", "ui_showGun 0",
        "setviewpos 3568 -5780 -296 0 0 0", "wait 12", "g_stopTime 1", "wait 20",
        'screenshot "screenshots/hub2_off.png"', "wait 4",
        "r_emissiveFillLights 1", "wait 8",
        "echo REN25_TAG_HUB2_ON", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/hub2_on.png"', "wait 4",
        "r_emissiveFillLights 0", "wait 10",
        'screenshot "screenshots/hub2_rollback.png"', "wait 4",
        "quit",
    ]


def build_ad1_cfg() -> list[str]:
    return [
        "wait 140", "god", "notarget", "noclip", "g_showHud 0", "ui_showGun 0",
        "script sys.setShaderParm(1, 0)",
        "setviewpos 9719 -6767 0 0 225 0", "wait 10", "g_stopTime 1", "wait 25",
        'screenshot "screenshots/ad1_gui_off.png"', "wait 4",
        "r_emissiveFillLights 1", "r_emissiveFillGui 1", "r_emissiveFillSurfaces 0", "wait 8",
        "echo REN25_TAG_AD1_GUI", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/ad1_gui_on.png"', "wait 4",
        "r_emissiveFillSurfaces 1", "r_emissiveFillLights 0", "wait 8",
        'screenshot "screenshots/ad1_gui_rollback.png"', "wait 4",
        # Indoor hall with bright green terminal & light fixtures
        "setviewpos 10616 -2536 68 0 180 0", "wait 16",
        'screenshot "screenshots/ad1_hall_off.png"', "wait 4",
        "r_emissiveFillLights 1", "wait 8",
        "echo REN25_TAG_AD1_HALL", "rendererEmissiveFillStatus verbose",
        'screenshot "screenshots/ad1_hall_on.png"', "wait 4",
        "r_emissiveFillLights 0", "wait 8",
        'screenshot "screenshots/ad1_hall_rollback.png"', "wait 4",
        "quit",
    ]


def build_demo_neutrality_cfg() -> list[str]:
    """Record a render demo with r_emissiveFillLights 1, then play it back with 0 and 1."""
    return [
        "wait 120", "god", "notarget", "g_showHud 0", "ui_showGun 0", "g_stopTime 1", "wait 20",
        "r_emissiveFillLights 0", "wait 8",
        'screenshot "screenshots/live_off.png"', "wait 4",
        "r_emissiveFillLights 1", "wait 8",
        "recordDemo ren25neutral", "wait 300", "stopRecording", "wait 10",
        "r_emissiveFillLights 0", "wait 6",
        "playDemo ren25neutral", "wait 16",
        "echo REN25_TAG_DEMO_PLAY_OFF", "rendererEmissiveFillStatus",
        'screenshot "screenshots/demo_play_off.png"', "wait 4",
        "r_emissiveFillLights 1", "wait 8",
        "echo REN25_TAG_DEMO_PLAY_ON", "rendererEmissiveFillStatus",
        'screenshot "screenshots/demo_play_on.png"', "wait 4",
        "quit",
    ]


def run_bench_suite(binary: Path, api: str, save_dir: Path, width: int = 2560, height: int = 1440) -> dict:
    """Measure 1440p A-B-A GPU and front-end CPU cost on game/airdefense2 spawn."""
    cases = [
        ("BASE_A", ["r_emissiveFillLights 0"]),
        ("EMISSIVE_ON", ["r_emissiveFillLights 1"]),
        ("BASE_B", ["r_emissiveFillLights 0"]),
    ]
    cfg = [
        "wait 90", "god", "notarget", "g_showHud 0", "ui_showGun 0", "g_stopTime 1",
        "wait 180", "r_rendererMetrics 0", "wait 2",
    ]
    for name, cmds in cases:
        if api == "vulkan":
            cfg += cmds + [
                "wait 20", "r_rendererMetrics 1", f"echo REN25_BENCH_{name}",
                "r_vkGpuPhaseProfile 150", "wait 170",
                "rendererBenchmarkCapture",
                f"echo REN25_TAG_BENCH_{name}", "rendererEmissiveFillStatus",
                "r_rendererMetrics 0", "wait 4",
            ]
        else:
            cfg += cmds + [
                "wait 20", "r_rendererMetrics 1", "wait 160",
                f"echo REN25_BENCH_{name}", "rendererBenchmarkCapture",
                f"echo REN25_TAG_BENCH_{name}", "rendererEmissiveFillStatus",
                "r_rendererMetrics 0", "wait 4",
            ]
    cfg += ["quit"]
    code, log = run_client(
        binary, "airdefense2", api, save_dir, cfg,
        vk_validation=0, width=width, height=height,
        extra_cvars={"com_maxfps": 0, "r_swapInterval": 0, "r_rendererMetrics": 0, "r_rendererGpuTimers": 1, "ui_retained": 0},
    )
    if code != 0:
        raise RuntimeError(f"bench {api} exited {code}")
    timings = parse_gpu_timings(log)
    status = parse_emissive_status(log)
    ba = timings.get("BASE_A", {}).get("gpu_p50_us", -1)
    bb = timings.get("BASE_B", {}).get("gpu_p50_us", -1)
    on = timings.get("EMISSIVE_ON", {}).get("gpu_p50_us", -1)
    base_avg_us = 0.5 * (ba + bb) if ba > 0 and bb > 0 else -1.0
    result: dict = {
        "resolution": f"{width}x{height}",
        "timings": timings,
        "status_on": status.get("BENCH_EMISSIVE_ON", {}),
        "base_avg_gpu_ms": round(base_avg_us / 1000.0, 3) if base_avg_us > 0 else None,
        "emissive_on_gpu_ms": round(on / 1000.0, 3) if on > 0 else None,
        "gpu_delta_ms": round((on - base_avg_us) / 1000.0, 3) if base_avg_us > 0 and on > 0 else None,
    }
    if api == "vulkan":
        phases: dict[str, dict[str, float]] = {}
        cur = None
        for ln in log.splitlines():
            m_lbl = re.match(r"^REN25_BENCH_(\S+)$", ln.strip())
            if m_lbl:
                cur = m_lbl.group(1)
                phases[cur] = {}
                continue
            if cur:
                m_ph = re.match(r"^Vulkan GPU phase=(\S+) samples=\d+ mean_us=([0-9.]+) max_us=\d+$", ln.strip())
                if m_ph and m_ph.group(1) in ("worldView", "worldDepth", "worldLights", "bloom"):
                    phases[cur][m_ph.group(1) + "_mean_us"] = float(m_ph.group(2))
        result["vk_phases_us"] = phases
        la = phases.get("BASE_A", {}).get("worldLights_mean_us", -1.0)
        lb = phases.get("BASE_B", {}).get("worldLights_mean_us", -1.0)
        lon = phases.get("EMISSIVE_ON", {}).get("worldLights_mean_us", -1.0)
        da = phases.get("BASE_A", {}).get("worldDepth_mean_us", 1.0)
        db = phases.get("BASE_B", {}).get("worldDepth_mean_us", 1.0)
        don = phases.get("EMISSIVE_ON", {}).get("worldDepth_mean_us", 0.0)
        if la > 0 and lb > 0 and lon > 0:
            base_lights = 0.5 * (la + lb)
            base_depth = 0.5 * (da + db)
            result["vk_worldLights_base_avg_us"] = round(base_lights, 1)
            result["vk_worldLights_on_us"] = round(lon, 1)
            result["vk_worldLights_delta_us"] = round(lon - base_lights, 1)
            if don > 0 and base_depth > 0:
                result["vk_worldLights_clock_norm_delta_us"] = round(lon * (base_depth / don) - base_lights, 1)
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, default=ROOT / ".install")
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".tmp" / "ren25_validation")
    parser.add_argument("--backends", nargs="+", choices=("gl", "vulkan"), default=["gl", "vulkan"])
    parser.add_argument("--skip-bench", action="store_true")
    parser.add_argument("--skip-sheets", action="store_true")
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

        # 1. Airdefense2 corridor suite (GUI, surfaces, weapon, shaping, specular, vid_restart, rollback)
        print(f"=== Running {api.upper()} airdefense2 suite ===", flush=True)
        c_ad2, log_ad2 = run_client(binary, "airdefense2", api, bdir / "ad2", build_ad2_corridor_cfg(api))
        b_rep["ad2_exit"] = c_ad2
        if c_ad2 != 0:
            report["failures"].append(f"{api} ad2 exit={c_ad2}")
        report["failures"].extend(check_log_clean(log_ad2, f"{api}/ad2"))
        st_ad2 = parse_emissive_status(log_ad2)
        b_rep["ad2_status"] = st_ad2
        s_ad2 = bdir / "ad2" / "baseoq4" / "screenshots"

        # Rollback checks
        rb_corr = diff_images(s_ad2 / "corridor_off.png", s_ad2 / "corridor_rollback.png")
        b_rep["corridor_rollback"] = rb_corr
        if rb_corr["changed_pixels"] != 0:
            report["failures"].append(f"{api}: corridor rollback changed {rb_corr['changed_pixels']} pixels")
        if st_ad2.get("ROLLBACK", {}).get("lights", -1) != 0 or st_ad2.get("ROLLBACK", {}).get("enabled", -1) != 0:
            report["failures"].append(f"{api}: ROLLBACK status should report enabled=0 lights=0 ({st_ad2.get('ROLLBACK')})")

        rb_wpn = diff_images(s_ad2 / "weapon_off.png", s_ad2 / "weapon_rollback.png")
        b_rep["weapon_rollback"] = rb_wpn
        if rb_wpn["changed_pixels"] != 0:
            report["failures"].append(f"{api}: weapon rollback changed {rb_wpn['changed_pixels']} pixels")

        # Emitter category checks
        d_on = diff_images(s_ad2 / "corridor_off.png", s_ad2 / "corridor_on.png")
        d_gui = diff_images(s_ad2 / "corridor_off.png", s_ad2 / "corridor_gui_only.png")
        d_surf = diff_images(s_ad2 / "corridor_off.png", s_ad2 / "corridor_surf_only.png")
        d_wpn = diff_images(s_ad2 / "weapon_off.png", s_ad2 / "weapon_on.png")
        d_spec = diff_images(s_ad2 / "corridor_nospec.png", s_ad2 / "corridor_on.png")
        d_restart = diff_images(s_ad2 / "corridor_on.png", s_ad2 / "corridor_post_restart_on.png")
        b_rep["corridor_on"] = d_on
        b_rep["corridor_gui_only"] = d_gui
        b_rep["corridor_surf_only"] = d_surf
        b_rep["weapon_only"] = d_wpn
        b_rep["specular_toggle"] = d_spec
        b_rep["vid_restart_parity"] = d_restart

        if st_ad2.get("GUI_ONLY", {}).get("candGui", 0) < 1 or d_gui["brighter_pixels"] < 5000:
            report["failures"].append(f"{api}: in-world GUI fill failed (status={st_ad2.get('GUI_ONLY')}, d={d_gui})")
        if st_ad2.get("SURF_ONLY", {}).get("candSurf", 0) < 1 or d_surf["brighter_pixels"] < 5000:
            report["failures"].append(f"{api}: surface fill failed (status={st_ad2.get('SURF_ONLY')}, d={d_surf})")
        if st_ad2.get("WEAPON_ONLY", {}).get("candWeapon", 0) < 1 or d_wpn["brighter_pixels"] < 2000:
            report["failures"].append(f"{api}: view-weapon fill failed (status={st_ad2.get('WEAPON_ONLY')}, d={d_wpn})")
        if d_spec["brighter_pixels"] < 1000:
            report["failures"].append(f"{api}: r_emissiveFillSpecular toggle produced insufficient delta ({d_spec})")
        if d_restart["mean_abs_delta"] > 0.5:
            report["failures"].append(f"{api}: vid_restart drift too high ({d_restart})")

        # Shaping controls checks
        if st_ad2.get("MAX1", {}).get("lights", 99) != 1:
            report["failures"].append(f"{api}: r_emissiveFillMaxLights 1 did not cap lights to 1 ({st_ad2.get('MAX1')})")
        d_max1 = diff_images(s_ad2 / "corridor_max1.png", s_ad2 / "corridor_on.png")
        d_rad = diff_images(s_ad2 / "corridor_rad48.png", s_ad2 / "corridor_rad192.png")
        d_cone = diff_images(s_ad2 / "corridor_cone60.png", s_ad2 / "corridor_cone145.png")
        d_falloff = diff_images(s_ad2 / "corridor_falloff35.png", s_ad2 / "corridor_falloff08.png")
        d_int = diff_images(s_ad2 / "corridor_int03.png", s_ad2 / "corridor_int12.png")
        d_sat = diff_images(s_ad2 / "corridor_sat00.png", s_ad2 / "corridor_sat16.png")
        c_sat00 = chroma_spread(s_ad2 / "corridor_off.png", s_ad2 / "corridor_sat00.png")
        c_sat16 = chroma_spread(s_ad2 / "corridor_off.png", s_ad2 / "corridor_sat16.png")
        b_rep["shaping"] = {
            "max1_vs_8": d_max1,
            "rad48_vs_192": d_rad,
            "cone60_vs_145": d_cone,
            "falloff35_vs_08": d_falloff,
            "int03_vs_12": d_int,
            "sat00_vs_16": d_sat,
            "sat00_chroma": round(c_sat00, 4),
            "sat16_chroma": round(c_sat16, 4),
        }
        for cname, cdiff in (("maxLights", d_max1), ("radius", d_rad), ("cone", d_cone),
                             ("falloff", d_falloff), ("intensity", d_int), ("saturation", d_sat)):
            if cdiff["changed_pixels"] < 1000:
                report["failures"].append(f"{api}: shaping control {cname} produced insufficient change ({cdiff})")
        if d_falloff["mean_signed_delta"] <= 0.0:
            report["failures"].append(f"{api}: lower falloff exponent (0.8) should be brighter than 3.5 ({d_falloff})")
        if d_int["mean_signed_delta"] <= 0.0:
            report["failures"].append(f"{api}: intensity 1.2 should be brighter than 0.3 ({d_int})")
        if c_sat16 <= c_sat00:
            report["failures"].append(f"{api}: saturation 1.6 chroma ({c_sat16:.3f}) not > 0.0 ({c_sat00:.3f})")

        # Dark elevator bay GUI consoles + behind-wall containment check
        d_elev = diff_images(s_ad2 / "elev_gui_off.png", s_ad2 / "elev_gui_on.png")
        rb_elev = diff_images(s_ad2 / "elev_gui_off.png", s_ad2 / "elev_gui_rollback.png")
        b_rep["elev_gui_on"] = d_elev
        b_rep["elev_gui_rollback"] = rb_elev
        if rb_elev["changed_pixels"] != 0:
            report["failures"].append(f"{api}: elevator GUI rollback changed {rb_elev['changed_pixels']} pixels")
        if d_elev["brighter_pixels"] < 5000:
            report["failures"].append(f"{api}: elevator GUI fill delta too small ({d_elev})")

        d_behind = diff_images(s_ad2 / "behind_wall_off.png", s_ad2 / "behind_wall_on.png")
        b_rep["behind_wall"] = d_behind
        if d_behind["changed_pixels"] != 0:
            report["failures"].append(f"{api}: behind-wall GUI leaked {d_behind['changed_pixels']} pixels")

        if api == "vulkan":
            d_rt2_on = diff_images(s_ad2 / "corridor_on.png", s_ad2 / "corridor_on_rt2.png")
            d_rt2_ns = diff_images(s_ad2 / "corridor_nospec.png", s_ad2 / "corridor_nospec_rt2.png")
            b_rep["vk_rt2_parity"] = {"on": d_rt2_on, "nospec": d_rt2_ns}
            if d_rt2_on["changed_pixels"] != 0 or d_rt2_ns["changed_pixels"] != 0:
                report["failures"].append(f"vulkan: r_vkRenderThread 2 diverged from inline (on={d_rt2_on}, nospec={d_rt2_ns})")

        # 2. HUB2 blue Strogg conduits suite
        print(f"=== Running {api.upper()} hub2 suite ===", flush=True)
        c_hub2, log_hub2 = run_client(binary, "hub2", api, bdir / "hub2", build_hub2_cfg())
        b_rep["hub2_exit"] = c_hub2
        if c_hub2 != 0:
            report["failures"].append(f"{api} hub2 exit={c_hub2}")
        report["failures"].extend(check_log_clean(log_hub2, f"{api}/hub2"))
        s_hub2 = bdir / "hub2" / "baseoq4" / "screenshots"
        d_hub2 = diff_images(s_hub2 / "hub2_off.png", s_hub2 / "hub2_on.png")
        rb_hub2 = diff_images(s_hub2 / "hub2_off.png", s_hub2 / "hub2_rollback.png")
        b_rep["hub2_on"] = d_hub2
        b_rep["hub2_rollback"] = rb_hub2
        if rb_hub2["changed_pixels"] != 0:
            report["failures"].append(f"{api}: hub2 rollback changed {rb_hub2['changed_pixels']} pixels")
        if d_hub2["brighter_pixels"] < 10000 or d_hub2["mean_rgb_delta"][2] <= d_hub2["mean_rgb_delta"][0]:
            report["failures"].append(f"{api}: hub2 blue emissive fill unexpected ({d_hub2})")

        # 3. Airdefense1 vidcomm1 GUI + indoor hall suite
        print(f"=== Running {api.upper()} airdefense1 suite ===", flush=True)
        c_ad1, log_ad1 = run_client(binary, "airdefense1", api, bdir / "ad1", build_ad1_cfg())
        b_rep["ad1_exit"] = c_ad1
        if c_ad1 != 0:
            report["failures"].append(f"{api} ad1 exit={c_ad1}")
        report["failures"].extend(check_log_clean(log_ad1, f"{api}/ad1"))
        s_ad1 = bdir / "ad1" / "baseoq4" / "screenshots"
        d_ad1_gui = diff_images(s_ad1 / "ad1_gui_off.png", s_ad1 / "ad1_gui_on.png")
        rb_ad1_gui = diff_images(s_ad1 / "ad1_gui_off.png", s_ad1 / "ad1_gui_rollback.png")
        d_ad1_hall = diff_images(s_ad1 / "ad1_hall_off.png", s_ad1 / "ad1_hall_on.png")
        rb_ad1_hall = diff_images(s_ad1 / "ad1_hall_off.png", s_ad1 / "ad1_hall_rollback.png")
        b_rep["ad1_gui_on"] = d_ad1_gui
        b_rep["ad1_gui_rollback"] = rb_ad1_gui
        b_rep["ad1_hall_on"] = d_ad1_hall
        b_rep["ad1_hall_rollback"] = rb_ad1_hall
        if rb_ad1_gui["changed_pixels"] != 0 or rb_ad1_hall["changed_pixels"] != 0:
            report["failures"].append(f"{api}: ad1 rollback nonzero (gui={rb_ad1_gui['changed_pixels']}, hall={rb_ad1_hall['changed_pixels']})")
        if d_ad1_gui["brighter_pixels"] < 2000 or d_ad1_hall["brighter_pixels"] < 20000:
            report["failures"].append(f"{api}: ad1 fill delta too small (gui={d_ad1_gui}, hall={d_ad1_hall})")

        # 4. Render-demo neutrality suite
        print(f"=== Running {api.upper()} render-demo neutrality suite ===", flush=True)
        c_demo, log_demo = run_client(binary, "airdefense2", api, bdir / "demo", build_demo_neutrality_cfg())
        b_rep["demo_exit"] = c_demo
        if c_demo != 0:
            report["failures"].append(f"{api} demo exit={c_demo}")
        report["failures"].extend(check_log_clean(log_demo, f"{api}/demo"))
        st_demo = parse_emissive_status(log_demo)
        s_demo = bdir / "demo" / "baseoq4" / "screenshots"
        d_demo_off_vs_live = diff_images(s_demo / "live_off.png", s_demo / "demo_play_off.png")
        d_demo_off_vs_on = diff_images(s_demo / "demo_play_off.png", s_demo / "demo_play_on.png")
        b_rep["demo_neutrality"] = {
            "status_play_off": st_demo.get("DEMO_PLAY_OFF", {}),
            "status_play_on": st_demo.get("DEMO_PLAY_ON", {}),
            "play_off_vs_live_off": d_demo_off_vs_live,
            "play_off_vs_play_on": d_demo_off_vs_on,
        }
        if st_demo.get("DEMO_PLAY_OFF", {}).get("lights", -1) != 0:
            report["failures"].append(f"{api}: demo playback with r_emissiveFillLights 0 reported lights!=0")
        if d_demo_off_vs_live["mean_abs_delta"] > 1.5:
            report["failures"].append(f"{api}: demo recorded with fill lights leaked into play_off ({d_demo_off_vs_live})")
        if d_demo_off_vs_on["brighter_pixels"] < 20000:
            report["failures"].append(f"{api}: demo playback with r_emissiveFillLights 1 did not synthesize fill ({d_demo_off_vs_on})")

        # 5. 2560x1440 GPU & CPU A-B-A benchmark
        if not args.skip_bench:
            print(f"=== Running {api.upper()} 2560x1440 A-B-A GPU/CPU micro-benchmark ===", flush=True)
            b_rep["bench_1440p"] = run_bench_suite(binary, api, bdir / "bench")

        # Visual comparison sheets
        if not args.skip_sheets and Image is not None:
            make_comparison_sheet([
                ("AD2 Dark Elevator Bay (In-World GUI Consoles)", s_ad2 / "elev_gui_off.png", s_ad2 / "elev_gui_on.png", 5.0),
                ("AD2 Strogg Corridor (GUI + Panels)", s_ad2 / "corridor_off.png", s_ad2 / "corridor_on.png", 6.0),
                ("AD2 View-Weapon Fill (Hyperblaster)", s_ad2 / "weapon_off.png", s_ad2 / "weapon_on.png", 6.0),
                ("HUB2 Strogg Blue Energy Conduits", s_hub2 / "hub2_off.png", s_hub2 / "hub2_on.png", 6.0),
                ("AD1 Hall Emissive Panels", s_ad1 / "ad1_hall_off.png", s_ad1 / "ad1_hall_on.png", 6.0),
            ], out_root / f"ren25_showcase_{api}.png")
            make_grid_sheet([
                ("Baseline OFF", s_ad2 / "corridor_off.png"),
                ("GUI Console Only", s_ad2 / "corridor_gui_only.png"),
                ("World Surfaces Only", s_ad2 / "corridor_surf_only.png"),
                ("Combined Default (Specular ON)", s_ad2 / "corridor_on.png"),
                ("Diffuse-Only (Specular OFF)", s_ad2 / "corridor_nospec.png"),
                ("High Intensity (1.2)", s_ad2 / "corridor_int12.png"),
                ("Tight Cone (60 deg) / Radius 48", s_ad2 / "corridor_rad48.png"),
                ("Wide Radius (192)", s_ad2 / "corridor_rad192.png"),
                ("Debug Frustum Bounds Overlay", s_ad2 / "corridor_debug.png"),
            ], out_root / f"ren25_controls_{api}.png", cols=3)

        report["backends"][api] = b_rep

    # Cross-backend GL vs Vulkan parity:
    # - Static indoor corridor scenes verify direct raw frame parity (<= 1.5 levels).
    # - Both corridor and animated-haze hub2 verify added-light delta parity
    #   |(GL_on - GL_off) - (VK_on - VK_off)| (<= 0.25 levels).
    if "gl" in args.backends and "vulkan" in args.backends:
        gl_ad2 = out_root / "gl" / "ad2" / "baseoq4" / "screenshots"
        vk_ad2 = out_root / "vulkan" / "ad2" / "baseoq4" / "screenshots"
        gl_hub2 = out_root / "gl" / "hub2" / "baseoq4" / "screenshots"
        vk_hub2 = out_root / "vulkan" / "hub2" / "baseoq4" / "screenshots"
        for name, a_p, b_p in (
            ("corridor_off", gl_ad2 / "corridor_off.png", vk_ad2 / "corridor_off.png"),
            ("corridor_on", gl_ad2 / "corridor_on.png", vk_ad2 / "corridor_on.png"),
            ("corridor_gui_only", gl_ad2 / "corridor_gui_only.png", vk_ad2 / "corridor_gui_only.png"),
            ("corridor_nospec", gl_ad2 / "corridor_nospec.png", vk_ad2 / "corridor_nospec.png"),
        ):
            d = diff_images(a_p, b_p)
            report["gl_vk_parity"][name] = d
            if d["mean_abs_delta"] > 1.5:
                report["failures"].append(f"GL/VK parity drift on {name}: mean_abs_delta={d['mean_abs_delta']:.3f}")
        for name, gl0, gl1, vk0, vk1 in (
            ("corridor_added_delta", gl_ad2 / "corridor_off.png", gl_ad2 / "corridor_on.png",
             vk_ad2 / "corridor_off.png", vk_ad2 / "corridor_on.png"),
            ("hub2_added_delta", gl_hub2 / "hub2_off.png", gl_hub2 / "hub2_on.png",
             vk_hub2 / "hub2_off.png", vk_hub2 / "hub2_on.png"),
        ):
            g_delta = load_rgb_array(gl1).astype(np.float32) - load_rgb_array(gl0).astype(np.float32)
            v_delta = load_rgb_array(vk1).astype(np.float32) - load_rgb_array(vk0).astype(np.float32)
            diff_d = np.abs(g_delta - v_delta)
            mean_d = round(float(diff_d.mean()), 4)
            report["gl_vk_parity"][name] = {"mean_abs_delta": mean_d, "max_channel_delta": int(diff_d.max())}
            if mean_d > 0.25:
                report["failures"].append(f"GL/VK added-light delta parity drift on {name}: mean_abs_delta={mean_d:.4f}")

    report_path = out_root / "report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"\nReport written to {report_path}")
    print(json.dumps({
        "failures": report["failures"],
        "gl_vk_parity": {k: v["mean_abs_delta"] for k, v in report["gl_vk_parity"].items()},
        "bench_1440p": {k: v.get("bench_1440p", {}) for k, v in report["backends"].items()},
    }, indent=2))
    if report["failures"]:
        print(f"FAILED with {len(report['failures'])} issue(s).", file=sys.stderr)
        return 1
    print("ALL REN-25 VALIDATION CHECKS PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
