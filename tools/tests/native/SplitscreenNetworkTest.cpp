// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#include "src/framework/SplitscreenNetwork.h"

#include <cstdio>

namespace {

int gFailures = 0;

void Expect(bool cond, const char *msg) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", msg);
		++gFailures;
	}
}

void TestAdmissionPolicyAndPerAddressCaps() {
	openq4::SplitscreenServerPolicy policy;
	policy.allowSplitscreen = true;
	policy.maxGuestsPerClient = 3;
	policy.maxPlayers = 8;
	policy.maxClientsPerAddress = 4;

	// 4 seats from one address on an empty 8-player server -> allowed.
	Expect(openq4::EvaluateSplitscreenConnect(4, 0, 0, policy) == openq4::SplitscreenConnectDecision::Allow,
		"4 seats allowed when room exists");

	// 4 seats when 6 already connected -> server full (atomic refusal).
	Expect(openq4::EvaluateSplitscreenConnect(4, 6, 0, policy) == openq4::SplitscreenConnectDecision::ServerFull,
		"atomic refusal when total slots exceed maxPlayers");

	// 2 seats when 3 already connected from same address -> per-address cap exceeded.
	Expect(openq4::EvaluateSplitscreenConnect(2, 3, 3, policy) == openq4::SplitscreenConnectDecision::PerAddressLimitExceeded,
		"per-address cap counts all seats accurately");

	// Guest cap = 1 allows 2 seats, rejects 3 seats.
	policy.maxGuestsPerClient = 1;
	Expect(openq4::EvaluateSplitscreenConnect(2, 0, 0, policy) == openq4::SplitscreenConnectDecision::Allow,
		"guest cap 1 allows 2 seats");
	Expect(openq4::EvaluateSplitscreenConnect(3, 0, 0, policy) == openq4::SplitscreenConnectDecision::GuestCapExceeded,
		"guest cap 1 rejects 3 seats");

	// Splitscreen disabled still allows single-seat clients, refuses >= 2 seats.
	policy.allowSplitscreen = false;
	Expect(openq4::EvaluateSplitscreenConnect(1, 0, 0, policy) == openq4::SplitscreenConnectDecision::Allow,
		"disabled splitscreen still allows 1P client");
	Expect(openq4::EvaluateSplitscreenConnect(2, 0, 0, policy) == openq4::SplitscreenConnectDecision::SplitscreenDisabled,
		"disabled splitscreen refuses guests");
}

void TestPacketAndRateBudgets() {
	// MP-08 fragment size is 1132 bytes: 4 seats * 11 delta usercmds must stay inside ONE packet!
	const int bytes4x11 = openq4::EstimateMultiseatUsercmdBytes(4, 11);
	Expect(bytes4x11 < openq4::SPLITSCREEN_UDP_FRAGMENT_BUDGET_BYTES,
		"4 seats x 11 usercmds fits inside one 1132-byte MP-08 UDP fragment");

	// Flood/rate scaling respects hard cap.
	Expect(openq4::ScaleMultiseatBudget(120, 4, 480) == 480, "burst scales cleanly to 4 seats");
	Expect(openq4::ScaleMultiseatBudget(4096, 4, 12288) == 12288, "hard cap enforced");
}

void TestMultiSeatDemoCodecAndFuzzBounds() {
	openq4::MultiSeatDemoMeta meta;
	meta.seatCount = 4;
	meta.primarySeat = 0;
	meta.clientSlots[0] = 0;
	meta.clientSlots[1] = 2;
	meta.clientSlots[2] = 5;
	meta.clientSlots[3] = 7;

	std::uint8_t buf[16] = {};
	const int written = openq4::EncodeMultiSeatDemoMeta(meta, buf, sizeof(buf));
	Expect(written == 7, "encoded 4-seat demo metadata is 7 bytes");

	openq4::MultiSeatDemoMeta decoded;
	Expect(openq4::DecodeMultiSeatDemoMeta(buf, written, decoded), "decode valid 4-seat meta");
	Expect(decoded.seatCount == 4 && decoded.primarySeat == 0 && decoded.clientSlots[2] == 5 && decoded.clientSlots[3] == 7,
		"round-trip matches");

	// Truncation rejection (MP-24 robustness).
	for (int trunc = 0; trunc < written; ++trunc) {
		Expect(!openq4::DecodeMultiSeatDemoMeta(buf, trunc, decoded), "truncated multi-seat meta rejected");
	}

	// Hostile payloads: bad version, 0 seats, 5 seats, duplicate slots, out-of-range slot >= 32.
	buf[0] = 99;
	Expect(!openq4::DecodeMultiSeatDemoMeta(buf, written, decoded), "bad version rejected");
	buf[0] = 1;
	buf[1] = 5;
	Expect(!openq4::DecodeMultiSeatDemoMeta(buf, written, decoded), "seatCount > 4 rejected");
	buf[1] = 4;
	buf[4] = 0; // duplicate slot 0
	Expect(!openq4::DecodeMultiSeatDemoMeta(buf, written, decoded), "duplicate slot rejected");
	buf[4] = 33; // >= MAX_CLIENTS
	Expect(!openq4::DecodeMultiSeatDemoMeta(buf, written, decoded), "slot >= 32 rejected");
}

} // namespace

int main() {
	TestAdmissionPolicyAndPerAddressCaps();
	TestPacketAndRateBudgets();
	TestMultiSeatDemoCodecAndFuzzBounds();
	if (gFailures != 0) {
		std::fprintf(stderr, "SplitscreenNetworkTest FAILED (%d failures)\n", gFailures);
		return 1;
	}
	std::printf("SplitscreenNetworkTest PASSED\n");
	return 0;
}
