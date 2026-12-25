// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include <cstdint>

namespace openq4 {

// Which connected controller is in charge (PAD-01). The platform layer opens
// every gamepad and joystick and reports what happens to them here; this
// decides the active one and says when a handover or a loss took place. It
// holds no device handles and reads no clock or setting, so the same policy
// drives real pads, virtual test pads and, later, MP-25's seats.
//
// Rules:
//  - Automatic: the active controller is the last one used, where "used" is a
//    button press or a stick or trigger moved past its dead zone. A gamepad
//    that connects takes over from a plain joystick, as it always has, but
//    never from another gamepad.
//  - Use moves charge only from a controller that has been put down: one that
//    holds nothing (no button, no stick or trigger past its dead zone) and has
//    not been used for CONTROLLER_HANDOVER_REST_MSEC. One pair of hands often
//    shows up as two devices: a remapper's virtual pad (DS4Windows, reWASD,
//    x360ce, Steam Input) beside the physical one. Both report every movement,
//    and without this rule each event handed charge to the other, releasing
//    what was held and switching between two differently shaped sticks.
//  - Twins: when the controller that just lost charge is used again within
//    CONTROLLER_TWIN_WINDOW_MSEC, it is the same hands on a second device. The
//    pair is remembered, and the twin takes charge back only after the active
//    one has rested for CONTROLLER_TWIN_REST_MSEC, so the race at the start of
//    each movement does not move charge back and forth.
//  - Chosen device: while the saved device is connected only it can be
//    active. While it is away the rules above apply, and it takes charge
//    again when it returns.
//  - When the active controller goes away, another connected one takes over
//    (the chosen device, else a gamepad, else a joystick). With none left the
//    roster reports a loss.

constexpr int CONTROLLER_ROSTER_MAX = 16;
constexpr int CONTROLLER_IDENTITY_CHARS = 96;
constexpr int CONTROLLER_HANDOVER_REST_MSEC = 1000;
constexpr int CONTROLLER_TWIN_WINDOW_MSEC = 250;
constexpr int CONTROLLER_TWIN_REST_MSEC = 5000;

enum class ControllerChange {
	None,		// the active controller is the one it was
	Activated,	// a controller took charge where none was active
	HandedOver,	// charge moved from one connected controller to another
	Lost		// the active controller went away and none took over
};

struct ControllerEntry {
	std::uint32_t id = 0;		// the platform's instance id; never 0 for a connected device
	bool gamepad = false;		// a mapped gamepad, not a plain joystick
	char identity[CONTROLLER_IDENTITY_CHARS] = {};	// stable across reconnects: GUID, and serial where reported
	bool used = false;			// whether lastUseMsec holds a use
	int lastUseMsec = 0;		// when it was last used, on the caller's millisecond clock
	std::uint32_t twin = 0;		// the other device the same hands drive, if one was seen
};

class ControllerRoster {
public:
	int Count() const { return count; }
	const ControllerEntry &Entry(int index) const { return entries[index]; }
	std::uint32_t Active() const { return active; }
	std::uint32_t Copilot() const { return copilot; }
	bool CopilotEnabled() const { return copilotEnabled; }
	bool IsActiveOrCopilot(std::uint32_t id) const { return id != 0 && (id == active || (copilotEnabled && id == copilot)); }
	bool Has(std::uint32_t id) const { return Find(id) >= 0; }
	const char *Preference() const { return preference; }
	const char *CopilotPreference() const { return copilotPreference; }

	const ControllerEntry *ActiveEntry() const {
		const int index = Find(active);
		return index >= 0 ? &entries[index] : nullptr;
	}

	const ControllerEntry *CopilotEntry() const {
		const int index = Find(copilot);
		return index >= 0 ? &entries[index] : nullptr;
	}

	// Whether the saved device is connected, so use cannot move charge elsewhere.
	bool PreferenceConnected() const { return FindPreferred() >= 0; }

	// Whether the saved co-pilot device is connected and eligible (not active, not active's twin).
	bool CopilotPreferenceConnected() const { return FindPreferredCopilot() >= 0; }

	// Co-pilot mode (PAD-10): two controllers driving one player simultaneously.
	// The primary (`active`) owns button prompts, Confirm/Back and glyph family
	// so prompts never flicker between two pads; `copilot` joins it without
	// triggering handover. Returns true if the co-pilot assignment changed.
	bool SetCopilotEnabled(bool enabled) {
		if (copilotEnabled == enabled) {
			return false;
		}
		const std::uint32_t before = copilot;
		copilotEnabled = enabled;
		ResolveCopilot();
		return copilot != before;
	}

	// Saved co-pilot device choice; empty is Automatic. Returns true if the
	// co-pilot assignment changed.
	bool SetCopilotPreference(const char *identity) {
		Copy(copilotPreference, identity);
		const std::uint32_t before = copilot;
		ResolveCopilot();
		return copilot != before;
	}

	// The saved device choice; empty is Automatic. Charge moves to the device
	// at once when it is connected.
	ControllerChange SetPreference(const char *identity) {
		Copy(preference, identity);
		const int preferred = FindPreferred();
		ControllerChange change = ControllerChange::None;
		if (preferred >= 0) {
			change = Activate(entries[preferred].id);
		}
		ResolveCopilot();
		return change;
	}

	// A device connected and was opened. False when the roster is full or the
	// id is already present; the caller then leaves the device closed.
	bool Add(std::uint32_t id, bool gamepad, const char *identity, ControllerChange &change) {
		change = ControllerChange::None;
		if (id == 0 || count >= CONTROLLER_ROSTER_MAX || Find(id) >= 0) {
			return false;
		}
		ControllerEntry &entry = entries[count++];
		entry.id = id;
		entry.gamepad = gamepad;
		Copy(entry.identity, identity);

		const int current = Find(active);
		if (current < 0) {
			change = Activate(id);
		} else if (Matches(entry)) {
			change = Activate(id);
		} else if (gamepad && !entries[current].gamepad && !Matches(entries[current])) {
			change = Activate(id);
		}
		ResolveCopilot();
		return true;
	}

	// A device went away.
	ControllerChange Remove(std::uint32_t id) {
		const int index = Find(id);
		if (index < 0) {
			return ControllerChange::None;
		}
		for (int i = index; i + 1 < count; ++i) {
			entries[i] = entries[i + 1];
		}
		entries[--count] = ControllerEntry();
		for (int i = 0; i < count; ++i) {
			if (entries[i].twin == id) {
				entries[i].twin = 0;
			}
		}
		if (handedFrom == id) {
			handedFrom = 0;
		}
		if (id == copilot) {
			copilot = 0;
		}
		if (id != active) {
			ResolveCopilot();
			return ControllerChange::None;
		}
		active = 0;
		int successor = FindPreferred();
		// In co-pilot mode, promote the connected co-pilot seamlessly if the primary leaves.
		if (successor < 0 && copilotEnabled && copilot != 0) {
			successor = Find(copilot);
		}
		for (int i = 0; successor < 0 && i < count; ++i) {
			if (entries[i].gamepad) {
				successor = i;
			}
		}
		if (successor < 0 && count > 0) {
			successor = 0;
		}
		if (successor < 0) {
			copilot = 0;
			return ControllerChange::Lost;
		}
		active = entries[successor].id;
		if (copilot == active) {
			copilot = 0;
		}
		ResolveCopilot();
		return ControllerChange::HandedOver;
	}

	// A connected device was used: a button went down, or a stick or trigger
	// passed its dead zone. The caller reports use of the active controller
	// too, so its rest is known, and says whether the active controller holds
	// anything now (a button, or a stick or trigger past its dead zone).
	//
	// In co-pilot mode (PAD-10):
	//  - Use of the active co-pilot never triggers a primary handover, so both
	//    pads drive the player together and prompts stay anchored to the primary.
	//  - Use of a third waiting controller can claim the co-pilot seat once the
	//    current co-pilot has rested (`copilotHolding == false`), unless the
	//    saved co-pilot preference is connected.
	ControllerChange NoteUse(std::uint32_t id, int nowMsec, bool activeHolding, bool copilotHolding = false) {
		const int index = Find(id);
		if (index < 0) {
			return ControllerChange::None;
		}
		entries[index].used = true;
		entries[index].lastUseMsec = nowMsec;
		if (id == active) {
			return ControllerChange::None;
		}
		if (copilotEnabled) {
			if (id == copilot) {
				return ControllerChange::None;
			}
			const int current = Find(active);
			if (current < 0) {
				const ControllerChange change = Activate(id);
				ResolveCopilot();
				return change;
			}
			// Never promote a known twin of the primary into the co-pilot seat.
			if (entries[current].twin == id) {
				return ControllerChange::None;
			}
			const int prefCopilot = FindPreferredCopilot();
			if (prefCopilot >= 0 && prefCopilot != index) {
				return ControllerChange::None;
			}
			const int copilotIdx = Find(copilot);
			if (copilotIdx < 0) {
				copilot = id;
				return ControllerChange::None;
			}
			const ControllerEntry &seat = entries[copilotIdx];
			if (copilotHolding || (seat.used && nowMsec - seat.lastUseMsec < CONTROLLER_HANDOVER_REST_MSEC)) {
				return ControllerChange::None;
			}
			copilot = id;
			return ControllerChange::None;
		}
		const int preferred = FindPreferred();
		if (preferred >= 0 && preferred != index) {
			return ControllerChange::None;
		}
		const int current = Find(active);
		if (current < 0) {
			return Activate(id);
		}
		ControllerEntry &holder = entries[current];
		if (id == handedFrom && nowMsec - handoverMsec <= CONTROLLER_TWIN_WINDOW_MSEC) {
			// the controller that just lost charge moved with the one that took it
			holder.twin = id;
			entries[index].twin = holder.id;
			handedFrom = 0;
			return ControllerChange::None;
		}
		const int rest = holder.twin == id ? CONTROLLER_TWIN_REST_MSEC : CONTROLLER_HANDOVER_REST_MSEC;
		if (activeHolding || (holder.used && nowMsec - holder.lastUseMsec < rest)) {
			return ControllerChange::None;
		}
		handedFrom = holder.id;
		handoverMsec = nowMsec;
		return Activate(id);
	}

	// The device the active one is known to mirror, or 0.
	std::uint32_t ActiveTwin() const {
		const int index = Find(active);
		return index >= 0 ? entries[index].twin : 0;
	}

	void Clear() {
		for (int i = 0; i < count; ++i) {
			entries[i] = ControllerEntry();
		}
		count = 0;
		active = 0;
		copilot = 0;
		handedFrom = 0;
	}

private:
	static void Copy(char (&out)[CONTROLLER_IDENTITY_CHARS], const char *text) {
		// plain loops: the engine redefines the C string functions
		int length = 0;
		for (; text != nullptr && text[length] != '\0' && length < CONTROLLER_IDENTITY_CHARS - 1; ++length) {
			out[length] = text[length];
		}
		for (; length < CONTROLLER_IDENTITY_CHARS; ++length) {
			out[length] = '\0';
		}
	}

	static bool MatchesIdentity(const char (&pattern)[CONTROLLER_IDENTITY_CHARS], const ControllerEntry &entry) {
		if (pattern[0] == '\0') {
			return false;
		}
		for (int i = 0; i < CONTROLLER_IDENTITY_CHARS; ++i) {
			if (pattern[i] != entry.identity[i]) {
				return false;
			}
			if (pattern[i] == '\0') {
				break;
			}
		}
		return true;
	}

	bool Matches(const ControllerEntry &entry) const {
		return MatchesIdentity(preference, entry);
	}

	int Find(std::uint32_t id) const {
		for (int i = 0; id != 0 && i < count; ++i) {
			if (entries[i].id == id) {
				return i;
			}
		}
		return -1;
	}

	int FindPreferred() const {
		for (int i = 0; i < count; ++i) {
			if (Matches(entries[i])) {
				return i;
			}
		}
		return -1;
	}

	bool EligibleCopilot(int index) const {
		if (index < 0 || index >= count) {
			return false;
		}
		const std::uint32_t id = entries[index].id;
		if (id == 0 || id == active) {
			return false;
		}
		const int activeIdx = Find(active);
		if (activeIdx >= 0 && entries[activeIdx].twin == id) {
			return false;
		}
		return true;
	}

	int FindPreferredCopilot() const {
		if (copilotPreference[0] == '\0') {
			return -1;
		}
		for (int i = 0; i < count; ++i) {
			if (EligibleCopilot(i) && MatchesIdentity(copilotPreference, entries[i])) {
				return i;
			}
		}
		return -1;
	}

	void ResolveCopilot() {
		if (!copilotEnabled || active == 0) {
			copilot = 0;
			return;
		}
		const int pref = FindPreferredCopilot();
		if (pref >= 0) {
			copilot = entries[pref].id;
			return;
		}
		const int current = Find(copilot);
		if (current >= 0 && EligibleCopilot(current)) {
			// Upgrade from a plain joystick to a connected gamepad if one arrived,
			// matching the single-controller preference rule.
			if (!entries[current].gamepad) {
				for (int i = 0; i < count; ++i) {
					if (EligibleCopilot(i) && entries[i].gamepad) {
						copilot = entries[i].id;
						return;
					}
				}
			}
			return;
		}
		copilot = 0;
		for (int i = 0; i < count; ++i) {
			if (EligibleCopilot(i) && entries[i].gamepad) {
				copilot = entries[i].id;
				return;
			}
		}
		for (int i = 0; i < count; ++i) {
			if (EligibleCopilot(i)) {
				copilot = entries[i].id;
				return;
			}
		}
	}

	ControllerChange Activate(std::uint32_t id) {
		if (id == active) {
			return ControllerChange::None;
		}
		const bool had = Find(active) >= 0;
		active = id;
		if (copilot == active) {
			copilot = 0;
		}
		return had ? ControllerChange::HandedOver : ControllerChange::Activated;
	}

	ControllerEntry entries[CONTROLLER_ROSTER_MAX];
	int count = 0;
	std::uint32_t active = 0;
	std::uint32_t copilot = 0;
	bool copilotEnabled = false;
	std::uint32_t handedFrom = 0;	// the controller the last use handover took charge from
	int handoverMsec = 0;
	char preference[CONTROLLER_IDENTITY_CHARS] = {};
	char copilotPreference[CONTROLLER_IDENTITY_CHARS] = {};
};

// The battery notices (PAD-01): one when the active controller's charge
// reaches the threshold on battery, one when it starts charging. Charge
// wandering around the threshold does not repeat the first; it shows again
// only after the controller has charged or another controller took over.
enum class ControllerPower { Unknown, OnBattery, Charging, Charged, Wired };

enum class ControllerBatteryNotice { None, Low, Charging };

struct ControllerBatteryState {
	std::uint32_t device = 0;
	bool lowShown = false;
	ControllerPower power = ControllerPower::Unknown;
};

inline ControllerBatteryNotice UpdateControllerBattery(ControllerBatteryState &state, std::uint32_t device,
	ControllerPower power, int percent, int lowPercent) {
	if (device != state.device) {
		// another controller: start again, and say nothing about how it arrived
		state.device = device;
		state.lowShown = false;
		state.power = device != 0 ? power : ControllerPower::Unknown;
		if (device != 0 && power == ControllerPower::OnBattery && lowPercent > 0 && percent >= 0 && percent <= lowPercent) {
			state.lowShown = true;
			return ControllerBatteryNotice::Low;
		}
		return ControllerBatteryNotice::None;
	}
	if (device == 0) {
		return ControllerBatteryNotice::None;
	}
	const ControllerPower previous = state.power;
	state.power = power;
	if (power == ControllerPower::Charging || power == ControllerPower::Charged || power == ControllerPower::Wired) {
		state.lowShown = false;
		if (power == ControllerPower::Charging && previous == ControllerPower::OnBattery) {
			return ControllerBatteryNotice::Charging;
		}
		return ControllerBatteryNotice::None;
	}
	if (power == ControllerPower::OnBattery && lowPercent > 0 && percent >= 0 && percent <= lowPercent && !state.lowShown) {
		state.lowShown = true;
		return ControllerBatteryNotice::Low;
	}
	return ControllerBatteryNotice::None;
}

} // namespace openq4
