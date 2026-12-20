// Copyright (C) 2026 DarkMatter Productions

#include "src/renderer/Vulkan/VulkanRecreateAccounting.h"
#include "src/renderer/Vulkan/VulkanPassTrace.h"
#include "src/renderer/Vulkan/VulkanDiagnosticTelemetry.h"

#include <cstdio>
#include <cstring>

static int failures = 0;

static void Expect( bool condition, const char *name ) {
	if ( !condition ) {
		std::fprintf( stderr, "FAIL: %s\n", name );
		++failures;
	}
}

int main() {
	// 1. Recreate accounting: reset, per-reason recording, window drain, lifetime retention.
	vkRecreateAccounting_t acc;
	VK_RecreateAccounting_Reset( acc );
	Expect( VK_RecreateAccounting_LifetimeTotal( acc ) == 0, "fresh accounting has zero total" );
	Expect( !acc.hasLast, "fresh accounting has no last reason" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_POLL ), "poll" ) == 0, "poll reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_ACQUIRE ), "acquire" ) == 0, "acquire reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_PRESENT_SUBOPTIMAL ), "present-suboptimal" ) == 0, "suboptimal reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_PRESENT_OUT_OF_DATE ), "present-out-of-date" ) == 0, "out-of-date reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_SWAP_INTERVAL ), "swap-interval" ) == 0, "swap-interval reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_HDR_OUTPUT ), "hdr-output" ) == 0, "hdr-output reason name" );
	Expect( std::strcmp( VK_RecreateAccounting_ReasonName( VK_RECREATE_LOW_LATENCY ), "low-latency" ) == 0, "low-latency reason name" );

	VK_RecreateAccounting_Record( acc, VK_RECREATE_POLL, 1920, 1080 );
	VK_RecreateAccounting_Record( acc, VK_RECREATE_ACQUIRE, 1920, 1080 );
	VK_RecreateAccounting_Record( acc, VK_RECREATE_ACQUIRE, 1280, 720 );
	VK_RecreateAccounting_Record( acc, VK_RECREATE_SWAP_INTERVAL, 1280, 720 );
	// The count is the out-of-range reason a caller can pass: the enum has no
	// fixed underlying type, so casting a larger integer to it is undefined.
	VK_RecreateAccounting_Record( acc, VK_RECREATE_REASON_COUNT, 1280, 720 );
	VK_RecreateAccounting_RecordSurfaceRecovery( acc );

	Expect( VK_RecreateAccounting_LifetimeTotal( acc ) == 5, "lifetime total accumulates all reasons" );
	Expect( acc.lifetimeCounts[ VK_RECREATE_ACQUIRE ] == 2, "acquire count is 2" );
	Expect( acc.lifetimeCounts[ VK_RECREATE_OTHER ] == 1, "invalid reason falls back to other" );
	Expect( acc.surfaceRecoveries == 1, "surface recovery counted" );
	Expect( acc.hasLast && acc.lastReason == VK_RECREATE_OTHER && acc.lastWidth == 1280 && acc.lastHeight == 720, "last extent and reason tracked" );

	uint64_t windowCounts[ VK_RECREATE_REASON_COUNT ];
	const uint64_t windowTotal = VK_RecreateAccounting_TakeWindow( acc, windowCounts );
	Expect( windowTotal == 5, "first window drain returns 5" );
	Expect( windowCounts[ VK_RECREATE_POLL ] == 1 && windowCounts[ VK_RECREATE_SWAP_INTERVAL ] == 1, "window counts match recorded reasons" );
	Expect( VK_RecreateAccounting_TakeWindow( acc, windowCounts ) == 0, "second window drain is zeroed" );
	Expect( VK_RecreateAccounting_LifetimeTotal( acc ) == 5, "window drain preserves lifetime totals" );

	// 2. Pass trace: unarmed ignores, arm captures passes/draws/empty count, drops past capacity.
	vkPassTrace_t trace;
	VK_PassTrace_Reset( trace );
	VK_PassTrace_RecordPass( trace, "ignored", 640, 480, 1, VK_PASS_LOAD_CLEAR, VK_PASS_STORE_STORE, VK_PASS_LOAD_CLEAR, VK_PASS_STORE_DONT_CARE, true );
	Expect( trace.count == 0 && trace.frameCounts.passes == 0, "unarmed pass trace records nothing" );

	VK_PassTrace_Arm( trace );
	Expect( trace.armed && trace.count == 0, "arm activates empty trace" );
	VK_PassTrace_RecordPass( trace, "main", 2560, 1440, 1, VK_PASS_LOAD_CLEAR, VK_PASS_STORE_STORE, VK_PASS_LOAD_CLEAR, VK_PASS_STORE_STORE, true );
	VK_PassTrace_NoteDraw( trace );
	VK_PassTrace_NoteDraw( trace );
	VK_PassTrace_RecordPass( trace, "depth-resolve", 2560, 1440, 0, VK_PASS_LOAD_NONE, VK_PASS_STORE_NONE, VK_PASS_LOAD_LOAD, VK_PASS_STORE_STORE, false );
	VK_PassTrace_RecordPass( trace, "main-resume", 2560, 1440, 2, VK_PASS_LOAD_LOAD, VK_PASS_STORE_STORE, VK_PASS_LOAD_LOAD, VK_PASS_STORE_DONT_CARE, true );
	VK_PassTrace_NoteDraw( trace );

	Expect( trace.count == 3 && trace.dropped == 0, "recorded 3 passes without drops" );
	Expect( trace.frameCounts.passes == 3, "frame pass counter is 3" );
	Expect( trace.frameCounts.colorLoads == 2, "2 color attachments loaded on resume" );
	Expect( trace.frameCounts.depthLoads == 2, "2 depth loads across resolve and resume" );
	Expect( trace.frameCounts.depthStores == 2, "2 depth stores across main and resolve" );
	Expect( trace.entries[ 0 ].draws == 2 && trace.entries[ 1 ].draws == 0 && trace.entries[ 2 ].draws == 1, "per-pass draw counts tracked" );
	Expect( VK_PassTrace_CountEmptyPasses( trace ) == 1, "empty pass detector identifies zero-draw pass" );
	Expect( std::strcmp( VK_PassTrace_LoadOpName( VK_PASS_LOAD_DONT_CARE ), "DONT_CARE" ) == 0, "load op name" );
	Expect( std::strcmp( VK_PassTrace_StoreOpName( VK_PASS_STORE_STORE ), "STORE" ) == 0, "store op name" );

	// Overflow test: beyond VK_PASS_TRACE_MAX_ENTRIES drops entries but still counts frame ops.
	for ( int i = 0; i < VK_PASS_TRACE_MAX_ENTRIES + 5; ++i ) {
		VK_PassTrace_RecordPass( trace, "extra", 64, 64, 1, VK_PASS_LOAD_LOAD, VK_PASS_STORE_STORE, VK_PASS_LOAD_NONE, VK_PASS_STORE_NONE, false );
	}
	Expect( trace.count == VK_PASS_TRACE_MAX_ENTRIES, "entry buffer caps at VK_PASS_TRACE_MAX_ENTRIES" );
	Expect( trace.dropped == 8, "dropped count matches overflow passes" );
	Expect( trace.frameCounts.passes == static_cast<uint64_t>( 3 + VK_PASS_TRACE_MAX_ENTRIES + 5 ), "frame total still counts overflow passes" );

	// 3. Diagnostic checkpoints ring: push, label copy/sanitization, wrap, pointer validation, stage decoding.
	vkCheckpointRing_t ring;
	VK_CheckpointRing_Reset( ring );
	Expect( ring.totalRecorded == 0 && ring.nextSequence == 1, "fresh checkpoint ring starts at sequence 1" );
	Expect( VK_CheckpointRing_ResolveMarker( ring, nullptr ) == nullptr, "null marker rejected" );
	Expect( VK_CheckpointRing_ResolveMarker( ring, &ring.entries[ 0 ] ) == nullptr, "unused slot rejected" );

	const vkCheckpointRecord_t *m1 = VK_CheckpointRing_Push( ring, 42, "worldLights", false, 6, VK_CHECKPOINT_QUEUE_GRAPHICS );
	const vkCheckpointRecord_t *m2 = VK_CheckpointRing_Push( ring, 42, "upload\nbatch", true, -1, VK_CHECKPOINT_QUEUE_TRANSFER );
	const vkCheckpointRecord_t *m3 = VK_CheckpointRing_Push( ring, 43, nullptr, false, -1, VK_CHECKPOINT_QUEUE_GRAPHICS );
	Expect( m1 != nullptr && m1->sequence == 1 && m1->frameNumber == 42 && m1->phase == 6 && m1->isEnd == 0
			&& std::strcmp( m1->label, "worldLights" ) == 0, "first checkpoint recorded" );
	Expect( m2 != nullptr && m2->sequence == 2 && m2->isEnd == 1 && m2->queueKind == VK_CHECKPOINT_QUEUE_TRANSFER
			&& std::strcmp( m2->label, "upload_batch" ) == 0, "control chars sanitized in checkpoint label" );
	Expect( m3 != nullptr && std::strcmp( m3->label, "(unnamed)" ) == 0, "null label gets fallback" );
	Expect( VK_CheckpointRing_ResolveMarker( ring, m1 ) == m1, "valid marker resolves" );
	Expect( VK_CheckpointRing_ResolveMarker( ring, reinterpret_cast<const char *>( m1 ) + 1 ) == nullptr, "misaligned marker rejected" );
	int foreignStackObj = 123;
	Expect( VK_CheckpointRing_ResolveMarker( ring, &foreignStackObj ) == nullptr, "foreign pointer rejected" );

	// Wrap past ring capacity and verify chronological copy of recent entries.
	for ( int i = 0; i < VK_CHECKPOINT_RING_SIZE + 10; ++i ) {
		char lbl[ 32 ];
		std::snprintf( lbl, sizeof( lbl ), "step_%d", i );
		VK_CheckpointRing_Push( ring, 100 + i, lbl, ( i & 1 ) != 0, -1, VK_CHECKPOINT_QUEUE_GRAPHICS );
	}
	Expect( ring.totalRecorded == static_cast<uint64_t>( 3 + VK_CHECKPOINT_RING_SIZE + 10 ), "total recorded tracks all pushes across wrap" );
	vkCheckpointRecord_t recent[ 4 ];
	const int gotRecent = VK_CheckpointRing_CopyRecent( ring, recent, 4 );
	Expect( gotRecent == 4, "recent copy returns requested count after wrap" );
	Expect( recent[ 0 ].sequence + 1 == recent[ 1 ].sequence
			&& recent[ 1 ].sequence + 1 == recent[ 2 ].sequence
			&& recent[ 2 ].sequence + 1 == recent[ 3 ].sequence, "recent copy is strictly chronological" );
	Expect( std::strcmp( recent[ 3 ].label, "step_521" ) == 0, "newest entry matches last push" );

	char stageBuf[ 128 ];
	VK_Checkpoint_StageFlags2ToString( 0, stageBuf, sizeof( stageBuf ) );
	Expect( std::strcmp( stageBuf, "NONE" ) == 0, "zero stage mask decodes to NONE" );
	VK_Checkpoint_StageFlags2ToString( 0x00000080ull | 0x100000000ull, stageBuf, sizeof( stageBuf ) );
	Expect( std::strcmp( stageBuf, "FRAGMENT_SHADER|COPY" ) == 0, "sync2 stage bits decode cleanly" );

	// 4. Pipeline executable properties formatting & filename sanitization.
	char shaderBuf[ 64 ];
	VK_PipelineExec_ShaderStageFlagsToString( 0x00000001u | 0x00000010u, shaderBuf, sizeof( shaderBuf ) );
	Expect( std::strcmp( shaderBuf, "VERT|FRAG" ) == 0, "graphics stage flags decode" );
	VK_PipelineExec_ShaderStageFlagsToString( 0x00000020u, shaderBuf, sizeof( shaderBuf ) );
	Expect( std::strcmp( shaderBuf, "COMP" ) == 0, "compute stage flag decodes" );

	char valBuf[ 64 ];
	VK_PipelineExec_FormatStatValue( VK_PIPE_STAT_BOOL32, 1, 0, 0, 0.0, valBuf, sizeof( valBuf ) );
	Expect( std::strcmp( valBuf, "true" ) == 0, "bool32 stat formats true" );
	VK_PipelineExec_FormatStatValue( VK_PIPE_STAT_INT64, 0, -42, 0, 0.0, valBuf, sizeof( valBuf ) );
	Expect( std::strcmp( valBuf, "-42" ) == 0, "int64 stat formats signed" );
	VK_PipelineExec_FormatStatValue( VK_PIPE_STAT_UINT64, 0, 0, 96ull, 0.0, valBuf, sizeof( valBuf ) );
	Expect( std::strcmp( valBuf, "96" ) == 0, "uint64 stat formats unsigned" );
	VK_PipelineExec_FormatStatValue( VK_PIPE_STAT_FLOAT64, 0, 0, 0, 62.5, valBuf, sizeof( valBuf ) );
	Expect( std::strcmp( valBuf, "62.50" ) == 0, "float64 stat formats fixed precision" );

	char tokenBuf[ 48 ];
	VK_PipelineExec_SanitizeFileToken( "../gfx/interaction[b=0x0,msaa4]", tokenBuf, sizeof( tokenBuf ) );
	Expect( std::strcmp( tokenBuf, "gfx_interaction_b_0x0_msaa4" ) == 0, "pipeline filter token sanitized safely" );
	VK_PipelineExec_SanitizeFileToken( "///..", tokenBuf, sizeof( tokenBuf ) );
	Expect( std::strcmp( tokenBuf, "all" ) == 0, "punctuation-only token falls back to all" );

	if ( failures != 0 ) {
		std::fprintf( stderr, "VulkanDiagnosticsCoreTest: %d failure(s)\n", failures );
		return 1;
	}
	std::printf( "VulkanDiagnosticsCoreTest: all checks passed\n" );
	return 0;
}
