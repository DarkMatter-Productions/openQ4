// Copyright (C) 2026 DarkMatter Productions

#include "src/renderer/Vulkan/VulkanRenderPassTrim.h"

#include <cmath>
#include <cstdio>

static int failures = 0;

static void Expect( bool condition, const char *name ) {
	if ( !condition ) {
		std::fprintf( stderr, "FAIL: %s\n", name );
		++failures;
	}
}

static bool FloatNear( float a, float b ) {
	return std::fabs( a - b ) < 1e-6f;
}

int main() {
	vkRenderPassTrim_t trim;
	VK_RenderPassTrim_Reset( trim );
	Expect( !trim.enabled && !trim.pendingWindowClear, "fresh state is idle" );
	Expect( !VK_RenderPassTrim_NeedsFlushForWindowAccess( trim ), "fresh state does not need flush" );

	// 1. Disabled mode never arms deferred clear.
	const float black[ 4 ] = { 0.0f, 0.0f, 0.0f, 1.0f };
	VK_RenderPassTrim_BeginFrame( trim, false, black );
	Expect( !trim.pendingWindowClear && trim.deferredBeginPasses == 0, "disabled mode does not defer" );

	// 2. Typical HDR/post-process frame: arm clear, render offscreen, then bind window with LOAD -> upgraded to CLEAR.
	const float teal[ 4 ] = { 0.1f, 0.25f, 0.3f, 1.0f };
	VK_RenderPassTrim_BeginFrame( trim, true, teal );
	Expect( trim.pendingWindowClear && trim.deferredBeginPasses == 1 && trim.frameDeferredBegins == 1,
		"enabled frame arms deferred window clear" );
	Expect( VK_RenderPassTrim_NeedsFlushForWindowAccess( trim ), "pending clear reports flush needed before window draw" );

	vkPassLoadOp_t colorLoad = VK_PASS_LOAD_LOAD;
	vkPassLoadOp_t depthLoad = VK_PASS_LOAD_LOAD;
	float clearRgba[ 4 ] = { 9.0f, 9.0f, 9.0f, 9.0f };
	float clearDepth = 0.25f;
	const bool consumed = VK_RenderPassTrim_ConsumeOnWindowBegin(
		trim, false, true, colorLoad, depthLoad, clearRgba, clearDepth );
	Expect( consumed, "first window begin consumes deferred clear" );
	Expect( !trim.pendingWindowClear && !VK_RenderPassTrim_NeedsFlushForWindowAccess( trim ),
		"consumed clear is no longer pending" );
	Expect( colorLoad == VK_PASS_LOAD_CLEAR && depthLoad == VK_PASS_LOAD_CLEAR,
		"color and depth LOAD upgraded to CLEAR" );
	Expect( FloatNear( clearRgba[ 0 ], 0.1f ) && FloatNear( clearRgba[ 1 ], 0.25f )
			&& FloatNear( clearRgba[ 2 ], 0.3f ) && FloatNear( clearRgba[ 3 ], 1.0f ),
		"deferred clear color propagated" );
	Expect( FloatNear( clearDepth, 1.0f ), "deferred depth clear propagated as 1.0" );
	Expect( trim.convertedLoadsToClears == 1 && trim.frameConvertedLoads == 1,
		"load-to-clear upgrade counted" );

	// Second window begin in the same frame keeps LOAD.
	colorLoad = VK_PASS_LOAD_LOAD;
	depthLoad = VK_PASS_LOAD_LOAD;
	Expect( !VK_RenderPassTrim_ConsumeOnWindowBegin(
		trim, false, true, colorLoad, depthLoad, clearRgba, clearDepth ),
		"subsequent window begin does not re-clear" );
	Expect( colorLoad == VK_PASS_LOAD_LOAD && depthLoad == VK_PASS_LOAD_LOAD,
		"subsequent window begin preserves LOAD" );

	// 3. Partial explicit override (caller clears depth to 0.5, leaves color LOAD):
	//    preserve caller's depth clear value while upgrading color to deferred frame clear.
	const float dark[ 4 ] = { 0.05f, 0.05f, 0.05f, 1.0f };
	VK_RenderPassTrim_BeginFrame( trim, true, dark );
	colorLoad = VK_PASS_LOAD_LOAD;
	depthLoad = VK_PASS_LOAD_CLEAR;
	float customRgba[ 4 ] = { 0.8f, 0.1f, 0.1f, 1.0f };
	float customDepth = 0.5f;
	Expect( VK_RenderPassTrim_ConsumeOnWindowBegin(
		trim, false, true, colorLoad, depthLoad, customRgba, customDepth ),
		"partial override consumes deferred clear" );
	Expect( colorLoad == VK_PASS_LOAD_CLEAR && depthLoad == VK_PASS_LOAD_CLEAR,
		"partial override clears both color and depth" );
	Expect( FloatNear( customRgba[ 0 ], 0.05f ), "un-cleared color receives frame clear value" );
	Expect( FloatNear( customDepth, 0.5f ), "explicit depth clear value preserved" );

	// 4. Explicit color clear override preserves caller's color while upgrading depth to 1.0.
	VK_RenderPassTrim_BeginFrame( trim, true, dark );
	colorLoad = VK_PASS_LOAD_CLEAR;
	depthLoad = VK_PASS_LOAD_LOAD;
	customRgba[ 0 ] = 0.7f; customRgba[ 1 ] = 0.2f; customRgba[ 2 ] = 0.3f; customRgba[ 3 ] = 1.0f;
	customDepth = 0.2f;
	Expect( VK_RenderPassTrim_ConsumeOnWindowBegin(
		trim, false, true, colorLoad, depthLoad, customRgba, customDepth ),
		"explicit color override consumes deferred clear" );
	Expect( FloatNear( customRgba[ 0 ], 0.7f ), "explicit color clear value preserved" );
	Expect( depthLoad == VK_PASS_LOAD_CLEAR && FloatNear( customDepth, 1.0f ),
		"un-cleared depth upgraded to 1.0" );

	// 5. Empty frame flush before present/readback/copy.
	VK_RenderPassTrim_BeginFrame( trim, true, black );
	Expect( VK_RenderPassTrim_NeedsFlushForWindowAccess( trim ), "empty frame needs flush before present" );
	VK_RenderPassTrim_NoteFlushedBeforeAccess( trim );
	Expect( !VK_RenderPassTrim_NeedsFlushForWindowAccess( trim ), "flushed frame clears pending flag" );
	Expect( trim.flushedBeforeAccess == 1 && trim.frameFlushedClears == 1, "flush counted once" );
	// Idempotent second flush note.
	VK_RenderPassTrim_NoteFlushedBeforeAccess( trim );
	Expect( trim.flushedBeforeAccess == 1, "double flush note is a no-op" );

	// 6. Explicit full clear on window retires pending clear without double-counting load conversion.
	const uint64_t prevConverted = trim.convertedLoadsToClears;
	VK_RenderPassTrim_BeginFrame( trim, true, black );
	colorLoad = VK_PASS_LOAD_CLEAR;
	depthLoad = VK_PASS_LOAD_CLEAR;
	Expect( VK_RenderPassTrim_ConsumeOnWindowBegin(
		trim, true, true, colorLoad, depthLoad, customRgba, customDepth ),
		"explicit clear retires pending clear" );
	Expect( trim.convertedLoadsToClears == prevConverted, "explicit clear does not inflate load conversions" );

	// 7. Explicit clear folding counter.
	VK_RenderPassTrim_NoteFoldedExplicitClear( trim );
	Expect( trim.foldedExplicitClears == 1 && trim.frameFoldedClears == 1, "folded clear counted" );

	// 8. Pass trace clear counter compatibility.
	vkPassTrace_t trace;
	VK_PassTrace_Arm( trace );
	VK_PassTrace_RecordPass( trace, "main:window", 1280, 720, 1,
		VK_PASS_LOAD_CLEAR, VK_PASS_STORE_STORE, VK_PASS_LOAD_CLEAR, VK_PASS_STORE_STORE, true );
	VK_PassTrace_NoteClear( trace );
	VK_PassTrace_NoteDraw( trace );
	Expect( trace.entries[ 0 ].clears == 1 && trace.entries[ 0 ].draws == 1,
		"pass trace tracks both draws and clears" );
	Expect( VK_PassTrace_CountEmptyPasses( trace ) == 0, "pass with draw is not empty" );

	if ( failures != 0 ) {
		std::fprintf( stderr, "VulkanRenderPassTrimTest: %d failure(s)\n", failures );
		return 1;
	}
	std::printf( "VulkanRenderPassTrimTest: all checks passed\n" );
	return 0;
}
