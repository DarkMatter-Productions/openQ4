// Native unit & concurrent stress test for CORE-16:
//   Quantized frame-throttled LRU deferred AI/bot LOS visibility cache
//   and AAS-masked 8x8 visibility grid (`src/game/ai/AIVisibilityCache.cpp`).

#include "src/game/ai/AIVisibilityCache.h"
#include "src/framework/ParallelJobSystem.h"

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

using namespace openq4::ai;

static void TestQuantizationAndKeyDisambiguation() {
	const VisCacheKey k0 = MakeQuantizedVisKey( VisVec3( 1.0f, 2.0f, 3.0f ), VisVec3( 100.0f, 200.0f, 50.0f ), 16.0f, 1, -1 );
	const VisCacheKey k1 = MakeQuantizedVisKey( VisVec3( 15.9f, 15.9f, 15.9f ), VisVec3( 111.9f, 207.9f, 63.9f ), 16.0f, 1, -1 );
	TEST_REQUIRE( k0 == k1 );
	TEST_REQUIRE( HashVisCacheKey( k0 ) == HashVisCacheKey( k1 ) );

	// Crossing a cell boundary (16.0) changes the quantized key.
	const VisCacheKey k2 = MakeQuantizedVisKey( VisVec3( 16.1f, 2.0f, 3.0f ), VisVec3( 100.0f, 200.0f, 50.0f ), 16.0f, 1, -1 );
	TEST_REQUIRE( !( k0 == k2 ) );

	// Negative coordinates floor consistently (not truncate toward zero).
	const VisCacheKey kn0 = MakeQuantizedVisKey( VisVec3( -0.1f, 0.0f, 0.0f ), VisVec3( 0.0f, 0.0f, 0.0f ), 16.0f, 1, -1 );
	const VisCacheKey kn1 = MakeQuantizedVisKey( VisVec3( 0.1f, 0.0f, 0.0f ), VisVec3( 0.0f, 0.0f, 0.0f ), 16.0f, 1, -1 );
	TEST_REQUIRE( kn0.fromX == -1 && kn1.fromX == 0 );
	TEST_REQUIRE( !( kn0 == kn1 ) );

	// Different masks / passEntityKeys (instance isolation) must never alias.
	const VisCacheKey km = MakeQuantizedVisKey( VisVec3( 1.0f, 2.0f, 3.0f ), VisVec3( 100.0f, 200.0f, 50.0f ), 16.0f, 2, -1 );
	const VisCacheKey kp = MakeQuantizedVisKey( VisVec3( 1.0f, 2.0f, 3.0f ), VisVec3( 100.0f, 200.0f, 50.0f ), 16.0f, 1, -2 );
	TEST_REQUIRE( !( k0 == km ) );
	TEST_REQUIRE( !( k0 == kp ) );

	// Non-finite inputs must not crash or produce UB.
	const float nanVal = std::nanf( "" );
	const VisCacheKey knan = MakeQuantizedVisKey( VisVec3( nanVal, 1e30f, -1e30f ), VisVec3( 0.0f, 0.0f, 0.0f ), 16.0f, 1, -1 );
	TEST_REQUIRE( knan.fromX == 0 && knan.fromY == 2000000000 && knan.fromZ == -2000000000 );
}

static void TestLRUEvictionTTLAndBudget() {
	VisibilityCache cache;
	VisCacheConfig cfg;
	cfg.capacity = 16;
	cfg.cellSize = 16.0f;
	cfg.ttlFrames = 3;
	cfg.budgetPerFrame = 4;
	cache.Configure( cfg );

	// Fill all 16 slots at frame 10.
	cache.BeginFrame( 10 );
	for ( int i = 0; i < 16; ++i ) {
		cache.Store( VisVec3( static_cast<float>( i * 32 ), 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ),
			1, -1, ( i % 2 ) == 0, ( i % 2 ) == 0 ? 1.0f : 0.4f, i, 10 );
	}
	TEST_REQUIRE( cache.GetEntryCount() == 16 );

	// Touch entry 0 at frame 11 so entry 1 becomes the LRU victim.
	bool vis = false;
	float frac = 0.0f;
	int32_t hitEnt = -1;
	TEST_REQUIRE( cache.Query( VisVec3( 0.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 11, vis, frac, &hitEnt ) == VisLookupStatus::HIT_FRESH );
	TEST_REQUIRE( vis == true && frac == 1.0f && hitEnt == 0 );

	// Insert 17th entry -> must evict entry 1 (NOT entry 0!).
	cache.Store( VisVec3( 9999.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, true, 1.0f, 99, 11 );
	TEST_REQUIRE( cache.GetEntryCount() == 16 );
	TEST_REQUIRE( cache.GetStats().evictions == 1 );
	TEST_REQUIRE( cache.Query( VisVec3( 0.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 11, vis, frac ) == VisLookupStatus::HIT_FRESH );
	TEST_REQUIRE( cache.Query( VisVec3( 32.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 11, vis, frac ) == VisLookupStatus::MISS_SYNC_FALLBACK );

	// TTL check:
	// At frame 13 (age 3 == ttl): still HIT_FRESH.
	TEST_REQUIRE( cache.Query( VisVec3( 64.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 13, vis, frac ) == VisLookupStatus::HIT_FRESH );

	// At frame 14 (age 4 in (ttl, 2*ttl]): HIT_STALE_REFRESH_QUEUED up to budgetPerFrame (4),
	// 5th distinct stale key hits budget cap -> MISS_SYNC_FALLBACK.
	for ( int i = 2; i < 6; ++i ) {
		const VisLookupStatus st = cache.Query( VisVec3( static_cast<float>( i * 32 ), 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 14, vis, frac );
		TEST_REQUIRE( st == VisLookupStatus::HIT_STALE_REFRESH_QUEUED );
	}
	// Duplicate stale query for i==2 must deduplicate and still succeed without consuming extra budget.
	TEST_REQUIRE( cache.Query( VisVec3( 64.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 14, vis, frac ) == VisLookupStatus::HIT_STALE_REFRESH_QUEUED );
	TEST_REQUIRE( cache.GetStats().deduplicated >= 1 );

	// 5th distinct stale entry exceeds budgetPerFrame (4) -> exact sync fallback.
	TEST_REQUIRE( cache.Query( VisVec3( static_cast<float>( 6 * 32 ), 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 14, vis, frac ) == VisLookupStatus::MISS_SYNC_FALLBACK );
	TEST_REQUIRE( cache.GetStats().budgetDrops >= 1 );

	// Beyond 2*ttl (frame 17, age 7 > 6): always MISS_SYNC_FALLBACK.
	TEST_REQUIRE( cache.Query( VisVec3( 64.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 17, vis, frac ) == VisLookupStatus::MISS_SYNC_FALLBACK );

	// Churn evictions well past bucket 3/4 load rebuild threshold (capacity=16 -> buckets=32 -> rebuild at 8 evictions)
	// and verify 1:1 bucket/entry invariants with zero duplicate buckets or lost keys.
	cfg.ttlFrames = 3;
	cache.Configure( cfg );
	for ( int i = 0; i < 128; ++i ) {
		cache.Store( VisVec3( static_cast<float>( i * 32 ), 64.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ),
			1, -1, ( i & 1 ) != 0, 1.0f, i, 30 );
		TEST_REQUIRE( cache.ValidateInvariants() );
	}
	for ( int i = 112; i < 128; ++i ) {
		int32_t h = -1;
		TEST_REQUIRE( cache.Query( VisVec3( static_cast<float>( i * 32 ), 64.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ),
			1, -1, 30, vis, frac, &h ) == VisLookupStatus::HIT_FRESH );
		TEST_REQUIRE( h == i && vis == ( ( i & 1 ) != 0 ) );
	}
	TEST_REQUIRE( cache.ValidateInvariants() );

	// TTL == 0 disables cache completely (always exact sync fallback).
	cfg.ttlFrames = 0;
	cache.Configure( cfg );
	cache.Store( VisVec3( 0.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, true, 1.0f, 0, 20 );
	TEST_REQUIRE( cache.Query( VisVec3( 0.0f, 0.0f, 0.0f ), VisVec3( 0.0f, 100.0f, 0.0f ), 1, -1, 20, vis, frac ) == VisLookupStatus::MISS_SYNC_FALLBACK );
}

static void TestAASMaskedVisibilityGrid8x8() {
	VisibilityGridPool pool;
	const int32_t slot = pool.AcquireOrFindGrid( 0, 100 );
	TEST_REQUIRE( slot >= 0 );
	VisibilityGrid8x8 *grid = pool.GetGridBySlot( slot );
	TEST_REQUIRE( grid != nullptr );

	const VisVec3 targetCenter( 256.0f, 512.0f, 64.0f );
	TEST_REQUIRE( grid->NeedsRefresh( targetCenter, 64.0f, 100, 3 ) );

	grid->targetEntityNum = 0;
	grid->stride = 64.0f;
	grid->center = targetCenter;
	grid->validFrame = 100;
	// Only even cells reachable in AAS; of those, cells divisible by 4 are visible.
	grid->aasValidMask = 0x5555555555555555ULL;
	grid->evaluatedMask = grid->aasValidMask;
	grid->visibleMask = 0x1111111111111111ULL;

	TEST_REQUIRE( !grid->NeedsRefresh( VisVec3( 260.0f, 515.0f, 64.0f ), 64.0f, 102, 3 ) );
	// Moved > 0.35 * 64 (~22.4) -> needs refresh.
	TEST_REQUIRE( grid->NeedsRefresh( VisVec3( 290.0f, 512.0f, 64.0f ), 64.0f, 102, 3 ) );
	// Expired frame -> needs refresh.
	TEST_REQUIRE( grid->NeedsRefresh( targetCenter, 64.0f, 104, 3 ) );

	bool visible = false;
	// Cell 0 (even, div by 4) -> hit, visible = true.
	TEST_REQUIRE( pool.QueryTargetVisibility( 0, grid->CellWorldPos( 0 ), 102, 3, visible ) );
	TEST_REQUIRE( visible == true );
	// Cell 2 (even, not div by 4) -> hit, visible = false.
	TEST_REQUIRE( pool.QueryTargetVisibility( 0, grid->CellWorldPos( 2 ), 102, 3, visible ) );
	TEST_REQUIRE( visible == false );
	// Cell 1 (masked out by AAS) -> miss!
	TEST_REQUIRE( !pool.QueryTargetVisibility( 0, grid->CellWorldPos( 1 ), 102, 3, visible ) );
	// Out of Z tolerance (> 96) -> miss!
	VisVec3 highPos = grid->CellWorldPos( 0 );
	highPos.z += 120.0f;
	TEST_REQUIRE( !pool.QueryTargetVisibility( 0, highPos, 102, 3, visible ) );
	// Out of XY range -> miss!
	TEST_REQUIRE( !pool.QueryTargetVisibility( 0, VisVec3( 256.0f + 400.0f, 512.0f, 64.0f ), 102, 3, visible ) );
	// Expired frame -> miss!
	TEST_REQUIRE( !pool.QueryTargetVisibility( 0, grid->CellWorldPos( 0 ), 105, 3, visible ) );
	TEST_REQUIRE( pool.GetGridHits() == 2 );
	TEST_REQUIRE( pool.GetGridMisses() == 4 );
}

static void TestParallelBatchCommitDeterminism() {
	VisibilityCache serialCache;
	VisibilityCache parallelCache;
	VisCacheConfig cfg;
	cfg.capacity = 512;
	cfg.cellSize = 16.0f;
	cfg.ttlFrames = 3;
	cfg.budgetPerFrame = 512;
	serialCache.Configure( cfg );
	parallelCache.Configure( cfg );

	const int kRays = 384;
	for ( int i = 0; i < kRays; ++i ) {
		const VisVec3 from( static_cast<float>( ( i % 32 ) * 24 ), static_cast<float>( ( i / 32 ) * 24 ), 48.0f );
		const VisVec3 to( 300.0f, 300.0f, 64.0f );
		serialCache.QueueRequest( from, to, 1, -1, -1, false );
		parallelCache.QueueRequest( from, to, 1, -1, -1, false );
	}

	std::vector<VisCacheRequest> sBatch, pBatch;
	serialCache.TakePendingBatch( sBatch );
	parallelCache.TakePendingBatch( pBatch );
	TEST_REQUIRE( sBatch.size() == pBatch.size() && !sBatch.empty() );

	auto evalRay = []( const VisCacheRequest &r ) -> VisCacheResult {
		const float dx = r.to.x - r.from.x;
		const float dy = r.to.y - r.from.y;
		const float d = std::sqrt( dx * dx + dy * dy );
		VisCacheResult res;
		res.visible = ( d < 320.0f && ( static_cast<int>( r.key.fromX + r.key.fromY ) & 3 ) != 0 ) ? 1u : 0u;
		res.fraction = res.visible ? 1.0f : 0.45f;
		res.hitEntityNum = res.visible ? -1 : 1022;
		return res;
	};

	std::vector<VisCacheResult> sRes( sBatch.size() );
	for ( size_t i = 0; i < sBatch.size(); ++i ) {
		sRes[i] = evalRay( sBatch[i] );
	}
	serialCache.CommitBatch( sBatch, sRes, 50 );

	idJobSystem jobSys;
	idJobSystemConfig jcfg;
	jcfg.workerThreads = 8;
	jcfg.foregroundWorkers = 6;
	jcfg.backgroundWorkers = 2;
	jcfg.synchronous = false;
	TEST_REQUIRE( jobSys.Initialize( jcfg ) );
	TEST_REQUIRE( jobSys.GetWorkerThreadCountForLane( idJobLane::FOREGROUND ) >= 4 );

	std::vector<VisCacheResult> pRes( pBatch.size() );
	struct BatchCtx {
		const std::vector<VisCacheRequest> *reqs;
		std::vector<VisCacheResult> *res;
	};
	BatchCtx bctx{ &pBatch, &pRes };
	auto jobFn = []( const idFrameJobContext &ctx ) {
		BatchCtx *b = static_cast<BatchCtx *>( ctx.data );
		for ( int i = ctx.rangeStart; i < ctx.rangeEnd; ++i ) {
			const VisCacheRequest &r = ( *b->reqs )[static_cast<size_t>( i )];
			const float dx = r.to.x - r.from.x;
			const float dy = r.to.y - r.from.y;
			const float d = std::sqrt( dx * dx + dy * dy );
			VisCacheResult out;
			out.visible = ( d < 320.0f && ( static_cast<int>( r.key.fromX + r.key.fromY ) & 3 ) != 0 ) ? 1u : 0u;
			out.fraction = out.visible ? 1.0f : 0.45f;
			out.hitEntityNum = out.visible ? -1 : 1022;
			( *b->res )[static_cast<size_t>( i )] = out;
		}
	};
	jobSys.ParallelForFrame( static_cast<int>( pBatch.size() ), jobFn, &bctx, 8, idJobLane::FOREGROUND );
	parallelCache.CommitBatch( pBatch, pRes, 50 );
	jobSys.Shutdown( idJobShutdownMode::DRAIN );

	for ( size_t i = 0; i < sBatch.size(); ++i ) {
		bool sVis = false, pVis = false;
		float sFrac = 0.0f, pFrac = 0.0f;
		int32_t sEnt = -99, pEnt = -99;
		const VisLookupStatus sSt = serialCache.Query( sBatch[i].from, sBatch[i].to, 1, -1, 51, sVis, sFrac, &sEnt );
		const VisLookupStatus pSt = parallelCache.Query( pBatch[i].from, pBatch[i].to, 1, -1, 51, pVis, pFrac, &pEnt );
		TEST_REQUIRE( sSt == VisLookupStatus::HIT_FRESH && pSt == VisLookupStatus::HIT_FRESH );
		TEST_REQUIRE( sVis == pVis && sFrac == pFrac && sEnt == pEnt );
	}
}

} // namespace

int main() {
	TestQuantizationAndKeyDisambiguation();
	TestLRUEvictionTTLAndBudget();
	TestAASMaskedVisibilityGrid8x8();
	TestParallelBatchCommitDeterminism();
	std::printf( "AIVisibilityCacheTest PASS (quantization + LRU + TTL + budget + 8x8 AAS grid + 8-thread batch parity)\n" );
	return 0;
}
