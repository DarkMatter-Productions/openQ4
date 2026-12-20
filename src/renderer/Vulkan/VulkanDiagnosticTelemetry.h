// Copyright (C) 2026 DarkMatter Productions
//
// Pure, self-contained Vulkan diagnostic telemetry primitives:
// - Fixed-capacity POD ring buffer and safe marker resolution for
//   VK_NV_device_diagnostic_checkpoints (zero heap allocation, safe against
//   stale/foreign pointers returned by a faulted GPU queue).
// - Stage-mask decoders, statistic value formatting, and filename sanitization
//   for VK_KHR_pipeline_executable_properties.
// Kept free of <vulkan/vulkan.h> and engine headers so native unit tests can
// exercise the exact production logic without a Vulkan loader or GPU.

#ifndef __VULKAN_DIAGNOSTIC_TELEMETRY_H__
#define __VULKAN_DIAGNOSTIC_TELEMETRY_H__

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

static const int VK_CHECKPOINT_RING_SIZE = 512;
static const int VK_CHECKPOINT_LABEL_BYTES = 64;

enum vkCheckpointQueueKind_t : uint8_t {
	VK_CHECKPOINT_QUEUE_GRAPHICS = 0,
	VK_CHECKPOINT_QUEUE_TRANSFER = 1
};

struct vkCheckpointRecord_t {
	uint64_t	sequence;							// 1-based monotonic id; 0 = unused slot
	int32_t		frameNumber;
	int16_t		phase;								// vkGpuPhase_t index, or -1 for non-phase breadcrumbs
	uint8_t		isEnd;								// 0 = begin/marker, 1 = end
	uint8_t		queueKind;							// vkCheckpointQueueKind_t
	char		label[ VK_CHECKPOINT_LABEL_BYTES ];
};

struct vkCheckpointRing_t {
	uint64_t				nextSequence;
	uint64_t				totalRecorded;
	vkCheckpointRecord_t	entries[ VK_CHECKPOINT_RING_SIZE ];
};

static inline void VK_CheckpointRing_Reset( vkCheckpointRing_t &ring ) {
	std::memset( &ring, 0, sizeof( ring ) );
	ring.nextSequence = 1;
}

static inline const vkCheckpointRecord_t *VK_CheckpointRing_Push(
		vkCheckpointRing_t &ring, int32_t frameNumber, const char *label,
		bool isEnd, int16_t phase, uint8_t queueKind ) {
	if ( ring.nextSequence == 0 ) {
		ring.nextSequence = 1;
	}
	const uint64_t seq = ring.nextSequence++;
	const size_t slot = static_cast<size_t>( ( seq - 1u ) % static_cast<uint64_t>( VK_CHECKPOINT_RING_SIZE ) );
	vkCheckpointRecord_t &entry = ring.entries[ slot ];
	entry.sequence = seq;
	entry.frameNumber = frameNumber;
	entry.phase = phase;
	entry.isEnd = isEnd ? 1u : 0u;
	entry.queueKind = queueKind;

	const char *src = ( label != nullptr && label[ 0 ] != '\0' ) ? label : "(unnamed)";
	size_t i = 0;
	for ( ; i + 1u < static_cast<size_t>( VK_CHECKPOINT_LABEL_BYTES ) && src[ i ] != '\0'; ++i ) {
		const unsigned char ch = static_cast<unsigned char>( src[ i ] );
		entry.label[ i ] = ( ch >= 0x20u && ch < 0x7fu ) ? static_cast<char>( ch ) : '_';
	}
	entry.label[ i ] = '\0';
	++ring.totalRecorded;
	return &entry;
}

static inline const vkCheckpointRecord_t *VK_CheckpointRing_ResolveMarker(
		const vkCheckpointRing_t &ring, const void *marker ) {
	if ( marker == nullptr ) {
		return nullptr;
	}
	const uintptr_t addr = reinterpret_cast<uintptr_t>( marker );
	const uintptr_t base = reinterpret_cast<uintptr_t>( &ring.entries[ 0 ] );
	const uintptr_t end = base + sizeof( ring.entries );
	if ( addr < base || addr >= end ) {
		return nullptr;
	}
	const uintptr_t offset = addr - base;
	if ( ( offset % sizeof( vkCheckpointRecord_t ) ) != 0 ) {
		return nullptr;
	}
	const size_t slot = static_cast<size_t>( offset / sizeof( vkCheckpointRecord_t ) );
	const vkCheckpointRecord_t &entry = ring.entries[ slot ];
	if ( entry.sequence == 0 ) {
		return nullptr;
	}
	return &entry;
}

// Copies up to maxCount most-recent entries into out in chronological order (oldest -> newest).
static inline int VK_CheckpointRing_CopyRecent(
		const vkCheckpointRing_t &ring, vkCheckpointRecord_t *out, int maxCount ) {
	if ( out == nullptr || maxCount <= 0 || ring.totalRecorded == 0 || ring.nextSequence <= 1 ) {
		return 0;
	}
	uint64_t avail = ring.totalRecorded;
	if ( avail > static_cast<uint64_t>( VK_CHECKPOINT_RING_SIZE ) ) {
		avail = static_cast<uint64_t>( VK_CHECKPOINT_RING_SIZE );
	}
	int count = static_cast<int>( avail );
	if ( count > maxCount ) {
		count = maxCount;
	}
	const uint64_t newestSeq = ring.nextSequence - 1u;
	const uint64_t startSeq = newestSeq - static_cast<uint64_t>( count - 1 );
	int written = 0;
	for ( int i = 0; i < count; ++i ) {
		const uint64_t seq = startSeq + static_cast<uint64_t>( i );
		const size_t slot = static_cast<size_t>( ( seq - 1u ) % static_cast<uint64_t>( VK_CHECKPOINT_RING_SIZE ) );
		if ( ring.entries[ slot ].sequence == seq ) {
			out[ written++ ] = ring.entries[ slot ];
		}
	}
	return written;
}

static inline void VK_Diag_AppendToken( char *out, size_t outSize, size_t &pos, const char *token ) {
	if ( out == nullptr || outSize == 0 || token == nullptr || token[ 0 ] == '\0' ) {
		return;
	}
	if ( pos > 0 && pos + 1u < outSize ) {
		out[ pos++ ] = '|';
	}
	for ( size_t i = 0; token[ i ] != '\0' && pos + 1u < outSize; ++i ) {
		out[ pos++ ] = token[ i ];
	}
	out[ pos ] = '\0';
}

// Decodes Vulkan 1.3 VkPipelineStageFlags2 (and legacy 32-bit VkPipelineStageFlags,
// which share identical bit positions 0..16) into a human-readable bit list.
static inline void VK_Checkpoint_StageFlags2ToString( uint64_t stageMask, char *out, size_t outSize ) {
	if ( out == nullptr || outSize == 0 ) {
		return;
	}
	out[ 0 ] = '\0';
	if ( stageMask == 0 ) {
		std::snprintf( out, outSize, "NONE" );
		return;
	}
	struct stageBit_t {
		uint64_t bit;
		const char *name;
	};
	static const stageBit_t kStages[] = {
		{ 0x00000001ull, "TOP_OF_PIPE" },
		{ 0x00000002ull, "DRAW_INDIRECT" },
		{ 0x00000004ull, "VERTEX_INPUT" },
		{ 0x00000008ull, "VERTEX_SHADER" },
		{ 0x00000010ull, "TESSELLATION_CONTROL" },
		{ 0x00000020ull, "TESSELLATION_EVAL" },
		{ 0x00000040ull, "GEOMETRY_SHADER" },
		{ 0x00000080ull, "FRAGMENT_SHADER" },
		{ 0x00000100ull, "EARLY_FRAGMENT_TESTS" },
		{ 0x00000200ull, "LATE_FRAGMENT_TESTS" },
		{ 0x00000400ull, "COLOR_ATTACHMENT_OUTPUT" },
		{ 0x00000800ull, "COMPUTE_SHADER" },
		{ 0x00001000ull, "ALL_TRANSFER" },
		{ 0x00002000ull, "BOTTOM_OF_PIPE" },
		{ 0x00004000ull, "HOST" },
		{ 0x00008000ull, "ALL_GRAPHICS" },
		{ 0x00010000ull, "ALL_COMMANDS" },
		{ 0x00080000ull, "TASK_SHADER" },
		{ 0x00100000ull, "MESH_SHADER" },
		{ 0x00200000ull, "RAY_TRACING_SHADER" },
		{ 0x02000000ull, "ACCEL_BUILD" },
		{ 0x100000000ull, "COPY" },
		{ 0x200000000ull, "RESOLVE" },
		{ 0x400000000ull, "BLIT" },
		{ 0x800000000ull, "CLEAR" },
		{ 0x1000000000ull, "INDEX_INPUT" },
		{ 0x2000000000ull, "VERTEX_ATTRIBUTE_INPUT" },
		{ 0x4000000000ull, "PRE_RASTERIZATION" }
	};
	uint64_t remaining = stageMask;
	size_t pos = 0;
	for ( size_t i = 0; i < sizeof( kStages ) / sizeof( kStages[ 0 ] ); ++i ) {
		if ( ( remaining & kStages[ i ].bit ) != 0 ) {
			VK_Diag_AppendToken( out, outSize, pos, kStages[ i ].name );
			remaining &= ~kStages[ i ].bit;
		}
	}
	if ( remaining != 0 ) {
		char hexBuf[ 32 ];
		std::snprintf( hexBuf, sizeof( hexBuf ), "0x%llx", static_cast<unsigned long long>( remaining ) );
		VK_Diag_AppendToken( out, outSize, pos, hexBuf );
	}
}

// Decodes VkShaderStageFlags bitmask into short stage tokens (e.g. "VERT|FRAG", "COMP").
static inline void VK_PipelineExec_ShaderStageFlagsToString( uint32_t stageMask, char *out, size_t outSize ) {
	if ( out == nullptr || outSize == 0 ) {
		return;
	}
	out[ 0 ] = '\0';
	if ( stageMask == 0 ) {
		std::snprintf( out, outSize, "NONE" );
		return;
	}
	struct shaderBit_t {
		uint32_t bit;
		const char *name;
	};
	static const shaderBit_t kShaderStages[] = {
		{ 0x00000001u, "VERT" },
		{ 0x00000002u, "TESC" },
		{ 0x00000004u, "TESE" },
		{ 0x00000008u, "GEOM" },
		{ 0x00000010u, "FRAG" },
		{ 0x00000020u, "COMP" },
		{ 0x00000040u, "TASK" },
		{ 0x00000080u, "MESH" },
		{ 0x00000100u, "RGEN" },
		{ 0x00000200u, "RAHIT" },
		{ 0x00000400u, "RCHIT" },
		{ 0x00000800u, "RMISS" },
		{ 0x00001000u, "RINT" },
		{ 0x00002000u, "RCALL" }
	};
	uint32_t remaining = stageMask;
	size_t pos = 0;
	for ( size_t i = 0; i < sizeof( kShaderStages ) / sizeof( kShaderStages[ 0 ] ); ++i ) {
		if ( ( remaining & kShaderStages[ i ].bit ) != 0 ) {
			VK_Diag_AppendToken( out, outSize, pos, kShaderStages[ i ].name );
			remaining &= ~kShaderStages[ i ].bit;
		}
	}
	if ( remaining != 0 ) {
		char hexBuf[ 24 ];
		std::snprintf( hexBuf, sizeof( hexBuf ), "0x%x", static_cast<unsigned int>( remaining ) );
		VK_Diag_AppendToken( out, outSize, pos, hexBuf );
	}
}

// Mirrors VkPipelineExecutableStatisticFormatKHR enum values 0..3 without <vulkan/vulkan.h>.
enum vkPipelineExecStatFormat_t : int {
	VK_PIPE_STAT_BOOL32 = 0,
	VK_PIPE_STAT_INT64 = 1,
	VK_PIPE_STAT_UINT64 = 2,
	VK_PIPE_STAT_FLOAT64 = 3
};

static inline void VK_PipelineExec_FormatStatValue(
		vkPipelineExecStatFormat_t format, uint32_t b32, int64_t i64, uint64_t u64, double f64,
		char *out, size_t outSize ) {
	if ( out == nullptr || outSize == 0 ) {
		return;
	}
	switch ( format ) {
		case VK_PIPE_STAT_BOOL32:
			std::snprintf( out, outSize, "%s", b32 != 0 ? "true" : "false" );
			break;
		case VK_PIPE_STAT_INT64:
			std::snprintf( out, outSize, "%lld", static_cast<long long>( i64 ) );
			break;
		case VK_PIPE_STAT_UINT64:
			std::snprintf( out, outSize, "%llu", static_cast<unsigned long long>( u64 ) );
			break;
		case VK_PIPE_STAT_FLOAT64:
			std::snprintf( out, outSize, "%.2f", f64 );
			break;
		default:
			std::snprintf( out, outSize, "?" );
			break;
	}
}

// Sanitizes a pipeline name or filter string into a safe single-segment ASCII filename token.
static inline void VK_PipelineExec_SanitizeFileToken( const char *input, char *out, size_t outSize ) {
	if ( out == nullptr || outSize == 0 ) {
		return;
	}
	out[ 0 ] = '\0';
	if ( input == nullptr || input[ 0 ] == '\0' ) {
		std::snprintf( out, outSize, "all" );
		return;
	}
	size_t pos = 0;
	bool lastUnderscore = false;
	for ( size_t i = 0; input[ i ] != '\0' && pos + 1u < outSize; ++i ) {
		const unsigned char ch = static_cast<unsigned char>( input[ i ] );
		const bool alnum = ( ch >= 'a' && ch <= 'z' ) || ( ch >= 'A' && ch <= 'Z' ) || ( ch >= '0' && ch <= '9' );
		if ( alnum || ch == '-' ) {
			out[ pos++ ] = static_cast<char>( ch );
			lastUnderscore = false;
		} else if ( !lastUnderscore && pos > 0 ) {
			out[ pos++ ] = '_';
			lastUnderscore = true;
		}
	}
	while ( pos > 0 && out[ pos - 1 ] == '_' ) {
		--pos;
	}
	out[ pos ] = '\0';
	if ( pos == 0 ) {
		std::snprintf( out, outSize, "all" );
	}
}

#endif /* !__VULKAN_DIAGNOSTIC_TELEMETRY_H__ */
