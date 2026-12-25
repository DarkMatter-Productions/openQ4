// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include <cmath>
#include <cstdint>

namespace openq4 {

// MP-25 Stage 5 (Decision D4): multi-listener audio routing for up to 4 local
// splitscreen seats.
//
// Policy:
//  - SSF_PRIVATE_SOUND: audible ONLY if emitterId matches an active local
//    listener. Plays centered (non-spatialized) so each seat hears its own
//    first-person weapon, pickup, announcer, and hit cues cleanly without
//    doubling.
//  - SSF_ANTI_PRIVATE_SOUND: excludes the matching local listener and evaluates
//    all other active local listeners so seat B hears seat A's third-person
//    weapon/footsteps spatialized from seat B's ears!
//  - Shared world emitters: selects the single nearest (lowest effective
//    distance) valid listener for spatialization and gain so shared world
//    sounds never double in volume.
//  - Rumble attribution: returns the winning listener's seatIndex so gamepad
//    sound-rumble drives the seat closest to the explosion/shot.

constexpr int MAX_SOUND_LISTENERS = 4;

struct SoundListenerSample {
	float pos[3] = { 0.0f, 0.0f, 0.0f };
	// Row-major idMat3 basis: axis[0]=forward, axis[1]=left, axis[2]=up.
	float axis[3][3] = {
		{ 1.0f, 0.0f, 0.0f },
		{ 0.0f, 1.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f }
	};
	int id = 0;         // entityNumber + 1
	int area = -1;
	int seatIndex = 0;
	bool valid = false;
};

struct MultiListenerResult {
	bool audible = false;
	int chosenIndex = -1;
	int chosenSeat = 0;
	float effectiveDistance = 0.0f;
	bool spatialize = true;
	float localPos[3] = { 0.0f, 0.0f, 0.0f };
};

// Projects world-space delta (emitterPos - listener.pos) into listener space
// matching idSoundChannel / idMat3::operator*(vec) convention.
inline void ProjectToListenerSpace(
	const SoundListenerSample &listener,
	const float emitterPos[3],
	float outLocal[3]) {
	const float dx = emitterPos[0] - listener.pos[0];
	const float dy = emitterPos[1] - listener.pos[1];
	const float dz = emitterPos[2] - listener.pos[2];
	outLocal[0] = listener.axis[0][0] * dx + listener.axis[0][1] * dy + listener.axis[0][2] * dz;
	outLocal[1] = listener.axis[1][0] * dx + listener.axis[1][1] * dy + listener.axis[1][2] * dz;
	outLocal[2] = listener.axis[2][0] * dx + listener.axis[2][1] * dy + listener.axis[2][2] * dz;
}

inline float EuclideanDistance3(const float a[3], const float b[3]) {
	const float dx = a[0] - b[0];
	const float dy = a[1] - b[1];
	const float dz = a[2] - b[2];
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// DistanceFn signature: float(int listenerIndex, const SoundListenerSample &listener)
// returning effective (possibly portal-routed) distance in world units.
template <typename DistanceFn>
inline MultiListenerResult ResolveMultiListener(
	const SoundListenerSample *listeners,
	int numListeners,
	const float emitterPos[3],
	int emitterId,
	bool isPrivate,
	bool isAntiPrivate,
	bool isGlobal,
	DistanceFn &&distanceFn) {
	MultiListenerResult res;
	if (listeners == nullptr || numListeners <= 0) {
		return res;
	}
	if (numListeners > MAX_SOUND_LISTENERS) {
		numListeners = MAX_SOUND_LISTENERS;
	}

	if (isPrivate) {
		for (int i = 0; i < numListeners; ++i) {
			if (!listeners[i].valid) {
				continue;
			}
			if (emitterId != 0 && listeners[i].id == emitterId) {
				res.audible = true;
				res.chosenIndex = i;
				res.chosenSeat = listeners[i].seatIndex;
				res.effectiveDistance = 0.0f;
				res.spatialize = false;
				res.localPos[0] = 0.0f;
				res.localPos[1] = 0.0f;
				res.localPos[2] = 0.0f;
				return res;
			}
		}
		// Private sound belonging to no active local listener stays silent.
		return res;
	}

	int bestIndex = -1;
	float bestDist = 1.0e30f;

	for (int i = 0; i < numListeners; ++i) {
		if (!listeners[i].valid) {
			continue;
		}
		if (isAntiPrivate && emitterId != 0 && listeners[i].id == emitterId) {
			continue;
		}
		const float d = isGlobal ? 0.0f : distanceFn(i, listeners[i]);
		if (bestIndex < 0 || d < bestDist) {
			bestIndex = i;
			bestDist = d;
		}
	}

	if (bestIndex < 0) {
		return res;
	}

	res.audible = true;
	res.chosenIndex = bestIndex;
	res.chosenSeat = listeners[bestIndex].seatIndex;
	res.effectiveDistance = bestDist;
	res.spatialize = !isGlobal;
	if (res.spatialize) {
		ProjectToListenerSpace(listeners[bestIndex], emitterPos, res.localPos);
	}
	return res;
}

inline MultiListenerResult ResolveMultiListenerEuclidean(
	const SoundListenerSample *listeners,
	int numListeners,
	const float emitterPos[3],
	int emitterId,
	bool isPrivate,
	bool isAntiPrivate,
	bool isGlobal) {
	return ResolveMultiListener(
		listeners,
		numListeners,
		emitterPos,
		emitterId,
		isPrivate,
		isAntiPrivate,
		isGlobal,
		[&](int, const SoundListenerSample &listener) {
			return EuclideanDistance3(emitterPos, listener.pos);
		});
}

} // namespace openq4
