/*
===========================================================================

openQ4 collision contact manifold reduction & omni-directional contact helpers (CORE-16)

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

===========================================================================
*/

#ifndef __OPENQ4_COLLISION_MANIFOLD_H__
#define __OPENQ4_COLLISION_MANIFOLD_H__

#include <cmath>
#include <cstdint>
#include <cstring>

namespace openq4 {
namespace cm {

struct ManifoldVec3 {
	float x;
	float y;
	float z;

	ManifoldVec3() : x( 0.0f ), y( 0.0f ), z( 0.0f ) {}
	ManifoldVec3( float inX, float inY, float inZ ) : x( inX ), y( inY ), z( inZ ) {}

	ManifoldVec3 operator+( const ManifoldVec3 &o ) const { return ManifoldVec3( x + o.x, y + o.y, z + o.z ); }
	ManifoldVec3 operator-( const ManifoldVec3 &o ) const { return ManifoldVec3( x - o.x, y - o.y, z - o.z ); }
	ManifoldVec3 operator*( float s ) const { return ManifoldVec3( x * s, y * s, z * s ); }
	float Dot( const ManifoldVec3 &o ) const { return x * o.x + y * o.y + z * o.z; }
	ManifoldVec3 Cross( const ManifoldVec3 &o ) const {
		return ManifoldVec3(
			y * o.z - z * o.y,
			z * o.x - x * o.z,
			x * o.y - y * o.x );
	}
	float LengthSqr() const { return x * x + y * y + z * z; }
};

struct ManifoldContact {
	ManifoldVec3	point;
	ManifoldVec3	normal;
	float			separation;
	int				entityNum;
	int				subId;
	int				originalIndex;
};

struct ManifoldReductionConfig {
	float	normalCosThreshold;		// cosine similarity threshold for normal clustering (default ~20 deg)
	float	mergeDistance;			// merge near-coincident points within cluster keeping smallest separation
	int		maxContactsPerCluster;	// 3 = maximal-area support triangle, 4 = maximal-area convex quad

	ManifoldReductionConfig()
		: normalCosThreshold( 0.94f )
		, mergeDistance( 1.0f )
		, maxContactsPerCluster( 3 ) {
	}
};

// Reduces a set of contacts by clustering contacts that share (entityNum, subId)
// and aligned normals, deduplicating near-coincident contacts (keeping the
// smallest/deepest separation), and selecting the maximal-area support triangle
// (or 4-point quad when maxContactsPerCluster == 4) per cluster.
//
// Selected indices into `contacts[]` are written into `outIndices[]` in
// deterministic ascending input order. Zero heap allocations.
inline int ReduceContactManifold(
	const ManifoldContact *contacts,
	const int numContacts,
	int *outIndices,
	const int maxOutIndices,
	const ManifoldReductionConfig &config = ManifoldReductionConfig() ) {
	if ( contacts == nullptr || outIndices == nullptr || numContacts <= 0 || maxOutIndices <= 0 ) {
		return 0;
	}

	const int maxKeepPerCluster = ( config.maxContactsPerCluster < 1 ) ? 1 :
		( ( config.maxContactsPerCluster > 4 ) ? 4 : config.maxContactsPerCluster );
	const float mergeDistSqr = ( config.mergeDistance > 0.0f ) ? ( config.mergeDistance * config.mergeDistance ) : 0.0f;
	const float cosThresh = config.normalCosThreshold;

	// Hard bounded stack working buffers cover every game contact array (RB_CONTACTS_MAX <= 64, AF <= 64).
	static const int kMaxWorking = 128;
	const int count = ( numContacts > kMaxWorking ) ? kMaxWorking : numContacts;

	uint8_t assigned[kMaxWorking];
	uint8_t selected[kMaxWorking];
	std::memset( assigned, 0, static_cast<size_t>( count ) );
	std::memset( selected, 0, static_cast<size_t>( count ) );

	int clusterMembers[kMaxWorking];
	int dedupMembers[kMaxWorking];

	for ( int seed = 0; seed < count; ++seed ) {
		if ( assigned[seed] != 0 ) {
			continue;
		}
		assigned[seed] = 1;
		const ManifoldContact &seedC = contacts[seed];

		// 1. Gather all unassigned contacts matching (entityNum, subId) and normal direction.
		int clusterSize = 0;
		clusterMembers[clusterSize++] = seed;
		for ( int j = seed + 1; j < count; ++j ) {
			if ( assigned[j] != 0 ) {
				continue;
			}
			const ManifoldContact &cand = contacts[j];
			if ( cand.entityNum != seedC.entityNum || cand.subId != seedC.subId ) {
				continue;
			}
			if ( cand.normal.Dot( seedC.normal ) >= cosThresh ) {
				assigned[j] = 1;
				clusterMembers[clusterSize++] = j;
			}
		}

		// 2. Deduplicate near-coincident points within the cluster, keeping the deepest (minimum separation).
		int dedupSize = 0;
		for ( int m = 0; m < clusterSize; ++m ) {
			const int idx = clusterMembers[m];
			bool merged = false;
			if ( mergeDistSqr > 0.0f ) {
				for ( int d = 0; d < dedupSize; ++d ) {
					const int existing = dedupMembers[d];
					if ( ( contacts[existing].point - contacts[idx].point ).LengthSqr() <= mergeDistSqr ) {
						if ( contacts[idx].separation < contacts[existing].separation ) {
							dedupMembers[d] = idx;
						}
						merged = true;
						break;
					}
				}
			}
			if ( !merged ) {
				dedupMembers[dedupSize++] = idx;
			}
		}

		if ( dedupSize <= maxKeepPerCluster ) {
			for ( int d = 0; d < dedupSize; ++d ) {
				selected[dedupMembers[d]] = 1;
			}
			continue;
		}

		// Compute average unit cluster normal for tangential projections.
		ManifoldVec3 avgNormal( 0.0f, 0.0f, 0.0f );
		for ( int d = 0; d < dedupSize; ++d ) {
			avgNormal = avgNormal + contacts[dedupMembers[d]].normal;
		}
		const float nLenSqr = avgNormal.LengthSqr();
		if ( nLenSqr > 1e-12f ) {
			const float invLen = 1.0f / std::sqrt( nLenSqr );
			avgNormal = avgNormal * invLen;
		} else {
			avgNormal = seedC.normal;
		}

		// 3. Select Point 0: deepest (minimum separation; ties broken deterministically by lowest index).
		int pick[4] = { -1, -1, -1, -1 };
		int numPicked = 0;
		{
			int bestPos = 0;
			float bestSep = contacts[dedupMembers[0]].separation;
			for ( int d = 1; d < dedupSize; ++d ) {
				const float sep = contacts[dedupMembers[d]].separation;
				if ( sep < bestSep ) {
					bestSep = sep;
					bestPos = d;
				}
			}
			pick[numPicked++] = dedupMembers[bestPos];
		}

		// 4. Select Point 1: farthest tangentially from Point 0 in the contact plane.
		if ( maxKeepPerCluster >= 2 ) {
			const ManifoldVec3 p0 = contacts[pick[0]].point;
			int bestIdx = -1;
			float bestDistSqr = -1.0f;
			for ( int d = 0; d < dedupSize; ++d ) {
				const int idx = dedupMembers[d];
				if ( idx == pick[0] ) {
					continue;
				}
				const ManifoldVec3 delta = contacts[idx].point - p0;
				const ManifoldVec3 tang = delta - avgNormal * delta.Dot( avgNormal );
				const float distSqr = tang.LengthSqr();
				if ( distSqr > bestDistSqr ) {
					bestDistSqr = distSqr;
					bestIdx = idx;
				}
			}
			if ( bestIdx >= 0 ) {
				pick[numPicked++] = bestIdx;
			}
		}

		// 5. Select Point 2: maximizes support triangle area |((p1 - p0) x (p - p0)) . avgNormal|.
		if ( maxKeepPerCluster >= 3 && numPicked == 2 ) {
			const ManifoldVec3 p0 = contacts[pick[0]].point;
			const ManifoldVec3 edge01 = contacts[pick[1]].point - p0;
			int bestIdx = -1;
			float bestArea2 = -1.0f;
			for ( int d = 0; d < dedupSize; ++d ) {
				const int idx = dedupMembers[d];
				if ( idx == pick[0] || idx == pick[1] ) {
					continue;
				}
				const ManifoldVec3 edge0k = contacts[idx].point - p0;
				const float signedArea2 = edge01.Cross( edge0k ).Dot( avgNormal );
				const float area2 = std::fabs( signedArea2 );
				if ( area2 > bestArea2 ) {
					bestArea2 = area2;
					bestIdx = idx;
				}
			}
			if ( bestIdx >= 0 ) {
				pick[numPicked++] = bestIdx;
			}
		}

		// 6. Optional Point 3 (when maxContactsPerCluster == 4): maximizes convex quad extension area.
		if ( maxKeepPerCluster >= 4 && numPicked == 3 ) {
			const ManifoldVec3 p0 = contacts[pick[0]].point;
			const ManifoldVec3 p1 = contacts[pick[1]].point;
			const ManifoldVec3 p2 = contacts[pick[2]].point;
			const float triSign = ( ( p1 - p0 ).Cross( p2 - p0 ).Dot( avgNormal ) >= 0.0f ) ? 1.0f : -1.0f;
			int bestIdx = -1;
			float bestExtraArea2 = 0.0f;
			for ( int d = 0; d < dedupSize; ++d ) {
				const int idx = dedupMembers[d];
				if ( idx == pick[0] || idx == pick[1] || idx == pick[2] ) {
					continue;
				}
				const ManifoldVec3 pk = contacts[idx].point;
				// Check outside each edge of triangle (p0, p1, p2) in consistent winding
				const float a01 = -( ( p1 - p0 ).Cross( pk - p0 ).Dot( avgNormal ) * triSign );
				const float a12 = -( ( p2 - p1 ).Cross( pk - p1 ).Dot( avgNormal ) * triSign );
				const float a20 = -( ( p0 - p2 ).Cross( pk - p2 ).Dot( avgNormal ) * triSign );
				float maxEdgeArea = a01;
				if ( a12 > maxEdgeArea ) maxEdgeArea = a12;
				if ( a20 > maxEdgeArea ) maxEdgeArea = a20;
				if ( maxEdgeArea > bestExtraArea2 ) {
					bestExtraArea2 = maxEdgeArea;
					bestIdx = idx;
				}
			}
			if ( bestIdx >= 0 ) {
				pick[numPicked++] = bestIdx;
			}
		}

		for ( int p = 0; p < numPicked; ++p ) {
			if ( pick[p] >= 0 ) {
				selected[pick[p]] = 1;
			}
		}
	}

	// Emit selected indices in ascending original order for deterministic solving.
	int outCount = 0;
	for ( int i = 0; i < count && outCount < maxOutIndices; ++i ) {
		if ( selected[i] != 0 ) {
			outIndices[outCount++] = i;
		}
	}
	return outCount;
}

// Builds 6 omni-directional unit sweep directions: primary direction, its opposite,
// and four orthogonal directions spanning the perpendicular plane.
// Used for opt-in omni-directional proximity contact queries around a body.
inline void BuildOmniContactDirections( const ManifoldVec3 &primaryDir, ManifoldVec3 outDirs[6] ) {
	ManifoldVec3 d0 = primaryDir;
	const float lenSqr = d0.LengthSqr();
	if ( std::isfinite( lenSqr ) && lenSqr > 1e-12f ) {
		const float invLen = 1.0f / std::sqrt( lenSqr );
		d0 = d0 * invLen;
	} else {
		d0 = ManifoldVec3( 0.0f, 0.0f, -1.0f );
	}

	ManifoldVec3 t1;
	if ( std::fabs( d0.z ) > 0.7071f ) {
		const float a = d0.y * d0.y + d0.z * d0.z;
		const float inv = ( a > 1e-12f ) ? ( 1.0f / std::sqrt( a ) ) : 1.0f;
		t1 = ManifoldVec3( 0.0f, -d0.z * inv, d0.y * inv );
	} else {
		const float a = d0.x * d0.x + d0.y * d0.y;
		const float inv = ( a > 1e-12f ) ? ( 1.0f / std::sqrt( a ) ) : 1.0f;
		t1 = ManifoldVec3( -d0.y * inv, d0.x * inv, 0.0f );
	}
	const ManifoldVec3 t2 = d0.Cross( t1 );

	outDirs[0] = d0;
	outDirs[1] = ManifoldVec3( -d0.x, -d0.y, -d0.z );
	outDirs[2] = t1;
	outDirs[3] = ManifoldVec3( -t1.x, -t1.y, -t1.z );
	outDirs[4] = t2;
	outDirs[5] = ManifoldVec3( -t2.x, -t2.y, -t2.z );
}

#ifdef __COLLISIONMODELMANAGER_H__

inline int ReduceContactManifold(
	const contactInfo_t *contacts,
	const int numContacts,
	int *outIndices,
	const int maxOutIndices,
	const ManifoldReductionConfig &config = ManifoldReductionConfig(),
	const float *separations = nullptr ) {
	if ( contacts == nullptr || outIndices == nullptr || numContacts <= 0 || maxOutIndices <= 0 ) {
		return 0;
	}
	static const int kMaxWorking = 128;
	const int count = ( numContacts > kMaxWorking ) ? kMaxWorking : numContacts;
	ManifoldContact adapted[kMaxWorking];
	for ( int i = 0; i < count; ++i ) {
		adapted[i].point = ManifoldVec3( contacts[i].point.x, contacts[i].point.y, contacts[i].point.z );
		adapted[i].normal = ManifoldVec3( contacts[i].normal.x, contacts[i].normal.y, contacts[i].normal.z );
		adapted[i].separation = ( separations != nullptr ) ? separations[i] : 0.0f;
		adapted[i].entityNum = contacts[i].entityNum;
		adapted[i].subId = contacts[i].id;
		adapted[i].originalIndex = i;
	}
	return ReduceContactManifold( adapted, count, outIndices, maxOutIndices, config );
}

inline void BuildOmniContactDirections( const idVec3 &primaryDir, idVec3 outDirs[6] ) {
	ManifoldVec3 dirs[6];
	BuildOmniContactDirections( ManifoldVec3( primaryDir.x, primaryDir.y, primaryDir.z ), dirs );
	for ( int i = 0; i < 6; ++i ) {
		outDirs[i].Set( dirs[i].x, dirs[i].y, dirs[i].z );
	}
}

#endif

} // namespace cm
} // namespace openq4

#endif /* !__OPENQ4_COLLISION_MANIFOLD_H__ */
