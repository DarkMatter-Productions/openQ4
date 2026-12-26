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

	idFrameJobDesc()
		: function( nullptr )
		, data( nullptr )
		, rangeStart( 0 )
		, rangeEnd( 1 ) {
	}

	idFrameJobDesc( const idFrameJobFunction fn, void *userData,
		const int start = 0, const int end = 1 )
		: function( fn )
		, data( userData )
		, rangeStart( start )
		, rangeEnd( end ) {
	}
};

typedef idFrameJobContext jobRangeContext_t;
typedef idFrameJobFunction jobFrameFunction_t;
typedef idFrameJobDesc jobFrameDesc_t;

#endif /* !__JOB_TYPES_H__ */
