// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include <cmath>
#include <cstdint>

namespace openq4 {

// MP-25: multiplayer splitscreen for up to four local players.
// Pure, asset-free core policy for seat assignment, hot-plug reconnect,
// per-seat profile resolution, viewport layout geometry, FOV aspect
// correction, resolution scaling, and cheat-gated automated probes (D6).
// Holds no engine globals, cvars, SDL handles, or clocks so it is exercised
// directly by native unit tests and shared identically by sys, framework,
// renderer, sound, UI, and game layers.

constexpr int MAX_SPLITSCREEN_SEATS = 4;
constexpr int SPLITSCREEN_IDENTITY_CHARS = 96;
constexpr int SPLITSCREEN_NAME_CHARS = 64;
constexpr int SPLITSCREEN_FAMILY_CHARS = 16;
constexpr int SPLITSCREEN_VIRTUAL_WIDTH = 640;
constexpr int SPLITSCREEN_VIRTUAL_HEIGHT = 480;
constexpr int SPLITSCREEN_DIVIDER_PX = 2;

enum class SeatDeviceKind : std::uint8_t {
	None = 0,
	KeyboardMouse = 1,
	Controller = 2
};

enum class SplitLayoutPreference : std::uint8_t {
	Auto = 0,
	Horizontal = 1,
	Vertical = 2
};

struct SplitscreenSeat {
	bool active = false;
	bool joined = false;
	bool ready = false;
	bool disconnected = false;
	SeatDeviceKind deviceKind = SeatDeviceKind::None;
	std::uint32_t deviceId = 0;
	std::uint32_t twinDeviceId = 0;
	int clientNum = -1;
	int team = -1; // -1 = auto, 0 = Marine, 1 = Strogg
	char deviceIdentity[SPLITSCREEN_IDENTITY_CHARS] = {};
	char name[SPLITSCREEN_NAME_CHARS] = {};
	char promptFamily[SPLITSCREEN_FAMILY_CHARS] = {};
};

struct SplitscreenProfileValues {
	bool invertLook = false;
	float yawSpeed = 157.5f;
	float pitchSpeed = 157.5f;
	float lookDeadZone = 0.18f;
	float moveDeadZone = 0.18f;
	int aimAssist = 0;
	bool rumble = true;
	float rumbleScale = 1.0f;
	float fov = 90.0f;
	int controllerLayout = 0; // 0 = Classic, 1 = Bumper Jumper, 2 = One-Handed L, 3 = One-Handed R
};

// Sentinels meaning "inherit Seat 0's global setting" for guest seats 1..3.
struct SplitscreenProfileOverrides {
	int invertLook = -1;      // -1 inherit, 0 off, 1 on
	float yawSpeed = 0.0f;    // <= 0 inherit
	float pitchSpeed = 0.0f;  // <= 0 inherit
	float lookDeadZone = -1.0f;
	float moveDeadZone = -1.0f;
	int aimAssist = -1;       // -1 inherit, 0..3 explicit
	int rumble = -1;          // -1 inherit, 0 off, 1 on
	float rumbleScale = -1.0f;
	float fov = 0.0f;         // <= 0 inherit
	int controllerLayout = -1;// -1 inherit, 0..3 explicit
};

inline SplitscreenProfileValues ResolveSplitscreenProfile(
	const SplitscreenProfileValues &base,
	const SplitscreenProfileOverrides &overrides) {
	SplitscreenProfileValues out = base;
	if (overrides.invertLook >= 0) {
		out.invertLook = overrides.invertLook != 0;
	}
	if (overrides.yawSpeed > 0.0f) {
		out.yawSpeed = overrides.yawSpeed;
	}
	if (overrides.pitchSpeed > 0.0f) {
		out.pitchSpeed = overrides.pitchSpeed;
	}
	if (overrides.lookDeadZone >= 0.0f && overrides.lookDeadZone <= 0.6f) {
		out.lookDeadZone = overrides.lookDeadZone;
	}
	if (overrides.moveDeadZone >= 0.0f && overrides.moveDeadZone <= 0.6f) {
		out.moveDeadZone = overrides.moveDeadZone;
	}
	if (overrides.aimAssist >= 0 && overrides.aimAssist <= 3) {
		out.aimAssist = overrides.aimAssist;
	}
	if (overrides.rumble >= 0) {
		out.rumble = overrides.rumble != 0;
	}
	if (overrides.rumbleScale >= 0.0f && overrides.rumbleScale <= 2.0f) {
		out.rumbleScale = overrides.rumbleScale;
	}
	if (overrides.fov >= 60.0f && overrides.fov <= 130.0f) {
		out.fov = overrides.fov;
	}
	if (overrides.controllerLayout >= 0 && overrides.controllerLayout <= 3) {
		out.controllerLayout = overrides.controllerLayout;
	}
	return out;
}

// D6: cheat-gated seat-addressed movement/look/action probe for deterministic
// automated runtime verification without synthesizing OS input.
struct SplitscreenProbeState {
	bool active = false;
	signed char forwardMove = 0;
	signed char rightMove = 0;
	signed char upMove = 0;
	float yawRateDegPerSec = 0.0f;
	float pitchRateDegPerSec = 0.0f;
	short buttons = 0;
	signed char impulse = 0;
	int endTimeMsec = 0; // 0 = indefinite until cleared
};

struct SplitViewportRect {
	int seatIndex = 0;
	// Physical pixel rect in bottom-left origin (OpenGL / Vulkan viewport & scissor).
	int px = 0;
	int py = 0;
	int pw = 0;
	int ph = 0;
	// Physical pixel rect in top-left origin (Retained UI / 2D HUD viewport).
	int uiX = 0;
	int uiY = 0;
	int uiW = 0;
	int uiH = 0;
	// Virtual 640x480 rect for renderView_t and legacy 2D projection.
	int vx = 0;
	int vy = 0;
	int vw = SPLITSCREEN_VIRTUAL_WIDTH;
	int vh = SPLITSCREEN_VIRTUAL_HEIGHT;
	// Aspect ratio of the physical viewport (pw / ph).
	float aspectRatio = 16.0f / 9.0f;
	// Readable minimum HUD scale floor applied inside this viewport.
	float hudScale = 1.0f;
	// Per-viewport safe margins in physical pixels (only outer screen edges
	// carry display overscan inset; interior seams carry a tight 4px margin).
	float safeLeft = 0.0f;
	float safeTop = 0.0f;
	float safeRight = 0.0f;
	float safeBottom = 0.0f;
};

struct SplitDividerLine {
	// Top-left physical pixel coordinates for divider strip rendering.
	int x = 0;
	int y = 0;
	int w = 0;
	int h = 0;
};

struct SplitscreenLayout {
	int seatCount = 1;
	int screenWidth = 0;
	int screenHeight = 0;
	bool verticalTwoWay = false;
	bool threeWayLeftTall = false;
	SplitViewportRect rects[MAX_SPLITSCREEN_SEATS];
	SplitDividerLine dividers[4];
	int dividerCount = 0;
};

namespace detail {

template <int N>
inline void CopyChars(char (&dst)[N], const char *src) {
	int i = 0;
	for (; src != nullptr && src[i] != '\0' && i < N - 1; ++i) {
		dst[i] = src[i];
	}
	for (; i < N; ++i) {
		dst[i] = '\0';
	}
}

inline bool EqualChars(const char *a, const char *b) {
	if (a == nullptr || b == nullptr) {
		return false;
	}
	for (int i = 0;; ++i) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
}

inline void FormatDefaultSeatName(int seatIndex, char (&dst)[SPLITSCREEN_NAME_CHARS]) {
	const char prefix[] = "Player ";
	int i = 0;
	for (; prefix[i] != '\0' && i < SPLITSCREEN_NAME_CHARS - 2; ++i) {
		dst[i] = prefix[i];
	}
	dst[i++] = static_cast<char>('1' + (seatIndex < 0 ? 0 : (seatIndex >= MAX_SPLITSCREEN_SEATS ? MAX_SPLITSCREEN_SEATS - 1 : seatIndex)));
	for (; i < SPLITSCREEN_NAME_CHARS; ++i) {
		dst[i] = '\0';
	}
}

inline float ClampFloat(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

inline int ClampInt(int v, int lo, int hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

inline void PopulateViewportRect(
	SplitViewportRect &r,
	int seatIndex,
	int uiX,
	int uiY,
	int uiW,
	int uiH,
	int screenWidth,
	int screenHeight,
	float outerSafeX,
	float outerSafeY) {
	r.seatIndex = seatIndex;
	r.uiX = ClampInt(uiX, 0, screenWidth);
	r.uiY = ClampInt(uiY, 0, screenHeight);
	r.uiW = ClampInt(uiW, 1, screenWidth - r.uiX > 0 ? screenWidth - r.uiX : 1);
	r.uiH = ClampInt(uiH, 1, screenHeight - r.uiY > 0 ? screenHeight - r.uiY : 1);

	// Convert top-left UI coordinates into bottom-left GL/Vulkan coordinates.
	r.px = r.uiX;
	r.pw = r.uiW;
	r.ph = r.uiH;
	r.py = screenHeight - (r.uiY + r.uiH);
	if (r.py < 0) {
		r.py = 0;
	}

	// Virtual 640x480 coordinates (top-left origin for renderView_t).
	const float sx = screenWidth > 0 ? static_cast<float>(SPLITSCREEN_VIRTUAL_WIDTH) / static_cast<float>(screenWidth) : 1.0f;
	const float sy = screenHeight > 0 ? static_cast<float>(SPLITSCREEN_VIRTUAL_HEIGHT) / static_cast<float>(screenHeight) : 1.0f;
	r.vx = static_cast<int>(std::lround(static_cast<float>(r.uiX) * sx));
	r.vy = static_cast<int>(std::lround(static_cast<float>(r.uiY) * sy));
	const int vxEnd = static_cast<int>(std::lround(static_cast<float>(r.uiX + r.uiW) * sx));
	const int vyEnd = static_cast<int>(std::lround(static_cast<float>(r.uiY + r.uiH) * sy));
	r.vw = vxEnd - r.vx > 1 ? vxEnd - r.vx : 1;
	r.vh = vyEnd - r.vy > 1 ? vyEnd - r.vy : 1;

	r.aspectRatio = r.ph > 0 ? static_cast<float>(r.pw) / static_cast<float>(r.ph) : (16.0f / 9.0f);

	// Outer edges inherit display safe area; interior divider edges get a crisp 4px inset.
	const float innerPad = 4.0f;
	r.safeLeft = (r.uiX <= SPLITSCREEN_DIVIDER_PX) ? outerSafeX : innerPad;
	r.safeTop = (r.uiY <= SPLITSCREEN_DIVIDER_PX) ? outerSafeY : innerPad;
	r.safeRight = (r.uiX + r.uiW >= screenWidth - SPLITSCREEN_DIVIDER_PX) ? outerSafeX : innerPad;
	r.safeBottom = (r.uiY + r.uiH >= screenHeight - SPLITSCREEN_DIVIDER_PX) ? outerSafeY : innerPad;

	// Readable minimum HUD scale: scale down gently for split panels while
	// keeping text and crosshair crisp even on 720p 4-way quadrants.
	const float heightRatio = screenHeight > 0 ? static_cast<float>(r.uiH) / static_cast<float>(screenHeight) : 1.0f;
	const float widthRatio = screenWidth > 0 ? static_cast<float>(r.uiW) / static_cast<float>(screenWidth) : 1.0f;
	const float minRatio = heightRatio < widthRatio ? heightRatio : widthRatio;
	if (minRatio >= 0.99f) {
		r.hudScale = 1.0f;
	} else if (minRatio >= 0.49f) {
		r.hudScale = 0.85f;
	} else {
		r.hudScale = 0.72f;
	}
}

} // namespace detail

class SplitscreenSeatTable {
public:
	SplitscreenSeatTable() {
		Reset();
	}

	void Reset() {
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			seats[i] = SplitscreenSeat();
			detail::FormatDefaultSeatName(i, seats[i].name);
		}
		// Seat 0 is always present as the primary local player (KB+M by default per D5).
		seats[0].active = true;
		seats[0].joined = true;
		seats[0].deviceKind = SeatDeviceKind::KeyboardMouse;
	}

	int ActiveCount() const {
		int n = 0;
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (seats[i].active) {
				++n;
			}
		}
		return n;
	}

	bool IsSplitscreenActive() const {
		return ActiveCount() > 1;
	}

	const SplitscreenSeat &Seat(int index) const {
		return seats[detail::ClampInt(index, 0, MAX_SPLITSCREEN_SEATS - 1)];
	}

	SplitscreenSeat &SeatMut(int index) {
		return seats[detail::ClampInt(index, 0, MAX_SPLITSCREEN_SEATS - 1)];
	}

	// Set exact active seat count (1..4) for direct lobby / console setup.
	void SetActiveSeatCount(int desiredCount) {
		const int count = detail::ClampInt(desiredCount, 1, MAX_SPLITSCREEN_SEATS);
		seats[0].active = true;
		seats[0].joined = true;
		if (seats[0].deviceKind == SeatDeviceKind::None) {
			seats[0].deviceKind = SeatDeviceKind::KeyboardMouse;
		}
		for (int i = 1; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (i < count) {
				seats[i].active = true;
				seats[i].joined = true;
				if (seats[i].name[0] == '\0') {
					detail::FormatDefaultSeatName(i, seats[i].name);
				}
			} else {
				ClearSeatSlot(i);
			}
		}
	}

	// D5: keyboard and mouse together form at most one seat.
	bool AssignKeyboardMouse(int seatIndex) {
		if (seatIndex < 0 || seatIndex >= MAX_SPLITSCREEN_SEATS) {
			return false;
		}
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (i != seatIndex && seats[i].deviceKind == SeatDeviceKind::KeyboardMouse) {
				seats[i].deviceKind = SeatDeviceKind::None;
				seats[i].deviceId = 0;
				seats[i].twinDeviceId = 0;
				seats[i].deviceIdentity[0] = '\0';
				seats[i].disconnected = false;
			}
		}
		SplitscreenSeat &s = seats[seatIndex];
		s.active = true;
		s.joined = true;
		s.disconnected = false;
		s.deviceKind = SeatDeviceKind::KeyboardMouse;
		s.deviceId = 0;
		s.twinDeviceId = 0;
		s.deviceIdentity[0] = '\0';
		s.promptFamily[0] = '\0';
		return true;
	}

	int KeyboardMouseSeat() const {
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (seats[i].active && seats[i].deviceKind == SeatDeviceKind::KeyboardMouse) {
				return i;
			}
		}
		return -1;
	}

	int FindSeatByDevice(std::uint32_t deviceId) const {
		if (deviceId == 0) {
			return -1;
		}
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (seats[i].active && seats[i].deviceKind == SeatDeviceKind::Controller && seats[i].deviceId == deviceId) {
				return i;
			}
		}
		return -1;
	}

	int FindSeatByClientNum(int clientNum) const {
		if (clientNum < 0) {
			return -1;
		}
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (seats[i].active && seats[i].clientNum == clientNum) {
				return i;
			}
		}
		return -1;
	}

	// Returns PAD-08 player LED index (0..3) for a controller, or -1 if unseated.
	int PlayerLedIndex(std::uint32_t deviceId) const {
		return FindSeatByDevice(deviceId);
	}

	bool AssignController(
		int seatIndex,
		std::uint32_t deviceId,
		const char *identity,
		const char *promptFamily = nullptr,
		std::uint32_t twinDeviceId = 0) {
		if (seatIndex < 0 || seatIndex >= MAX_SPLITSCREEN_SEATS || deviceId == 0) {
			return false;
		}
		// Reject assigning a known twin of a controller already owning another seat.
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (i == seatIndex || !seats[i].active || seats[i].deviceKind != SeatDeviceKind::Controller) {
				continue;
			}
			if (twinDeviceId != 0 && seats[i].deviceId == twinDeviceId) {
				return false;
			}
			if (seats[i].twinDeviceId != 0 && seats[i].twinDeviceId == deviceId) {
				return false;
			}
			// Detach from any previous seat if re-assigning explicitly.
			if (seats[i].deviceId == deviceId) {
				seats[i].deviceId = 0;
				seats[i].twinDeviceId = 0;
				seats[i].disconnected = true;
			}
		}
		SplitscreenSeat &s = seats[seatIndex];
		s.active = true;
		s.joined = true;
		s.disconnected = false;
		s.deviceKind = SeatDeviceKind::Controller;
		s.deviceId = deviceId;
		s.twinDeviceId = twinDeviceId;
		detail::CopyChars(s.deviceIdentity, identity != nullptr ? identity : "");
		detail::CopyChars(s.promptFamily, promptFamily != nullptr ? promptFamily : "");
		return true;
	}

	// Press-a-button-to-join lobby flow:
	// 1. If device is already seated, return its seat.
	// 2. If device is a known twin of an already-seated pad, ignore (-1).
	// 3. If a disconnected seat matches this device's stable identity, restore it.
	// 4. If an active seat has no assigned device (e.g. from split_seats N), claim it.
	// 5. Otherwise open the next inactive seat (up to MAX_SPLITSCREEN_SEATS).
	int JoinController(
		std::uint32_t deviceId,
		const char *identity,
		const char *promptFamily = nullptr,
		std::uint32_t twinDeviceId = 0) {
		if (deviceId == 0) {
			return -1;
		}
		const int existing = FindSeatByDevice(deviceId);
		if (existing >= 0) {
			return existing;
		}
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (!seats[i].active || seats[i].deviceKind != SeatDeviceKind::Controller) {
				continue;
			}
			if ((twinDeviceId != 0 && seats[i].deviceId == twinDeviceId) ||
				(seats[i].twinDeviceId != 0 && seats[i].twinDeviceId == deviceId)) {
				return -1;
			}
		}
		// Match reserved identity first.
		if (identity != nullptr && identity[0] != '\0') {
			for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
				if (seats[i].active && seats[i].disconnected &&
					seats[i].deviceIdentity[0] != '\0' &&
					detail::EqualChars(seats[i].deviceIdentity, identity)) {
					AssignController(i, deviceId, identity, promptFamily, twinDeviceId);
					return i;
				}
			}
		}
		// Fill any active seat currently awaiting a device.
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (seats[i].active && (seats[i].deviceKind == SeatDeviceKind::None || seats[i].disconnected)) {
				AssignController(i, deviceId, identity, promptFamily, twinDeviceId);
				return i;
			}
		}
		// Open the next inactive seat.
		for (int i = 1; i < MAX_SPLITSCREEN_SEATS; ++i) {
			if (!seats[i].active) {
				AssignController(i, deviceId, identity, promptFamily, twinDeviceId);
				return i;
			}
		}
		return -1;
	}

	bool LeaveSeat(int seatIndex) {
		if (seatIndex <= 0 || seatIndex >= MAX_SPLITSCREEN_SEATS || !seats[seatIndex].active) {
			return false;
		}
		ClearSeatSlot(seatIndex);
		return true;
	}

	// Compact inactive gaps in seats 1..3 while preserving order (optional for lobby).
	void CompactSeats() {
		int write = 1;
		for (int read = 1; read < MAX_SPLITSCREEN_SEATS; ++read) {
			if (seats[read].active) {
				if (write != read) {
					seats[write] = seats[read];
					ClearSeatSlot(read);
				}
				++write;
			}
		}
	}

	bool SwapSeats(int a, int b) {
		if (a < 0 || a >= MAX_SPLITSCREEN_SEATS || b < 0 || b >= MAX_SPLITSCREEN_SEATS || a == b) {
			return false;
		}
		if (!seats[a].active || !seats[b].active) {
			return false;
		}
		SplitscreenSeat tmp = seats[a];
		seats[a] = seats[b];
		seats[b] = tmp;
		return true;
	}

	// Hot-plug disconnect: keep the seat and its identity reserved so reconnect restores it.
	// Returns the affected seat index or -1.
	int OnControllerDisconnected(std::uint32_t deviceId) {
		const int seat = FindSeatByDevice(deviceId);
		if (seat < 0) {
			return -1;
		}
		seats[seat].deviceId = 0;
		seats[seat].twinDeviceId = 0;
		seats[seat].disconnected = true;
		return seat;
	}

	// Hot-plug reconnect: restores a disconnected seat with matching identity,
	// or claims an active seat waiting for a controller if autoClaimWaiting is true.
	// Returns the restored seat index or -1.
	int OnControllerConnected(
		std::uint32_t deviceId,
		const char *identity,
		const char *promptFamily = nullptr,
		bool autoClaimWaiting = false) {
		if (deviceId == 0) {
			return -1;
		}
		const int already = FindSeatByDevice(deviceId);
		if (already >= 0) {
			return already;
		}
		if (identity != nullptr && identity[0] != '\0') {
			for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
				if (seats[i].active && seats[i].disconnected &&
					seats[i].deviceIdentity[0] != '\0' &&
					detail::EqualChars(seats[i].deviceIdentity, identity)) {
					AssignController(i, deviceId, identity, promptFamily);
					return i;
				}
			}
		}
		if (autoClaimWaiting) {
			for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
				if (seats[i].active && (seats[i].disconnected || seats[i].deviceKind == SeatDeviceKind::None)) {
					AssignController(i, deviceId, identity, promptFamily);
					return i;
				}
			}
		}
		return -1;
	}

	void SetClientNum(int seatIndex, int clientNum) {
		if (seatIndex >= 0 && seatIndex < MAX_SPLITSCREEN_SEATS) {
			seats[seatIndex].clientNum = clientNum;
		}
	}

	void ClearAllClientNums() {
		for (int i = 0; i < MAX_SPLITSCREEN_SEATS; ++i) {
			seats[i].clientNum = -1;
		}
	}

	void SetSeatName(int seatIndex, const char *name) {
		if (seatIndex >= 0 && seatIndex < MAX_SPLITSCREEN_SEATS) {
			if (name != nullptr && name[0] != '\0') {
				detail::CopyChars(seats[seatIndex].name, name);
			} else {
				detail::FormatDefaultSeatName(seatIndex, seats[seatIndex].name);
			}
		}
	}

private:
	void ClearSeatSlot(int index) {
		seats[index] = SplitscreenSeat();
		detail::FormatDefaultSeatName(index, seats[index].name);
	}

	SplitscreenSeat seats[MAX_SPLITSCREEN_SEATS];
};

// Computes physical & virtual viewport rectangles, safe areas, HUD scales, and
// crisp divider strips for 1..4 seats across 16:9, 21:9, 4:3, and arbitrary sizes.
inline SplitscreenLayout ComputeSplitscreenLayout(
	int seatCount,
	int screenWidth,
	int screenHeight,
	SplitLayoutPreference preference = SplitLayoutPreference::Auto,
	float safeInsetFraction = 0.0f) {
	SplitscreenLayout layout;
	const int clampedSeats = detail::ClampInt(seatCount, 1, MAX_SPLITSCREEN_SEATS);
	const int w = screenWidth > 16 ? screenWidth : 16;
	const int h = screenHeight > 16 ? screenHeight : 16;
	const float clampedSafe = detail::ClampFloat(safeInsetFraction, 0.0f, 0.10f);
	const float outerSafeX = static_cast<float>(w) * clampedSafe;
	const float outerSafeY = static_cast<float>(h) * clampedSafe;
	const float screenAspect = static_cast<float>(w) / static_cast<float>(h);
	const int div = SPLITSCREEN_DIVIDER_PX;

	layout.seatCount = clampedSeats;
	layout.screenWidth = w;
	layout.screenHeight = h;

	if (clampedSeats == 1) {
		detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, w, h, w, h, outerSafeX, outerSafeY);
		return layout;
	}

	if (clampedSeats == 2) {
		// Auto picks vertical side-by-side on ultrawide (>= 2.1, e.g. 21:9) so
		// neither player gets a cramped 42:9 letterbox; horizontal top/bottom on
		// 16:9, 16:10, and 4:3 for natural wide sightlines.
		bool vertical = false;
		if (preference == SplitLayoutPreference::Vertical) {
			vertical = true;
		} else if (preference == SplitLayoutPreference::Horizontal) {
			vertical = false;
		} else {
			vertical = (screenAspect >= 2.05f && w >= 1280);
		}
		layout.verticalTwoWay = vertical;
		if (vertical) {
			const int leftW = (w - div) / 2;
			const int rightX = leftW + div;
			const int rightW = w - rightX;
			detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, leftW, h, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[1], 1, rightX, 0, rightW, h, w, h, outerSafeX, outerSafeY);
			layout.dividers[0] = { leftW, 0, div, h };
			layout.dividerCount = 1;
		} else {
			const int topH = (h - div) / 2;
			const int bottomY = topH + div;
			const int bottomH = h - bottomY;
			detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, w, topH, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[1], 1, 0, bottomY, w, bottomH, w, h, outerSafeX, outerSafeY);
			layout.dividers[0] = { 0, topH, w, div };
			layout.dividerCount = 1;
		}
		return layout;
	}

	if (clampedSeats == 3) {
		const bool leftTall = (preference == SplitLayoutPreference::Vertical) ||
			(preference == SplitLayoutPreference::Auto && screenAspect >= 2.05f && w >= 1280);
		layout.threeWayLeftTall = leftTall;
		const int leftW = (w - div) / 2;
		const int rightX = leftW + div;
		const int rightW = w - rightX;
		const int topH = (h - div) / 2;
		const int bottomY = topH + div;
		const int bottomH = h - bottomY;
		if (leftTall) {
			// Seat 0 takes full left half; Seats 1 & 2 stack on the right half.
			detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, leftW, h, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[1], 1, rightX, 0, rightW, topH, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[2], 2, rightX, bottomY, rightW, bottomH, w, h, outerSafeX, outerSafeY);
			layout.dividers[0] = { leftW, 0, div, h };
			layout.dividers[1] = { rightX, topH, rightW, div };
			layout.dividerCount = 2;
		} else {
			// Seat 0 takes full top half; Seats 1 & 2 share the bottom half.
			detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, w, topH, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[1], 1, 0, bottomY, leftW, bottomH, w, h, outerSafeX, outerSafeY);
			detail::PopulateViewportRect(layout.rects[2], 2, rightX, bottomY, rightW, bottomH, w, h, outerSafeX, outerSafeY);
			layout.dividers[0] = { 0, topH, w, div };
			layout.dividers[1] = { leftW, bottomY, div, bottomH };
			layout.dividerCount = 2;
		}
		return layout;
	}

	// 4 seats: 2x2 grid (Top-Left P1, Top-Right P2, Bottom-Left P3, Bottom-Right P4).
	const int leftW = (w - div) / 2;
	const int rightX = leftW + div;
	const int rightW = w - rightX;
	const int topH = (h - div) / 2;
	const int bottomY = topH + div;
	const int bottomH = h - bottomY;
	detail::PopulateViewportRect(layout.rects[0], 0, 0, 0, leftW, topH, w, h, outerSafeX, outerSafeY);
	detail::PopulateViewportRect(layout.rects[1], 1, rightX, 0, rightW, topH, w, h, outerSafeX, outerSafeY);
	detail::PopulateViewportRect(layout.rects[2], 2, 0, bottomY, leftW, bottomH, w, h, outerSafeX, outerSafeY);
	detail::PopulateViewportRect(layout.rects[3], 3, rightX, bottomY, rightW, bottomH, w, h, outerSafeX, outerSafeY);
	layout.dividers[0] = { leftW, 0, div, h };
	layout.dividers[1] = { 0, topH, w, div };
	layout.dividerCount = 2;
	return layout;
}

// Aspect-corrected FOV for a splitscreen viewport matching Quake 4's Hor+ convention
// (4:3 reference vertical FOV preserved, clamped safely for extreme wide/narrow panes).
inline void ComputeSplitscreenFov(
	float baseFovXDeg,
	float viewportAspect,
	float &outFovXDeg,
	float &outFovYDeg) {
	constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
	constexpr float kRad2Deg = 180.0f / 3.14159265358979323846f;
	const float fovX43 = detail::ClampFloat(baseFovXDeg, 10.0f, 150.0f);
	const float aspect = detail::ClampFloat(viewportAspect, 0.35f, 4.5f);

	// Derive canonical vertical FOV from the 4:3 reference horizontal FOV.
	const float tanHalfX43 = std::tan(fovX43 * 0.5f * kDeg2Rad);
	const float tanHalfYBase = tanHalfX43 / (4.0f / 3.0f);

	// For wide panels (aspect >= 4:3, e.g. 16:9 or 32:9 horizontal split), keep
	// vertical FOV stable (Hor+) while capping horizontal FOV at 135 deg so
	// extreme 32:9 panels stay natural rather than fish-eyed.
	// For tall panels (aspect < 4:3, e.g. 8:9 vertical split), gently widen
	// vertical FOV so horizontal FOV does not collapse into tunnel vision.
	float tanHalfX = tanHalfYBase * aspect;
	float tanHalfY = tanHalfYBase;

	const float maxTanHalfX = std::tan(135.0f * 0.5f * kDeg2Rad);
	if (tanHalfX > maxTanHalfX) {
		tanHalfX = maxTanHalfX;
		tanHalfY = tanHalfX / aspect;
	}
	const float minHorizontalDeg = fovX43 * 0.78f;
	const float minTanHalfX = std::tan(detail::ClampFloat(minHorizontalDeg, 55.0f, 95.0f) * 0.5f * kDeg2Rad);
	if (tanHalfX < minTanHalfX) {
		tanHalfX = minTanHalfX;
		tanHalfY = tanHalfX / aspect;
	}
	const float maxTanHalfY = std::tan(115.0f * 0.5f * kDeg2Rad);
	if (tanHalfY > maxTanHalfY) {
		tanHalfY = maxTanHalfY;
		tanHalfX = tanHalfY * aspect;
	}

	outFovXDeg = 2.0f * std::atan(tanHalfX) * kRad2Deg;
	outFovYDeg = 2.0f * std::atan(tanHalfY) * kRad2Deg;
}

// Per-layout internal resolution scale helper (Stage 8 budget control).
// requestedScalePercent == 0 selects automatic budget scaling per seat count;
// explicit 50..100 overrides. Single-seat always returns baseScalePercent unchanged.
inline int ComputeSplitscreenResolutionScale(
	int seatCount,
	int requestedScalePercent,
	int baseScalePercent) {
	const int clampedBase = detail::ClampInt(baseScalePercent, 50, 100);
	if (seatCount <= 1) {
		return clampedBase;
	}
	if (requestedScalePercent >= 50 && requestedScalePercent <= 100) {
		return requestedScalePercent;
	}
	// Each viewport already renders 1/2 to 1/4 of full-screen pixels; modest
	// per-seat scale caps keep fill-rate & post-FX cost within FPS-02 budgets
	// when running 3-4 simultaneous viewports.
	int cap = 100;
	if (seatCount == 2) {
		cap = 90;
	} else if (seatCount == 3) {
		cap = 80;
	} else {
		cap = 75;
	}
	return clampedBase < cap ? clampedBase : cap;
}

} // namespace openq4
