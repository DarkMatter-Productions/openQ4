// Copyright (C) 2026 DarkMatter Productions
#ifndef __VULKAN_RENDER_PASS_TRIM_H__
#define __VULKAN_RENDER_PASS_TRIM_H__

#include "VulkanPassTrace.h"

#include <stdint.h>
#include <string.h>

/*
Pure state machine for opt-in Vulkan dynamic-rendering pass trimming (0019-D /
r_vkLazyRenderPass).

Defers the frame-open swapchain clear pass until the default window target is
actually opened for rendering or accessed for copy/readback/present:
  - When a frame renders 3D scenes into offscreen targets (HDR, temporal AA,
    post-processing, shadows) before compositing to the swapchain, this eliminates
    the empty frame-open CLEAR/STORE pass on the swapchain and upgrades the first
    real swapchain pass from LOAD to CLEAR (saving a full-screen tile LOAD/STORE
    round-trip on TBDR GPUs such as Apple Silicon / iOS / Vision Pro).
  - When a frame reads back, copies, or presents the swapchain without ever
    opening a rendering pass on it, NeedsFlushForWindowAccess() stays true so the
    executor flushes the deferred clear before the swapchain is observed, keeping
    empty-frame output pixel-identical to eager clearing.
  - Also tracks full-target explicit clears folded into LOAD_OP_CLEAR on unopened
    scopes.
*/
struct vkRenderPassTrim_t {
	bool		enabled;
	bool		pendingWindowClear;
	float		windowClearColor[ 4 ];
	// Lifetime counters (also readable per-frame by delta or pass trace).
	uint64_t	deferredBeginPasses;
	uint64_t	convertedLoadsToClears;
	uint64_t	flushedBeforeAccess;
	uint64_t	foldedExplicitClears;
	// Per-frame snapshot for r_vkPassTrace summary.
	uint32_t	frameDeferredBegins;
	uint32_t	frameConvertedLoads;
	uint32_t	frameFlushedClears;
	uint32_t	frameFoldedClears;
};

inline void VK_RenderPassTrim_Reset( vkRenderPassTrim_t &state ) {
	memset( &state, 0, sizeof( state ) );
}

inline void VK_RenderPassTrim_BeginFrame( vkRenderPassTrim_t &state, bool lazyEnabled, const float clearRgba[ 4 ] ) {
	state.enabled = lazyEnabled;
	state.pendingWindowClear = false;
	state.frameDeferredBegins = 0;
	state.frameConvertedLoads = 0;
	state.frameFlushedClears = 0;
	state.frameFoldedClears = 0;
	if ( clearRgba != NULL ) {
		memcpy( state.windowClearColor, clearRgba, sizeof( state.windowClearColor ) );
	} else {
		memset( state.windowClearColor, 0, sizeof( state.windowClearColor ) );
	}
	if ( lazyEnabled ) {
		state.pendingWindowClear = true;
		state.deferredBeginPasses++;
		state.frameDeferredBegins++;
	}
}

inline bool VK_RenderPassTrim_NeedsFlushForWindowAccess( const vkRenderPassTrim_t &state ) {
	return state.pendingWindowClear;
}

inline void VK_RenderPassTrim_NoteFlushedBeforeAccess( vkRenderPassTrim_t &state ) {
	if ( !state.pendingWindowClear ) {
		return;
	}
	state.pendingWindowClear = false;
	state.flushedBeforeAccess++;
	state.frameFlushedClears++;
}

inline void VK_RenderPassTrim_NoteFoldedExplicitClear( vkRenderPassTrim_t &state ) {
	state.foldedExplicitClears++;
	state.frameFoldedClears++;
}

/*
Applies any pending deferred window clear to a default-window
vkCmdBeginRendering scope. Returns true if the deferred clear was consumed.

If explicitClearColorDepth is true, the caller is already performing a full
frame-open clear so we simply retire the pending flag without double-counting.
Otherwise, any attachment whose loadOp is LOAD (not already overridden to CLEAR
by the caller) is upgraded to CLEAR using the frame's deferred clear color /
depth 1.0f.
*/
inline bool VK_RenderPassTrim_ConsumeOnWindowBegin( vkRenderPassTrim_t &state,
		bool explicitClearColorDepth, bool hasDepthAttachment,
		vkPassLoadOp_t &ioColorLoad, vkPassLoadOp_t &ioDepthLoad,
		float ioClearRgba[ 4 ], float &ioClearDepth ) {
	if ( !state.pendingWindowClear ) {
		return false;
	}
	state.pendingWindowClear = false;
	if ( explicitClearColorDepth ) {
		return true;
	}

	bool upgraded = false;
	if ( ioColorLoad != VK_PASS_LOAD_CLEAR ) {
		ioColorLoad = VK_PASS_LOAD_CLEAR;
		if ( ioClearRgba != NULL ) {
			memcpy( ioClearRgba, state.windowClearColor, sizeof( state.windowClearColor ) );
		}
		upgraded = true;
	}
	if ( hasDepthAttachment && ioDepthLoad != VK_PASS_LOAD_CLEAR ) {
		ioDepthLoad = VK_PASS_LOAD_CLEAR;
		ioClearDepth = 1.0f;
		upgraded = true;
	}
	if ( upgraded ) {
		state.convertedLoadsToClears++;
		state.frameConvertedLoads++;
	}
	return true;
}

#endif /* !__VULKAN_RENDER_PASS_TRIM_H__ */
