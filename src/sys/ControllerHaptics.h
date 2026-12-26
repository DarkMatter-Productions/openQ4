// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include <cmath>
#include <cstdint>

namespace openq4 {

// HD Haptics for DualSense and Nintendo Switch controllers (PAD-10).
//
// Synthesizes asset-free, frequency-shaped dual-actuator haptic envelopes from
// Quake 4's weapon fire pulses, directional impacts, beams, and stereo
// sound-world rumble, then encodes them for:
//   1. Nintendo Switch (Pro Controller & Joy-Con): independent left/right
//      4-byte dual-band LRA packets sent inside SDL's 10-byte 0x10 rumble
//      effect report (SDL_SendGamepadEffect).
//   2. DualSense (PS5):
//      - Over USB: 4-channel 48 kHz float32 audio stream (ch 0..1 headphones
//        silent, ch 2..3 Left/Right VCM waveforms).
//      - Over Bluetooth or without a 4-channel USB audio endpoint: 47-byte
//        DS5EffectsState_t enhanced VCM haptic HID report via
//        SDL_SendGamepadEffect, preserving any active adaptive trigger bytes.
//
// Pure header: reads no cvars, clock, or SDL handles, so every encoder and
// envelope runs deterministically in native unit tests.

inline float HapticClamp(float value, float low, float high) {
	if (!std::isfinite(value)) {
		return low;
	}
	return value < low ? low : (value > high ? high : value);
}

enum class HapticEventKind {
	ShotLight = 0,	// automatic/rapid fire: crisp high-band click + light low kick
	ShotHeavy = 1,	// shotgun/launcher/railgun: punchy sub-bass thump + breech snap
	Beam = 2,		// lightning gun/gauntlet: harmonic dual-band buzz
	Hit = 3			// directional damage impact: sharp crack + resonant body thud
};

// One actuator's dual-band HD haptic target (one grip: left or right).
struct HapticActuatorFrame {
	float lowFreqHz = 80.0f;		// low-band carrier frequency (41..626 Hz)
	float lowAmp = 0.0f;			// low-band amplitude (0..1)
	float highFreqHz = 240.0f;		// high-band carrier frequency (82..1252 Hz)
	float highAmp = 0.0f;			// high-band amplitude (0..1)
};

struct HapticStereoFrame {
	HapticActuatorFrame left;
	HapticActuatorFrame right;

	bool IsSilent(float threshold = 0.01f) const {
		return left.lowAmp <= threshold && left.highAmp <= threshold &&
			right.lowAmp <= threshold && right.highAmp <= threshold;
	}
};

struct HapticVoice {
	bool active = false;
	HapticEventKind kind = HapticEventKind::ShotLight;
	float strength = 0.0f;			// 0..1
	float leftGain = 1.0f;			// 0..1 stereo weight
	float rightGain = 1.0f;			// 0..1 stereo weight
	float elapsedSec = 0.0f;
	float durationSec = 0.0f;
};

constexpr int HAPTIC_MAX_VOICES = 8;

struct HapticSoundState {
	float leftLow = 0.0f;
	float leftHigh = 0.0f;
	float rightLow = 0.0f;
	float rightHigh = 0.0f;
	float remainingSec = 0.0f;
};

struct HapticMixer {
	HapticVoice voices[HAPTIC_MAX_VOICES];
	HapticSoundState sound;
	float phaseTimeSec = 0.0f;

	void Clear() {
		for (int i = 0; i < HAPTIC_MAX_VOICES; ++i) {
			voices[i] = HapticVoice();
		}
		sound = HapticSoundState();
		phaseTimeSec = 0.0f;
	}

	// Updates continuous sound-world rumble (stereo low/high energy from audible
	// shake and SSF_CAUSE_RUMBLE sound channels).
	void SetSound(float leftLow, float leftHigh, float rightLow, float rightHigh, float durationSec) {
		if (!std::isfinite(durationSec) || durationSec <= 0.0f) {
			sound = HapticSoundState();
			return;
		}
		sound.leftLow = HapticClamp(leftLow, 0.0f, 1.0f);
		sound.leftHigh = HapticClamp(leftHigh, 0.0f, 1.0f);
		sound.rightLow = HapticClamp(rightLow, 0.0f, 1.0f);
		sound.rightHigh = HapticClamp(rightHigh, 0.0f, 1.0f);
		sound.remainingSec = HapticClamp(durationSec, 0.0f, 2.0f);
	}

	// Triggers a gameplay haptic pulse. `direction` is -1 (left) .. 0 (centre) .. +1 (right);
	// pass 0 for centre/omnidirectional events.
	void Trigger(HapticEventKind kind, float strength, float direction, float durationSec, bool directional) {
		const float amp = HapticClamp(strength, 0.0f, 1.0f);
		const float dur = HapticClamp(durationSec, 0.0f, 2.0f);
		if (amp <= 0.01f || dur <= 0.001f) {
			return;
		}
		float leftGain = 1.0f;
		float rightGain = 1.0f;
		if (directional && std::isfinite(direction)) {
			const float side = HapticClamp(direction, -1.0f, 1.0f);
			if (side > 0.0f) {
				leftGain = 1.0f - 0.80f * side;
			} else if (side < 0.0f) {
				rightGain = 1.0f + 0.80f * side;
			}
		}

		// Coalesce continuous beam voices so rapid ticks modulate cleanly instead
		// of filling every slot.
		int slot = -1;
		if (kind == HapticEventKind::Beam) {
			for (int i = 0; i < HAPTIC_MAX_VOICES; ++i) {
				if (voices[i].active && voices[i].kind == HapticEventKind::Beam) {
					slot = i;
					break;
				}
			}
		}
		if (slot < 0) {
			float oldestProgress = -1.0f;
			for (int i = 0; i < HAPTIC_MAX_VOICES; ++i) {
				if (!voices[i].active) {
					slot = i;
					break;
				}
				const float progress = voices[i].durationSec > 0.0f ? (voices[i].elapsedSec / voices[i].durationSec) : 1.0f;
				if (progress > oldestProgress) {
					oldestProgress = progress;
					slot = i;
				}
			}
		}

		HapticVoice &voice = voices[slot];
		voice.active = true;
		voice.kind = kind;
		voice.strength = amp;
		voice.leftGain = leftGain;
		voice.rightGain = rightGain;
		voice.elapsedSec = 0.0f;
		voice.durationSec = dur;
	}

	// Evaluates the current composite dual-band stereo frame and advances envelopes
	// by `dtSec`. `masterScale` folds in in_joystickRumbleScale and the low-battery cap.
	HapticStereoFrame Sample(float dtSec, float masterScale) {
		const float dt = HapticClamp(dtSec, 0.0f, 0.1f);
		const float scale = HapticClamp(masterScale, 0.0f, 2.0f);
		phaseTimeSec += dt;
		if (phaseTimeSec > 1000.0f) {
			phaseTimeSec -= 1000.0f;
		}

		HapticStereoFrame out;
		float leftLowFreqSum = 0.0f, leftLowWeight = 0.0f;
		float leftHighFreqSum = 0.0f, leftHighWeight = 0.0f;
		float rightLowFreqSum = 0.0f, rightLowWeight = 0.0f;
		float rightHighFreqSum = 0.0f, rightHighWeight = 0.0f;

		auto accumulate = [&](float lLow, float lLowHz, float lHigh, float lHighHz,
				float rLow, float rLowHz, float rHigh, float rHighHz) {
			if (lLow > 0.0f) {
				out.left.lowAmp = out.left.lowAmp > lLow ? out.left.lowAmp : lLow;
				leftLowFreqSum += lLowHz * lLow;
				leftLowWeight += lLow;
			}
			if (lHigh > 0.0f) {
				out.left.highAmp = out.left.highAmp > lHigh ? out.left.highAmp : lHigh;
				leftHighFreqSum += lHighHz * lHigh;
				leftHighWeight += lHigh;
			}
			if (rLow > 0.0f) {
				out.right.lowAmp = out.right.lowAmp > rLow ? out.right.lowAmp : rLow;
				rightLowFreqSum += rLowHz * rLow;
				rightLowWeight += rLow;
			}
			if (rHigh > 0.0f) {
				out.right.highAmp = out.right.highAmp > rHigh ? out.right.highAmp : rHigh;
				rightHighFreqSum += rHighHz * rHigh;
				rightHighWeight += rHigh;
			}
		};

		// 1. Continuous sound-world rumble (explosions, lifts, walkers, gunfire mix).
		if (sound.remainingSec > 0.0f) {
			accumulate(sound.leftLow, 68.0f, sound.leftHigh, 210.0f,
				sound.rightLow, 68.0f, sound.rightHigh, 210.0f);
			sound.remainingSec -= dt;
			if (sound.remainingSec <= 0.0f) {
				sound = HapticSoundState();
			}
		}

		// 2. Gameplay event voices with frequency sweeps and transient envelopes.
		for (int i = 0; i < HAPTIC_MAX_VOICES; ++i) {
			HapticVoice &voice = voices[i];
			if (!voice.active) {
				continue;
			}
			const float progress = voice.durationSec > 0.0f ? HapticClamp(voice.elapsedSec / voice.durationSec, 0.0f, 1.0f) : 1.0f;
			float lowEnv = 0.0f;
			float highEnv = 0.0f;
			float lowHz = 80.0f;
			float highHz = 240.0f;

			switch (voice.kind) {
				case HapticEventKind::ShotLight: {
					// Crisp bolt click at onset (310 -> 210 Hz), light 92 Hz kick
					const float transient = std::exp(-progress * 4.5f);
					lowEnv = voice.strength * 0.55f * (1.0f - progress);
					highEnv = voice.strength * (0.40f + 0.60f * transient) * (1.0f - 0.5f * progress);
					lowHz = 96.0f - 18.0f * progress;
					highHz = 315.0f - 105.0f * progress;
					break;
				}
				case HapticEventKind::ShotHeavy: {
					// Heavy sub-bass boom (78 -> 48 Hz) + sharp breech crack at onset
					const float crack = std::exp(-progress * 5.0f);
					const float body = std::pow(1.0f - progress, 0.7f);
					lowEnv = voice.strength * body;
					highEnv = voice.strength * (0.25f * body + 0.75f * crack);
					lowHz = 78.0f - 30.0f * progress;
					highHz = 260.0f - 95.0f * progress;
					break;
				}
				case HapticEventKind::Beam: {
					// Textured high-energy electrical buzz with subtle 24 Hz pulse
					const float mod = 0.85f + 0.15f * std::sin(phaseTimeSec * 150.796447f);
					const float fade = progress > 0.75f ? (1.0f - (progress - 0.75f) * 4.0f) : 1.0f;
					lowEnv = voice.strength * 0.65f * mod * fade;
					highEnv = voice.strength * 0.95f * mod * fade;
					lowHz = 148.0f;
					highHz = 345.0f;
					break;
				}
				case HapticEventKind::Hit: {
					// Sharp directional crack (380 -> 180 Hz) + heavy chest thump (64 Hz)
					const float crack = std::exp(-progress * 6.0f);
					const float thud = (1.0f - progress) * (1.0f - 0.25f * progress);
					lowEnv = voice.strength * thud;
					highEnv = voice.strength * (0.30f * thud + 0.70f * crack);
					lowHz = 66.0f - 14.0f * progress;
					highHz = 370.0f - 185.0f * progress;
					break;
				}
			}

			accumulate(
				lowEnv * voice.leftGain, lowHz, highEnv * voice.leftGain, highHz,
				lowEnv * voice.rightGain, lowHz, highEnv * voice.rightGain, highHz);

			voice.elapsedSec += dt;
			if (voice.elapsedSec >= voice.durationSec) {
				voice.active = false;
			}
		}

		out.left.lowAmp = HapticClamp(out.left.lowAmp * scale, 0.0f, 1.0f);
		out.left.highAmp = HapticClamp(out.left.highAmp * scale, 0.0f, 1.0f);
		out.right.lowAmp = HapticClamp(out.right.lowAmp * scale, 0.0f, 1.0f);
		out.right.highAmp = HapticClamp(out.right.highAmp * scale, 0.0f, 1.0f);

		out.left.lowFreqHz = leftLowWeight > 0.0f ? (leftLowFreqSum / leftLowWeight) : 80.0f;
		out.left.highFreqHz = leftHighWeight > 0.0f ? (leftHighFreqSum / leftHighWeight) : 240.0f;
		out.right.lowFreqHz = rightLowWeight > 0.0f ? (rightLowFreqSum / rightLowWeight) : 80.0f;
		out.right.highFreqHz = rightHighWeight > 0.0f ? (rightHighFreqSum / rightHighWeight) : 240.0f;
		return out;
	}
};

// ---------------------------------------------------------------------------
// Nintendo Switch HD Rumble encoder (Pro Controller & Joy-Con).
// Encodes dual-band LRA frequency + logarithmic amplitude into the 4-byte
// SwitchRumbleData_t layout accepted by SDL's HIDAPI Switch driver via
// SDL_SendGamepadEffect (10-byte SwitchCommonOutputPacket_t, report 0x10).

struct SwitchHDRumblePacket {
	std::uint8_t bytes[10] = {
		0x10, 0x00,
		0x00, 0x01, 0x40, 0x40,		// left LRA neutral
		0x00, 0x01, 0x40, 0x40		// right LRA neutral
	};
};

// Encodes amplitude in [0, 1] using the Switch LRA logarithmic curve
// (dekuNukem/Nintendo_Switch_Reverse_Engineering rumble_data_table).
inline std::uint8_t EncodeSwitchHighAmp(float amp) {
	const float clamped = HapticClamp(amp, 0.0f, 1.0f);
	if (clamped <= 0.008f) {
		return 0x00;
	}
	int encoded = 0;
	if (clamped < 0.117f) {
		encoded = static_cast<int>(std::round(((std::log2(clamped * 1000.0f) * 32.0f) - 0x60) / (5.0f - std::pow(clamped, 2.0f)) - 1.0f));
	} else if (clamped < 0.23f) {
		encoded = static_cast<int>(std::round(((std::log2(clamped * 1000.0f) * 32.0f) - 0x60) - 0x5c));
	} else {
		encoded = static_cast<int>(std::round((((std::log2(clamped * 1000.0f) * 32.0f) - 0x60) * 2.0f) - 0xf6));
	}
	if (encoded < 0) {
		encoded = 0;
	} else if (encoded > 0x64) {
		encoded = 0x64;
	}
	return static_cast<std::uint8_t>(encoded * 2);	// 0x00 .. 0xC8 (even bytes)
}

inline std::uint16_t EncodeSwitchLowAmp(float amp) {
	const std::uint8_t highByte = EncodeSwitchHighAmp(amp);
	if (highByte == 0) {
		return 0x0040;
	}
	// Low-band amplitude is high-band step / 2 + 0x40, with the half-step in bit 15.
	const std::uint16_t step = static_cast<std::uint16_t>(highByte >> 1);
	const std::uint16_t base = static_cast<std::uint16_t>((step >> 1) + 0x40);
	const std::uint16_t half = (step & 1u) ? 0x8000u : 0x0000u;
	return static_cast<std::uint16_t>(base | half);
}

inline std::uint16_t EncodeSwitchHighFreq(float hz) {
	const float clamped = HapticClamp(hz, 81.75177f, 1252.572266f);
	int code = static_cast<int>(std::round(std::log2(clamped / 10.0f) * 32.0f)) - 0x60;
	if (code < 0x00) {
		code = 0x00;
	} else if (code > 0x7F) {
		code = 0x7F;
	}
	return static_cast<std::uint16_t>(code * 4);
}

inline std::uint8_t EncodeSwitchLowFreq(float hz) {
	const float clamped = HapticClamp(hz, 40.875885f, 626.286133f);
	int code = static_cast<int>(std::round(std::log2(clamped / 10.0f) * 32.0f)) - 0x40;
	if (code < 0x01) {
		code = 0x01;
	} else if (code > 0x7F) {
		code = 0x7F;
	}
	return static_cast<std::uint8_t>(code);
}

inline void EncodeSwitchLRA(const HapticActuatorFrame &actuator, std::uint8_t out[4]) {
	const std::uint8_t hfAmp = EncodeSwitchHighAmp(actuator.highAmp);
	const std::uint16_t lfAmp = EncodeSwitchLowAmp(actuator.lowAmp);
	if (hfAmp == 0 && lfAmp == 0x0040) {
		out[0] = 0x00;
		out[1] = 0x01;
		out[2] = 0x40;
		out[3] = 0x40;
		return;
	}
	const std::uint16_t hf = EncodeSwitchHighFreq(actuator.highFreqHz);
	const std::uint8_t lf = EncodeSwitchLowFreq(actuator.lowFreqHz);
	out[0] = static_cast<std::uint8_t>(hf & 0xFFu);
	out[1] = static_cast<std::uint8_t>((hfAmp & 0xFEu) | ((hf >> 8) & 0x01u));
	out[2] = static_cast<std::uint8_t>((lf & 0x7Fu) | ((lfAmp >> 8) & 0x80u));
	out[3] = static_cast<std::uint8_t>(lfAmp & 0xFFu);
}

inline SwitchHDRumblePacket EncodeSwitchHDRumblePacket(const HapticStereoFrame &frame) {
	SwitchHDRumblePacket packet;
	packet.bytes[0] = 0x10;		// k_eSwitchOutputReportIDs_Rumble
	packet.bytes[1] = 0x00;		// overwritten by SDL HIDAPI driver with rolling sequence
	EncodeSwitchLRA(frame.left, &packet.bytes[2]);
	EncodeSwitchLRA(frame.right, &packet.bytes[6]);
	return packet;
}

// ---------------------------------------------------------------------------
// DualSense (PS5) HD Haptics:
//  1) Enhanced HID VCM haptic state (47-byte DS5EffectsState_t for
//     SDL_SendGamepadEffect, matching SDL_hidapi_ps5.c).
//  2) 4-channel 48 kHz float32 USB audio VCM waveform synthesis (ch 0..1
//     silent headphone passthrough, ch 2..3 Left/Right VCM actuators).

struct DualSenseHIDReport {
	std::uint8_t bytes[47] = {};
};

// Combines an actuator's low and high bands into an 8-bit enhanced VCM drive
// level (0..255), weighting sharp high-band transients for tactile punch.
inline std::uint8_t DualSenseVCMLevel(const HapticActuatorFrame &actuator) {
	const float low = HapticClamp(actuator.lowAmp, 0.0f, 1.0f);
	const float high = HapticClamp(actuator.highAmp, 0.0f, 1.0f);
	const float combined = HapticClamp(low + high * (1.0f - 0.55f * low), 0.0f, 1.0f);
	const int level = static_cast<int>(std::round(combined * 255.0f));
	return static_cast<std::uint8_t>(level < 0 ? 0 : (level > 255 ? 255 : level));
}

// Builds a 47-byte DS5EffectsState_t report. When `includeTriggers` is true,
// the 11-byte right/left adaptive trigger arrays are also written in the same
// report so adaptive triggers and HD haptics never overwrite each other.
// When `audioHapticsMode` is true, emulated HID rumble bits are left off so
// the DualSense's USB 4-channel audio VCM stream stays active.
inline DualSenseHIDReport BuildDualSenseHIDReport(const HapticStereoFrame &frame, bool audioHapticsMode,
	bool includeTriggers = false, const std::uint8_t rightTrigger[11] = nullptr, const std::uint8_t leftTrigger[11] = nullptr) {
	DualSenseHIDReport report;
	if (!audioHapticsMode) {
		const std::uint8_t leftLevel = DualSenseVCMLevel(frame.left);
		const std::uint8_t rightLevel = DualSenseVCMLevel(frame.right);
		report.bytes[0] |= 0x02;		// ucEnableBits1: disable audio haptics while HID VCM runs
		report.bytes[2] = rightLevel;	// ucRumbleRight
		report.bytes[3] = leftLevel;	// ucRumbleLeft
		report.bytes[38] |= 0x04;		// ucEnableBits3: DualSense improved VCM haptic mode (fw >= 2.24)
	}
	if (includeTriggers && rightTrigger != nullptr && leftTrigger != nullptr) {
		report.bytes[0] |= (0x04 | 0x08);
		for (int i = 0; i < 11; ++i) {
			report.bytes[10 + i] = rightTrigger[i];
			report.bytes[21 + i] = leftTrigger[i];
		}
	}
	return report;
}

struct DualSenseAudioPhase {
	float leftLowPhase = 0.0f;
	float leftHighPhase = 0.0f;
	float rightLowPhase = 0.0f;
	float rightHighPhase = 0.0f;

	void Reset() { *this = DualSenseAudioPhase(); }
};

// Synthesizes `frameCount` 4-channel float32 samples at `sampleRateHz` (48000 Hz):
//   ch 0, ch 1 = 0.0f (headphone jack untouched)
//   ch 2       = Left VCM haptic waveform in [-0.95, +0.95]
//   ch 3       = Right VCM haptic waveform in [-0.95, +0.95]
inline void SynthesizeDualSenseAudioHaptics(DualSenseAudioPhase &phase, const HapticStereoFrame &frame,
	float *interleaved4ch, int frameCount, float sampleRateHz = 48000.0f) {
	if (interleaved4ch == nullptr || frameCount <= 0 || !(sampleRateHz > 0.0f)) {
		return;
	}
	constexpr float kTwoPi = 6.28318530717958647692f;
	const float invRate = kTwoPi / sampleRateHz;
	const float lLowInc = HapticClamp(frame.left.lowFreqHz, 30.0f, 500.0f) * invRate;
	const float lHighInc = HapticClamp(frame.left.highFreqHz, 60.0f, 1200.0f) * invRate;
	const float rLowInc = HapticClamp(frame.right.lowFreqHz, 30.0f, 500.0f) * invRate;
	const float rHighInc = HapticClamp(frame.right.highFreqHz, 60.0f, 1200.0f) * invRate;

	const float lLowAmp = HapticClamp(frame.left.lowAmp, 0.0f, 1.0f) * 0.65f;
	const float lHighAmp = HapticClamp(frame.left.highAmp, 0.0f, 1.0f) * 0.40f;
	const float rLowAmp = HapticClamp(frame.right.lowAmp, 0.0f, 1.0f) * 0.65f;
	const float rHighAmp = HapticClamp(frame.right.highAmp, 0.0f, 1.0f) * 0.40f;

	for (int i = 0; i < frameCount; ++i) {
		const float lSample = HapticClamp(
			std::sin(phase.leftLowPhase) * lLowAmp + std::sin(phase.leftHighPhase) * lHighAmp,
			-0.95f, 0.95f);
		const float rSample = HapticClamp(
			std::sin(phase.rightLowPhase) * rLowAmp + std::sin(phase.rightHighPhase) * rHighAmp,
			-0.95f, 0.95f);

		interleaved4ch[i * 4 + 0] = 0.0f;
		interleaved4ch[i * 4 + 1] = 0.0f;
		interleaved4ch[i * 4 + 2] = lSample;
		interleaved4ch[i * 4 + 3] = rSample;

		phase.leftLowPhase += lLowInc;
		if (phase.leftLowPhase >= kTwoPi) { phase.leftLowPhase -= kTwoPi; }
		phase.leftHighPhase += lHighInc;
		if (phase.leftHighPhase >= kTwoPi) { phase.leftHighPhase -= kTwoPi; }
		phase.rightLowPhase += rLowInc;
		if (phase.rightLowPhase >= kTwoPi) { phase.rightLowPhase -= kTwoPi; }
		phase.rightHighPhase += rHighInc;
		if (phase.rightHighPhase >= kTwoPi) { phase.rightHighPhase -= kTwoPi; }
	}
}

// Strict matcher for the DualSense USB 4-channel audio haptics endpoint:
// requires BOTH 4 channels AND a DualSense/Sony Wireless Controller name so
// haptic waveforms can never route to regular stereo speakers or headphones.
inline bool IsDualSenseHapticAudioDevice(const char *deviceName, int channels) {
	if (deviceName == nullptr || channels != 4) {
		return false;
	}
	auto containsCI = [](const char *haystack, const char *needle) {
		for (int i = 0; haystack[i] != '\0'; ++i) {
			int j = 0;
			while (needle[j] != '\0' && haystack[i + j] != '\0') {
				char a = haystack[i + j];
				char b = needle[j];
				if (a >= 'A' && a <= 'Z') { a = static_cast<char>(a - 'A' + 'a'); }
				if (b >= 'A' && b <= 'Z') { b = static_cast<char>(b - 'A' + 'a'); }
				if (a != b) { break; }
				++j;
			}
			if (needle[j] == '\0') {
				return true;
			}
		}
		return false;
	};
	return containsCI(deviceName, "dualsense") || containsCI(deviceName, "wireless controller");
}

} // namespace openq4
