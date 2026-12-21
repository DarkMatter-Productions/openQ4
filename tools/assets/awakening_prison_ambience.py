#!/usr/bin/env python3
"""Mix the selected ElevenLabs takes for M04. Runs offline.

See docs/dev/voice-generation-breakdown.md for the source take directory.
Each location has six separate performances. The game handles placement,
occlusion, the gaps between cries and the scientist's one-shot trigger.
"""
from pathlib import Path

import numpy as np
from scipy import signal

from elevenlabs_voice import GAME_RATE as RATE, PACK, encode_ogg, out_dir, read_wav, write_wav


# Early reflection spacing (ms), decay (s), direct cutoff (Hz), wet level,
# then (lead take, playback rate in percent, active dBFS). Keep the individual
# cries well back in the mix around the talking marines and Strauss.
ROOMS = {
    "cells0": (53, 3.3, 3450, .90, [
        ("f02", 95, -15), ("v03", 103, -19), ("f20", 94, -16),
        ("f44", 98, -16), ("v12", 97, -19), ("f37", 91, -18)]),
    "cells1": (36, 2.8, 3800, .79, [
        ("v01", 102, -15), ("f33", 94, -15), ("f29", 90, -18),
        ("f27", 90, -14), ("f28", 93, -17), ("v11", 98, -16)]),
    "cells2": (42, 3.2, 3250, .86, [
        ("f04", 92, -15), ("f34", 98, -15), ("f15", 89, -14),
        ("f36", 101, -18), ("v15", 94, -17), ("f13", 81, -16)]),
    "cells3": (57, 3.6, 3200, .95, [
        ("f07", 94, -14), ("f45", 100, -17), ("f08", 81, -16),
        ("v09", 103, -18), ("f26", 91, -15), ("v02", 96, -16)]),
    "hall": (85, 4.1, 3900, 1.05, [
        ("f41", 88, -14), ("v13", 87, -15), ("f47", 93, -14),
        ("f12", 94, -16), ("f32", 103, -15), ("f06", 90, -17)]),
    "transfer": (63, 3.8, 2650, 1.10, [
        ("v17", 94, -17), ("f14", 97, -18), ("f30", 95, -16),
        ("f48", 91, -16), ("v10", 98, -19), ("f38", 83, -16)]),
    "lower": (97, 4.6, 2400, 1.20, [
        ("f03", 96, -16), ("f35", 93, -16), ("f49", 90, -15),
        ("v07", 92, -18), ("f43", 92, -17), ("f01", 80, -17)]),
    "procedure": (29, 2.5, 6600, .53, [
        ("f22", 98, -15), ("v05", 90, -16), ("f31", 88, -15),
        ("f53", 91, -16), ("f51", 91, -16), ("f25", 93, -16)]),
}

# Quieter answers in other cells, the door and the shaft. The offsets let
# the main voice break through before the distant sound rises behind it.
# Each tuple gives the backing take, offset (s), rate (%) and relative dB.
ANSWERS = {
    "f02": ("v16", 1.9, 92, -8), "f44": ("f19", .6, 102, -10),
    "f37": ("v19", 2.3, 98, -7), "f27": ("f46", .44, 96, -9),
    "f28": ("v06", .9, 93, -7), "f15": ("v08", .75, 105, -8),
    "f13": ("f21", 1.2, 95, -6), "f08": ("v20", .99, 104, -8),
    "f41": ("f50", 1.12, 111, -7), "f12": ("f17", 1.51, 89, -7),
    "f32": ("v18", 2.45, 94, -9), "f48": ("f39", .63, 108, -10),
    "f03": ("f05", 0, 106, -14),
}

# Trim the selected recordings before the room response. In particular
# remove the spoken ad-lib from v07.
CUTS = {"v07": (0, 4.95), "v09": (0, 6.1),
        "f25": (.62, 3.5), "f37": (0, 3.69), "f01": (.81, 3.7)}


def band(x, lo, hi):
    return signal.sosfilt(signal.butter(2, [lo, hi], btype="bandpass", fs=RATE, output="sos"), x)


def active_level(x):
    frames = x[:len(x) // 1024 * 1024].reshape(-1, 1024)
    power = np.mean(frames ** 2, axis=1)
    return np.sqrt(power[power > power.max() * .01].mean())


def take(dry: Path, name: str, speed: int, cutoff: int):
    x = read_wav(dry / f"{name}.take0.wav")
    start, end = CUTS.get(name, (0, len(x) / RATE))
    x = x[round(start * RATE):round(end * RATE)]
    if len(x) < RATE // 4:
        raise ValueError(f"{name}: recheck the edit points against this take")
    x = band(signal.resample_poly(x, 100, speed), 105, cutoff)
    audible = np.flatnonzero(abs(x) > np.max(abs(x)) * .012)
    if not audible.size or audible[-1] - audible[0] < RATE // 4:
        raise ValueError(f"{name}: take is silent or too short")
    x = x[max(0, audible[0] - 1100):audible[-1] + 4410]
    fade = 9000 if name == "f37" else 2700
    x[:550] *= np.linspace(0, 1, 550)
    x[-fade:] *= np.linspace(1, 0, fade)
    return x / active_level(x)


def reflections(spacing, decay, seed):
    # A few discrete wall returns followed by a diffuse tail. The high
    # frequencies die sooner than the low end of the corridor.
    rng = np.random.default_rng(seed)
    t = np.arange(round(RATE * decay)) / RATE
    tail = np.zeros_like(t)
    for low, high, scale, gain in ((130, 700, 1, .68), (700, 2300, .79, .72), (2300, 5000, .44, .27)):
        noise = band(rng.standard_normal(len(t)), low, high)
        tail += gain * noise / noise.std() * np.exp(-6.91 * t / (decay * scale))
    tail *= np.clip((t - spacing / 1000) / .085, 0, 1)
    tail /= np.linalg.norm(tail)
    for delay, gain in ((1, .48), (1.47, -.32), (2.94, .31), (4.1, .17), (5.8, -.13)):
        tail[round(spacing * delay * RATE / 1000)] += gain
    return tail


def mix(dry, voice, speed, db, cutoff, room, wet):
    x = take(dry, voice, speed, cutoff)
    if voice in ANSWERS:
        name, offset, rate, relative = ANSWERS[voice]
        layer = take(dry, name, rate, 1760) * 10 ** (relative / 20)
        layer = np.pad(layer, (round(offset * RATE), 0))
        length = max(len(layer), len(x))
        x = np.pad(x, (0, length - len(x))) + np.pad(layer, (0, length - len(layer)))
    echo = signal.fftconvolve(x, room)
    y = np.pad(x, (0, len(echo) - len(x))) + echo * (wet / active_level(echo))
    y *= 10 ** (db / 20) / active_level(y)
    return .88 * np.tanh(y / .88)


def main():
    work = out_dir("prison_ambience")
    sound = PACK / "sound"
    folder = sound / "openq4/awakening/prison"
    folder.mkdir(parents=True, exist_ok=True)
    shaders = ["// Original ElevenLabs performances. Mixed by tools/assets/awakening_prison_ambience.py."]
    for room, (spacing, decay, cutoff, wet, voices) in ROOMS.items():
        ir = reflections(spacing, decay, spacing)
        distance = (39, 708, 1) if room == "procedure" else (228, 712, -6)
        # The minimum performance preset otherwise loads only the first take.
        shaders += ["", f"sound oq4_prison_{room} {{", f"    minSamples {len(voices)}", f"    minDistance {distance[0]}",
                    f"    maxDistance {distance[1]}", f"    volumeDb {distance[2]}"]
        # The game shuffles the timed banks itself. no_dups could change an
        # explicit choice while an earlier echo is still playing.
        if room == "procedure":
            shaders.append("    no_dups")
        for i, (voice, speed, db) in enumerate(voices, 1):
            audio = mix(work / "dry", voice, speed, db, cutoff, ir, wet)
            wav = work / "processed" / f"{room}_{i}.wav"
            target = folder / f"{room}_{i}.ogg"
            if not (target.exists() and wav.exists() and np.array_equal(
                    read_wav(wav), (audio * 32767).astype(np.int16) / 32768.0)):
                write_wav(wav, audio)
                encode_ogg(wav, target, .52)
            shaders.append("    " + target.relative_to(PACK).as_posix())
            print(f"{wav.stem} {voice} {len(audio) / RATE:.2f}s", flush=True)
        shaders.append("}")
    path = sound / "openq4_prison_ambience.sndshd"
    text = "\n".join(shaders) + "\n"
    if not path.exists() or path.read_text(encoding="ascii") != text:
        path.write_text(text, encoding="ascii", newline="\n")


if __name__ == "__main__":
    main()
