/*
===========================================================================

openQ4 — Developer Profiler Overlay Math & Lane Layout Helpers (TOOL-06 / CORE-20)

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

Pure, allocation-free helpers shared by the in-engine developer profiler overlay
and standalone native unit tests.

===========================================================================
*/

#ifndef __DEVELOPER_PROFILER_MATH_H__
#define __DEVELOPER_PROFILER_MATH_H__

#include "JobTypes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace openq4 {
namespace profiler {

struct FrameSummaryStats {
	float		avgCpuMs = 0.0f;
	float		p95CpuMs = 0.0f;
	float		maxCpuMs = 0.0f;
	float		avgGpuMs = 0.0f;
	float		lastCpuMs = 0.0f;
	float		lastGpuMs = 0.0f;
	float		fps = 0.0f;
	bool		hasGpu = false;
};

struct TimelineLaneDescriptor {
	uint32_t	threadSlot = 0;
	uint32_t	eventCount = 0;
	uint64_t	busyUs = 0;
	uint8_t		lane = JOB_LANE_FOREGROUND;
	uint8_t		isWorker = 0;
	char		name[24] = {};
};

struct TimelineSpanProjection {
	float		x0 = 0.0f;
	float		width = 0.0f;
	bool		visible = false;
};

inline float SelectGraphScaleMs( const float peakMs ) {
	if ( !std::isfinite( peakMs ) || peakMs <= 15.0f ) {
		return 16.67f;
	}
	if ( peakMs <= 31.0f ) {
		return 33.33f;
	}
	if ( peakMs <= 48.0f ) {
		return 50.0f;
	}
	return 100.0f;
}

inline FrameSummaryStats SummarizeFrameSamples( const float *cpuMs, const float *gpuMs,
		const bool *gpuValid, const int count ) {
	FrameSummaryStats out;
	if ( cpuMs == nullptr || count <= 0 ) {
		return out;
	}

	constexpr int MAX_SORT = 256;
	float sorted[MAX_SORT];
	const int clamped = ( count > MAX_SORT ) ? MAX_SORT : count;
	const int offset = ( count > MAX_SORT ) ? ( count - MAX_SORT ) : 0;

	double cpuSum = 0.0;
	double gpuSum = 0.0;
	int gpuSamples = 0;
	float maxCpu = 0.0f;
	float lastCpu = 0.0f;

	for ( int i = 0; i < clamped; ++i ) {
		const int srcIdx = offset + i;
		const float c = ( std::isfinite( cpuMs[ srcIdx ] ) && cpuMs[ srcIdx ] > 0.0f ) ? cpuMs[ srcIdx ] : 0.0f;
		sorted[ i ] = c;
		lastCpu = c;
		cpuSum += static_cast<double>( c );
		if ( c > maxCpu ) {
			maxCpu = c;
		}
		if ( gpuMs != nullptr && gpuValid != nullptr && gpuValid[ srcIdx ] &&
				std::isfinite( gpuMs[ srcIdx ] ) && gpuMs[ srcIdx ] > 0.0f ) {
			gpuSum += static_cast<double>( gpuMs[ srcIdx ] );
			out.lastGpuMs = gpuMs[ srcIdx ];
			gpuSamples++;
		}
	}

	std::sort( sorted, sorted + clamped );
	int p95Idx = static_cast<int>( std::ceil( static_cast<double>( clamped ) * 0.95 ) ) - 1;
	if ( p95Idx < 0 ) {
		p95Idx = 0;
	}
	if ( p95Idx >= clamped ) {
		p95Idx = clamped - 1;
	}

	out.avgCpuMs = static_cast<float>( cpuSum / static_cast<double>( clamped ) );
	out.p95CpuMs = sorted[ p95Idx ];
	out.maxCpuMs = maxCpu;
	out.lastCpuMs = lastCpu;
	out.hasGpu = ( gpuSamples > 0 );
	out.avgGpuMs = out.hasGpu ? static_cast<float>( gpuSum / static_cast<double>( gpuSamples ) ) : 0.0f;
	out.fps = ( out.avgCpuMs > 0.05f ) ? ( 1000.0f / out.avgCpuMs ) : 0.0f;
	return out;
}

inline TimelineSpanProjection ProjectTimelineSpan( const uint64_t spanStartUs, const uint64_t spanEndUs,
		const uint64_t windowStartUs, const uint64_t windowDurationUs,
		const float trackX, const float trackWidth, const float minVisualWidth = 1.5f ) {
	TimelineSpanProjection proj;
	if ( windowDurationUs == 0 || trackWidth <= 0.0f ) {
		return proj;
	}
	const uint64_t effEndUs = ( spanEndUs >= spanStartUs ) ? spanEndUs : spanStartUs;
	const uint64_t windowEndUs = windowStartUs + windowDurationUs;
	if ( effEndUs < windowStartUs || spanStartUs > windowEndUs ) {
		return proj;
	}
	const uint64_t clampedStart = ( spanStartUs < windowStartUs ) ? windowStartUs : spanStartUs;
	const uint64_t clampedEnd = ( effEndUs > windowEndUs ) ? windowEndUs : effEndUs;
	const double invWindow = 1.0 / static_cast<double>( windowDurationUs );
	const double fracStart = static_cast<double>( clampedStart - windowStartUs ) * invWindow;
	const double fracEnd = static_cast<double>( clampedEnd - windowStartUs ) * invWindow;

	const float clampedMinW = ( minVisualWidth > trackWidth ) ? trackWidth : ( ( minVisualWidth > 0.0f ) ? minVisualWidth : 0.0f );
	const float floorW = ( trackWidth < 1.0f ) ? trackWidth : 1.0f;
	float x0 = trackX + static_cast<float>( fracStart * static_cast<double>( trackWidth ) );
	float w = static_cast<float>( ( fracEnd - fracStart ) * static_cast<double>( trackWidth ) );
	if ( w < clampedMinW ) {
		w = clampedMinW;
	}
	if ( x0 + w > trackX + trackWidth ) {
		w = ( trackX + trackWidth ) - x0;
		if ( w < floorW ) {
			x0 = trackX + trackWidth - floorW;
			w = floorW;
		}
	}
	if ( x0 < trackX ) {
		x0 = trackX;
		if ( x0 + w > trackX + trackWidth ) {
			w = trackWidth;
		}
	}
	proj.x0 = x0;
	proj.width = w;
	proj.visible = ( w > 0.0f );
	return proj;
}

inline int LaneSortPriority( const TimelineLaneDescriptor &desc ) {
	if ( desc.isWorker == 0 ) {
		const std::string_view nameView( desc.name );
		if ( nameView == "Main" ) {
			return 0;
		}
		if ( nameView == "RenderThread" ) {
			return 1;
		}
		return 2;
	}
	return ( desc.lane == JOB_LANE_FOREGROUND ) ? 3 : 4;
}

// Selects up to maxVisible lanes from candidate threads, always prioritizing Main,
// RenderThread, then the busiest foreground workers, then active background workers.
inline int SelectVisibleTimelineLanes( TimelineLaneDescriptor *lanes, const int totalLanes, const int maxVisible ) {
	if ( lanes == nullptr || totalLanes <= 0 || maxVisible <= 0 ) {
		return 0;
	}

	// Sort first by role priority, then within workers prefer lanes with live activity.
	std::sort( lanes, lanes + totalLanes, []( const TimelineLaneDescriptor &a, const TimelineLaneDescriptor &b ) {
		const int pa = LaneSortPriority( a );
		const int pb = LaneSortPriority( b );
		if ( pa != pb ) {
			return pa < pb;
		}
		const bool aActive = ( a.eventCount > 0 );
		const bool bActive = ( b.eventCount > 0 );
		if ( aActive != bActive ) {
			return aActive;
		}
		if ( a.isWorker != 0 && b.isWorker != 0 && a.busyUs != b.busyUs ) {
			return a.busyUs > b.busyUs;
		}
		return a.threadSlot < b.threadSlot;
	} );

	const int selected = ( totalLanes > maxVisible ) ? maxVisible : totalLanes;

	// Re-sort selected lanes in clean visual reading order: Main, RenderThread, FG-0..N, BG-0..M.
	std::sort( lanes, lanes + selected, []( const TimelineLaneDescriptor &a, const TimelineLaneDescriptor &b ) {
		const int pa = LaneSortPriority( a );
		const int pb = LaneSortPriority( b );
		if ( pa != pb ) {
			return pa < pb;
		}
		return a.threadSlot < b.threadSlot;
	} );
	return selected;
}

} // namespace profiler
} // namespace openq4

#endif /* !__DEVELOPER_PROFILER_MATH_H__ */
