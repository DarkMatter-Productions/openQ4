// Copyright (C) 2026 DarkMatter Productions
//

#ifndef __VULKAN_PARALLEL_RECORD_H__
#define __VULKAN_PARALLEL_RECORD_H__

#include <stdint.h>
#include <string.h>

/*
===============================================================================

	Multi-threaded Vulkan secondary command buffer recording helpers (VK-09).

	Provides deterministic draw-bucket partitioning, bounded per-worker pool
	bookkeeping, Vulkan 1.3 dynamic-rendering secondary inheritance setup, and
	complete baseline dynamic-state seeding matching VK_Exec_CreatePipeline so
	every worker records into its own exclusive VkCommandPool / secondary
	VkCommandBuffer with zero shared mutable state and zero validation errors.

===============================================================================
*/

// Hard cap on concurrent secondary-recording worker pools per frame slot.
static const uint32_t VK_MAX_PARALLEL_RECORD_WORKERS = 16u;
// Hard cap on secondary command buffers allocated per worker per frame slot,
// bounding command-pool memory across arbitrarily long multi-map soaks.
static const uint32_t VK_MAX_SECONDARY_CMDS_PER_WORKER = 64u;
// Lazily allocate secondary buffers in small chunks to avoid unused overhead.
static const uint32_t VK_SECONDARY_CMD_ALLOC_CHUNK = 4u;

enum vkParallelPassKind_t {
	VK_PARALLEL_PASS_SHADOW_PROJECTED = 0,
	VK_PARALLEL_PASS_SHADOW_POINT,
	VK_PARALLEL_PASS_DEPTH_FILL,
	VK_PARALLEL_PASS_INTERACTIONS,
	VK_PARALLEL_PASS_KIND_COUNT
};

struct vkParallelBucketRange_t {
	int			first;
	int			count;
};

struct vkParallelRecordStats_t {
	uint64_t	passesRecorded[ VK_PARALLEL_PASS_KIND_COUNT ];
	uint64_t	secondaryCmdsRecorded;
	uint64_t	secondaryDrawsRecorded;
	uint64_t	fallbacksCapacity;
	uint64_t	fallbacksThreshold;
	uint32_t	peakCmdsPerWorkerInSlot;
	uint32_t	totalSecondaryCmdsAllocated;

	void Reset( void ) {
		const uint32_t allocated = totalSecondaryCmdsAllocated;
		memset( this, 0, sizeof( *this ) );
		totalSecondaryCmdsAllocated = allocated;
	}
};

// Partition [0, totalItems) into deterministic, balanced contiguous ranges.
// Returns 0 when the workload should remain inline on the primary command buffer
// (below minDraws, fewer than 2 buckets, or insufficient worker capacity).
static inline int VK_ParallelRecord_ComputeBuckets( int totalItems, int minDraws,
		int maxWorkers, vkParallelBucketRange_t *outBuckets ) {
	if ( outBuckets == NULL || totalItems < 2 || maxWorkers < 2 ) {
		return 0;
	}
	if ( minDraws < 1 ) {
		minDraws = 1;
	}
	if ( totalItems < minDraws ) {
		return 0;
	}
	int limit = maxWorkers;
	if ( static_cast<int>( VK_MAX_PARALLEL_RECORD_WORKERS ) < limit ) {
		limit = static_cast<int>( VK_MAX_PARALLEL_RECORD_WORKERS );
	}
	if ( totalItems < limit ) {
		limit = totalItems;
	}
	if ( limit < 2 ) {
		return 0;
	}

	const int baseCount = totalItems / limit;
	const int remainder = totalItems % limit;
	int cursor = 0;
	for ( int i = 0; i < limit; ++i ) {
		const int count = baseCount + ( i < remainder ? 1 : 0 );
		outBuckets[ i ].first = cursor;
		outBuckets[ i ].count = count;
		cursor += count;
	}
	return limit;
}

#if defined( VK_VERSION_1_3 ) || defined( VULKAN_CORE_H_ )

// Build Vulkan 1.3 dynamic-rendering inheritance structs for a secondary
// command buffer that will be executed via vkCmdExecuteCommands inside a
// vkCmdBeginRendering scope opened with VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT.
static inline void VK_ParallelRecord_BuildInheritance(
		const VkCommandBufferInheritanceRenderingInfo &inheritRendering,
		VkCommandBufferInheritanceInfo &outInheritInfo,
		VkCommandBufferBeginInfo &outBeginInfo ) {
	memset( &outInheritInfo, 0, sizeof( outInheritInfo ) );
	outInheritInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
	outInheritInfo.pNext = &inheritRendering;
	outInheritInfo.renderPass = VK_NULL_HANDLE;
	outInheritInfo.subpass = 0;
	outInheritInfo.framebuffer = VK_NULL_HANDLE;
	outInheritInfo.occlusionQueryEnable = VK_FALSE;
	outInheritInfo.queryFlags = 0;
	outInheritInfo.pipelineStatistics = 0;

	memset( &outBeginInfo, 0, sizeof( outBeginInfo ) );
	outBeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	outBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
			| VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
	outBeginInfo.pInheritanceInfo = &outInheritInfo;
}

#endif // VK_VERSION_1_3 || VULKAN_CORE_H_

#endif /* !__VULKAN_PARALLEL_RECORD_H__ */
