#!/usr/bin/env python3
"""Generate and master original security shutter audio for Awakening M04 (Prison).

Follows the same offline asset workflow as tools/assets/awakening_turret/motor.py:
raw ElevenLabs Sound Effects v2 takes are cached under .tmp/prison-shutters/raw/
(never committed), then layered, aligned, crossfaded, and mastered into 44.1 kHz
mono Ogg Vorbis files under content/baseoq4/pak3/sound/openq4/awakening/prison/
alongside content/baseoq4/pak3/sound/openq4_prison_shutters.sndshd.

The two adjacent armored window shutters (sec_windowShield_01 and
sec_windowShield_02) move simultaneously over 4.0 s:
  - Closing (run_for_alarm):        accel 1.0 s, linear 2.5 s, decel 0.5 s
  - Opening (unlockSecRoomDoors):   accel 0.5 s, linear 3.0 s, decel 0.5 s

Each phase carries two distinct mastered takes so both shutters play independent
recordings (via s_diversity) with zero comb filtering.
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path
import sys

import numpy as np
from scipy import signal

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

from elevenlabs_voice import GAME_RATE as RATE, encode_ogg, read_wav, write_wav

RAW = ROOT / ".tmp/prison-shutters/raw"
WORK = ROOT / ".tmp/prison-shutters/processed"
PACK = ROOT / "content/baseoq4/pak3"
OUT_DIR = PACK / "sound/openq4/awakening/prison"
SHADERS_PATH = PACK / "sound/openq4_prison_shutters.sndshd"

# (duration_seconds, loop, prompt_influence, prompt)
TAKES: dict[str, tuple[float, bool, float, str]] = {
    "close_start_1": (
        1.5, False, 0.55,
        "Heavy armored sci-fi steel blast shutter unlatching from ceiling housing to drop shut: "
        "sharp heavy steel latch release clunk, short pressurized pneumatic valve burst, and a "
        "massive geared electric-hydraulic motor engaging under heavy torque. Close, punchy, dry "
        "industrial mechanical foley, no music, no voices, no explosions.",
    ),
    "close_start_2": (
        1.5, False, 0.55,
        "Industrial fortified steel window shutter lockdown engagement: crisp metallic retention "
        "catch releasing, brief compressed air hiss, and heavy worm-gear hydraulic drive spooling "
        "up as a thick steel armor plate starts descending in iron tracks. Close dry machinery "
        "foley, no music, no voices, no ambience.",
    ),
    "close_move_1": (
        3.6, True, 0.55,
        "Seamless steady loop of a massive vertical armored steel blast shutter grinding smoothly "
        "downward along heavy greased iron guide rails. Deep low hydraulic gear motor hum layered "
        "with dense metallic track friction and heavy industrial plate vibration. Constant steady "
        "speed and pitch, close dry mechanical recording, no impacts, no start or stop, no music.",
    ),
    "close_move_2": (
        3.6, True, 0.55,
        "Seamless steady loop of a thick industrial steel security bulkhead sliding downward under "
        "motorized hydraulic control inside reinforced steel wall channels. Heavy low geared drive "
        "rumble, dark resonant metal-on-metal sliding grind, subtle mechanical roller rattle. "
        "Steady constant speed and pitch, close dry machinery, no slams, no start or stop, no music.",
    ),
    "close_decel_1": (
        1.1, False, 0.55,
        "Heavy armored steel blast shutter braking rapidly right before seating: short descending "
        "geared hydraulic motor pitch wind-down layered with tight pressurized pneumatic cylinder "
        "brake hiss and heavy steel track friction slowing to a stop. Close dry industrial foley, "
        "no final bang, no music, no voices.",
    ),
    "close_decel_2": (
        1.1, False, 0.55,
        "Massive vertical steel security door decelerating into its lower frame: brief pneumatic "
        "damping hiss and heavy geared electric drive slowing down sharply over half a second with "
        "metallic rail drag. Close dry mechanical sound effect, no crash, no music, no voices.",
    ),
    "close_stop_1": (
        1.8, False, 0.60,
        "Massive armored steel blast shutter slamming forcefully shut into a reinforced iron sill "
        "frame: brutal deep metallic THUD-SLAM followed immediately by heavy twin steel locking "
        "deadbolts snapping shut with a crisp resonant metallic KA-CHUNK seal and tight steel ring. "
        "Close visceral industrial foley, dry, no gunfire, no explosion, no music.",
    ),
    "close_stop_2": (
        1.8, False, 0.60,
        "Heavy fortified sci-fi steel security shutter hitting the bottom stop and sealing locked: "
        "authoritative heavy iron impact thud followed a beat later by thick pneumatic steel bolts "
        "clanking firmly into lockdown with a tight metallic resonance. Close punchy dry machinery "
        "foley, no explosions, no voices, no music.",
    ),
    "open_start_1": (
        1.3, False, 0.55,
        "Heavy steel blast shutter unlocking from lockdown to open upward: crisp twin armored steel "
        "deadbolts snapping open with a sharp metallic UNLATCH CLACK, short pneumatic seal release "
        "hiss, and a high-torque industrial hoist clutch engaging under load. Close punchy dry "
        "mechanical foley, no music, no voices.",
    ),
    "open_start_2": (
        1.3, False, 0.55,
        "Fortified industrial steel window shutter releasing its bottom locks to lift open: solid "
        "metallic bolt retraction clank, brief pressurized air vent, and geared electric winch "
        "engaging with heavy mechanical bite to lift a thick armor plate. Close dry machinery "
        "foley, no music, no voices.",
    ),
    "open_move_1": (
        3.6, True, 0.55,
        "Seamless steady loop of a heavy industrial electric hoist and worm-gear winch straining "
        "under gravity to lift a massive vertical steel blast shutter upward along iron tracks. "
        "Distinctive upward-load geared motor whine over deep chain-and-rail steel rumble. Steady "
        "constant speed and pitch, close dry mechanical recording, no impacts, no start or stop, no music.",
    ),
    "open_move_2": (
        3.6, True, 0.55,
        "Seamless steady loop of a motorized hydraulic lift winch hauling a thick vertical armored "
        "steel security shutter upward inside steel wall channels. Straining high-torque gear drive "
        "hum, heavy steel roller friction, and steady industrial hoisting rumble. Constant speed, "
        "close dry machinery, no bangs, no start or stop, no music.",
    ),
    "open_decel_1": (
        1.1, False, 0.55,
        "Heavy industrial electric hoist motor powering down smoothly as a vertical steel shutter "
        "finishes retracting upward: short descending winch gear whine with a controlled pneumatic "
        "pressure bleed hiss over half a second. Close dry mechanical foley, no music, no voices.",
    ),
    "open_decel_2": (
        1.1, False, 0.55,
        "Motorized steel shutter winch slowing into an overhead housing: brief descending geared "
        "motor pitch drop and smooth compressed air vent release over half a second. Close dry "
        "industrial machinery sound, no bang, no music, no voices.",
    ),
    "open_stop_1": (
        1.4, False, 0.55,
        "Heavy vertical steel blast shutter reaching the top of its ceiling recess and latching "
        "open: solid muffled overhead metallic stop thud followed immediately by a crisp heavy "
        "mechanical upper retention catch click settling firmly in place. Close dry industrial "
        "foley, controlled recessed stop, no explosion, no music.",
    ),
    "open_stop_2": (
        1.4, False, 0.55,
        "Armored industrial steel shutter seating cleanly into its upper overhead pocket: firm "
        "damped metallic top-stop clunk with a neat secondary steel latch lock click and short "
        "tight metal decay. Close dry mechanical foley, controlled stop, no music, no voices.",
    ),
}

# Sound shader definitions: (shader_name, base_stem, looping, volume_db)
# Calibrated for two adjacent shutters moving simultaneously under
# s_speakerFraction (0.65) with clean headroom and no clipping.
# minDistance 120 / maxDistance 1200 with no_occlusion keeps both shutters bold
# from either side of the security booth windows (and while retracted in area -1).
SHADERS: list[tuple[str, str, bool, float]] = [
    ("oq4_prison_shutter_close_start", "close_start", False, -1.0),
    ("oq4_prison_shutter_close_move",  "close_move",  True,  -1.5),
    ("oq4_prison_shutter_close_decel", "close_decel", False, -1.5),
    ("oq4_prison_shutter_close_stop",  "close_stop",  False,  0.5),
    ("oq4_prison_shutter_open_start",  "open_start",  False, -1.0),
    ("oq4_prison_shutter_open_move",   "open_move",   True,  -1.5),
    ("oq4_prison_shutter_open_decel",  "open_decel",  False, -1.5),
    ("oq4_prison_shutter_open_stop",   "open_stop",   False, -0.5),
]


def frames(seconds: float) -> int:
    return round(seconds * RATE)


def generate() -> None:
    from elevenlabs_voice import request

    RAW.mkdir(parents=True, exist_ok=True)
    for name, (seconds, loop, influence, prompt) in TAKES.items():
        path = RAW / f"{name}.wav"
        if path.is_file():
            print(f"cached  {name}: {path.stat().st_size} bytes", flush=True)
            continue
        data = request(
            "POST",
            "/v1/sound-generation",
            {
                "model_id": "eleven_text_to_sound_v2",
                "text": prompt,
                "duration_seconds": seconds,
                "loop": loop,
                "prompt_influence": influence,
            },
            {"output_format": "wav_44100"},
            expect_json=False,
            attempts=2,
        )
        if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
            raise ValueError(f"Unexpected audio format for {name}")
        path.write_bytes(data)
        print(f"fetched {name}: {len(data)} bytes", flush=True)


def bandpass(x: np.ndarray, lo: float, hi: float, order: int = 3) -> np.ndarray:
    sos = signal.butter(order, [lo, hi], btype="bandpass", fs=RATE, output="sos")
    return signal.sosfilt(sos, x)


def active_rms(x: np.ndarray) -> float:
    n = (len(x) // 512) * 512
    if n <= 0:
        return float(np.sqrt(np.mean(x ** 2))) + 1e-9
    frames_2d = x[:n].reshape(-1, 512)
    p = np.mean(frames_2d ** 2, axis=1)
    active = p[p > p.max() * 0.02]
    return float(np.sqrt(active.mean())) if active.size else float(np.sqrt(np.mean(x ** 2))) + 1e-9


def load_source(name: str, pitch: float = 1.0, lo: float = 36.0, hi: float = 14500.0) -> np.ndarray:
    x = read_wav(RAW / f"{name}.wav")
    x = x - np.mean(x)
    if abs(pitch - 1.0) > 1e-4:
        x = signal.resample_poly(x, 100, round(100 * pitch))
    x = bandpass(x, lo, hi)
    return x / active_rms(x)


def cut(x: np.ndarray, start_s: float, dur_s: float, att_s: float = 0.002, rel_s: float = 0.05) -> np.ndarray:
    a = min(len(x) - 1, max(0, frames(start_s)))
    b = min(len(x), a + frames(dur_s))
    y = x[a:b].copy()
    if len(y) < 4:
        return np.zeros(max(4, frames(dur_s)))
    att = min(len(y) // 3, max(1, frames(att_s)))
    rel = min(len(y) // 2, max(1, frames(rel_s)))
    y[:att] *= np.sin(np.linspace(0, np.pi / 2, att)) ** 2
    y[-rel:] *= np.cos(np.linspace(0, np.pi / 2, rel)) ** 2
    return y


def cycle(x: np.ndarray, start_s: float, dur_s: float, overlap_s: float = 0.22) -> np.ndarray:
    """Equal-power crossfaded seamless loop slice."""
    a = frames(start_s)
    n = frames(dur_s)
    fade = frames(overlap_s)
    if a + n + fade > len(x):
        a = max(0, len(x) - n - fade)
    out = x[a:a + n].copy()
    tail = x[a + n:a + n + fade]
    phase = np.linspace(0, np.pi / 2, fade)
    out[:fade] = out[:fade] * np.sin(phase) + tail * np.cos(phase)
    return out


def pitch_spindown(x: np.ndarray, dur_s: float, rate_start: float = 1.0, rate_end: float = 0.52,
                   start_s: float = 0.25) -> np.ndarray:
    """Physically decelerate a steady motor/rail loop over dur_s via variable-rate resampling."""
    n = frames(dur_s)
    t = np.linspace(0.0, 1.0, n)
    # Smooth quadratic-eased speed drop matching EXTRAPOLATION_DECELLINEAR
    speed = rate_start + (rate_end - rate_start) * (t ** 1.35)
    pos = frames(start_s) + np.cumsum(speed)
    idx = pos % len(x)
    i0 = np.floor(idx).astype(np.int64)
    i1 = (i0 + 1) % len(x)
    frac = idx - i0
    y = x[i0] * (1.0 - frac) + x[i1] * frac
    # Smooth crossfade-in (25 ms) from the moving loop and taper cleanly to zero at stop
    att = frames(0.025)
    y[:att] *= np.sin(np.linspace(0, np.pi / 2, att)) ** 2
    y *= np.cos(np.linspace(0, np.pi / 2, n)) ** 1.4
    return y


def mix_layers(length_s: float, layers: list[tuple[np.ndarray, float, float]]) -> np.ndarray:
    """Place (audio, offset_s, linear_gain) layers onto a shared buffer."""
    out = np.zeros(frames(length_s), dtype=np.float64)
    for seg, offset_s, gain in layers:
        pos = frames(offset_s)
        if pos >= len(out):
            continue
        end = min(len(out), pos + len(seg))
        out[pos:end] += gain * seg[:end - pos]
    return out


def finish(x: np.ndarray, target_rms_db: float, ceiling: float = 0.89, fade_end_s: float = 0.0) -> np.ndarray:
    y = x - np.mean(x)
    if fade_end_s > 0:
        n = min(len(y) // 3, frames(fade_end_s))
        y[-n:] *= np.cos(np.linspace(0, np.pi / 2, n)) ** 2
    target_lin = 10.0 ** (target_rms_db / 20.0)
    y = y * (target_lin / active_rms(y))
    y = ceiling * np.tanh(y / ceiling)
    return y - np.mean(y)


def spectral_profile(x: np.ndarray) -> tuple[float, float, float, float]:
    spec = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2
    freqs = np.fft.rfftfreq(len(x), 1.0 / RATE)
    total = spec.sum() + 1e-18
    centroid = float(np.sum(freqs * spec) / total)
    lo = float(spec[(freqs >= 30) & (freqs < 250)].sum() / total)
    mid = float(spec[(freqs >= 250) & (freqs < 2500)].sum() / total)
    hi = float(spec[(freqs >= 2500) & (freqs <= 16000)].sum() / total)
    return centroid, lo, mid, hi


def build_all() -> dict[str, np.ndarray]:
    """Layer and align all 16 mastered shutter cues (2 independent takes x 8 cues)."""
    out: dict[str, np.ndarray] = {}

    # 1. CLOSE START (t = 0.0s, accel = 1.0s): heavy ceiling latch release +
    #    pneumatic air burst + structural release thump + descending motor engage.
    for idx, (p_clunk, p_air, p_thump, air_off) in enumerate(
        [(1.00, 0.96, 1.00, 0.025), (0.93, 0.86, 0.94, 0.05)], 1
    ):
        clunk = cut(load_source("close_start_1", p_clunk, 55, 12000), 0.165 / p_clunk, 0.55, 0.001, 0.08)
        air = cut(load_source("close_start_2", p_air, 550, 7500), 0.01, 0.48, 0.012, 0.20)
        thump = cut(load_source("close_stop_1", p_thump, 40, 260), 0.0, 0.32, 0.002, 0.14)
        engage = cut(load_source("close_move_1", 0.96 if idx == 1 else 0.91, 45, 7000), 0.25, 0.70, 0.12, 0.25)
        y = mix_layers(1.02, [
            (clunk, 0.0, 1.00),
            (thump, 0.004, 0.44),
            (air, air_off, 0.22),
            (engage, 0.16, 0.34),
        ])
        out[f"close_start_{idx}"] = finish(y, -12.2, ceiling=0.86, fade_end_s=0.06)

    # 2. CLOSE MOVE (seamless descending steel shutter + deep hydraulic rumble loop).
    for idx, (p1, p2, o1, o2, g2) in enumerate(
        [(1.00, 1.00, 0.28, 0.42, 0.64), (0.94, 1.06, 0.72, 0.88, 0.58)], 1
    ):
        grind = cycle(load_source("close_move_1", p1, 42, 10000), o1, 2.40, 0.24)
        rumble = cycle(load_source("close_move_2", p2, 36, 520), o2, 2.40, 0.24)
        y = grind + g2 * rumble
        out[f"close_move_{idx}"] = finish(y, -14.8, ceiling=0.84)

    # 3. CLOSE DECEL (t = 3.5s..4.0s): physically continuous pitch-down brake
    #    of the actual descending shutter loop + warm pneumatic cylinder brake hiss.
    for idx, (start_s, p_air, p_drag) in enumerate([(0.30, 0.88, 0.86), (0.95, 0.82, 0.80)], 1):
        loop_src = out[f"close_move_{idx}"]
        spindown = pitch_spindown(loop_src, 0.56, rate_start=1.00, rate_end=0.55, start_s=start_s)
        spindown /= active_rms(spindown)
        air = cut(load_source("close_start_2", p_air, 500, 5800), 0.02, 0.52, 0.03, 0.20)
        drag = cut(load_source("close_decel_2", p_drag, 70, 2600), 0.02, 0.50, 0.03, 0.20)
        y = mix_layers(0.62, [
            (spindown, 0.0, 1.05),
            (drag, 0.01, 0.24),
            (air, 0.03, 0.26),
        ])
        out[f"close_decel_{idx}"] = finish(y, -14.0, ceiling=0.84, fade_end_s=0.06)

    # 4. CLOSE STOP (t = 4.0s): MASSIVE armored steel SLAM into floor sill +
    #    twin heavy steel deadbolts snapping locked (~175 ms after impact).
    for idx, (p_sub, p_slam, p_bolt, bolt_off) in enumerate(
        [(1.00, 1.00, 0.84, 0.165), (0.92, 0.94, 0.78, 0.195)], 1
    ):
        sub = cut(load_source("close_stop_1", p_sub, 34, 300), 0.0, 0.82, 0.001, 0.26)
        slam = cut(load_source("close_stop_2", p_slam, 65, 13500), 0.512 / p_slam, 1.02, 0.001, 0.22)
        bolt = cut(load_source("close_start_1", p_bolt, 75, 10500), 0.165 / p_bolt, 0.45, 0.001, 0.12)
        seal = cut(load_source("close_start_2", 0.82 if idx == 1 else 0.90, 700, 6800), 0.02, 0.22, 0.008, 0.12)
        y = mix_layers(1.32, [
            (sub, 0.0, 1.05),
            (slam, 0.0, 1.15),
            (bolt, bolt_off, 0.64),
            (seal, bolt_off + 0.025, 0.16),
        ])
        out[f"close_stop_{idx}"] = finish(y, -10.2, ceiling=0.90, fade_end_s=0.08)

    # 5. OPEN START (t = 0.0s, accel = 0.5s): heavy steel deadbolts retracting
    #    (CLACK-CLUNK) + subtle pneumatic unseal + high-torque hoist clutch bite.
    for idx, (bolt_src, bolt_start, p_bolt, p_body) in enumerate(
        [("open_start_1", 0.445, 0.96, 1.05), ("open_start_2", 0.0, 0.94, 0.98)], 1
    ):
        bolt = cut(load_source(bolt_src, p_bolt, 160, 13000), bolt_start / p_bolt, 0.56, 0.001, 0.10)
        body = cut(load_source("open_stop_1", p_body, 50, 3000), 0.185 / p_body, 0.44, 0.001, 0.12)
        low = cut(load_source("close_stop_1", 1.15 if idx == 1 else 1.08, 42, 220), 0.0, 0.26, 0.002, 0.12)
        air = cut(load_source("close_start_2", 1.04 if idx == 1 else 0.96, 650, 7200), 0.0, 0.34, 0.01, 0.16)
        hoist = cut(load_source("open_move_2", 0.98 if idx == 1 else 0.93, 55, 6200), 0.20, 0.52, 0.10, 0.20)
        y = mix_layers(0.88, [
            (bolt, 0.0, 0.88),
            (body, 0.005, 0.78),
            (low, 0.004, 0.36),
            (air, 0.035, 0.20),
            (hoist, 0.12, 0.44),
        ])
        out[f"open_start_{idx}"] = finish(y, -12.2, ceiling=0.86, fade_end_s=0.06)

    # 6. OPEN MOVE (seamless ascending high-torque hoist winch + loaded steel track loop).
    for idx, (p_winch, p_rail, p_slide, p_mass, o1, o2, o3) in enumerate(
        [(1.00, 1.00, 1.05, 1.12, 0.30, 0.40, 0.35),
         (0.94, 0.93, 0.99, 1.05, 0.85, 0.95, 0.78)], 1
    ):
        winch = cycle(load_source("open_move_2", p_winch, 55, 6600), o1, 2.40, 0.24)
        rail = cycle(load_source("open_move_1", p_rail, 320, 7800), o2, 2.40, 0.24)
        slide = cycle(load_source("close_move_1", p_slide, 180, 4200), o3, 2.40, 0.24)
        mass = cycle(load_source("close_move_2", p_mass, 42, 420), o3, 2.40, 0.24)
        y = winch + 0.34 * rail + 0.28 * slide + 0.44 * mass
        out[f"open_move_{idx}"] = finish(y, -14.8, ceiling=0.84)

    # 7. OPEN DECEL (t = 3.5s..4.0s): physically continuous hoist motor pitch-down
    #    from the actual open_move loop + controlled pneumatic pressure bleed.
    for idx, (start_s, p_bleed) in enumerate([(0.35, 0.92), (1.05, 0.86)], 1):
        loop_src = out[f"open_move_{idx}"]
        spindown = pitch_spindown(loop_src, 0.56, rate_start=1.00, rate_end=0.50, start_s=start_s)
        spindown /= active_rms(spindown)
        bleed = cut(load_source("open_decel_1", p_bleed, 380, 6200), 0.04, 0.52, 0.035, 0.20)
        y = mix_layers(0.62, [
            (spindown, 0.0, 1.05),
            (bleed, 0.025, 0.28),
        ])
        out[f"open_decel_{idx}"] = finish(y, -14.0, ceiling=0.84, fade_end_s=0.06)

    # 8. OPEN STOP (t = 4.0s): solid recessed ceiling-pocket stop THUD +
    #    crisp upper retention latch click (controlled, distinct from closing slam).
    for idx, (p_thud, p_latch, latch_off) in enumerate(
        [(1.00, 1.00, 0.085), (0.94, 0.95, 0.11)], 1
    ):
        thud = cut(load_source("open_stop_1", p_thud, 48, 8200), 0.185 / p_thud, 0.66, 0.001, 0.18)
        latch = cut(load_source("open_stop_2", p_latch, 140, 11500), 0.145 / p_latch, 0.70, 0.001, 0.16)
        low = cut(load_source("close_stop_1", p_thud * 1.15, 42, 200), 0.0, 0.34, 0.002, 0.14)
        y = mix_layers(1.02, [
            (thud, 0.0, 0.92),
            (low, 0.0, 0.36),
            (latch, latch_off, 0.68),
        ])
        out[f"open_stop_{idx}"] = finish(y, -11.8, ceiling=0.86, fade_end_s=0.06)

    return out


def render_preview(mastered: dict[str, np.ndarray], preview_dir: Path) -> None:
    """Render full 5.6 s closing & opening composites simulating both shutters."""
    preview_dir.mkdir(parents=True, exist_ok=True)
    vol_by_shader = {name: vol for name, _stem, _loop, vol in SHADERS}
    for mode in ("close", "open"):
        total = frames(5.6)
        mix = np.zeros(total, dtype=np.float64)
        # Simulate both adjacent shutters (shutter 02 closer at 1.0x, shutter 01 at 0.85x)
        # multiplied by s_speakerFraction (0.65).
        for idx, dist_scale in ((2, 0.65), (1, 0.55)):
            def db_gain(part: str) -> float:
                db = vol_by_shader[f"oq4_prison_shutter_{mode}_{part}"]
                return dist_scale * (2.0 ** (db / 6.0))

            start = mastered[f"{mode}_start_{idx}"]
            move = mastered[f"{mode}_move_{idx}"]
            decel = mastered[f"{mode}_decel_{idx}"]
            stop = mastered[f"{mode}_stop_{idx}"]

            # t = 0.0s: accel sound + looping travel
            mix[:len(start)] += db_gain("start") * start

            # Loop travel from t = 0.0s to t = 3.5s, fading smoothly over 0.22s at t = 3.5s
            move_end = frames(3.72)
            loop_offset = frames(0.15 if idx == 1 else 0.75) % len(move)
            tiled = np.tile(np.roll(move, -loop_offset), (move_end // len(move)) + 2)[:move_end]
            fi = frames(0.04)
            tiled[:fi] *= np.linspace(0, 1, fi)
            f0, f1 = frames(3.50), frames(3.72)
            tiled[f0:f1] *= np.cos(np.linspace(0, np.pi / 2, f1 - f0)) ** 2
            mix[:move_end] += db_gain("move") * tiled

            # t = 3.5s: decel sound
            d0 = frames(3.50)
            mix[d0:d0 + len(decel)] += db_gain("decel") * decel

            # t = 4.0s: stop / slam + lock sound
            s0 = frames(4.00)
            mix[s0:s0 + len(stop)] += db_gain("stop") * stop

        pk = float(np.max(np.abs(mix)))
        out_wav = preview_dir / f"preview_shutter_{mode}.wav"
        write_wav(out_wav, np.clip(mix, -0.98, 0.98))
        print(f"preview {out_wav.name}: peak={20*math.log10(pk+1e-9):.1f}dBFS (lin={pk:.3f})")


def master(export: bool, preview_dir: Path | None) -> None:
    WORK.mkdir(parents=True, exist_ok=True)
    if export:
        OUT_DIR.mkdir(parents=True, exist_ok=True)

    mastered = build_all()
    print("=== Mastered shutter assets ===")
    for _shader_name, stem, is_loop, _vol_db in SHADERS:
        for idx in (1, 2):
            take_name = f"{stem}_{idx}"
            y = mastered[take_name]
            wav_out = WORK / f"shutter_{take_name}.wav"
            write_wav(wav_out, y)
            if export:
                ogg_out = OUT_DIR / f"shutter_{take_name}.ogg"
                encode_ogg(wav_out, ogg_out, 0.65)

            pk_db = 20.0 * math.log10(float(np.max(np.abs(y))) + 1e-9)
            rms_db = 20.0 * math.log10(active_rms(y))
            c, lo, mid, hi = spectral_profile(y)
            seam = ""
            if is_loop:
                jump = abs(float(y[-1] - y[0]))
                seam = f" seam={20*math.log10(jump+1e-9):5.1f}dB"
            print(
                f"  shutter_{take_name:14s} dur={len(y)/RATE:4.2f}s pk={pk_db:5.1f}dB "
                f"rms={rms_db:5.1f}dB cen={c:5.0f}Hz (L={lo:.2f} M={mid:.2f} H={hi:.2f}){seam}"
            )

    if preview_dir is not None:
        render_preview(mastered, preview_dir)

    if export:
        lines = [
            "// Original ElevenLabs mechanical effects, mastered by",
            "// tools/assets/awakening_prison_shutters.py for M04 security shutters.",
        ]
        for shader_name, stem, is_loop, vol_db in SHADERS:
            vol_str = f"{vol_db:g}"
            lines += [
                "",
                f"sound {shader_name} {{",
                "    minSamples 2",
                "    minDistance 120",
                "    maxDistance 1200",
                f"    volumeDb {vol_str}",
                "    no_occlusion",
            ]
            if is_loop:
                lines.append("    looping")
            lines += [
                f"    sound/openq4/awakening/prison/shutter_{stem}_1.ogg",
                f"    sound/openq4/awakening/prison/shutter_{stem}_2.ogg",
                "}",
            ]
        text = "\n".join(lines) + "\n"
        SHADERS_PATH.write_text(text, encoding="ascii", newline="\n")
        print(f"Wrote {SHADERS_PATH}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generate", action="store_true", help="generate missing raw takes via ElevenLabs")
    parser.add_argument("--export", action="store_true", help="export mastered OGGs and sndshd into pak3")
    parser.add_argument("--preview", type=Path, help="render 5.6s closing/opening composite WAVs to DIR")
    args = parser.parse_args()
    if args.generate:
        generate()
    master(export=args.export, preview_dir=args.preview)


if __name__ == "__main__":
    main()
