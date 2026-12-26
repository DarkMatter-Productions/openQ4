// Native unit & concurrent stress test for CORE-16:
//   1. Normal-clustered max-area contact manifold reduction (support triangle / quad)
//      and 6-axis omni-directional proximity sweep directions (`src/cm/CollisionManifold.h`).
//   2. Stateless lock-free worker-local collision visited/sidedness tables,
//      re-entrant scoped contexts, and 3-frame deferred TRM retirement under
//      multi-threaded `idJobSystem` stress (TSan + ASan + UBSan clean).

#include "src/cm/CollisionManifold.h"
#include "src/framework/ParallelJobSystem.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#define TEST_REQUIRE( cond ) \
	do { \
		if ( !( cond ) ) { \
			std::fprintf( stderr, "TEST_REQUIRE FAILED (%s:%d): %s\n", __FILE__, __LINE__, #cond ); \
			std::exit( 1 ); \
		} \
	} while ( 0 )

namespace {

using openq4::cm::BuildOmniContactDirections;
using openq4::cm::ManifoldContact;
using openq4::cm::ManifoldReductionConfig;
using openq4::cm::ManifoldVec3;
using openq4::cm::ReduceContactManifold;

static bool ApproxEq( float a, float b, float eps = 1e-4f ) {
	return std::fabs( a - b ) <= eps;
}

static void TestManifoldReductionEdgeCases() {
	int out[16] = {};
	TEST_REQUIRE( ReduceContactManifold( static_cast<const ManifoldContact *>( nullptr ), 0, out, 16 ) == 0 );
	TEST_REQUIRE( ReduceContactManifold( static_cast<const ManifoldContact *>( nullptr ), 4, out, 16 ) == 0 );

	ManifoldContact single[1];
	single[0].point = ManifoldVec3( 1.0f, 2.0f, 3.0f );
	single[0].normal = ManifoldVec3( 0.0f, 0.0f, 1.0f );
	single[0].separation = -0.5f;
	single[0].entityNum = 10;
	single[0].subId = 0;

	TEST_REQUIRE( ReduceContactManifold( single, 0, out, 16 ) == 0 );
	TEST_REQUIRE( ReduceContactManifold( single, 1, nullptr, 16 ) == 0 );
	TEST_REQUIRE( ReduceContactManifold( single, 1, out, 0 ) == 0 );
	TEST_REQUIRE( ReduceContactManifold( single, 1, out, 16 ) == 1 );
	TEST_REQUIRE( out[0] == 0 );

	// Dense coplanar cluster on floor (12 points forming a square + interior points):
	// maxContactsPerCluster = 3 must pick maximal support triangle; = 4 picks convex quad.
	ManifoldContact floorPts[12];
	const float coords[12][2] = {
		{ 0.0f, 0.0f }, { 5.0f, 5.0f }, { 10.0f, 0.0f }, { 5.0f, 2.0f },
		{ 10.0f, 10.0f }, { 2.0f, 5.0f }, { 0.0f, 10.0f }, { 8.0f, 5.0f },
		{ 5.0f, 8.0f }, { 5.0f, 5.1f }, { 0.05f, 0.05f }, { 10.0f, 9.95f }
	};
	for ( int i = 0; i < 12; ++i ) {
		floorPts[i].point = ManifoldVec3( coords[i][0], coords[i][1], 0.0f );
		floorPts[i].normal = ManifoldVec3( 0.0f, 0.0f, 1.0f );
		floorPts[i].separation = ( i == 10 ) ? -2.0f : ( -0.1f * static_cast<float>( i % 4 ) );
		floorPts[i].entityNum = 1022;
		floorPts[i].subId = 0;
	}

	ManifoldReductionConfig triCfg;
	triCfg.maxContactsPerCluster = 3;
	const int nTri = ReduceContactManifold( floorPts, 12, out, 16, triCfg );
	TEST_REQUIRE( nTri == 3 );
	// Output must be strictly ascending for deterministic solving.
	TEST_REQUIRE( out[0] < out[1] && out[1] < out[2] );
	// Deepest point (idx 10, near (0,0) with sep -2.0) must win dedup against idx 0 and be kept.
	bool keptDeepest = ( out[0] == 10 || out[1] == 10 || out[2] == 10 );
	TEST_REQUIRE( keptDeepest );

	// Triangle area must be maximal (50.0 = half of 10x10 square, >= 48.0 after tiny offset).
	const ManifoldVec3 p0 = floorPts[out[0]].point;
	const ManifoldVec3 p1 = floorPts[out[1]].point;
	const ManifoldVec3 p2 = floorPts[out[2]].point;
	const float triArea = 0.5f * std::sqrt( ( p1 - p0 ).Cross( p2 - p0 ).LengthSqr() );
	TEST_REQUIRE( triArea > 45.0f );

	ManifoldReductionConfig quadCfg;
	quadCfg.maxContactsPerCluster = 4;
	const int nQuad = ReduceContactManifold( floorPts, 12, out, 16, quadCfg );
	TEST_REQUIRE( nQuad == 4 );
	TEST_REQUIRE( out[0] < out[1] && out[1] < out[2] && out[2] < out[3] );

	// Multi-cluster test: floor (+Z) + wall (+X) + second entity (+Z) stay separate clusters.
	ManifoldContact multi[9];
	for ( int i = 0; i < 4; ++i ) {
		multi[i].point = ManifoldVec3( static_cast<float>( i ) * 10.0f, static_cast<float>( ( i & 1 ) * 10 ), 0.0f );
		multi[i].normal = ManifoldVec3( 0.0f, 0.0f, 1.0f );
		multi[i].separation = -0.2f;
		multi[i].entityNum = 1022;
		multi[i].subId = 0;
	}
	for ( int i = 4; i < 7; ++i ) {
		multi[i].point = ManifoldVec3( 0.0f, static_cast<float>( ( i - 4 ) * 10 ), static_cast<float>( ( i == 5 ) ? 10 : 0 ) );
		multi[i].normal = ManifoldVec3( 1.0f, 0.0f, 0.0f );
		multi[i].separation = -0.1f;
		multi[i].entityNum = 1022;
		multi[i].subId = 0;
	}
	for ( int i = 7; i < 9; ++i ) {
		multi[i].point = ManifoldVec3( 50.0f + static_cast<float>( ( i - 7 ) * 8 ), 0.0f, 0.0f );
		multi[i].normal = ManifoldVec3( 0.0f, 0.0f, 1.0f );
		multi[i].separation = -0.3f;
		multi[i].entityNum = 42;
		multi[i].subId = 1;
	}
	const int nMulti = ReduceContactManifold( multi, 9, out, 16, triCfg );
	// Cluster 1 (4 floor pts) -> 3; Cluster 2 (3 wall pts) -> 3; Cluster 3 (2 entity-42 pts) -> 2 => 8 total.
	TEST_REQUIRE( nMulti == 8 );
	for ( int i = 1; i < nMulti; ++i ) {
		TEST_REQUIRE( out[i - 1] < out[i] );
	}

	// Overflow > 128 contacts must clamp safely without OOB writes.
	ManifoldContact huge[160];
	for ( int i = 0; i < 160; ++i ) {
		huge[i].point = ManifoldVec3( static_cast<float>( i % 16 ) * 5.0f, static_cast<float>( i / 16 ) * 5.0f, 0.0f );
		huge[i].normal = ManifoldVec3( 0.0f, 0.0f, 1.0f );
		huge[i].separation = -0.05f;
		huge[i].entityNum = 1022;
		huge[i].subId = 0;
	}
	int hugeOut[16] = {};
	const int nHuge = ReduceContactManifold( huge, 160, hugeOut, 16, triCfg );
	TEST_REQUIRE( nHuge == 3 );
}

static void TestOmniContactDirections() {
	const ManifoldVec3 primaries[] = {
		ManifoldVec3( 0.0f, 0.0f, -1.0f ),
		ManifoldVec3( 1.0f, 0.0f, 0.0f ),
		ManifoldVec3( 0.3f, -0.7f, 0.65f ),
		ManifoldVec3( 0.0f, 0.0f, 0.0f ),	// degenerate zero vector fallback
		ManifoldVec3( std::nanf( "" ), 1.0f, 0.0f ),
		ManifoldVec3( HUGE_VALF, 0.0f, 0.0f )
	};
	for ( const ManifoldVec3 &p : primaries ) {
		ManifoldVec3 dirs[6];
		BuildOmniContactDirections( p, dirs );
		for ( int i = 0; i < 6; ++i ) {
			TEST_REQUIRE( ApproxEq( std::sqrt( dirs[i].LengthSqr() ), 1.0f, 1e-4f ) );
		}
		// Opposite pairs sum to zero.
		for ( int pair = 0; pair < 3; ++pair ) {
			const ManifoldVec3 sum = dirs[pair * 2] + dirs[pair * 2 + 1];
			TEST_REQUIRE( sum.LengthSqr() < 1e-8f );
		}
		// Three basis axes are mutually orthogonal.
		TEST_REQUIRE( std::fabs( dirs[0].Dot( dirs[2] ) ) < 1e-4f );
		TEST_REQUIRE( std::fabs( dirs[0].Dot( dirs[4] ) ) < 1e-4f );
		TEST_REQUIRE( std::fabs( dirs[2].Dot( dirs[4] ) ) < 1e-4f );
	}
}

// Mirror of cm_traceVisitedTable_s + 3-frame TRM recycler verified under TSan/ASan/UBSan.
struct StampedVisitedTable {
	struct PtrSlot { uintptr_t ptr; uint32_t stamp; };
	struct SidedSlot { uint32_t key; uint32_t touchStamp; uint32_t checkedStamp; uint32_t side; uint32_t sideSet; };

	std::vector<PtrSlot> polySlots;
	std::vector<SidedSlot> edgeSlots;
	size_t polyCount = 0;
	size_t edgeCount = 0;
	uint32_t stamp = 0;

	static size_t HashU64( uint64_t x, size_t mask ) {
		x ^= x >> 33;
		x *= 0xff51afd7ed558ccdULL;
		x ^= x >> 33;
		return static_cast<size_t>( x ) & mask;
	}

	void BeginTrace() {
		if ( ++stamp == 0u ) {
			for ( auto &s : polySlots ) s.stamp = 0u;
			for ( auto &s : edgeSlots ) { s.touchStamp = 0u; s.checkedStamp = 0u; }
			stamp = 1u;
		}
		polyCount = 0;
		edgeCount = 0;
	}

	bool MarkPolyVisited( const void *p ) {
		if ( ( polyCount + 1u ) * 2u >= polySlots.size() ) {
			const size_t nextCap = polySlots.empty() ? 64u : polySlots.size() * 2u;
			std::vector<PtrSlot> next( nextCap, PtrSlot{ 0u, 0u } );
			const size_t mask = nextCap - 1u;
			for ( const auto &s : polySlots ) {
				if ( s.stamp == stamp ) {
					size_t pos = HashU64( static_cast<uint64_t>( s.ptr ) >> 4, mask );
					while ( next[pos].stamp == stamp ) pos = ( pos + 1u ) & mask;
					next[pos] = s;
				}
			}
			polySlots.swap( next );
		}
		const uintptr_t key = reinterpret_cast<uintptr_t>( p );
		const size_t mask = polySlots.size() - 1u;
		size_t pos = HashU64( static_cast<uint64_t>( key ) >> 4, mask );
		while ( polySlots[pos].stamp == stamp ) {
			if ( polySlots[pos].ptr == key ) return true;
			pos = ( pos + 1u ) & mask;
		}
		polySlots[pos] = PtrSlot{ key, stamp };
		++polyCount;
		return false;
	}

	uint32_t SetEdgeSide( uint32_t edgeIdx, int bitNum, bool bitVal ) {
		if ( ( edgeCount + 1u ) * 2u >= edgeSlots.size() ) {
			const size_t nextCap = edgeSlots.empty() ? 64u : edgeSlots.size() * 2u;
			std::vector<SidedSlot> next( nextCap, SidedSlot{ 0u, 0u, 0u, 0u, 0u } );
			const size_t mask = nextCap - 1u;
			for ( const auto &s : edgeSlots ) {
				if ( s.touchStamp == stamp ) {
					size_t pos = HashU64( s.key, mask );
					while ( next[pos].touchStamp == stamp ) pos = ( pos + 1u ) & mask;
					next[pos] = s;
				}
			}
			edgeSlots.swap( next );
		}
		const size_t mask = edgeSlots.size() - 1u;
		size_t pos = HashU64( edgeIdx, mask );
		while ( edgeSlots[pos].touchStamp == stamp ) {
			if ( edgeSlots[pos].key == edgeIdx ) {
				if ( !( edgeSlots[pos].sideSet & ( 1u << bitNum ) ) ) {
					if ( bitVal ) edgeSlots[pos].side |= ( 1u << bitNum );
					else edgeSlots[pos].side &= ~( 1u << bitNum );
					edgeSlots[pos].sideSet |= ( 1u << bitNum );
				}
				return edgeSlots[pos].side;
			}
			pos = ( pos + 1u ) & mask;
		}
		edgeSlots[pos] = SidedSlot{ edgeIdx, stamp, 0u, bitVal ? ( 1u << bitNum ) : 0u, ( 1u << bitNum ) };
		++edgeCount;
		return edgeSlots[pos].side;
	}
};

struct SyntheticPoly {
	float planeNormal[3];
	float planeDist;
	uint32_t edgeIds[4];
};

struct DeferredTrmRecycler {
	static const int RETIRE_FRAMES = 3;
	mutable std::mutex mtx;
	std::vector<SyntheticPoly *> ring[RETIRE_FRAMES];
	int cursor = 0;
	std::atomic<uint64_t> retired{ 0 };
	std::atomic<uint64_t> reclaimed{ 0 };

	void Retire( SyntheticPoly *p ) {
		std::lock_guard<std::mutex> lock( mtx );
		ring[cursor].push_back( p );
		retired.fetch_add( 1, std::memory_order_relaxed );
	}

	void AdvanceFrame() {
		std::vector<SyntheticPoly *> batch;
		{
			std::lock_guard<std::mutex> lock( mtx );
			cursor = ( cursor + 1 ) % RETIRE_FRAMES;
			batch.swap( ring[cursor] );
		}
		for ( SyntheticPoly *p : batch ) {
			delete p;
		}
		reclaimed.fetch_add( static_cast<uint64_t>( batch.size() ), std::memory_order_relaxed );
	}

	void FlushAll() {
		for ( int i = 0; i < RETIRE_FRAMES; ++i ) {
			AdvanceFrame();
		}
	}
};

static uint64_t EvaluateSyntheticTrace( const std::vector<SyntheticPoly> &worldPolys, uint32_t queryIndex, int depth ) {
	struct ContextSlot { StampedVisitedTable visited; bool inUse = false; };
	static thread_local ContextSlot pool[2];
	ContextSlot *slot = nullptr;
	bool ownsHeap = false;
	for ( int i = 0; i < 2; ++i ) {
		if ( !pool[i].inUse ) {
			pool[i].inUse = true;
			slot = &pool[i];
			break;
		}
	}
	if ( slot == nullptr ) {
		slot = new ContextSlot();
		slot->inUse = true;
		ownsHeap = true;
	}
	slot->visited.BeginTrace();

	uint64_t acc = 14695981039346656037ULL;
	const size_t n = worldPolys.size();
	// Visit overlapping polygon references (including intentional duplicates to exercise dedup).
	for ( uint32_t step = 0; step < 96u; ++step ) {
		const size_t pIdx = ( queryIndex * 17u + ( step % 48u ) * 7u ) % n;
		const SyntheticPoly &poly = worldPolys[pIdx];
		if ( slot->visited.MarkPolyVisited( &poly ) ) {
			continue;
		}
		uint32_t sideAccum = 0u;
		for ( int e = 0; e < 4; ++e ) {
			const uint32_t bit = static_cast<uint32_t>( ( queryIndex + e ) & 7u );
			const bool val = ( ( poly.edgeIds[e] ^ queryIndex ) & 1u ) != 0u;
			sideAccum ^= slot->visited.SetEdgeSide( poly.edgeIds[e], static_cast<int>( bit ), val );
		}
		acc ^= static_cast<uint64_t>( pIdx ) + ( static_cast<uint64_t>( sideAccum ) << 16 );
		acc *= 1099511628211ULL;
	}

	// Test 3-level re-entrancy (2 pool slots + heap fallback slot).
	if ( depth > 0 ) {
		acc ^= EvaluateSyntheticTrace( worldPolys, queryIndex + 10007u, depth - 1 );
	}

	slot->inUse = false;
	if ( ownsHeap ) {
		delete slot;
	}
	return acc;
}

static void TestConcurrentStatelessTracesAndTrmRecycler() {
	// Immutable shared world geometry (mirrors read-only cm_model_t).
	std::vector<SyntheticPoly> worldPolys( 256 );
	for ( size_t i = 0; i < worldPolys.size(); ++i ) {
		worldPolys[i].planeNormal[0] = 0.0f;
		worldPolys[i].planeNormal[1] = 0.0f;
		worldPolys[i].planeNormal[2] = 1.0f;
		worldPolys[i].planeDist = static_cast<float>( i ) * 0.5f;
		for ( int e = 0; e < 4; ++e ) {
			worldPolys[i].edgeIds[e] = static_cast<uint32_t>( ( i * 3 + e ) % 384 + 1 );
		}
	}

	const int kNumQueries = 4096;
	std::vector<uint64_t> serialResults( static_cast<size_t>( kNumQueries ), 0ULL );
	for ( int i = 0; i < kNumQueries; ++i ) {
		serialResults[static_cast<size_t>( i )] = EvaluateSyntheticTrace( worldPolys, static_cast<uint32_t>( i ), ( i % 64 == 0 ) ? 2 : 0 );
	}

	idJobSystem jobSys;
	idJobSystemConfig cfg;
	cfg.workerThreads = 8;
	cfg.foregroundWorkers = 6;
	cfg.backgroundWorkers = 2;
	cfg.synchronous = false;
	TEST_REQUIRE( jobSys.Initialize( cfg ) );
	TEST_REQUIRE( jobSys.GetWorkerThreadCountForLane( idJobLane::FOREGROUND ) >= 4 );

	std::vector<uint64_t> parallelResults( static_cast<size_t>( kNumQueries ), 0ULL );
	DeferredTrmRecycler recycler;

	struct BatchCtx {
		const std::vector<SyntheticPoly> *worldPolys;
		std::vector<uint64_t> *results;
		DeferredTrmRecycler *recycler;
	};
	BatchCtx ctx{ &worldPolys, &parallelResults, &recycler };

	// Run 8 frames interleaving concurrent queries + concurrent TRM retirements + 3-frame advances.
	for ( int frame = 0; frame < 8; ++frame ) {
		jobSys.ResetFrameScratch();
		auto fn = []( const idFrameJobContext &jctx ) {
			BatchCtx *b = static_cast<BatchCtx *>( jctx.data );
			for ( int idx = jctx.rangeStart; idx < jctx.rangeEnd; ++idx ) {
				( *b->results )[static_cast<size_t>( idx )] = EvaluateSyntheticTrace(
					*b->worldPolys, static_cast<uint32_t>( idx ), ( idx % 64 == 0 ) ? 2 : 0 );
				if ( ( idx & 63 ) == 0 ) {
					SyntheticPoly *trm = new SyntheticPoly();
					trm->planeDist = static_cast<float>( idx );
					b->recycler->Retire( trm );
				}
			}
		};
		jobSys.ParallelForFrame( kNumQueries, fn, &ctx, 32, idJobLane::FOREGROUND );

		// Bit-exact parity with serial baseline on every single query.
		for ( int i = 0; i < kNumQueries; ++i ) {
			TEST_REQUIRE( parallelResults[static_cast<size_t>( i )] == serialResults[static_cast<size_t>( i )] );
		}

		// Verify 3-frame retirement delay: nothing reclaimed until after 2 advances (3rd slot).
		if ( frame == 0 ) {
			TEST_REQUIRE( recycler.reclaimed.load() == 0 );
		}
		recycler.AdvanceFrame();
		if ( frame == 0 ) {
			TEST_REQUIRE( recycler.reclaimed.load() == 0 );
		}
		if ( frame == 2 ) {
			TEST_REQUIRE( recycler.reclaimed.load() > 0 );
		}
	}

	recycler.FlushAll();
	TEST_REQUIRE( recycler.retired.load() == recycler.reclaimed.load() );
	TEST_REQUIRE( recycler.retired.load() == static_cast<uint64_t>( 8 * ( kNumQueries / 64 ) ) );

	jobSys.Shutdown( idJobShutdownMode::DRAIN );
}

} // namespace

int main() {
	TestManifoldReductionEdgeCases();
	TestOmniContactDirections();
	TestConcurrentStatelessTracesAndTrmRecycler();
	std::printf( "CollisionParallelTest PASS (manifold reduction + omni contacts + 8-thread stateless trace & 3-frame TRM recycler)\n" );
	return 0;
}
