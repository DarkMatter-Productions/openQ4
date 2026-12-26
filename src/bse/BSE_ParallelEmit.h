/*
===========================================================================

openQ4 two-phase gather / exclusive prefix-sum BSE particle emission (CORE-15)

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

===========================================================================
*/

#ifndef __BSE_PARALLEL_EMIT_H__
#define __BSE_PARALLEL_EMIT_H__

#include <cstddef>

namespace openq4 {
namespace bse {

struct ParticleEmitSpan {
	int		sourceIndex;
	int		baseVert;
	int		baseIndex;
	int		vertCount;
	int		indexCount;
};

struct ParticleEmitPlanTotals {
	int		emittedCount;
	int		totalVerts;
	int		totalIndexes;
};

// Computes deterministic exclusive prefix sums (baseVert, baseIndex) for a
// gathered sequence of BSE particle candidates, matching rvSegment::Render's
// exact template-budget break rule and per-particle capacity check.
//
// candidateCount: number of gathered candidates in draw order.
// candidateVerts[i] / candidateIndexes[i]: vertex & index count this particle
//   will emit (<= 0 means the particle was filtered out by GetEvaluationTime
//   or invalid model geometry and is skipped without terminating the loop).
// linkedStrip: when true, the first emitted particle uses 0 indexes and each
//   subsequent emitted particle uses baseRequiredIndexes (6).
template <typename QueryFn>
inline ParticleEmitPlanTotals BuildParticleEmitPrefixPlan(
		int candidateCount,
		int templateRequiredVerts,
		int templateBaseRequiredIndexes,
		bool linkedStrip,
		int maxVerts,
		int maxIndexes,
		QueryFn &&queryParticle,
		ParticleEmitSpan *outSpans ) {
	ParticleEmitPlanTotals totals = { 0, 0, 0 };
	if ( candidateCount <= 0 || maxVerts <= 0 || maxIndexes <= 0
			|| templateRequiredVerts < 0 || templateBaseRequiredIndexes < 0 ) {
		return totals;
	}

	int runningVerts = 0;
	int runningIndexes = 0;
	int emitted = 0;

	for ( int i = 0; i < candidateCount; ++i ) {
		const int requiredIndexes = ( linkedStrip && runningVerts == 0 ) ? 0 : templateBaseRequiredIndexes;
		if ( templateRequiredVerts > maxVerts - runningVerts
				|| requiredIndexes > maxIndexes - runningIndexes ) {
			break;
		}

		int particleVerts = 0;
		int particleIndexes = 0;
		if ( !queryParticle( i, runningVerts, particleVerts, particleIndexes ) ) {
			continue;
		}
		if ( particleVerts <= 0 || particleIndexes < 0 ) {
			continue;
		}
		if ( particleVerts > maxVerts - runningVerts
				|| particleIndexes > maxIndexes - runningIndexes ) {
			continue;
		}

		ParticleEmitSpan &span = outSpans[emitted++];
		span.sourceIndex = i;
		span.baseVert = runningVerts;
		span.baseIndex = runningIndexes;
		span.vertCount = particleVerts;
		span.indexCount = particleIndexes;

		runningVerts += particleVerts;
		runningIndexes += particleIndexes;
	}

	totals.emittedCount = emitted;
	totals.totalVerts = runningVerts;
	totals.totalIndexes = runningIndexes;
	return totals;
}

} // namespace bse
} // namespace openq4

#endif /* !__BSE_PARALLEL_EMIT_H__ */
