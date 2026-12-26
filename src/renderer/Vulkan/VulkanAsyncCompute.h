// Copyright (C) 2026 DarkMatter Productions
//

#ifndef __VULKAN_ASYNC_COMPUTE_H__
#define __VULKAN_ASYNC_COMPUTE_H__

#include <stdint.h>
#include <string.h>

/*
===============================================================================

	Vulkan async compute queue & timeline semaphore state tracking (VK-09).

	Pure, self-contained bookkeeping for:
	- Dedicated async compute queue family selection (COMPUTE without GRAPHICS,
	  distinct from graphicsQueueFamily, automatic fallback to single graphics
	  queue when unavailable or when timelineSemaphore is missing).
	- Per-frame-slot timeline semaphore synchronization between graphicsQueue
	  and computeQueue (monotonic timeline counters, pending graphics waits,
	  and retirement tracking for slot reset / shutdown / vid_restart).
	- Bounded split graphics submission and compute batch budgets.

===============================================================================
*/

// Maximum async compute command buffer submissions per frame slot.
static const uint32_t VK_MAX_ASYNC_COMPUTE_BATCHES = 16u;
// Maximum mid-frame primary graphics command buffer splits per frame slot.
static const uint32_t VK_MAX_GFX_SPLIT_SEGMENTS = 4u;

struct vkAsyncComputeSlotState_t {
	uint32_t	computeCmdUsed;
	uint32_t	gfxSplitUsed;
	// Last per-slot asyncComputeTimelines[slot] value submitted on computeQueue
	// that references this slot's frame rings or per-slot resources (skinning / RT).
	uint64_t	submittedComputeValue;
	// Pending per-slot compute timeline value that the next graphics submission in
	// this slot must wait on (and accumulated destination stage mask).
	uint64_t	pendingGfxWaitValue;
	uint64_t	pendingGfxWaitStage;
	// Last ssaoTimeline value submitted on computeQueue for this slot (kept on its
	// own dedicated timeline semaphore so SSAO waiting on graphicsTimeline never
	// conflicts with wait-free Skinning / RT Prepare submissions).
	uint64_t	submittedSSAOValue;
	// Pending ssaoTimeline value that the next graphics submission in this slot
	// must wait on (e.g. Segment 2 SSAO resolve or mid-frame depth recapture).
	uint64_t	pendingGfxWaitSSAOValue;
	uint64_t	pendingGfxWaitSSAOStage;

	void Reset( void ) {
		memset( this, 0, sizeof( *this ) );
	}
};

struct vkAsyncComputeStats_t {
	uint64_t	computeSubmits;
	uint64_t	ssaoDispatches;
	uint64_t	ssaoDepthDirtyInvalidations;
	uint64_t	skinningDispatches;
	uint64_t	rtPrepareDispatches;
	uint64_t	splitGraphicsSubmits;
	uint64_t	timelineSignals;
	uint64_t	timelineWaits;
	uint64_t	fallbacksNoQueue;
	uint64_t	fallbacksBudget;

	void Reset( void ) {
		memset( this, 0, sizeof( *this ) );
	}
};

static inline uint64_t VK_AsyncCompute_AdvanceTimeline( uint64_t &counter ) {
	return ++counter;
}

static inline void VK_AsyncCompute_NoteComputeSubmit( vkAsyncComputeSlotState_t &slot,
		uint64_t signaledValue, uint64_t gfxConsumeStage ) {
	if ( signaledValue > slot.submittedComputeValue ) {
		slot.submittedComputeValue = signaledValue;
	}
	if ( gfxConsumeStage != 0 ) {
		if ( signaledValue > slot.pendingGfxWaitValue ) {
			slot.pendingGfxWaitValue = signaledValue;
		}
		slot.pendingGfxWaitStage |= gfxConsumeStage;
	}
}

static inline void VK_AsyncCompute_NoteSSAOSubmit( vkAsyncComputeSlotState_t &slot,
		uint64_t signaledValue, uint64_t gfxConsumeStage ) {
	if ( signaledValue > slot.submittedSSAOValue ) {
		slot.submittedSSAOValue = signaledValue;
	}
	if ( gfxConsumeStage != 0 ) {
		if ( signaledValue > slot.pendingGfxWaitSSAOValue ) {
			slot.pendingGfxWaitSSAOValue = signaledValue;
		}
		slot.pendingGfxWaitSSAOStage |= gfxConsumeStage;
	}
}

static inline bool VK_AsyncCompute_ConsumePendingGfxWait( vkAsyncComputeSlotState_t &slot,
		uint64_t &outValue, uint64_t &outStage ) {
	if ( slot.pendingGfxWaitValue == 0 || slot.pendingGfxWaitStage == 0 ) {
		outValue = 0;
		outStage = 0;
		return false;
	}
	outValue = slot.pendingGfxWaitValue;
	outStage = slot.pendingGfxWaitStage;
	slot.pendingGfxWaitValue = 0;
	slot.pendingGfxWaitStage = 0;
	return true;
}

static inline bool VK_AsyncCompute_ConsumePendingGfxSSAOWait( vkAsyncComputeSlotState_t &slot,
		uint64_t &outValue, uint64_t &outStage ) {
	if ( slot.pendingGfxWaitSSAOValue == 0 || slot.pendingGfxWaitSSAOStage == 0 ) {
		outValue = 0;
		outStage = 0;
		return false;
	}
	outValue = slot.pendingGfxWaitSSAOValue;
	outStage = slot.pendingGfxWaitSSAOStage;
	slot.pendingGfxWaitSSAOValue = 0;
	slot.pendingGfxWaitSSAOStage = 0;
	return true;
}

#if defined( VK_VERSION_1_0 ) || defined( VULKAN_CORE_H_ )

// Select a dedicated async compute queue family (COMPUTE without GRAPHICS,
// distinct from graphicsQueueFamily). Falls back cleanly to graphicsQueueFamily
// when the physical device exposes no dedicated async compute family.
static inline bool VK_AsyncCompute_SelectQueueFamily(
		const VkQueueFamilyProperties *queues, uint32_t queueCount,
		uint32_t graphicsQueueFamily,
		uint32_t &outComputeFamily, uint32_t &outTimestampValidBits ) {
	outComputeFamily = graphicsQueueFamily;
	outTimestampValidBits = ( queues != NULL && graphicsQueueFamily < queueCount )
			? queues[ graphicsQueueFamily ].timestampValidBits : 0u;
	if ( queues == NULL || queueCount == 0u ) {
		return false;
	}
	for ( uint32_t i = 0u; i < queueCount; ++i ) {
		if ( i == graphicsQueueFamily || queues[ i ].queueCount == 0u ) {
			continue;
		}
		const VkQueueFlags flags = queues[ i ].queueFlags;
		if ( ( flags & VK_QUEUE_COMPUTE_BIT ) != 0u && ( flags & VK_QUEUE_GRAPHICS_BIT ) == 0u ) {
			outComputeFamily = i;
			outTimestampValidBits = queues[ i ].timestampValidBits;
			return true;
		}
	}
	return false;
}

#endif // VK_VERSION_1_0 || VULKAN_CORE_H_

#endif /* !__VULKAN_ASYNC_COMPUTE_H__ */
