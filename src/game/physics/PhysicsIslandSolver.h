// openQ4 additions to the SDK game sources; see src/game/LICENSE.
//
// CORE-19: Deterministic Union-Find physics island partitioner for parallel
// 60 Hz rigid-body and articulated-figure solves (PHYS-02 / PHYS-03).
//
// Guarantees:
//   - Two active bodies in the same clip-world instance are merged into one
//     island whenever:
//       1) their expanded swept AABBs intersect (detected via X-axis sweep),
//       2) either body holds a cached/active contact against the other, or
//       3) both bodies touch a common dynamic/sleeping non-world entity (so
//          concurrent workers can never race on waking or impulsing a shared
//          resting neighbor).
//   - Resulting islands are ordered deterministically by ascending minimum
//     entityNum, with member indices sorted by ascending entityNum.
//   - Every index in `isolatedIndices` belongs to a size-1 island guaranteed to
//     be spatially and topologically disjoint from every other active body in
//     the wave, making parallel compute + deterministic main-thread commit
//     bit-exact with serial execution.

#ifndef OPENQ4_PHYSICS_ISLAND_SOLVER_H
#define OPENQ4_PHYSICS_ISLAND_SOLVER_H

#include <algorithm>
#include <cstdint>
#include <vector>

namespace openq4 {
namespace physics {

struct IslandBodyDesc {
	static const int MAX_NEIGHBORS = 16;

	int32_t		entityNum;
	int32_t		instanceId;
	float		boundsMin[3];
	float		boundsMax[3];
	int32_t		numNeighbors;
	int32_t		neighbors[MAX_NEIGHBORS];	// dynamic/sleeping non-world contact entityNums
	bool		forceSerial;				// true for multi-body coupling edge cases

	IslandBodyDesc()
		: entityNum( -1 )
		, instanceId( 0 )
		, numNeighbors( 0 )
		, forceSerial( false ) {
		boundsMin[0] = boundsMin[1] = boundsMin[2] = 0.0f;
		boundsMax[0] = boundsMax[1] = boundsMax[2] = 0.0f;
	}

	void AddNeighbor( int32_t otherEntityNum ) {
		if ( otherEntityNum < 0 || otherEntityNum == entityNum ) {
			return;
		}
		for ( int32_t i = 0; i < numNeighbors; ++i ) {
			if ( neighbors[i] == otherEntityNum ) {
				return;
			}
		}
		if ( numNeighbors < MAX_NEIGHBORS ) {
			neighbors[numNeighbors++] = otherEntityNum;
		} else {
			// Conservative fallback: if a body touches more dynamic neighbors than
			// our fixed inline table can represent, force it serial so coupled
			// islands can never be split across workers.
			forceSerial = true;
		}
	}
};

struct PhysicsIsland {
	int32_t					minEntityNum;
	std::vector<int32_t>	bodyIndices;	// indices into input IslandBodyDesc array, sorted by entityNum
};

struct IslandPartitionResult {
	std::vector<PhysicsIsland>	islands;
	std::vector<int32_t>		isolatedIndices;	// size-1 islands eligible for parallel compute
	std::vector<int32_t>		coupledIndices;		// size > 1 or forceSerial bodies (run serially)

	void Clear() {
		islands.clear();
		isolatedIndices.clear();
		coupledIndices.clear();
	}
};

namespace detail {

class DisjointSet {
public:
	explicit DisjointSet( int32_t n ) : parent( static_cast<size_t>( n ) ), rank( static_cast<size_t>( n ), 0 ) {
		for ( int32_t i = 0; i < n; ++i ) {
			parent[static_cast<size_t>( i )] = i;
		}
	}

	int32_t Find( int32_t x ) {
		while ( parent[static_cast<size_t>( x )] != x ) {
			parent[static_cast<size_t>( x )] = parent[static_cast<size_t>( parent[static_cast<size_t>( x )] )];
			x = parent[static_cast<size_t>( x )];
		}
		return x;
	}

	void Unite( int32_t a, int32_t b ) {
		a = Find( a );
		b = Find( b );
		if ( a == b ) {
			return;
		}
		if ( rank[static_cast<size_t>( a )] < rank[static_cast<size_t>( b )] ) {
			std::swap( a, b );
		}
		parent[static_cast<size_t>( b )] = a;
		if ( rank[static_cast<size_t>( a )] == rank[static_cast<size_t>( b )] ) {
			++rank[static_cast<size_t>( a )];
		}
	}

private:
	std::vector<int32_t> parent;
	std::vector<uint8_t> rank;
};

static inline bool BoundsOverlapYZ( const IslandBodyDesc &a, const IslandBodyDesc &b ) {
	return a.boundsMin[1] <= b.boundsMax[1] && a.boundsMax[1] >= b.boundsMin[1] &&
		   a.boundsMin[2] <= b.boundsMax[2] && a.boundsMax[2] >= b.boundsMin[2];
}

} // namespace detail

inline void PartitionPhysicsIslands( const IslandBodyDesc *bodies, int32_t count, IslandPartitionResult &out ) {
	out.Clear();
	if ( bodies == nullptr || count <= 0 ) {
		return;
	}

	detail::DisjointSet dsu( count );

	// 1. X-axis sweep-and-prune for swept AABB overlaps within the same clip-world instance.
	std::vector<int32_t> sweepOrder( static_cast<size_t>( count ) );
	for ( int32_t i = 0; i < count; ++i ) {
		sweepOrder[static_cast<size_t>( i )] = i;
	}
	std::sort( sweepOrder.begin(), sweepOrder.end(), [bodies]( int32_t a, int32_t b ) {
		if ( bodies[a].instanceId != bodies[b].instanceId ) {
			return bodies[a].instanceId < bodies[b].instanceId;
		}
		if ( bodies[a].boundsMin[0] != bodies[b].boundsMin[0] ) {
			return bodies[a].boundsMin[0] < bodies[b].boundsMin[0];
		}
		return bodies[a].entityNum < bodies[b].entityNum;
	} );

	for ( int32_t si = 0; si < count; ++si ) {
		const int32_t aIdx = sweepOrder[static_cast<size_t>( si )];
		const IslandBodyDesc &a = bodies[aIdx];
		for ( int32_t sj = si + 1; sj < count; ++sj ) {
			const int32_t bIdx = sweepOrder[static_cast<size_t>( sj )];
			const IslandBodyDesc &b = bodies[bIdx];
			if ( b.instanceId != a.instanceId ) {
				break;
			}
			if ( b.boundsMin[0] > a.boundsMax[0] ) {
				break;
			}
			if ( detail::BoundsOverlapYZ( a, b ) ) {
				dsu.Unite( aIdx, bIdx );
			}
		}
	}

	// 2. Contact-graph edges: direct active-to-active edges AND shared dynamic/sleeping
	//    neighbor edges (instance-scoped so independent MP instances stay disjoint).
	struct NeighborRef {
		int32_t instanceId;
		int32_t targetEntityNum;
		int32_t bodyIndex;
	};
	std::vector<NeighborRef> refs;
	refs.reserve( static_cast<size_t>( count ) * 4u );
	for ( int32_t i = 0; i < count; ++i ) {
		const IslandBodyDesc &b = bodies[i];
		if ( b.entityNum >= 0 ) {
			refs.push_back( NeighborRef{ b.instanceId, b.entityNum, i } );
		}
		for ( int32_t k = 0; k < b.numNeighbors; ++k ) {
			if ( b.neighbors[k] >= 0 ) {
				refs.push_back( NeighborRef{ b.instanceId, b.neighbors[k], i } );
			}
		}
	}

	std::sort( refs.begin(), refs.end(), []( const NeighborRef &lhs, const NeighborRef &rhs ) {
		if ( lhs.instanceId != rhs.instanceId ) {
			return lhs.instanceId < rhs.instanceId;
		}
		if ( lhs.targetEntityNum != rhs.targetEntityNum ) {
			return lhs.targetEntityNum < rhs.targetEntityNum;
		}
		return lhs.bodyIndex < rhs.bodyIndex;
	} );

	for ( size_t i = 1; i < refs.size(); ++i ) {
		if ( refs[i].instanceId == refs[i - 1].instanceId &&
			 refs[i].targetEntityNum == refs[i - 1].targetEntityNum ) {
			dsu.Unite( refs[i - 1].bodyIndex, refs[i].bodyIndex );
		}
	}

	// 3. Collect components in deterministic root -> member order.
	std::vector<int32_t> rootToIsland( static_cast<size_t>( count ), -1 );
	for ( int32_t i = 0; i < count; ++i ) {
		const int32_t root = dsu.Find( i );
		int32_t islandIdx = rootToIsland[static_cast<size_t>( root )];
		if ( islandIdx < 0 ) {
			islandIdx = static_cast<int32_t>( out.islands.size() );
			rootToIsland[static_cast<size_t>( root )] = islandIdx;
			PhysicsIsland island;
			island.minEntityNum = bodies[i].entityNum;
			out.islands.push_back( std::move( island ) );
		}
		PhysicsIsland &island = out.islands[static_cast<size_t>( islandIdx )];
		if ( bodies[i].entityNum < island.minEntityNum ) {
			island.minEntityNum = bodies[i].entityNum;
		}
		island.bodyIndices.push_back( i );
	}

	// Sort each island's members by ascending entityNum (tie-break by input index),
	// then sort islands by ascending minEntityNum (tie-break by first bodyIndex).
	for ( size_t i = 0; i < out.islands.size(); ++i ) {
		std::sort( out.islands[i].bodyIndices.begin(), out.islands[i].bodyIndices.end(),
			[bodies]( int32_t a, int32_t b ) {
				if ( bodies[a].entityNum != bodies[b].entityNum ) {
					return bodies[a].entityNum < bodies[b].entityNum;
				}
				return a < b;
			} );
	}
	std::sort( out.islands.begin(), out.islands.end(), []( const PhysicsIsland &a, const PhysicsIsland &b ) {
		if ( a.minEntityNum != b.minEntityNum ) {
			return a.minEntityNum < b.minEntityNum;
		}
		const int32_t aFirst = a.bodyIndices.empty() ? -1 : a.bodyIndices[0];
		const int32_t bFirst = b.bodyIndices.empty() ? -1 : b.bodyIndices[0];
		return aFirst < bFirst;
	} );

	for ( size_t i = 0; i < out.islands.size(); ++i ) {
		const PhysicsIsland &island = out.islands[i];
		if ( island.bodyIndices.size() == 1u && !bodies[island.bodyIndices[0]].forceSerial ) {
			out.isolatedIndices.push_back( island.bodyIndices[0] );
		} else {
			for ( size_t j = 0; j < island.bodyIndices.size(); ++j ) {
				out.coupledIndices.push_back( island.bodyIndices[j] );
			}
		}
	}
}

} // namespace physics
} // namespace openq4

#endif // OPENQ4_PHYSICS_ISLAND_SOLVER_H
