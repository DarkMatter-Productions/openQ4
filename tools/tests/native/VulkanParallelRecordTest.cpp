// Copyright (C) 2026 DarkMatter Productions
// Native unit & thread-safety test for VK-09 parallel secondary command buffer
// bucketing, dynamic-rendering inheritance setup, and async compute timeline
// queue-family selection & slot synchronization helpers.

#include <vulkan/vulkan.h>
#include "../../../src/renderer/Vulkan/VulkanParallelRecord.h"
#include "../../../src/renderer/Vulkan/VulkanAsyncCompute.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

int g_passed = 0;
const char *g_case = "init";

void Require( bool cond, const char *msg ) {
	if ( !cond ) {
		std::fprintf( stderr, "VulkanParallelRecordTest [%s]: %s\n", g_case, msg );
		std::exit( 1 );
	}
}

void TestBucketingEdgeCases( void ) {
	vkParallelBucketRange_t buckets[ VK_MAX_PARALLEL_RECORD_WORKERS ];

	g_case = "bucket_zero_draws";
	Require( VK_ParallelRecord_ComputeBuckets( 0, 1, 4, buckets ) == 0, "zero draws should produce 0 buckets" );
	Require( VK_ParallelRecord_ComputeBuckets( -5, 1, 4, buckets ) == 0, "negative draws should produce 0 buckets" );
	Require( VK_ParallelRecord_ComputeBuckets( 100, 1, 0, buckets ) == 0, "zero workers should produce 0 buckets" );
	Require( VK_ParallelRecord_ComputeBuckets( 100, 1, 1, buckets ) == 0, "single worker should produce 0 buckets" );
	Require( VK_ParallelRecord_ComputeBuckets( 100, 1, 4, NULL ) == 0, "null output should produce 0 buckets" );
	++g_passed;

	g_case = "bucket_below_threshold";
	Require( VK_ParallelRecord_ComputeBuckets( 23, 24, 4, buckets ) == 0, "below minDraws should decline parallel" );
	Require( VK_ParallelRecord_ComputeBuckets( 24, 24, 4, buckets ) == 4, "exact minDraws should activate parallel" );
	++g_passed;

	g_case = "bucket_partition_coverage_and_determinism";
	const int counts[] = { 2, 3, 5, 6, 7, 15, 24, 25, 31, 64, 100, 1023, 4097 };
	const int workers[] = { 2, 3, 4, 6, 8, 16, 32 };
	for ( int total : counts ) {
		for ( int maxW : workers ) {
			const int bCount = VK_ParallelRecord_ComputeBuckets( total, 2, maxW, buckets );
			const int expectedB = ( maxW > static_cast<int>( VK_MAX_PARALLEL_RECORD_WORKERS ) )
					? static_cast<int>( VK_MAX_PARALLEL_RECORD_WORKERS ) : maxW;
			const int clampedB = ( total < expectedB ) ? total : expectedB;
			Require( bCount == clampedB, "unexpected bucket count" );
			int cursor = 0;
			int minC = total + 1;
			int maxC = 0;
			for ( int b = 0; b < bCount; ++b ) {
				Require( buckets[ b ].first == cursor, "non-contiguous bucket start" );
				Require( buckets[ b ].count > 0, "empty bucket emitted" );
				cursor += buckets[ b ].count;
				if ( buckets[ b ].count < minC ) minC = buckets[ b ].count;
				if ( buckets[ b ].count > maxC ) maxC = buckets[ b ].count;
			}
			Require( cursor == total, "buckets did not cover full draw range" );
			Require( maxC - minC <= 1, "buckets imbalanced by more than 1 draw" );
		}
	}
	++g_passed;
}

void TestSecondaryInheritanceBuilder( void ) {
	g_case = "inheritance_depth_only_shadow";
	VkCommandBufferInheritanceRenderingInfo renderInfo = {};
	renderInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO;
	renderInfo.colorAttachmentCount = 0;
	renderInfo.pColorAttachmentFormats = NULL;
	renderInfo.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
	renderInfo.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
	renderInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	VkCommandBufferInheritanceInfo inheritInfo = {};
	VkCommandBufferBeginInfo beginInfo = {};
	VK_ParallelRecord_BuildInheritance( renderInfo, inheritInfo, beginInfo );
	Require( inheritInfo.sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, "wrong inheritInfo sType" );
	Require( inheritInfo.pNext == &renderInfo, "inheritInfo did not chain renderingInfo" );
	Require( inheritInfo.renderPass == VK_NULL_HANDLE && inheritInfo.framebuffer == VK_NULL_HANDLE, "dynamic rendering must leave legacy renderPass/framebuffer null" );
	Require( beginInfo.sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, "wrong beginInfo sType" );
	Require( beginInfo.flags == ( VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT ), "missing required secondary usage flags" );
	Require( beginInfo.pInheritanceInfo == &inheritInfo, "beginInfo did not attach inheritInfo" );
	++g_passed;

	g_case = "inheritance_main_hdr_mrt";
	VkFormat colors[ 2 ] = { VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT };
	VkCommandBufferInheritanceRenderingInfo hdrRender = {};
	hdrRender.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO;
	hdrRender.colorAttachmentCount = 2;
	hdrRender.pColorAttachmentFormats = colors;
	hdrRender.depthAttachmentFormat = VK_FORMAT_D24_UNORM_S8_UINT;
	hdrRender.stencilAttachmentFormat = VK_FORMAT_D24_UNORM_S8_UINT;
	hdrRender.rasterizationSamples = VK_SAMPLE_COUNT_4_BIT;
	VK_ParallelRecord_BuildInheritance( hdrRender, inheritInfo, beginInfo );
	Require( inheritInfo.pNext == &hdrRender, "MRT render info not chained" );
	Require( hdrRender.rasterizationSamples == VK_SAMPLE_COUNT_4_BIT, "sample count lost" );
	++g_passed;
}

void TestAsyncComputeTimelineAndQueueSelection( void ) {
	g_case = "timeline_monotonic_and_deferred_wait";
	uint64_t counter = 0;
	vkAsyncComputeSlotState_t slot;
	slot.Reset();

	// 1. GPU skinning submits with immediate graphics consume stage.
	const uint64_t skinVal = VK_AsyncCompute_AdvanceTimeline( counter );
	Require( skinVal == 1, "first timeline value must be 1" );
	VK_AsyncCompute_NoteComputeSubmit( slot, skinVal, VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT );
	Require( slot.submittedComputeValue == 1, "submittedComputeValue mismatch" );

	uint64_t waitVal = 0, waitStage = 0;
	Require( VK_AsyncCompute_ConsumePendingGfxWait( slot, waitVal, waitStage ), "expected pending graphics wait" );
	Require( waitVal == 1 && waitStage == VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, "consumed skin wait mismatch" );
	Require( !VK_AsyncCompute_ConsumePendingGfxWait( slot, waitVal, waitStage ), "second consume should be empty" );

	// 2. Async SSAO submits onto its own dedicated ssaoTimeline with gfxConsumeStage=0
	//    so Segment 1 overlaps without waiting AND Skinning/RT Prepare stay decoupled.
	uint64_t ssaoCounter = 0;
	const uint64_t ssaoVal = VK_AsyncCompute_AdvanceTimeline( ssaoCounter );
	Require( ssaoVal == 1, "first SSAO timeline value must be 1" );
	VK_AsyncCompute_NoteSSAOSubmit( slot, ssaoVal, 0 );
	Require( slot.submittedSSAOValue == 1, "deferred SSAO must track slot retirement value on ssaoTimeline" );
	Require( slot.submittedComputeValue == 1, "SSAO submit must not mutate per-slot compute timeline value" );
	Require( !VK_AsyncCompute_ConsumePendingGfxWait( slot, waitVal, waitStage ), "deferred SSAO must not stall Segment 1 compute wait" );
	Require( !VK_AsyncCompute_ConsumePendingGfxSSAOWait( slot, waitVal, waitStage ), "deferred SSAO must not stall Segment 1 SSAO wait" );

	// 3. Consumer Segment 2 queues the deferred SSAO wait on ssaoTimeline independently
	//    of RT Prepare's wait on per-slot asyncComputeTimelines[slot].
	VK_AsyncCompute_NoteSSAOSubmit( slot, ssaoVal, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT );
	const uint64_t rtVal = VK_AsyncCompute_AdvanceTimeline( counter );
	VK_AsyncCompute_NoteComputeSubmit( slot, rtVal, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT );
	Require( VK_AsyncCompute_ConsumePendingGfxWait( slot, waitVal, waitStage ), "RT compute wait missing" );
	Require( waitVal == 2 && waitStage == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
			"RT wait value or stage mask incorrect" );
	Require( VK_AsyncCompute_ConsumePendingGfxSSAOWait( slot, waitVal, waitStage ), "SSAO wait missing" );
	Require( waitVal == 1 && waitStage == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
			"SSAO wait value or stage mask incorrect" );
	Require( !VK_AsyncCompute_ConsumePendingGfxSSAOWait( slot, waitVal, waitStage ), "second SSAO consume should be empty" );
	++g_passed;

	g_case = "queue_family_selection";
	VkQueueFamilyProperties rtx4060[ 3 ] = {};
	rtx4060[ 0 ].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
	rtx4060[ 0 ].queueCount = 16;
	rtx4060[ 0 ].timestampValidBits = 64;
	rtx4060[ 1 ].queueFlags = VK_QUEUE_TRANSFER_BIT;
	rtx4060[ 1 ].queueCount = 2;
	rtx4060[ 1 ].timestampValidBits = 64;
	rtx4060[ 2 ].queueFlags = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
	rtx4060[ 2 ].queueCount = 8;
	rtx4060[ 2 ].timestampValidBits = 64;

	uint32_t compFam = 99, tsBits = 0;
	Require( VK_AsyncCompute_SelectQueueFamily( rtx4060, 3, 0, compFam, tsBits ), "RTX 4060 dedicated compute family not found" );
	Require( compFam == 2 && tsBits == 64, "wrong dedicated compute family selected" );

	VkQueueFamilyProperties irisXe[ 1 ] = {};
	irisXe[ 0 ].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
	irisXe[ 0 ].queueCount = 1;
	irisXe[ 0 ].timestampValidBits = 36;
	Require( !VK_AsyncCompute_SelectQueueFamily( irisXe, 1, 0, compFam, tsBits ), "single-family GPU falsely marked dedicated" );
	Require( compFam == 0 && tsBits == 36, "single-family fallback family/timestamps mismatch" );

	Require( !VK_AsyncCompute_SelectQueueFamily( NULL, 0, 0, compFam, tsBits ), "null queue array should return false" );
	++g_passed;
}

void TestConcurrentWorkerBucketIsolation( void ) {
	g_case = "concurrent_bucket_isolation";
	constexpr int kTotalDraws = 4096;
	constexpr int kWorkers = 8;
	vkParallelBucketRange_t buckets[ VK_MAX_PARALLEL_RECORD_WORKERS ];
	const int bucketCount = VK_ParallelRecord_ComputeBuckets( kTotalDraws, 24, kWorkers, buckets );
	Require( bucketCount == kWorkers, "expected 8 buckets" );

	std::vector<int> output( kTotalDraws, -1 );
	std::vector<int> perWorkerCount( kWorkers, 0 );
	std::vector<std::thread> threads;
	threads.reserve( kWorkers );
	for ( int b = 0; b < bucketCount; ++b ) {
		threads.emplace_back( [&, b]() {
			const int first = buckets[ b ].first;
			const int end = first + buckets[ b ].count;
			for ( int i = first; i < end; ++i ) {
				// Each worker writes exclusively to its disjoint slice — TSAN verifies zero races.
				output[ i ] = i * 3 + b;
				perWorkerCount[ b ]++;
			}
		} );
	}
	for ( auto &t : threads ) {
		t.join();
	}
	int merged = 0;
	for ( int b = 0; b < bucketCount; ++b ) {
		merged += perWorkerCount[ b ];
		const int first = buckets[ b ].first;
		const int end = first + buckets[ b ].count;
		for ( int i = first; i < end; ++i ) {
			Require( output[ i ] == i * 3 + b, "bucket output corrupted or out of deterministic order" );
		}
	}
	Require( merged == kTotalDraws, "merged draw count mismatch" );
	++g_passed;
}

} // namespace

int main( void ) {
	TestBucketingEdgeCases();
	TestSecondaryInheritanceBuilder();
	TestAsyncComputeTimelineAndQueueSelection();
	TestConcurrentWorkerBucketIsolation();
	std::printf( "Vulkan parallel record & async compute: %d test groups passed\n", g_passed );
	return 0;
}
