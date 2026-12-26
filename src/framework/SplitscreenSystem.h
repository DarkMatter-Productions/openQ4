// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#ifndef __SPLITSCREEN_SYSTEM_H__
#define __SPLITSCREEN_SYSTEM_H__

#include "Splitscreen.h"
#include "SplitscreenNetwork.h"

class idDict;
class idStr;

// Engine-owned runtime coordinator for MP-25 (up to 4-player multiplayer
// splitscreen). Single-player, The Awakening campaign, and SP Arena never
// activate splitscreen: ActiveSeatCount() stays 1 and every subsystem takes
// its legacy Seat 0 path untouched.
class idSplitscreenSystem {
public:
	virtual ~idSplitscreenSystem() {}

	virtual void Init() = 0;
	virtual void Shutdown() = 0;

	// Seat table access & lobby control.
	virtual const openq4::SplitscreenSeatTable &Table() const = 0;
	virtual openq4::SplitscreenSeatTable &TableMut() = 0;

	// Configured desired seat count (1..4) from split_seats / lobby table.
	virtual int DesiredSeatCount() const = 0;
	// Active in-match local seat count (1 when not in a splitscreen MP match).
	virtual int ActiveSeatCount() const = 0;
	virtual bool IsActive() const = 0;
	virtual bool IsLobbyOpen() const = 0;
	virtual void SetLobbyOpen(bool open) = 0;

	// Called by AsyncServer / AsyncClient when entering or leaving an MP match.
	// Never activated in SP or Awakening campaign.
	virtual void BeginMatch(int activeSeats) = 0;
	virtual void EndMatch() = 0;

	// Enforces MP-only + D3 (Retained UI required) policy.
	// If denied, writes a localized #str_* key into outReasonKey (if non-null).
	virtual bool CanActivateSplitscreen(idStr *outReasonKey = NULL) const = 0;

	// Device hot-plug & lobby join notifications from the platform layer.
	virtual int HandleControllerConnected(uint32_t deviceId, const char *identity, const char *promptFamily) = 0;
	virtual int HandleControllerDisconnected(uint32_t deviceId) = 0;
	virtual int HandleControllerJoinButton(uint32_t deviceId, const char *identity, const char *promptFamily, uint32_t twinDeviceId) = 0;
	virtual int SeatForController(uint32_t deviceId) const = 0;
	virtual int KeyboardMouseSeat() const = 0;
	virtual int SeatForClientNum(int clientNum) const = 0;
	virtual int ClientNumForSeat(int seatIndex) const = 0;
	virtual void SetSeatClientNum(int seatIndex, int clientNum) = 0;
	virtual void ClearSeatClientNums() = 0;

	// Per-seat profile & userinfo resolution.
	virtual openq4::SplitscreenProfileValues GetResolvedProfile(int seatIndex) const = 0;
	virtual void BuildSeatUserInfo(int seatIndex, idDict &outUserInfo) const = 0;
	virtual const char *GetSeatName(int seatIndex) const = 0;

	// Viewport geometry, debug focus seat (-1 = normal split layout, 0..3 = full screen).
	virtual openq4::SplitscreenLayout ComputeLayout(int screenWidth, int screenHeight) const = 0;
	virtual int DebugFocusSeat() const = 0;
	virtual bool DrawDividersEnabled() const = 0;
	virtual bool LateLookEnabled() const = 0;
	virtual int EffectiveResolutionScale(int baseScalePercent) const = 0;

	// Per-seat menu & OSK ownership (Stage 4).
	virtual bool IsSeatMenuOpen(int seatIndex) const = 0;
	virtual void SetSeatMenuOpen(int seatIndex, bool open) = 0;
	virtual void CloseAllSeatMenus() = 0;
	virtual int ActiveOskSeat() const = 0;
	virtual void SetActiveOskSeat(int seatIndex) = 0;
	virtual const char *GetSeatNotice(int seatIndex) const = 0;
	virtual void SetSeatNotice(int seatIndex, const char *notice) = 0;

	// D6: cheat-gated seat-addressed input probe for automated verification.
	virtual bool SampleSeatProbe(int seatIndex, int nowMsec, openq4::SplitscreenProbeState &outProbe) = 0;
	virtual void ClearSeatProbes(int seatIndex = -1) = 0;

	// Server admission policy snapshot (D2).
	virtual openq4::SplitscreenServerPolicy GetServerPolicy(int maxPlayers, int maxClientsPerAddress) const = 0;

	// Syncs split_seats cvar -> seat table & updates controller player LEDs.
	virtual void SyncFromCVars() = 0;
};

extern idSplitscreenSystem *splitscreen;

#endif /* !__SPLITSCREEN_SYSTEM_H__ */
