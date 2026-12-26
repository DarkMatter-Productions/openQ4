// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#include "src/framework/Splitscreen.h"

#include <cmath>
#include <cstdio>
#include <cstring>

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

void TestSeatAssignmentAndHotPlug() {
	openq4::SplitscreenSeatTable table;
	Expect(table.ActiveCount() == 1, "initial active seat count is 1");
	Expect(!table.IsSplitscreenActive(), "initial splitscreen inactive");
	Expect(table.KeyboardMouseSeat() == 0, "D5: seat 0 defaults to KB+M");

	// Press-a-button-to-join controllers for seats 1, 2, 3.
	const int s1 = table.JoinController(101, "GUID_PAD_1:SER1", "xbox", 0);
	Expect(s1 == 1, "first joining controller claims seat 1");
	Expect(table.ActiveCount() == 2, "active count is 2 after P2 joins");
	Expect(table.IsSplitscreenActive(), "splitscreen active with 2 seats");
	Expect(table.PlayerLedIndex(101) == 1, "PAD-08 player LED for seat 1 is index 1");

	// Twin device of already-seated controller must be rejected.
	const int twinSeat = table.JoinController(199, "GUID_TWIN_1", "xbox", 101);
	Expect(twinSeat == -1, "twin of seated controller cannot claim another seat");
	Expect(table.ActiveCount() == 2, "twin rejection preserves seat count");

	// P3 and P4 join cleanly.
	Expect(table.JoinController(102, "GUID_PAD_2:SER2", "playstation", 0) == 2, "P3 joins seat 2");
	Expect(table.JoinController(103, "GUID_PAD_3:SER3", "nintendo", 0) == 3, "P4 joins seat 3");
	Expect(table.ActiveCount() == 4, "active count reaches 4");

	// 5th controller rejected when full.
	Expect(table.JoinController(104, "GUID_PAD_4", "xbox", 0) == -1, "5th controller cannot exceed 4 seats");

	// Hot-plug disconnect preserves seat & identity.
	Expect(table.OnControllerDisconnected(102) == 2, "disconnect returns seat 2");
	Expect(table.Seat(2).active && table.Seat(2).disconnected, "seat 2 remains reserved while disconnected");
	Expect(table.FindSeatByDevice(102) == -1, "old instance id detached");

	// Reconnect with new SDL instance id but matching stable identity restores exact seat 2!
	Expect(table.OnControllerConnected(202, "GUID_PAD_2:SER2", "playstation", false) == 2, "reconnect matches identity to seat 2");
	Expect(!table.Seat(2).disconnected && table.Seat(2).deviceId == 202, "seat 2 restored with new instance id");
	Expect(table.PlayerLedIndex(202) == 2, "restored seat 2 LED index is 2");

	// D5: assigning KB+M to seat 2 detaches KB+M from seat 0 (at most one KB+M seat).
	Expect(table.AssignKeyboardMouse(2), "assign KB+M to seat 2");
	Expect(table.KeyboardMouseSeat() == 2, "KB+M now solely on seat 2");
	Expect(table.Seat(0).deviceKind == openq4::SeatDeviceKind::None, "seat 0 no longer owns KB+M");

	// Swap & leave rules.
	Expect(!table.LeaveSeat(0), "seat 0 cannot leave");
	Expect(table.LeaveSeat(3), "seat 3 leaves cleanly");
	Expect(table.ActiveCount() == 3, "active count drops to 3");
}

void TestProfileNamespaces() {
	openq4::SplitscreenProfileValues base;
	base.invertLook = false;
	base.yawSpeed = 160.0f;
	base.pitchSpeed = 140.0f;
	base.lookDeadZone = 0.15f;
	base.moveDeadZone = 0.16f;
	base.aimAssist = 2;
	base.rumble = true;
	base.fov = 95.0f;
	base.controllerLayout = 0;

	// Default sentinels inherit everything from Seat 0.
	openq4::SplitscreenProfileOverrides inherited;
	const auto r0 = openq4::ResolveSplitscreenProfile(base, inherited);
	Expect(r0.invertLook == false && r0.yawSpeed == 160.0f && r0.aimAssist == 2 && r0.fov == 95.0f, "sentinel profile inherits Seat 0");

	// Selective overrides only replace specified fields.
	openq4::SplitscreenProfileOverrides custom;
	custom.invertLook = 1;
	custom.yawSpeed = 240.0f;
	custom.aimAssist = 0;
	custom.controllerLayout = 1;
	const auto r1 = openq4::ResolveSplitscreenProfile(base, custom);
	Expect(r1.invertLook == true, "override invertLook");
	ExpectNear(r1.yawSpeed, 240.0f, 0.01f, "override yawSpeed");
	ExpectNear(r1.pitchSpeed, 140.0f, 0.01f, "unmodified pitchSpeed stays inherited");
	Expect(r1.aimAssist == 0, "override aimAssist to 0");
	Expect(r1.controllerLayout == 1, "override controller layout to Bumper Jumper");
}

void TestLayoutsAndAspectFov() {
	// 16:9 2-way auto -> horizontal split.
	const auto lay2_169 = openq4::ComputeSplitscreenLayout(2, 1920, 1080, openq4::SplitLayoutPreference::Auto, 0.05f);
	Expect(!lay2_169.verticalTwoWay, "16:9 2-player auto selects horizontal");
	Expect(lay2_169.dividerCount == 1, "2-player has 1 divider");
	Expect(lay2_169.rects[0].uiW == 1920 && lay2_169.rects[1].uiW == 1920, "horizontal split full width");
	Expect(lay2_169.rects[0].uiY == 0 && lay2_169.rects[1].uiY > lay2_169.rects[0].uiH, "non-overlapping top/bottom");
	Expect(lay2_169.rects[0].py > lay2_169.rects[1].py, "GL bottom-left origin puts seat 0 on top");
	Expect(lay2_169.rects[0].safeBottom < lay2_169.rects[0].safeTop, "interior edge has tighter inset than outer edge");

	// 21:9 ultrawide 2-way auto -> vertical split!
	const auto lay2_219 = openq4::ComputeSplitscreenLayout(2, 2560, 1080, openq4::SplitLayoutPreference::Auto, 0.0f);
	Expect(lay2_219.verticalTwoWay, "21:9 2-player auto selects vertical side-by-side");
	Expect(lay2_219.rects[0].uiH == 1080 && lay2_219.rects[1].uiH == 1080, "vertical split full height");
	Expect(lay2_219.rects[1].uiX == lay2_219.rects[0].uiW + openq4::SPLITSCREEN_DIVIDER_PX, "vertical divider separates left/right");

	// 4:3 3-way -> top wide + bottom two.
	const auto lay3_43 = openq4::ComputeSplitscreenLayout(3, 1280, 960, openq4::SplitLayoutPreference::Auto, 0.0f);
	Expect(!lay3_43.threeWayLeftTall, "4:3 3-player auto selects top-wide");
	Expect(lay3_43.rects[0].uiW == 1280, "seat 0 full top width");
	Expect(lay3_43.rects[1].uiX == 0 && lay3_43.rects[2].uiX > lay3_43.rects[1].uiW, "seats 1 and 2 split bottom");

	// 4-way grid covers all 4 quadrants cleanly with zero overlap.
	const auto lay4 = openq4::ComputeSplitscreenLayout(4, 1280, 720, openq4::SplitLayoutPreference::Auto, 0.0f);
	Expect(lay4.seatCount == 4 && lay4.dividerCount == 2, "4-player 2x2 grid");
	for (int i = 0; i < 4; ++i) {
		Expect(lay4.rects[i].pw > 600 && lay4.rects[i].ph > 340, "quadrant dimensions sane at 720p");
		Expect(lay4.rects[i].hudScale >= 0.70f, "minimum readable HUD scale preserved");
		for (int j = i + 1; j < 4; ++j) {
			const auto &a = lay4.rects[i];
			const auto &b = lay4.rects[j];
			const bool overlapX = (a.uiX < b.uiX + b.uiW) && (b.uiX < a.uiX + a.uiW);
			const bool overlapY = (a.uiY < b.uiY + b.uiH) && (b.uiY < a.uiY + a.uiH);
			Expect(!(overlapX && overlapY), "4-way quadrants never overlap");
		}
	}

	// Aspect-corrected FOV for 32:9 horizontal split vs 8:9 vertical split.
	float fxWide = 0.0f, fyWide = 0.0f;
	openq4::ComputeSplitscreenFov(90.0f, lay2_169.rects[0].aspectRatio, fxWide, fyWide);
	Expect(fxWide > 110.0f && fxWide <= 135.05f, "32:9 horizontal split widens Hor+ FOV safely");
	Expect(fyWide > 45.0f && fyWide < 80.0f, "32:9 vertical FOV stays sane");

	float fxTall = 0.0f, fyTall = 0.0f;
	openq4::ComputeSplitscreenFov(90.0f, 8.0f / 9.0f, fxTall, fyTall);
	Expect(fxTall >= 70.0f && fxTall <= 95.0f, "8:9 vertical split prevents tunnel-vision horizontal collapse");
	Expect(fyTall > fxTall, "tall viewport has vertical FOV > horizontal FOV");

	// Resolution scale helper leaves single-seat untouched and scales 2/3/4 seats.
	Expect(openq4::ComputeSplitscreenResolutionScale(1, 0, 100) == 100, "1P scale untouched");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 0, 100) == 75, "4P auto scale caps to 75%");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 90, 100) == 90, "explicit override respected");
}

} // namespace

int main() {
	TestSeatAssignmentAndHotPlug();
	TestProfileNamespaces();
	TestLayoutsAndAspectFov();
	if (gFailures != 0) {
		std::fprintf(stderr, "SplitscreenCoreTest FAILED (%d failures)\n", gFailures);
		return 1;
	}
	std::printf("SplitscreenCoreTest PASSED\n");
	return 0;
}
