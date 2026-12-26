// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
// HD Haptics (PAD-10): asset-free dual-band synthesis, Switch LRA packet
// encoding, DualSense 47-byte HID VCM report construction, DualSense 4-channel
// 48 kHz float32 audio synthesis, and strict USB endpoint matching, exercised
// without SDL or hardware.
#include "src/sys/ControllerHaptics.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

#define CHECK(value) do { if (!(value)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #value); std::exit(1); } } while (0)

static bool Near(double a, double b, double eps = 0.001) { return std::fabs(a - b) < eps; }

static void MixerEnvelopesAndPanning() {
	openq4::HapticMixer mixer;
	CHECK(mixer.Sample(1.0f / 60.0f, 1.0f).IsSilent());

	// Light shot: sharper high-band click; Heavy shot: deeper low-band thump
	mixer.Trigger(openq4::HapticEventKind::ShotLight, 0.8f, 0.0f, 0.08f, false);
	const openq4::HapticStereoFrame light = mixer.Sample(0.01f, 1.0f);
	CHECK(!light.IsSilent());
	CHECK(Near(light.left.lowAmp, light.right.lowAmp));
	CHECK(Near(light.left.highAmp, light.right.highAmp));

	mixer.Clear();
	mixer.Trigger(openq4::HapticEventKind::ShotHeavy, 0.9f, 0.0f, 0.16f, false);
	const openq4::HapticStereoFrame heavy = mixer.Sample(0.01f, 1.0f);
	CHECK(!heavy.IsSilent());
	CHECK(heavy.left.lowAmp > light.left.lowAmp);
	CHECK(heavy.left.lowFreqHz < light.left.lowFreqHz);

	// Beam: sustained harmonic buzz over multiple ticks
	mixer.Clear();
	mixer.Trigger(openq4::HapticEventKind::Beam, 0.7f, 0.0f, 0.12f, false);
	const openq4::HapticStereoFrame beam1 = mixer.Sample(0.02f, 1.0f);
	const openq4::HapticStereoFrame beam2 = mixer.Sample(0.02f, 1.0f);
	CHECK(!beam1.IsSilent() && !beam2.IsSilent());
	CHECK(beam2.left.highAmp > 0.1f && beam2.left.lowAmp > 0.1f);

	// Directional hit: left (-1) drives left actuator stronger; right (+1) drives right stronger
	mixer.Clear();
	mixer.Trigger(openq4::HapticEventKind::Hit, 0.9f, -1.0f, 0.16f, true);
	const openq4::HapticStereoFrame leftHit = mixer.Sample(0.01f, 1.0f);
	CHECK(leftHit.left.lowAmp > leftHit.right.lowAmp * 2.0f);
	CHECK(leftHit.left.highAmp > leftHit.right.highAmp * 2.0f);

	mixer.Clear();
	mixer.Trigger(openq4::HapticEventKind::Hit, 0.9f, 1.0f, 0.16f, true);
	const openq4::HapticStereoFrame rightHit = mixer.Sample(0.01f, 1.0f);
	CHECK(rightHit.right.lowAmp > rightHit.left.lowAmp * 2.0f);
	CHECK(rightHit.right.highAmp > rightHit.left.highAmp * 2.0f);

	// Scale = 0 silences; voice eventually decays to silence
	CHECK(mixer.Sample(0.01f, 0.0f).IsSilent());
	for (int i = 0; i < 20; ++i) {
		(void)mixer.Sample(0.02f, 1.0f);
	}
	CHECK(mixer.Sample(0.02f, 1.0f).IsSilent());

	// Stereo sound-world rumble pans independently and expires cleanly
	mixer.SetSound(0.6f, 0.4f, 0.1f, 0.05f, 0.08f);
	const openq4::HapticStereoFrame snd = mixer.Sample(0.02f, 1.0f);
	CHECK(snd.left.lowAmp > snd.right.lowAmp && snd.left.highAmp > snd.right.highAmp);
	for (int i = 0; i < 6; ++i) {
		(void)mixer.Sample(0.02f, 1.0f);
	}
	CHECK(mixer.Sample(0.02f, 1.0f).IsSilent());

	// Stress voice eviction past HAPTIC_MAX_VOICES
	for (int i = 0; i < openq4::HAPTIC_MAX_VOICES * 3; ++i) {
		mixer.Trigger(openq4::HapticEventKind::ShotHeavy, 0.8f, 0.0f, 0.10f, false);
	}
	const openq4::HapticStereoFrame saturated = mixer.Sample(0.01f, 2.0f);
	CHECK(saturated.left.lowAmp <= 1.0f && saturated.left.highAmp <= 1.0f);
	CHECK(saturated.right.lowAmp <= 1.0f && saturated.right.highAmp <= 1.0f);
}

static void SwitchLRAEncoding() {
	// Neutral frame produces exact Nintendo Switch neutral 4-byte LRA payload
	const openq4::HapticStereoFrame zero;
	const openq4::SwitchHDRumblePacket neutral = openq4::EncodeSwitchHDRumblePacket(zero);
	CHECK(sizeof(neutral.bytes) == 10);
	CHECK(neutral.bytes[0] == 0x10);
	CHECK(neutral.bytes[2] == 0x00 && neutral.bytes[3] == 0x01 && neutral.bytes[4] == 0x40 && neutral.bytes[5] == 0x40);
	CHECK(neutral.bytes[6] == 0x00 && neutral.bytes[7] == 0x01 && neutral.bytes[8] == 0x40 && neutral.bytes[9] == 0x40);

	// Frequency encoding is monotonic across Switch bands
	std::uint16_t prevHf = 0;
	for (float hz = 82.0f; hz <= 1252.0f; hz += 60.0f) {
		const std::uint16_t hf = openq4::EncodeSwitchHighFreq(hz);
		CHECK(hf >= prevHf);
		prevHf = hf;
	}
	std::uint8_t prevLf = 0;
	for (float hz = 41.0f; hz <= 626.0f; hz += 30.0f) {
		const std::uint8_t lf = openq4::EncodeSwitchLowFreq(hz);
		CHECK(lf >= prevLf);
		prevLf = lf;
	}

	// Amplitude encoding is monotonic and strictly zero at rest
	CHECK(openq4::EncodeSwitchHighAmp(0.0f) == 0);
	CHECK(openq4::EncodeSwitchLowAmp(0.0f) == 0x40);
	std::uint8_t prevHa = 0;
	for (int i = 1; i <= 10; ++i) {
		const std::uint8_t ha = openq4::EncodeSwitchHighAmp(i / 10.0f);
		CHECK(ha >= prevHa && ha <= 0xC8);
		prevHa = ha;
	}

	// Independent stereo encoding: left active leaves right neutral, and vice versa
	openq4::HapticStereoFrame leftOnly;
	leftOnly.left.lowFreqHz = 70.0f;
	leftOnly.left.lowAmp = 0.7f;
	leftOnly.left.highFreqHz = 320.0f;
	leftOnly.left.highAmp = 0.5f;
	const openq4::SwitchHDRumblePacket leftPkt = openq4::EncodeSwitchHDRumblePacket(leftOnly);
	CHECK(!(leftPkt.bytes[2] == 0x00 && leftPkt.bytes[3] == 0x01 && leftPkt.bytes[4] == 0x40 && leftPkt.bytes[5] == 0x40));
	CHECK(leftPkt.bytes[6] == 0x00 && leftPkt.bytes[7] == 0x01 && leftPkt.bytes[8] == 0x40 && leftPkt.bytes[9] == 0x40);

	openq4::HapticStereoFrame rightOnly;
	rightOnly.right = leftOnly.left;
	const openq4::SwitchHDRumblePacket rightPkt = openq4::EncodeSwitchHDRumblePacket(rightOnly);
	CHECK(rightPkt.bytes[2] == 0x00 && rightPkt.bytes[3] == 0x01 && rightPkt.bytes[4] == 0x40 && rightPkt.bytes[5] == 0x40);
	CHECK(!(rightPkt.bytes[6] == 0x00 && rightPkt.bytes[7] == 0x01 && rightPkt.bytes[8] == 0x40 && rightPkt.bytes[9] == 0x40));
}

static void DualSenseHIDAndAudio() {
	// 47-byte HID report preserves adaptive trigger flag bits (never sets 0x04 or 0x08)
	openq4::HapticStereoFrame leftHit;
	leftHit.left.lowAmp = 0.85f;
	leftHit.left.highAmp = 0.65f;
	leftHit.right.lowAmp = 0.15f;
	leftHit.right.highAmp = 0.10f;
	const openq4::DualSenseHIDReport report = openq4::BuildDualSenseHIDReport(leftHit, false);
	CHECK(sizeof(report.bytes) == 47);
	CHECK(report.bytes[0] == 0x02);
	CHECK((report.bytes[0] & (0x04 | 0x08)) == 0);
	CHECK(report.bytes[38] == 0x04);
	// DS5EffectsState_t: byte[2] = right actuator, byte[3] = left actuator
	CHECK(report.bytes[3] > report.bytes[2] && report.bytes[3] > 120);

	const openq4::DualSenseHIDReport zeroReport = openq4::BuildDualSenseHIDReport(openq4::HapticStereoFrame(), true);
	CHECK(zeroReport.bytes[2] == 0 && zeroReport.bytes[3] == 0);

	// 4-channel 48 kHz float32 audio synthesis: ch 0..1 strictly silent, ch 2..3 bounded & directional
	openq4::DualSenseAudioPhase phase;
	float buf[960 * 4];
	openq4::HapticStereoFrame leftOnly;
	leftOnly.left.lowFreqHz = 75.0f;
	leftOnly.left.lowAmp = 0.8f;
	leftOnly.left.highFreqHz = 280.0f;
	leftOnly.left.highAmp = 0.5f;
	openq4::SynthesizeDualSenseAudioHaptics(phase, leftOnly, buf, 960, 48000.0f);
	double rmsCh2 = 0.0, rmsCh3 = 0.0;
	for (int i = 0; i < 960; ++i) {
		CHECK(buf[i * 4 + 0] == 0.0f && buf[i * 4 + 1] == 0.0f);
		CHECK(std::isfinite(buf[i * 4 + 2]) && buf[i * 4 + 2] >= -1.0f && buf[i * 4 + 2] <= 1.0f);
		CHECK(std::isfinite(buf[i * 4 + 3]) && buf[i * 4 + 3] >= -1.0f && buf[i * 4 + 3] <= 1.0f);
		rmsCh2 += double(buf[i * 4 + 2]) * double(buf[i * 4 + 2]);
		rmsCh3 += double(buf[i * 4 + 3]) * double(buf[i * 4 + 3]);
	}
	CHECK(std::sqrt(rmsCh2 / 960.0) > 0.15 && rmsCh3 == 0.0);

	// Right-only drives channel 3 and keeps channel 2 silent
	openq4::HapticStereoFrame rightOnly;
	rightOnly.right = leftOnly.left;
	openq4::SynthesizeDualSenseAudioHaptics(phase, rightOnly, buf, 960, 48000.0f);
	rmsCh2 = 0.0;
	rmsCh3 = 0.0;
	for (int i = 0; i < 960; ++i) {
		CHECK(buf[i * 4 + 0] == 0.0f && buf[i * 4 + 1] == 0.0f);
		rmsCh2 += double(buf[i * 4 + 2]) * double(buf[i * 4 + 2]);
		rmsCh3 += double(buf[i * 4 + 3]) * double(buf[i * 4 + 3]);
	}
	CHECK(rmsCh2 == 0.0 && std::sqrt(rmsCh3 / 960.0) > 0.15);

	// Strict USB 4-channel audio device guard
	CHECK(openq4::IsDualSenseHapticAudioDevice("Speakers (Wireless Controller)", 4));
	CHECK(openq4::IsDualSenseHapticAudioDevice("DualSense Wireless Controller", 4));
	CHECK(openq4::IsDualSenseHapticAudioDevice("DualSense Edge Wireless Controller", 4));
	CHECK(!openq4::IsDualSenseHapticAudioDevice("DualSense Wireless Controller", 2));
	CHECK(!openq4::IsDualSenseHapticAudioDevice("Wireless Controller", 2));
	CHECK(!openq4::IsDualSenseHapticAudioDevice("Realtek Quadraphonic Speakers", 4));
	CHECK(!openq4::IsDualSenseHapticAudioDevice(nullptr, 4));
	CHECK(!openq4::IsDualSenseHapticAudioDevice("", 4));
}

int main() {
	MixerEnvelopesAndPanning();
	SwitchLRAEncoding();
	DualSenseHIDAndAudio();
	std::puts("controller haptics: ok");
	return 0;
}
