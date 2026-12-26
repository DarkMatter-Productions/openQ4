// Native unit & concurrent stress test for CORE-19:
//   Deterministic Union-Find physics island partitioner (`src/game/physics/PhysicsIslandSolver.h`)
//   and concurrent isolated-island solve parity under `idJobSystem`.

#include "src/game/physics/PhysicsIslandSolver.h"
#include "src/framework/ParallelJobSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define TEST_REQUIRE( cond ) \
	do { \
		if ( !( cond ) ) { \
			std::fprintf( stderr, "TEST_REQUIRE FAILED (%s:%d): %s\n", __FILE__, __LINE__, #cond ); \
			std::exit( 1 ); \
		} \
	} while ( 0 )

namespace {

using openq4::physics::IslandBodyDesc;
using openq4::physics::IslandPartitionResult;
using openq4::physics::PartitionPhysicsIslands;

static IslandBodyDesc MakeBox( int32_t entNum, float cx, float cy, float cz, float halfExtent, int32_t instanceId = 0 ) {
	IslandBodyDesc d;
	d.entityNum = entNum;
	d.instanceId = instanceId;
	d.boundsMin[0] = cx - halfExtent;
	d.boundsMin[1] = cy - halfExtent;
	d.boundsMin[2] = cz - halfExtent;
	d.boundsMax[0] = cx + halfExtent;
	d.boundsMax[1] = cy + halfExtent;
	d.boundsMax[2] = cz + halfExtent;
	return d;
}

static void TestPartitionEdgeCasesAndTopologies() {
	IslandPartitionResult out;

	// Empty / null
	PartitionPhysicsIslands( nullptr, 0, out );
	TEST_REQUIRE( out.islands.empty() && out.isolatedIndices.empty() && out.coupledIndices.empty() );

	// Single body -> 1 isolated island
	IslandBodyDesc one = MakeBox( 12, 0, 0, 0, 16 );
	PartitionPhysicsIslands( &one, 1, out );
	TEST_REQUIRE( out.islands.size() == 1 );
	TEST_REQUIRE( out.isolatedIndices.size() == 1 && out.isolatedIndices[0] == 0 );
	TEST_REQUIRE( out.coupledIndices.empty() );

	// 32 disconnected ragdolls/crates -> 32 size-1 isolated islands sorted deterministically.
	std::vector<IslandBodyDesc> scattered;
	for ( int i = 0; i < 32; ++i ) {
		// Intentionally reverse entityNums to verify deterministic ascending ordering.
		scattered.push_back( MakeBox( 500 - i * 3, static_cast<float>( i * 200 ), 0.0f, 0.0f, 20.0f ) );
	}
	PartitionPhysicsIslands( scattered.data(), static_cast<int32_t>( scattered.size() ), out );
	TEST_REQUIRE( out.islands.size() == 32 );
	TEST_REQUIRE( out.isolatedIndices.size() == 32 );
	TEST_REQUIRE( out.coupledIndices.empty() );
	for ( size_t i = 1; i < out.islands.size(); ++i ) {
		TEST_REQUIRE( out.islands[i - 1].minEntityNum < out.islands[i].minEntityNum );
	}

	// Vertical stack of 6 overlapping crates -> 1 coupled island of size 6, 0 isolated.
	std::vector<IslandBodyDesc> stack;
	for ( int i = 0; i < 6; ++i ) {
		stack.push_back( MakeBox( 100 + i, 0.0f, 0.0f, static_cast<float>( i * 30 ), 18.0f ) );
	}
	PartitionPhysicsIslands( stack.data(), static_cast<int32_t>( stack.size() ), out );
	TEST_REQUIRE( out.islands.size() == 1 );
	TEST_REQUIRE( out.islands[0].bodyIndices.size() == 6 );
	TEST_REQUIRE( out.isolatedIndices.empty() );
	TEST_REQUIRE( out.coupledIndices.size() == 6 );

	// Transitive chain A-B-C-D via AABB overlap -> single island.
	IslandBodyDesc chain[4] = {
		MakeBox( 40, 0, 0, 0, 15 ),
		MakeBox( 10, 25, 0, 0, 15 ),
		MakeBox( 30, 50, 0, 0, 15 ),
		MakeBox( 20, 75, 0, 0, 15 )
	};
	PartitionPhysicsIslands( chain, 4, out );
	TEST_REQUIRE( out.islands.size() == 1 );
	TEST_REQUIRE( out.islands[0].minEntityNum == 10 );
	TEST_REQUIRE( chain[out.islands[0].bodyIndices[0]].entityNum == 10 );
	TEST_REQUIRE( chain[out.islands[0].bodyIndices[1]].entityNum == 20 );
	TEST_REQUIRE( chain[out.islands[0].bodyIndices[2]].entityNum == 30 );
	TEST_REQUIRE( chain[out.islands[0].bodyIndices[3]].entityNum == 40 );

	// Non-overlapping bodies sharing a common sleeping neighbor (entity 777) MUST merge!
	IslandBodyDesc sharedSleeper[3] = {
		MakeBox( 1, 0, 0, 0, 10 ),
		MakeBox( 2, 500, 0, 0, 10 ),
		MakeBox( 3, 1000, 0, 0, 10 )
	};
	sharedSleeper[0].AddNeighbor( 777 );
	sharedSleeper[1].AddNeighbor( 777 );
	PartitionPhysicsIslands( sharedSleeper, 3, out );
	TEST_REQUIRE( out.islands.size() == 2 );
	TEST_REQUIRE( out.isolatedIndices.size() == 1 && sharedSleeper[out.isolatedIndices[0]].entityNum == 3 );
	TEST_REQUIRE( out.coupledIndices.size() == 2 );

	// Cross-instance isolation: identical coordinates in different MP instances stay disjoint!
	IslandBodyDesc instances[2] = {
		MakeBox( 10, 0, 0, 0, 20, 0 ),
		MakeBox( 20, 0, 0, 0, 20, 1 )
	};
	instances[0].AddNeighbor( 500 );
	instances[1].AddNeighbor( 500 );
	PartitionPhysicsIslands( instances, 2, out );
	TEST_REQUIRE( out.islands.size() == 2 );
	TEST_REQUIRE( out.isolatedIndices.size() == 2 );

	// forceSerial projectile barrier overlapping body 0 forces body 0 serial, leaving body 1 isolated.
	IslandBodyDesc barrierTest[3] = {
		MakeBox( 10, 0, 0, 0, 16 ),
		MakeBox( 20, 200, 0, 0, 16 ),
		MakeBox( 30, 10, 0, 0, 16 )	// projectile barrier overlapping body 0
	};
	barrierTest[2].forceSerial = true;
	PartitionPhysicsIslands( barrierTest, 3, out );
	TEST_REQUIRE( out.isolatedIndices.size() == 1 && barrierTest[out.isolatedIndices[0]].entityNum == 20 );
	TEST_REQUIRE( out.coupledIndices.size() == 2 );

	// Neighbor-overflow safety: exceeding MAX_NEIGHBORS must conservatively forceSerial.
	IslandBodyDesc overflowBody = MakeBox( 900, 5000, 0, 0, 16 );
	for ( int n = 1; n <= IslandBodyDesc::MAX_NEIGHBORS + 3; ++n ) {
		overflowBody.AddNeighbor( n );
	}
	TEST_REQUIRE( overflowBody.forceSerial );
	PartitionPhysicsIslands( &overflowBody, 1, out );
	TEST_REQUIRE( out.isolatedIndices.empty() && out.coupledIndices.size() == 1 );

	// Permutation invariance: shuffling input produces identical entityNum island sets & ordering.
	std::vector<IslandBodyDesc> perm = {
		MakeBox( 5, 0, 0, 0, 12 ),
		MakeBox( 15, 20, 0, 0, 12 ),
		MakeBox( 25, 300, 0, 0, 12 ),
		MakeBox( 35, 600, 0, 0, 12 ),
		MakeBox( 45, 610, 0, 0, 12 )
	};
	IslandPartitionResult refOut;
	PartitionPhysicsIslands( perm.data(), static_cast<int32_t>( perm.size() ), refOut );
	std::reverse( perm.begin(), perm.end() );
	IslandPartitionResult revOut;
	PartitionPhysicsIslands( perm.data(), static_cast<int32_t>( perm.size() ), revOut );
	TEST_REQUIRE( refOut.islands.size() == revOut.islands.size() );
	for ( size_t i = 0; i < refOut.islands.size(); ++i ) {
		TEST_REQUIRE( refOut.islands[i].minEntityNum == revOut.islands[i].minEntityNum );
		TEST_REQUIRE( refOut.islands[i].bodyIndices.size() == revOut.islands[i].bodyIndices.size() );
	}
}

static void TestParallelIsolatedIslandSolveParity() {
	struct SimBody {
		int32_t entNum;
		float pos[3];
		float vel[3];
	};

	const int kBodies = 64;
	std::vector<SimBody> serialBodies( static_cast<size_t>( kBodies ) );
	std::vector<SimBody> parallelBodies( static_cast<size_t>( kBodies ) );
	for ( int i = 0; i < kBodies; ++i ) {
		SimBody b{};
		b.entNum = 10 + i;
		// Place 48 bodies well separated and 16 in 4 overlapping stacks of 4.
		if ( i < 48 ) {
			b.pos[0] = static_cast<float>( i * 128 );
			b.pos[1] = 0.0f;
			b.pos[2] = 64.0f + static_cast<float>( i % 5 ) * 4.0f;
		} else {
			const int s = ( i - 48 ) / 4;
			const int h = ( i - 48 ) % 4;
			b.pos[0] = static_cast<float>( s * 256 );
			b.pos[1] = 512.0f;
			b.pos[2] = static_cast<float>( h * 20 );
		}
		b.vel[0] = static_cast<float>( ( i % 7 ) - 3 ) * 5.0f;
		b.vel[1] = 0.0f;
		b.vel[2] = -20.0f;
		serialBodies[static_cast<size_t>( i )] = b;
		parallelBodies[static_cast<size_t>( i )] = b;
	}

	auto stepOne = []( SimBody &b ) {
		const float dt = 1.0f / 60.0f;
		b.vel[2] -= 1066.0f * dt;
		b.pos[0] += b.vel[0] * dt;
		b.pos[1] += b.vel[1] * dt;
		b.pos[2] += b.vel[2] * dt;
		if ( b.pos[2] < 0.0f ) {
			b.pos[2] = 0.0f;
			b.vel[2] = -b.vel[2] * 0.35f;
			b.vel[0] *= 0.85f;
		}
	};

	idJobSystem jobSys;
	idJobSystemConfig jcfg;
	jcfg.workerThreads = 8;
	jcfg.foregroundWorkers = 6;
	jcfg.backgroundWorkers = 2;
	jcfg.synchronous = false;
	TEST_REQUIRE( jobSys.Initialize( jcfg ) );
	TEST_REQUIRE( jobSys.GetWorkerThreadCountForLane( idJobLane::FOREGROUND ) >= 4 );

	for ( int frame = 0; frame < 60; ++frame ) {
		for ( int i = 0; i < kBodies; ++i ) {
			stepOne( serialBodies[static_cast<size_t>( i )] );
		}

		std::vector<IslandBodyDesc> descs( static_cast<size_t>( kBodies ) );
		for ( int i = 0; i < kBodies; ++i ) {
			const SimBody &b = parallelBodies[static_cast<size_t>( i )];
			descs[static_cast<size_t>( i )] = MakeBox( b.entNum, b.pos[0], b.pos[1], b.pos[2], 14.0f );
		}
		IslandPartitionResult part;
		PartitionPhysicsIslands( descs.data(), kBodies, part );
		TEST_REQUIRE( part.isolatedIndices.size() >= 40 );

		struct JobCtx {
			std::vector<SimBody> *bodies;
			const std::vector<int32_t> *isolated;
		};
		JobCtx ctx{ &parallelBodies, &part.isolatedIndices };
		auto jobFn = []( const idFrameJobContext &jctx ) {
			JobCtx *c = static_cast<JobCtx *>( jctx.data );
			for ( int k = jctx.rangeStart; k < jctx.rangeEnd; ++k ) {
				const int32_t idx = ( *c->isolated )[static_cast<size_t>( k )];
				SimBody &b = ( *c->bodies )[static_cast<size_t>( idx )];
				const float dt = 1.0f / 60.0f;
				b.vel[2] -= 1066.0f * dt;
				b.pos[0] += b.vel[0] * dt;
				b.pos[1] += b.vel[1] * dt;
				b.pos[2] += b.vel[2] * dt;
				if ( b.pos[2] < 0.0f ) {
					b.pos[2] = 0.0f;
					b.vel[2] = -b.vel[2] * 0.35f;
					b.vel[0] *= 0.85f;
				}
			}
		};
		jobSys.ParallelForFrame( static_cast<int>( part.isolatedIndices.size() ), jobFn, &ctx, 4, idJobLane::FOREGROUND );
		for ( int32_t idx : part.coupledIndices ) {
			stepOne( parallelBodies[static_cast<size_t>( idx )] );
		}

		for ( int i = 0; i < kBodies; ++i ) {
			for ( int a = 0; a < 3; ++a ) {
				TEST_REQUIRE( serialBodies[static_cast<size_t>( i )].pos[a] == parallelBodies[static_cast<size_t>( i )].pos[a] );
				TEST_REQUIRE( serialBodies[static_cast<size_t>( i )].vel[a] == parallelBodies[static_cast<size_t>( i )].vel[a] );
			}
		}
	}

	jobSys.Shutdown( idJobShutdownMode::DRAIN );
}

} // namespace

int main() {
	TestPartitionEdgeCasesAndTopologies();
	TestParallelIsolatedIslandSolveParity();
	std::printf( "PhysicsIslandSolverTest PASS (union-find topologies + barriers + cross-instance + 8-thread bit-exact parity)\n" );
	return 0;
}
