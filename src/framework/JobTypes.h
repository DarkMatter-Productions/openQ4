/*
===========================================================================

openQ4 portable parallel job system — cross-module POD ABI types

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

===========================================================================
*/

#ifndef __JOB_TYPES_H__
#define __JOB_TYPES_H__

#include <stddef.h>
#include <stdint.h>

// POD cross-module job-system ABI types (CORE-18, Phase 0).
// Shared directly between ParallelJobSystem.h and Common.h so renderer and
// game modules call frame-job entry points with zero STL types and zero
// function-pointer aliasing across DLL boundaries.

enum jobLane_t {
	JOB_LANE_FOREGROUND = 0,
	JOB_LANE_BACKGROUND = 1
};

enum jobPowerProfile_t {
	JOB_POWER_PROFILE_AUTO = 0,
	JOB_POWER_PROFILE_PERFORMANCE = 1,
	JOB_POWER_PROFILE_BALANCED = 2,
	JOB_POWER_PROFILE_POWERSAVE = 3
};

enum jobTraceCategory_t : uint8_t {
	JOB_TRACE_CAT_JOB_FG = 0,
	JOB_TRACE_CAT_JOB_BG = 1,
	JOB_TRACE_CAT_WAIT = 2,
	JOB_TRACE_CAT_FRAME = 3,
	JOB_TRACE_CAT_RENDER = 4,
	JOB_TRACE_CAT_VULKAN = 5,
	JOB_TRACE_CAT_SIM = 6,
	JOB_TRACE_CAT_BSE = 7,
	JOB_TRACE_CAT_COUNT = 8
};

enum jobTraceFlags_t : uint8_t {
	JOB_TRACE_FLAG_NONE = 0,
	JOB_TRACE_FLAG_STOLEN = 1u << 0,
	JOB_TRACE_FLAG_CALLER_HELP = 1u << 1,
	JOB_TRACE_FLAG_INLINE = 1u << 2,
	JOB_TRACE_FLAG_ASYNC_GPU = 1u << 3
};

struct jobCounter_t {
	uint64_t			handle;
};

struct idFrameJobContext {
	void *				data;
	int					rangeStart;
	int					rangeEnd;
	unsigned int		workerIndex;
	unsigned int		laneIndex;
};

typedef void ( *idFrameJobFunction )( const idFrameJobContext &context );

struct idFrameJobDesc {
	idFrameJobFunction	function;
	void *				data;
	int					rangeStart;
	int					rangeEnd;
	const char *		debugName;
	uint8_t				traceCategory;

	idFrameJobDesc()
		: function( nullptr )
		, data( nullptr )
		, rangeStart( 0 )
		, rangeEnd( 1 )
		, debugName( nullptr )
		, traceCategory( JOB_TRACE_CAT_JOB_FG ) {
	}

	idFrameJobDesc( const idFrameJobFunction fn, void *userData,
		const int start = 0, const int end = 1,
		const char *name = nullptr,
		const uint8_t category = JOB_TRACE_CAT_JOB_FG )
		: function( fn )
		, data( userData )
		, rangeStart( start )
		, rangeEnd( end )
		, debugName( name )
		, traceCategory( category ) {
	}
};

struct jobTimelineEvent_t {
	uint64_t			startUs;
	uint64_t			endUs;
	uint32_t			threadSlot;
	uint8_t				lane;
	uint8_t				category;
	uint8_t				flags;
	uint8_t				isWorker;
	char				name[24];
};

typedef idFrameJobContext jobRangeContext_t;
typedef idFrameJobFunction jobFrameFunction_t;
typedef idFrameJobDesc jobFrameDesc_t;

#endif /* !__JOB_TYPES_H__ */
