// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#include "src/sound/MultiListener.h"

#include <cmath>
#include <cstdio>

namespace {

int gFailures = 0;

void Expect(bool cond, const char *msg) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", msg);
		++gFailures;
	}
}

void ExpectNear(float a, float b, float eps, const char *msg) {
	if (std::fabs(a - b) > eps) {
		std::fprintf(stderr, "FAIL: %s (got %.4f, expected %.4f)\n", msg, a, b);
		++gFailures;
	}
}

openq4::SoundListenerSample MakeListener(int id, int seat, float x, float y, float z) {
	openq4::SoundListenerSample s;
	s.pos[0] = x;
	s.pos[1] = y;
	s.pos[2] = z;
	s.id = id;
	s.seatIndex = seat;
	s.valid = true;
	return s;
}

void TestNearestListenerNoDoubling() {
	openq4::SoundListenerSample listeners[4] = {
		MakeListener(1, 0, 0.0f, 0.0f, 0.0f),
		MakeListener(2, 1, 500.0f, 0.0f, 0.0f),
		MakeListener(3, 2, 0.0f, 500.0f, 0.0f),
		MakeListener(4, 3, 500.0f, 500.0f, 0.0f)
	};

	// World explosion near seat 2 (at (10, 480, 0)): only seat 2 wins, no doubling.
	const float expPos[3] = { 10.0f, 480.0f, 0.0f };
	const auto res = openq4::ResolveMultiListenerEuclidean(listeners, 4, expPos, 99, false, false, false);
	Expect(res.audible, "world emitter is audible");
	Expect(res.chosenIndex == 2 && res.chosenSeat == 2, "nearest listener (seat 2) selected");
	Expect(res.spatialize, "world emitter remains spatialized");
	ExpectNear(res.effectiveDistance, std::sqrt(100.0f + 400.0f), 0.01f, "distance measured to nearest listener only");
	ExpectNear(res.localPos[0], 10.0f, 0.01f, "localPos X relative to seat 2");
	ExpectNear(res.localPos[1], -20.0f, 0.01f, "localPos Y relative to seat 2");
}

void TestPrivateAndAntiPrivateRouting() {
	openq4::SoundListenerSample listeners[2] = {
		MakeListener(1, 0, 0.0f, 0.0f, 0.0f),
		MakeListener(2, 1, 200.0f, 0.0f, 0.0f)
	};

	// Seat 1's first-person private weapon/pickup sound (emitterId = 2): audible, centered, seat 1.
	const float pos1[3] = { 200.0f, 0.0f, 0.0f };
	const auto privLocal = openq4::ResolveMultiListenerEuclidean(listeners, 2, pos1, 2, true, false, false);
	Expect(privLocal.audible && privLocal.chosenSeat == 1 && !privLocal.spatialize, "local seat 1 private sound audible & non-spatialized");

	// Remote player's private sound (emitterId = 5): silent for both local seats!
	const auto privRemote = openq4::ResolveMultiListenerEuclidean(listeners, 2, pos1, 5, true, false, false);
	Expect(!privRemote.audible, "non-local player's private sound stays silent");

	// Seat 0's anti-private (3rd-person) sound at (0,0,0): excluded for Seat 0, heard spatialized by Seat 1!
	const float pos0[3] = { 0.0f, 0.0f, 0.0f };
	const auto antiPriv = openq4::ResolveMultiListenerEuclidean(listeners, 2, pos0, 1, false, true, false);
	Expect(antiPriv.audible && antiPriv.chosenSeat == 1 && antiPriv.spatialize, "seat 0 anti-private sound heard by seat 1");
	ExpectNear(antiPriv.effectiveDistance, 200.0f, 0.01f, "seat 1 hears seat 0 at 200 units");

	// Single-player anti-private for own listener: silent (exact legacy behavior).
	const auto antiSingle = openq4::ResolveMultiListenerEuclidean(listeners, 1, pos0, 1, false, true, false);
	Expect(!antiSingle.audible, "1P own anti-private sound remains silent");
}

} // namespace

int main() {
	TestNearestListenerNoDoubling();
	TestPrivateAndAntiPrivateRouting();
	if (gFailures != 0) {
		std::fprintf(stderr, "SplitscreenAudioTest FAILED (%d failures)\n", gFailures);
		return 1;
	}
	std::printf("SplitscreenAudioTest PASSED\n");
	return 0;
}
