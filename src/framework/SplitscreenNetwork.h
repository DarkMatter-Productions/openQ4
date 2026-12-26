// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include <cstdint>
#include "Splitscreen.h"

namespace openq4 {

// MP-25 Stage 6 & 7 (Decisions D1 & D2): multiplexed remote splitscreen
// transport validation, guest admission policy, packet/rate budgeting, and
// multi-seat client-view MVD framing helpers.

constexpr int SPLITSCREEN_PROTOCOL_MINOR = 44;
constexpr int SPLITSCREEN_OOB_CAPABILITY_BIT = 1 << 1; // Beside OutOfBandReply::CAPABILITY_DEFERRED_SERVERINFO (1 << 0)
constexpr int SPLITSCREEN_UDP_FRAGMENT_BUDGET_BYTES = 1132; // MP-08 unified IPv4/IPv6 fragment size
constexpr int SPLITSCREEN_SNAPSHOT_MAX_BYTES = 16384;       // MAX_MESSAGE_SIZE
constexpr std::uint32_t SPLITSCREEN_MVD_FEATURE_MULTI_SEAT = 1u << 7;

enum class SplitscreenConnectDecision : std::uint8_t {
	Allow = 0,
	InvalidSeatCount = 1,
	SplitscreenDisabled = 2,
	GuestCapExceeded = 3,
	ServerFull = 4,
	PerAddressLimitExceeded = 5
};

struct SplitscreenServerPolicy {
	bool allowSplitscreen = true;
	int maxGuestsPerClient = MAX_SPLITSCREEN_SEATS - 1; // 0..3 (default 3 -> up to 4 seats total)
	int maxPlayers = 16;
	int maxClientsPerAddress = 0; // 0 = unlimited
};

// Atomic server admission check for a connection requesting `requestedSeats` (1..4).
// Counts every seat (primary + guests) against si_maxPlayers and net_serverMaxClientsPerAddress.
inline SplitscreenConnectDecision EvaluateSplitscreenConnect(
	int requestedSeats,
	int currentActiveClients,
	int currentClientsFromAddress,
	const SplitscreenServerPolicy &policy) {
	if (requestedSeats < 1 || requestedSeats > MAX_SPLITSCREEN_SEATS) {
		return SplitscreenConnectDecision::InvalidSeatCount;
	}
	const int requestedGuests = requestedSeats - 1;
	if (requestedGuests > 0) {
		if (!policy.allowSplitscreen) {
			return SplitscreenConnectDecision::SplitscreenDisabled;
		}
		const int cappedMaxGuests = detail::ClampInt(policy.maxGuestsPerClient, 0, MAX_SPLITSCREEN_SEATS - 1);
		if (requestedGuests > cappedMaxGuests) {
			return SplitscreenConnectDecision::GuestCapExceeded;
		}
	}
	if (currentActiveClients + requestedSeats > policy.maxPlayers) {
		return SplitscreenConnectDecision::ServerFull;
	}
	if (policy.maxClientsPerAddress > 0 &&
		currentClientsFromAddress + requestedSeats > policy.maxClientsPerAddress) {
		return SplitscreenConnectDecision::PerAddressLimitExceeded;
	}
	return SplitscreenConnectDecision::Allow;
}

// Estimates worst-case upstream CLIENT_UNRELIABLE_MESSAGE_MULTISEAT_USERCMD size
// (header + N seats * (slot + count + delta usercmd payload)).
// Standard openQ4 delta usercmd is ~12-18 bytes worst case (header 10B + per-seat 3B).
inline int EstimateMultiseatUsercmdBytes(int seatCount, int cmdsPerSeat, int bytesPerDeltaCmd = 18) {
	const int seats = detail::ClampInt(seatCount, 1, MAX_SPLITSCREEN_SEATS);
	const int cmds = detail::ClampInt(cmdsPerSeat, 1, 11);
	const int headerBytes = 12; // msgId + prediction + gameFrame + seatCount + flags
	const int perSeatHeaderBytes = 3; // seatSlot + numCmds + flags
	return headerBytes + seats * (perSeatHeaderBytes + cmds * bytesPerDeltaCmd);
}

// Scales per-connection flood / userinfo / rate budgets cleanly for multiplexed seats
// so 4 local seats never trip false-positive flood kicks while preserving server caps.
inline int ScaleMultiseatBudget(int singleSeatBudget, int seatCount, int hardCap) {
	if (singleSeatBudget <= 0) {
		return 0;
	}
	const int seats = detail::ClampInt(seatCount, 1, MAX_SPLITSCREEN_SEATS);
	const std::int64_t scaled = static_cast<std::int64_t>(singleSeatBudget) * seats;
	if (hardCap > 0 && scaled > hardCap) {
		return hardCap;
	}
	return static_cast<int>(scaled);
}

// Multi-seat MVD client-view metadata payload (compact, endian-safe, fuzz-checked).
// Wire layout: [u8 version=1][u8 seatCount 1..4][u8 primarySeat 0..seatCount-1][u8 slot[0..seatCount-1]]
struct MultiSeatDemoMeta {
	std::uint8_t seatCount = 1;
	std::uint8_t primarySeat = 0;
	std::uint8_t clientSlots[MAX_SPLITSCREEN_SEATS] = { 0, 0, 0, 0 };
};

inline int EncodeMultiSeatDemoMeta(const MultiSeatDemoMeta &meta, std::uint8_t *outBuf, int outCapacity) {
	if (outBuf == nullptr || meta.seatCount < 1 || meta.seatCount > MAX_SPLITSCREEN_SEATS) {
		return 0;
	}
	const int needed = 3 + static_cast<int>(meta.seatCount);
	if (outCapacity < needed) {
		return 0;
	}
	if (meta.primarySeat >= meta.seatCount) {
		return 0;
	}
	// Reject duplicate or out-of-range client slots (>= 32).
	for (int i = 0; i < meta.seatCount; ++i) {
		if (meta.clientSlots[i] >= 32) {
			return 0;
		}
		for (int j = 0; j < i; ++j) {
			if (meta.clientSlots[i] == meta.clientSlots[j]) {
				return 0;
			}
		}
	}
	outBuf[0] = 1; // version
	outBuf[1] = meta.seatCount;
	outBuf[2] = meta.primarySeat;
	for (int i = 0; i < meta.seatCount; ++i) {
		outBuf[3 + i] = meta.clientSlots[i];
	}
	return needed;
}

inline bool DecodeMultiSeatDemoMeta(const std::uint8_t *buf, int len, MultiSeatDemoMeta &outMeta) {
	if (buf == nullptr || len < 4) {
		return false;
	}
	const std::uint8_t version = buf[0];
	const std::uint8_t seatCount = buf[1];
	const std::uint8_t primarySeat = buf[2];
	if (version != 1 || seatCount < 1 || seatCount > MAX_SPLITSCREEN_SEATS) {
		return false;
	}
	if (len < 3 + static_cast<int>(seatCount) || primarySeat >= seatCount) {
		return false;
	}
	MultiSeatDemoMeta parsed;
	parsed.seatCount = seatCount;
	parsed.primarySeat = primarySeat;
	for (int i = 0; i < seatCount; ++i) {
		const std::uint8_t slot = buf[3 + i];
		if (slot >= 32) {
			return false;
		}
		for (int j = 0; j < i; ++j) {
			if (parsed.clientSlots[j] == slot) {
				return false;
			}
		}
		parsed.clientSlots[i] = slot;
	}
	outMeta = parsed;
	return true;
}

} // namespace openq4
