"""Generate and master the four original rotary drive layers for The Awakening."""
from pathlib import Path
import argparse
import sys

import numpy as np
from scipy import signal
from scipy.io import wavfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RAW = ROOT / ".tmp/turret-art/drive"
OUTPUT = ROOT / "content/baseoq4/pak3/sound/openq4/awakening/turret"
RATE = 44100

TAKES = {
    "clutch": (0.8, False,
               "Single brutal industrial clutch engagement, immediate heavy steel KA-CHUNK into "
               "a very fast rising geared electric motor snarl. Huge teeth mesh under torque. "
               "Close, dry, visceral metal transients. Isolated mechanical sound effect, no gunfire or music."),
    "drive": (2.4, True,
              "Seamless steady loop of a massive rotary ammunition feed gearbox already running at "
              "full speed under load. Fast regular chain chatter over a deep grinding motor roar and "
              "narrow steel gear whine. Constant pitch and speed. Close dry machine recording. "
              "No shots, no music, no startup or shutdown."),
    "coast": (1.4, False,
              "Heavy rotary steel flywheel powering down fast. Descending gritty gear whine and "
              "rapid ratchet teeth ticking progressively slower as the machinery coasts to rest. "
              "One continuous spin-down from full speed, close and dry, isolated mechanical sound. "
              "No shots, no music, no voices."),
    "brake": (0.8, False,
              "One abrupt massive steel brake pawl slamming shut. Hard low metallic THUNK followed by "
              "a short bright spring-loaded double clack and a tight resonant metal tail. "
              "Close, punchy industrial foley, dry, no ambience, no gunshot, no music."),
    "bearing": (1.6, True,
                "Steady high RPM electric minigun barrel motor free spinning at constant speed, "
                "piercing steel bearing whine layered with the fast percussive buzz of a rotating "
                "toothed gear. Mechanical industrial power tool. Dry isolated seamless loop, no gunfire."),
    "slam": (0.7, False,
             "Single enormous gun bolt rack, a heavy greased steel breech slams forward and locks. "
             "Short crunchy metal sliding scrape then a savage deep two-part ka-chunk. "
             "Sharp dry close-up machinery foley, no shots, no echo, no music."),
}


def generate():
    sys.path.insert(0, str(HERE.parent))
    from elevenlabs_voice import request

    RAW.mkdir(parents=True, exist_ok=True)
    for name, (seconds, loop, prompt) in TAKES.items():
        path = RAW / (name + ".wav")
        if path.is_file():
            continue
        data = request("POST", "/v1/sound-generation",
                       {"model_id": "eleven_text_to_sound_v2", "text": prompt,
                        "duration_seconds": seconds, "loop": loop, "prompt_influence": 0.55},
                       {"output_format": "wav_44100"}, expect_json=False, attempts=1)
        if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
            raise ValueError(f"Unexpected audio format for {name}")
        path.write_bytes(data)
        print(f"{name}: {len(data)} bytes", flush=True)


def frames(seconds):
    return round(seconds * RATE)


def trim(x, seconds, attack=0.001, release=0.024):
    out = x[:frames(seconds)].copy()
    for side, duration in ((out, attack), (out[::-1], release)):
        n = frames(duration)
        side[:n] *= np.sin(np.linspace(0, np.pi / 2, n)) ** 2
    return out


def source(name, pitch=1.0, low=46, high=14000):
    rate, pcm = wavfile.read(RAW / (name + ".wav"))
    assert rate == RATE
    x = pcm.astype(float)
    if x.ndim == 2:
        x = x.mean(axis=1)
    if pitch != 1:
        x = signal.resample_poly(x, 100, round(100 * pitch))
    band = signal.butter(3, [low, high], btype="bandpass", fs=rate, output="sos")
    x = signal.sosfilt(band, x)
    return x / np.sqrt(np.mean(x ** 2))


def cycle(x, start, length, overlap=0.115):
    # Continue past the seam into the beginning with an equal-power splice.
    a, n, fade = frames(start), frames(length), frames(overlap)
    out = x[a:a + n].copy()
    phase = np.linspace(0, np.pi / 2, fade)
    out[:fade] = out[:fade] * np.sin(phase) + x[a + n:a + n + fade] * np.cos(phase)
    return out


def master(folder):
    folder.mkdir(parents=True, exist_ok=True)

    def write(name, x, gain):
        # Leave headroom for the flash, casings and the separate vent channel.
        mix = 0.83 * np.tanh(gain * x)
        wavfile.write(folder / (name + ".wav"), RATE, np.rint(32767 * mix).astype("<i2"))
        print(f"{name}  {len(x) / RATE:.3f}s  peak {np.max(abs(mix)):.3f}  rms {np.std(mix):.3f}")

    # One short engagement. The pitched loop supplies the rising motor note.
    clutch = trim(source("clutch", 0.72, high=7800), 0.270, release=0.133)
    clutch += 0.62 * trim(source("slam", 1.12, high=9800), 0.270)
    clutch += 0.36 * trim(source("brake", 1.19, 64, 2100), 0.270)
    write("clutch", clutch, 0.211)

    # Three turns at six 64 ms firing intervals per turn. Use the motor
    # recording for weight and a quieter bearing an octave below the take.
    length = 18 * 0.064
    drive = cycle(source("drive", 1.03, 54, 5200), 0.48, length)
    drive += 0.49 * cycle(source("bearing", 0.47, 460, 3800), 0.56, length)
    drive += 0.32 * cycle(source("drive", 1.37, 180, 1490), 0.25, length)
    tooth = trim(source("clutch", 0.57, 310, 7200)[frames(0.071):], 0.048, 0.002, 0.031)
    for i in range(18):
        first = frames(0.064 * i)
        drive[first:first + len(tooth)] += (0.44 if i % 6 else 0.71) * tooth
    write("drive", drive, 0.235)

    # Retain the naturally widening spaces between the pawl clicks. The
    # motor pitch drops separately, driven by the current angular velocity.
    coast = trim(source("coast", 1.21, 320, 9800), 1.10, 0.015, 0.067)
    coast += 0.71 * trim(source("coast", 0.66, 110, 5400), 1.10, 0.012, 0.210)
    coast += 0.52 * trim(source("slam", 0.53, high=3700), 1.10, 0.002, 0.048)
    write("coast", coast, 0.153)

    brake = trim(source("brake", 0.88, 50, 3500), 0.51, 0.0007, 0.12)
    brake += 0.75 * trim(source("slam", 0.91, high=8600), 0.51)
    write("brake", brake, 0.215)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generate", action="store_true", help="request missing takes using ElevenLabs credits")
    parser.add_argument("--export", action="store_true", help="write the four game samples into pak3")
    args = parser.parse_args()
    if args.generate:
        generate()
    master(OUTPUT if args.export else RAW / "mix")
