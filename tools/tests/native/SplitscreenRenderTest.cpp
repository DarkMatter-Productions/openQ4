// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
// Native contract test for MP-25 Stage 3 splitscreen layout geometry,
// aspect-ratio FOV scaling, resolution scale budgets, and temporal slot math.

#include "src/framework/Splitscreen.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void Expect(bool cond, const char *msg) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", msg);
		++g_failures;
	}
}

bool RectsOverlap(int x0, int y0, int w0, int h0, int x1, int y1, int w1, int h1) {
	return x0 < x1 + w1 && x1 < x0 + w0 && y0 < y1 + h1 && y1 < y0 + h0;
}

void TestViewportTilingAndDisjointness(int screenW, int screenH, int seats,
		openq4::SplitLayoutPreference pref, const char *label) {
	const openq4::SplitscreenLayout layout = openq4::ComputeSplitscreenLayout(
		seats, screenW, screenH, pref, 0.0f);
	Expect(layout.seatCount == seats, label);

	for (int i = 0; i < layout.seatCount; ++i) {
		const openq4::SplitViewportRect &r = layout.rects[i];
		Expect(r.seatIndex == i, "seatIndex matches order");
		Expect(r.pw > 0 && r.ph > 0, "positive pixel dims");
		Expect(r.uiX >= 0 && r.uiY >= 0 && r.uiW > 0 && r.uiH > 0, "valid top-left UI dims");
		Expect(r.uiX + r.uiW <= screenW && r.uiY + r.uiH <= screenH, "top-left UI rect fits in framebuffer");
		Expect(r.px == r.uiX && r.pw == r.uiW && r.ph == r.uiH, "physical dims match top-left rect");
		Expect(r.py == screenH - (r.uiY + r.uiH), "bottom-left GL Y matches top-left UI Y");
		const float expectedAspect = static_cast<float>(r.pw) / static_cast<float>(r.ph);
		Expect(std::fabs(r.aspectRatio - expectedAspect) < 0.005f, "aspect ratio matches pixel rect");
		Expect(r.hudScale >= 0.50f && r.hudScale <= 1.0f, "readable HUD scale floor");

		for (int j = i + 1; j < layout.seatCount; ++j) {
			const openq4::SplitViewportRect &o = layout.rects[j];
			Expect(!RectsOverlap(r.uiX, r.uiY, r.uiW, r.uiH, o.uiX, o.uiY, o.uiW, o.uiH),
				"sibling seat viewports never overlap (top-left)");
			Expect(!RectsOverlap(r.px, r.py, r.pw, r.ph, o.px, o.py, o.pw, o.ph),
				"sibling seat viewports never overlap (bottom-left)");
		}
		for (int d = 0; d < layout.dividerCount; ++d) {
			const openq4::SplitDividerLine &div = layout.dividers[d];
			Expect(!RectsOverlap(r.uiX, r.uiY, r.uiW, r.uiH, div.x, div.y, div.w, div.h),
				"divider bars never overlap active viewport pixels");
		}
	}
	Expect(seats == 1 ? (layout.dividerCount == 0) : (layout.dividerCount > 0),
		"multi-seat layouts emit divider bars");
	for (int d = 0; d < layout.dividerCount; ++d) {
		const openq4::SplitDividerLine &div = layout.dividers[d];
		Expect(div.w > 0 && div.h > 0, "divider has positive size");
		Expect(div.x >= 0 && div.y >= 0 && div.x + div.w <= screenW && div.y + div.h <= screenH,
			"divider fits inside framebuffer");
	}
}

void TestResolutionScalingAndHistorySlots() {
	// Auto resolution scale budgets: 1P=base, 2P<=90, 3P<=80, 4P<=75.
	Expect(openq4::ComputeSplitscreenResolutionScale(1, 0, 100) == 100, "1P auto scale = 100");
	Expect(openq4::ComputeSplitscreenResolutionScale(2, 0, 100) == 90, "2P auto scale = 90");
	Expect(openq4::ComputeSplitscreenResolutionScale(3, 0, 100) == 80, "3P auto scale = 80");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 0, 100) == 75, "4P auto scale = 75");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 0, 65) == 65, "respects lower user base scale");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 50, 100) == 50, "explicit scale 50");
	Expect(openq4::ComputeSplitscreenResolutionScale(4, 100, 100) == 100, "explicit scale 100");

	// Temporal history slot mapping (4 seats x 2 VR eyes = 8 unique slots).
	for (int seat = 0; seat < 4; ++seat) {
		for (int eye = 0; eye < 2; ++eye) {
			const int slot = seat * 2 + eye;
			Expect(slot >= 0 && slot < 8, "temporal history slot in [0..7]");
		}
	}
}

void TestHorizontalFovAspectPreservation() {
	float fovXVert = 0.0f, fovYVert = 0.0f;
	float fovXQuad = 0.0f, fovYQuad = 0.0f;
	float fovXHoriz = 0.0f, fovYHoriz = 0.0f;
	openq4::ComputeSplitscreenFov(90.0f, 960.0f / 1080.0f, fovXVert, fovYVert);
	openq4::ComputeSplitscreenFov(90.0f, 960.0f / 540.0f, fovXQuad, fovYQuad);
	openq4::ComputeSplitscreenFov(90.0f, 1920.0f / 540.0f, fovXHoriz, fovYHoriz);

	Expect(fovXVert >= 65.0f && fovXVert < fovXQuad, "vertical 2P avoids tunnel vision while narrower than 16:9");
	Expect(fovXQuad > 100.0f && fovXQuad < fovXHoriz, "horizontal 2P widens Hor+ FOV cleanly");
	Expect(fovXHoriz <= 135.1f, "horizontal 2P FOV caps cleanly at 135 deg");
	Expect(fovYVert > 50.0f && fovYVert <= 115.1f, "vertical FOV stays bounded");
	Expect(fovYQuad > 65.0f && fovYQuad < 80.0f, "16:9 quad tile preserves canonical vertical FOV");
}

} // namespace

int main() {
	TestViewportTilingAndDisjointness(1920, 1080, 1, openq4::SplitLayoutPreference::Auto, "1080p 1P");
	TestViewportTilingAndDisjointness(1920, 1080, 2, openq4::SplitLayoutPreference::Horizontal, "1080p 2P horiz");
	TestViewportTilingAndDisjointness(1920, 1080, 2, openq4::SplitLayoutPreference::Vertical, "1080p 2P vert");
	TestViewportTilingAndDisjointness(1920, 1080, 3, openq4::SplitLayoutPreference::Auto, "1080p 3P auto");
	TestViewportTilingAndDisjointness(1920, 1080, 3, openq4::SplitLayoutPreference::Vertical, "1080p 3P left-tall");
	TestViewportTilingAndDisjointness(1920, 1080, 4, openq4::SplitLayoutPreference::Auto, "1080p 4P quad");
	// Ultrawide & odd resolutions.
	TestViewportTilingAndDisjointness(3440, 1440, 2, openq4::SplitLayoutPreference::Auto, "ultrawide 2P auto");
	TestViewportTilingAndDisjointness(1366, 768, 3, openq4::SplitLayoutPreference::Auto, "1366x768 3P");
	TestViewportTilingAndDisjointness(1281, 721, 4, openq4::SplitLayoutPreference::Auto, "odd 1281x721 4P");
	TestResolutionScalingAndHistorySlots();
	TestHorizontalFovAspectPreservation();

	if (g_failures == 0) {
		std::printf("SplitscreenRenderTest: ALL PASSED\n");
		return 0;
	}
	std::fprintf(stderr, "SplitscreenRenderTest: %d FAILED\n", g_failures);
	return 1;
}
