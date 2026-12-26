#!/usr/bin/env python3
"""Reject false passes in the retail/openQ4 rendered distance comparison."""
from array import array
import json
import math
from pathlib import Path
import random
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from sound_distance_retail_compare import (CLEAR, GAP, PASSES, SETTLE, RetailProbe, assess, build_cases, measure,
                                           probe_commands, read_wav, retail_launch, reuse_openq4, window_for)

RATE = 4800
FLOOR = 1e-4  # background amplitude, about -77 dB


def authored(case):
    return case["expected_gain"]


def synth(cases, gain=authored, floor=FLOOR, seed=1, drop=None, offset=68, disturb=None, disturb_gap=None):
    """Render a marker timeline like the engines': loop noise at each gain.

    `disturb` maps a pass-qualified tag to an extra amplitude played over that
    placement's whole window, like an unrelated map sound. `disturb_gap` maps a
    pass-qualified tag to an extra amplitude played over its trailing quiet gap.
    """
    rng = random.Random(seed)
    samples, markers = array("f"), {}

    def mark(name):
        if name != drop:
            markers[name] = offset + len(samples) * 4

    def play(seconds, amplitude):
        for _ in range(int(seconds * RATE)):
            noise = floor * rng.uniform(-1.7, 1.7)
            tone = amplitude * rng.uniform(-1.7, 1.7)
            samples.extend((tone + noise, tone + noise))

    play(.3, 0)
    mark("CMP_BG_BEGIN")
    play(GAP * 2, 0)
    mark("CMP_BG_END")
    for number in range(1, PASSES + 1):
        for case in cases:
            tag = f"{case['tag']}_P{number}"
            level = gain(case) + (disturb or {}).get(tag, 0)
            gap_level = (disturb_gap or {}).get(tag, 0)
            play(SETTLE, level)
            mark(f"CMP_ON_{tag}")
            play(window_for(case["shader"]), level)
            mark(f"CMP_OFF_{tag}")
            play(CLEAR, 0)
            mark(f"CMP_GAP_{tag}")
            play(GAP, gap_level)
            mark(f"CMP_GAPEND_{tag}")
    return {"rate": RATE, "channels": 2, "data_offset": offset, "samples": samples}, markers


class RetailComparisonTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cases = build_cases()
        cls.retail = measure(*synth(cls.cases, seed=2), cls.cases)

    def compare(self, gain=authored, **options):
        return assess(self.retail, measure(*synth(self.cases, gain, **options), self.cases))

    def test_matching_curves_pass(self):
        summary = self.compare()
        self.assertGreaterEqual(summary["compared"], 12)
        self.assertEqual(summary["silent"], 6)
        self.assertLess(summary["max_relative_delta_db"], .5)

    def test_small_level_offset_passes_but_large_one_fails(self):
        self.compare(lambda c: authored(c) * 10 ** (1 / 20))
        with self.assertRaisesRegex(AssertionError, "level"):
            self.compare(lambda c: authored(c) * 10 ** (3 / 20))

    def test_rejects_metre_conversion_either_way(self):
        def converted(scale):
            def gain(case):
                minimum, maximum = self.range(case)
                d = case["distance"] * scale
                frac = 1.0 if d <= minimum else max(0.0, (maximum - d) / (maximum - minimum))
                return 2 ** (case["authored_db"] / 6) * .65 * frac
            return gain
        for scale in (39.37, 1 / 39.37):
            with self.subTest(scale=scale), self.assertRaises((AssertionError, ValueError)):
                self.compare(converted(scale))

    def test_rejects_double_attenuation(self):
        # OpenAL's inverse-distance model on top of the engine curve.
        def doubled(case):
            minimum, _ = self.range(case)
            return authored(case) * min(1.0, minimum / case["distance"]) if case["distance"] else authored(case)
        with self.assertRaisesRegex(AssertionError, "openQ4 vs retail"):
            self.compare(doubled)

    def test_rejects_quadratic_curve(self):
        with self.assertRaises(AssertionError):
            self.compare(lambda c: authored(c) * c["falloff"])

    def test_rejects_audible_sound_beyond_maximum(self):
        with self.assertRaisesRegex(AssertionError, "audible"):
            self.compare(lambda c: authored(c) or .01)

    def test_rejects_loud_placement_hidden_under_floor(self):
        with self.assertRaises((AssertionError, ValueError)):
            self.compare(floor=.05)
        with self.assertRaisesRegex(AssertionError, "under the measurement floor"):
            self.compare(floor=.004)

    def test_rejects_missing_markers_and_mismatched_cases(self):
        for name in ("CMP_BG_END", "CMP_ON_0_3_P1", "CMP_GAPEND_2_8_P2", "CMP_OFF_1_4_P2"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                measure(*synth(self.cases, drop=name), self.cases)
        with self.assertRaises(ValueError):
            assess(self.retail, self.retail[:-1])

    def test_rejects_a_whole_missing_pass(self):
        cases = self.cases[:1]
        wav, markers = synth(cases)
        first = {key: value for key, value in markers.items() if not key.endswith("_P2")}
        with self.assertRaisesRegex(ValueError, "Missing marker"):
            measure(wav, first, cases)

    def test_retail_retry_keeps_measured_build_and_checks_recording(self):
        fixture = {"cases": self.cases, "retail_shaders": {"one": "source"}, "loops": {}, "routing": "dry",
                   "s_diversity": 0}
        hashes = {"openQ4-client_x64.exe": "client", "baseoq4/game_x64.dll": "game", "OpenAL32.dll": "audio"}
        original = {**fixture, "source_head": "recording", "runtime_sha256": hashes,
                    "source_sha256": {"tools/tests/sound_distance_retail_compare.py": "runner"},
                    "stale_runtime_override": False, "openq4": {"levels": self.retail, "exit_code": 0}}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "report.json"
            path.write_text(json.dumps(original), encoding="utf-8")
            reused = reuse_openq4(path, fixture)
            self.assertEqual(reused["reused_runtime_sha256"], hashes)
            self.assertEqual(reused["reused_source_head"], "recording")
            with self.assertRaisesRegex(ValueError, "fixtures"):
                reuse_openq4(path, {**fixture, "loops": {"one": "other"}})
            with self.assertRaisesRegex(ValueError, "fixtures"):
                reuse_openq4(path, {**fixture, "s_diversity": None})
            for change in ({"stale_runtime_override": True}, {"runtime_sha256": {}},
                           {"openq4": {**original["openq4"], "exit_code": 1}},
                           {"openq4": {"exit_code": 0, "levels": self.cases}}):
                path.write_text(json.dumps({**original, **change}), encoding="utf-8")
                with self.assertRaises(ValueError):
                    reuse_openq4(path, fixture)
            path.write_text(json.dumps({**original, "stale_runtime_override": True}), encoding="utf-8")
            pinned = reuse_openq4(path, {**fixture, "stale_runtime_override": True})
            self.assertEqual(pinned["reused_runtime_sha256"], hashes)

    def test_rejects_marker_past_written_audio(self):
        wav, markers = synth(self.cases)
        markers["CMP_GAPEND_2_8_P2"] += RATE * 8
        with self.assertRaises(ValueError):
            measure(wav, markers, self.cases)

    def test_disturbed_pass_is_discarded_but_not_both(self):
        # A loud unrelated sound over one pass of a quiet far placement.
        summary = self.compare(disturb={"0_6_P1": .05})
        row = next(r for r in summary["rows"] if r["tag"] == "0_6")
        self.assertGreater(row["openq4_pass_spread_db"], 3)
        self.assertLess(abs(row["relative_delta_db"]), .5)
        with self.assertRaises(AssertionError):
            self.compare(disturb={"0_6_P1": .05, "0_6_P2": .05})

    def test_disturbed_gap_on_one_pass_keeps_clean_pass_but_not_both(self):
        # An unrelated burst during one pass's trailing quiet gap (louder than
        # the fixture) must not discard the undisturbed pass, whichever pass has
        # the slightly lower on-window power; bursts in both passes still fail.
        for disturbed in ("1_2_P1", "1_2_P2"):
            with self.subTest(disturbed=disturbed):
                summary = self.compare(disturb_gap={disturbed: .5})
                row = next(r for r in summary["rows"] if r["tag"] == "1_2")
                self.assertEqual(row["kind"], "compared")
                self.assertGreater(row["openq4_snr_db"], 10)
        with self.assertRaisesRegex(AssertionError, "under the measurement floor"):
            self.compare(disturb_gap={"1_2_P1": .5, "1_2_P2": .5})

    def test_retail_launch_fits_command_line_and_sets_mix_before_map(self):
        command, settings, mix = retail_launch(Path("Quake 4"), Path("runtime"), Path("save"))
        # WinMain passes only the arguments after Quake4.exe to idCmdArgs.
        self.assertLessEqual(len(command[1:]), 64)
        self.assertEqual(command[-6:], ["+exec", "cmp_mix.cfg", "+devmap", "game/hangar1",
                                        "+exec", "cmp_stage.cfg"])
        self.assertEqual(mix[-1], "echo CMP_MIX_READY")
        for key, value in {"s_volume": "1", "s_speakerFraction": ".65", "s_quadraticFalloff": "0",
                           "s_useOcclusion": "0", "s_decompressionLimit": "5"}.items():
            self.assertIn(f"set {key} {value}", mix)
            self.assertEqual(settings[key], value)
        for key in ("com_skipLevelLoadPause", "s_useOpenAL"):
            index = command.index(key)
            self.assertEqual(command[index - 1:index + 2], ["+set", key, "1"])

    @patch("builtins.print")
    def test_retail_repeats_only_the_interrupted_step_after_a_fresh_view(self, _print):
        view = "(-1344 -8336 374) 0.0\n"
        session = SimpleNamespace(text=view, markers={}, wav_size=lambda: 555)
        with tempfile.TemporaryDirectory() as folder:
            probe = RetailProbe(Path(folder) / "cmp_stage.cfg", self.cases[:1])
            probe.poll(session, True, 0)
            self.assertFalse(probe.running)
            probe.poll(session, True, 2)
            self.assertTrue(probe.running)
            session.markers["CMP_BG_END"] = 100
            first = probe.stage
            probe.poll(session, True, 10)
            session.markers.update(CMP_ON_0_0_P1=200, CMP_OFF_0_0_P1=500)
            probe.poll(session, False, 14)
            self.assertFalse(probe.done)
            session.markers.update(CMP_GAP_0_0_P1=600, CMP_GAPEND_0_0_P1=700)
            probe.poll(session, True, 15)
            self.assertEqual(session.markers, {"CMP_BG_END": 100})
            self.assertEqual(probe.discarded[0]["markers"]["CMP_OFF_0_0_P1"], 500)
            probe.poll(session, True, 18)
            self.assertFalse(probe.running)  # the old view cannot restart a recording
            session.text += view
            retry = probe.stage
            probe.poll(session, True, 19)
            self.assertEqual(first.read_text().splitlines()[:-1], retry.read_text().splitlines()[:-1])
            session.markers.update(CMP_ON_0_0_P1=800, CMP_OFF_0_0_P1=900, CMP_GAP_0_0_P1=950, CMP_GAPEND_0_0_P1=1000)
            probe.poll(session, True, 24)
            self.assertEqual(session.markers["CMP_ON_0_0_P1"], 800)
            self.assertFalse(probe.done)
            session.markers["CMP_GAPEND_0_0_P2"] = 2000
            probe.poll(session, True, 30)
            self.assertTrue(probe.done)
            self.assertIn("echo CMP_COMPLETE", probe.stage.read_text())

    @patch("builtins.print")
    def test_interrupted_retail_setup_does_not_toggle_noclip_off(self, _print):
        view = "(-1344 -8336 374) 0.0\n"
        session = SimpleNamespace(text=view, markers={}, wav_size=lambda: 123)
        with tempfile.TemporaryDirectory() as folder:
            probe = RetailProbe(Path(folder) / "cmp_stage.cfg", self.cases[:1])
            probe.poll(session, True, 0)
            probe.poll(session, True, 2)
            probe.poll(session, False, 3)
            session.markers["CMP_BG_END"] = 456
            probe.poll(session, False, 10)
            retry = probe.stage
            probe.poll(session, True, 11)
            session.text += view
            probe.poll(session, True, 13)
            self.assertTrue(retry.read_text().startswith("setviewpos "))
            self.assertIn("echo CMP_BG_END", retry.read_text())

    @patch("builtins.print")
    def test_prearmed_retail_probe_keeps_noclip_and_removes_quiet_entities(self, _print):
        view = "(-1344 -8336 374) 0.0\n"
        session = SimpleNamespace(text=view, markers={}, wav_size=lambda: 123)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            stage = root / "cmp_next_0.cfg"
            probe = RetailProbe(stage, self.cases[:1], prearmed=True)
            probe.poll(session, True, 0)
            probe.poll(session, True, 2)
            lines = stage.read_text().splitlines()
            for toggle in ("god", "notarget", "noclip"):
                self.assertNotIn(toggle, lines)
            self.assertIn("remove fx_flyer_damage", lines)
            self.assertIn("remove speaker_2", lines)
            self.assertIn("echo CMP_READY", lines)
            self.assertEqual(lines[-1], 'set cmp_loop "exec cmp_wait_1.cfg"')
            wait_lines = (root / "cmp_wait_1.cfg").read_text().splitlines()
            self.assertEqual(wait_lines[0], 'set cmp_loop "exec cmp_wait_1.cfg"')
            self.assertEqual(wait_lines[-2:], ["exec cmp_next_1.cfg", "vstr cmp_loop"])
            # Every subsequent wait and trigger file is write-once (never overwritten).
            seen = {stage, root / "cmp_wait_1.cfg"}
            session.markers["CMP_BG_END"] = 200
            probe.poll(session, True, 5)
            self.assertNotIn(probe.stage, seen)
            self.assertTrue((root / "cmp_next_1.cfg").is_file())
            self.assertTrue((root / "cmp_wait_2.cfg").is_file())

    def test_commands_share_one_sequence(self):
        retail = probe_commands(self.cases, lambda s: f"wait {round(s * 60)}")
        openq4 = probe_commands(self.cases, lambda s: f"waitMsec {round(s * 1000)}")
        self.assertEqual(len(retail), len(openq4))
        strip = lambda lines: [line for line in lines if not line.startswith("wait")]
        self.assertEqual(strip(retail), strip(openq4))
        setup = retail[:retail.index("echo CMP_READY")]
        for source in ("speaker_3", "speaker_13", "speaker_46", "speaker_2",
                       "fx_flyer_damage", "fx_air_strogg_fighter_1", "mvr_fx_strogg_flyer_1"):
            self.assertIn(f"remove {source}", setup)
        # Bound skybox FX entities must be removed before their parent movers.
        self.assertLess(setup.index("remove fx_air_strogg_fighter_1"), setup.index("remove mvr_fx_strogg_flyer_1"))
        self.assertLess(setup.index("remove fx_air_marine_fighter_1"), setup.index("remove mvr_fx_marine_flyer_1"))
        self.assertTrue(any(line.startswith("setviewpos ") and len(line.split()) == 5 for line in retail))
        self.assertEqual(sum(line.startswith("spawn ") for line in retail), len(self.cases) * PASSES)
        # Every placement is stopped before it is removed, so no fade fills the gap.
        for index, line in enumerate(retail):
            if line.startswith("spawn "):
                self.assertIn(" s_diversity 0 ", line)
            if line.startswith("remove cmp_fixture"):
                self.assertEqual(retail[index - 1], "trigger cmp_fixture")

    def test_reads_float_wave_header(self):
        frames = array("f", [.5, -.5] * 960)
        fmt = struct.pack("<HHIIHHHHIH14s", 0xFFFE, 2, 48000, 384000, 8, 32, 22, 32, 3, 3,
                          b"\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71")
        data = b"RIFF" + struct.pack("<I", 0) + b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt
        data += b"data" + struct.pack("<I", 0xFFFFFFFF) + frames.tobytes()
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "mix.wav"
            path.write_bytes(data)
            wav = read_wav(path)
            self.assertEqual((wav["rate"], wav["data_offset"], len(wav["samples"])), (48000, 68, 1920))
            path.write_bytes(data.replace(struct.pack("<H", 3) + b"\x00\x00\x00\x00\x10", struct.pack("<H", 1)
                                          + b"\x00\x00\x00\x00\x10", 1))
            with self.assertRaises(ValueError):
                read_wav(path)

    def range(self, case):
        from sound_distance_runtime import SHADERS
        _, minimum, maximum, _ = SHADERS[case["shader"]]
        return minimum, maximum


if __name__ == "__main__":
    unittest.main()
