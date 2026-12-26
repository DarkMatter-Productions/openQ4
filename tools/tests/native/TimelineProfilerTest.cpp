// Native unit & concurrent stress test for CORE-20 and TOOL-06:
//   1. Zero-overhead-when-off guarantee for the lock-free job timeline ring buffer.
//   2. Lock-free multi-worker timeline recording + simultaneous reader snapshots +
//      ClearTimeline() generation invalidation under TSan and ASan+UBSan.
//   3. Chrome/Perfetto Trace Event Format JSON formatting & string escaping.
//   4. Cross-platform core-topology & power-profile scaling (AUTO/PERFORMANCE/
//      BALANCED/POWERSAVE across desktop, hybrid P+E, Steam Deck/handheld, ARM64).
//   5. TOOL-06 DeveloperProfilerMath & WarningSummary::CaptureSnapshot invariants.

#include "src/framework/DeveloperProfilerMath.h"
#include "src/framework/ParallelJobSystem.h"
#include "src/framework/WarningSummary.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define TEST_REQUIRE( cond ) \
	do { \
		if ( !( cond ) ) { \
			std::fprintf( stderr, "TEST_REQUIRE FAILED (%s:%d): %s\n", __FILE__, __LINE__, #cond ); \
			std::exit( 1 ); \
		} \
	} while ( 0 )

namespace {

static void TestZeroOverheadWhenOff() {
	idJobSystem jobs;
	idJobSystemConfig cfg;
	cfg.workerThreads = 4;
	cfg.frameSpinMicroseconds = 10;
	TEST_REQUIRE( jobs.Initialize( cfg ) );
	TEST_REQUIRE( !jobs.IsTimelineEnabled() );

	std::atomic<int> sum( 0 );
	for ( int iter = 0; iter < 50; ++iter ) {
		jobs.ParallelForFrame( 64, []( const idFrameJobContext &ctx ) {
			auto *acc = static_cast<std::atomic<int> *>( ctx.data );
			int local = 0;
			for ( int i = ctx.rangeStart; i < ctx.rangeEnd; ++i ) {
				local += i;
			}
			acc->fetch_add( local, std::memory_order_relaxed );
		}, &sum, 8, idJobLane::FOREGROUND, "SilentWave", JOB_TRACE_CAT_SIM );
	}
	TEST_REQUIRE( sum.load() == 50 * ( 63 * 64 / 2 ) );

	// Timeline must remain completely inactive with 0 recorded events.
	const idJobSystemMetrics metrics = jobs.GetMetrics();
	TEST_REQUIRE( !metrics.timelineEnabled );
	TEST_REQUIRE( metrics.timelineEventsRecorded == 0 );

	jobTimelineEvent_t events[64];
	idJobTimelineThreadInfo threads[16];
	std::size_t threadCount = 99;
	const idJobTimelineSnapshot snap = jobs.SnapshotTimelineEvents( events, 64, threads, 16, &threadCount, 0 );
	TEST_REQUIRE( snap.eventCount == 0 );
	TEST_REQUIRE( snap.totalEventsRecorded == 0 );
	TEST_REQUIRE( threadCount == 0 );

	std::size_t jsonEvents = 99;
	const std::string emptyJson = jobs.FormatTimelineChromeTraceJson( &jsonEvents, nullptr, nullptr );
	TEST_REQUIRE( jsonEvents == 0 );
	TEST_REQUIRE( emptyJson.find( "\"traceEvents\":[" ) != std::string::npos );
	TEST_REQUIRE( emptyJson.find( "\"process_name\"" ) != std::string::npos );

	jobs.Shutdown( idJobShutdownMode::DRAIN );
}

static void TestConcurrentTimelineWrapAndSnapshot() {
	idJobSystem jobs;
	idJobSystemConfig cfg;
	cfg.workerThreads = 6;
	cfg.foregroundWorkers = 4;
	cfg.backgroundWorkers = 2;
	cfg.frameSpinMicroseconds = 20;
	TEST_REQUIRE( jobs.Initialize( cfg ) );
	jobs.SetCurrentThreadTimelineName( "Main" );

	// Enable timeline dynamically after workers are already running (tests lazy
	// allocation + acquire/release publication under TSan).
	jobs.SetTimelineEnabled( true );
	TEST_REQUIRE( jobs.IsTimelineEnabled() );

	std::atomic<bool> stopReader( false );
	std::atomic<std::uint64_t> snapshotsTaken( 0 );
	std::atomic<std::uint64_t> maxObservedEvents( 0 );

	std::thread readerThread( [&]() {
		jobs.SetCurrentThreadTimelineName( "ProfilerReader" );
		std::vector<jobTimelineEvent_t> buf( 2048 );
		std::vector<idJobTimelineThreadInfo> tinfo( 48 );
		while ( !stopReader.load( std::memory_order_acquire ) ) {
			std::size_t tCount = 0;
			const idJobTimelineSnapshot snap = jobs.SnapshotTimelineEvents(
				buf.data(), buf.size(), tinfo.data(), tinfo.size(), &tCount, 0 );
			// Verify monotonic ordering & valid invariants on every snapshot.
			for ( std::size_t i = 0; i < snap.eventCount; ++i ) {
				TEST_REQUIRE( buf[ i ].endUs >= buf[ i ].startUs );
				TEST_REQUIRE( buf[ i ].category < JOB_TRACE_CAT_COUNT );
				TEST_REQUIRE( buf[ i ].name[ 23 ] == '\0' );
				if ( i > 0 ) {
					TEST_REQUIRE( buf[ i ].startUs >= buf[ i - 1 ].startUs );
				}
			}
			snapshotsTaken.fetch_add( 1, std::memory_order_relaxed );
			std::uint64_t prev = maxObservedEvents.load( std::memory_order_relaxed );
			while ( snap.eventCount > prev &&
				!maxObservedEvents.compare_exchange_weak( prev, snap.eventCount, std::memory_order_relaxed ) ) {
			}
		}
	} );

	// Emit > 700 waves to force wrap-around across the 512-event per-slot rings.
	std::atomic<int> workDone( 0 );
	for ( int wave = 0; wave < 240; ++wave ) {
		const std::uint64_t t0 = jobs.GetTimelineClockMicroseconds();
		jobs.ParallelForFrame( 64, []( const idFrameJobContext &ctx ) {
			auto *counter = static_cast<std::atomic<int> *>( ctx.data );
			int acc = 0;
			for ( int i = ctx.rangeStart; i < ctx.rangeEnd; ++i ) {
				acc += ( i ^ 17 );
			}
			counter->fetch_add( acc, std::memory_order_relaxed );
		}, &workDone, 4, ( wave % 4 == 0 ) ? idJobLane::BACKGROUND : idJobLane::FOREGROUND,
			( wave % 3 == 0 ) ? "SimPhysics" : ( ( wave % 3 == 1 ) ? "PortalEntCull" : "VkInterSec" ),
			( wave % 3 == 0 ) ? JOB_TRACE_CAT_SIM : ( ( wave % 3 == 1 ) ? JOB_TRACE_CAT_RENDER : JOB_TRACE_CAT_VULKAN ) );
		const std::uint64_t t1 = jobs.GetTimelineClockMicroseconds();
		jobs.RecordTimelineSpan( "FrameDraw", JOB_TRACE_CAT_FRAME, t0, t1 );

		// Trigger a mid-stream ClearTimeline() once to verify race-free generation bump.
		if ( wave == 60 ) {
			jobs.ClearTimeline();
		}
	}

	// Also exercise coarse idJobList span capture and JSON special-character escaping.
	std::unique_ptr<idJobList> list = jobs.CreateJobList( "Quote\"Slash\\Tab\t", 4, 0, idJobPriority::NORMAL );
	TEST_REQUIRE( list != nullptr );
	for ( int i = 0; i < 4; ++i ) {
		TEST_REQUIRE( list->AddJob( []( const idJobContext &ctx ) {
			auto *counter = static_cast<std::atomic<int> *>( ctx.data );
			counter->fetch_add( 1, std::memory_order_relaxed );
		}, &workDone ) );
	}
	TEST_REQUIRE( list->Submit() == idJobSubmitResult::ACCEPTED );
	TEST_REQUIRE( list->Wait() );

	stopReader.store( true, std::memory_order_release );
	readerThread.join();

	TEST_REQUIRE( snapshotsTaken.load() > 0 );
	TEST_REQUIRE( maxObservedEvents.load() > 0 );

	// Fair-share bounded snapshot check: even with a tight event buffer (64),
	// Main and multiple workers must all be represented without starvation.
	{
		jobTimelineEvent_t smallBuf[64];
		idJobTimelineThreadInfo smallThreads[32];
		std::size_t smallThreadCount = 0;
		const idJobTimelineSnapshot smallSnap = jobs.SnapshotTimelineEvents(
			smallBuf, 64, smallThreads, 32, &smallThreadCount, 0 );
		TEST_REQUIRE( smallSnap.eventCount > 0 && smallSnap.eventCount <= 64 );
		std::uint64_t seenSlotMask = 0;
		bool sawMainEvent = false;
		unsigned int mainSlot = 0xFFFFFFFFu;
		for ( std::size_t ti = 0; ti < smallThreadCount; ++ti ) {
			if ( std::strcmp( smallThreads[ ti ].name, "Main" ) == 0 ) {
				mainSlot = smallThreads[ ti ].threadSlot;
			}
		}
		TEST_REQUIRE( mainSlot != 0xFFFFFFFFu );
		for ( std::size_t ei = 0; ei < smallSnap.eventCount; ++ei ) {
			if ( smallBuf[ ei ].threadSlot < 64 ) {
				seenSlotMask |= ( std::uint64_t( 1 ) << smallBuf[ ei ].threadSlot );
			}
			if ( smallBuf[ ei ].threadSlot == mainSlot ) {
				sawMainEvent = true;
			}
		}
		int distinctSlots = 0;
		for ( int b = 0; b < 64; ++b ) {
			if ( ( seenSlotMask & ( std::uint64_t( 1 ) << b ) ) != 0u ) {
				distinctSlots++;
			}
		}
		TEST_REQUIRE( sawMainEvent );
		TEST_REQUIRE( distinctSlots >= 3 );
	}

	std::size_t exportedEvents = 0;
	std::size_t exportedThreads = 0;
	std::uint64_t spanUs = 0;
	const std::string json = jobs.FormatTimelineChromeTraceJson( &exportedEvents, &exportedThreads, &spanUs );
	TEST_REQUIRE( exportedEvents > 50 );
	TEST_REQUIRE( exportedThreads >= 6 );
	TEST_REQUIRE( json.find( "\"schema\":\"core20-timeline-v1\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"name\":\"Main\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"name\":\"FG-0\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"name\":\"BG-0\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"name\":\"SimPhysics\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"cat\":\"sim\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "\"cat\":\"vulkan\"" ) != std::string::npos );
	TEST_REQUIRE( json.find( "Quote\\\"Slash\\\\Tab\\t" ) != std::string::npos );

	// Post-ClearTimeline fair-share regression: stale cleared worker slots must
	// not dilute Main's event quota when only Main records fresh spans.
	{
		jobs.ClearTimeline();
		const std::uint64_t base = jobs.GetTimelineClockMicroseconds();
		for ( int i = 0; i < 30; ++i ) {
			jobs.RecordTimelineSpan( "PostClearMain", JOB_TRACE_CAT_FRAME, base + static_cast<std::uint64_t>( i * 10 ),
				base + static_cast<std::uint64_t>( i * 10 + 5 ) );
		}
		jobTimelineEvent_t tightBuf[24];
		idJobTimelineThreadInfo tightThreads[32];
		std::size_t tightThreadCount = 0;
		const idJobTimelineSnapshot tightSnap = jobs.SnapshotTimelineEvents(
			tightBuf, 24, tightThreads, 32, &tightThreadCount, 0 );
		TEST_REQUIRE( tightSnap.eventCount == 24 );
		for ( std::size_t i = 0; i < tightSnap.eventCount; ++i ) {
			TEST_REQUIRE( std::strcmp( tightBuf[ i ].name, "PostClearMain" ) == 0 );
		}
	}

	// Disable and clear: no further events may be recorded.
	jobs.SetTimelineEnabled( false );
	jobs.ClearTimeline();
	jobs.RecordTimelineSpan( "MustNotRecord", JOB_TRACE_CAT_FRAME, 100, 200 );
	std::size_t postDisableEvents = 99;
	(void)jobs.FormatTimelineChromeTraceJson( &postDisableEvents, nullptr, nullptr );
	TEST_REQUIRE( postDisableEvents == 0 );

	// Re-initialize lifecycle stress with rapid enable/disable toggling & reader snapshots.
	jobs.Shutdown( idJobShutdownMode::DRAIN );
	{
		idJobSystemConfig reCfg;
		reCfg.workerThreads = 4;
		reCfg.frameSpinMicroseconds = 10;
		TEST_REQUIRE( jobs.Initialize( reCfg ) );
		jobs.SetCurrentThreadTimelineName( "Main" );
		std::atomic<bool> stopToggleReader( false );
		std::thread toggleReader( [&]() {
			jobTimelineEvent_t localBuf[128];
			idJobTimelineThreadInfo localThreads[24];
			while ( !stopToggleReader.load( std::memory_order_acquire ) ) {
				std::size_t tc = 0;
				const idJobTimelineSnapshot s = jobs.SnapshotTimelineEvents(
					localBuf, 128, localThreads, 24, &tc, 20000 );
				for ( std::size_t i = 0; i < s.eventCount; ++i ) {
					TEST_REQUIRE( localBuf[ i ].endUs >= localBuf[ i ].startUs );
					TEST_REQUIRE( localBuf[ i ].name[ 23 ] == '\0' );
				}
			}
		} );
		for ( int cycle = 0; cycle < 40; ++cycle ) {
			jobs.SetTimelineEnabled( ( cycle & 1 ) == 0 );
			const std::uint64_t t0 = jobs.GetTimelineClockMicroseconds();
			jobs.ParallelForFrame( 32, []( const idFrameJobContext &ctx ) {
				volatile int sink = ctx.rangeStart + ctx.rangeEnd;
				(void)sink;
			}, nullptr, 4, idJobLane::FOREGROUND, "ToggleWave", JOB_TRACE_CAT_JOB_FG );
			jobs.RecordTimelineSpan( "ToggleFrame", JOB_TRACE_CAT_FRAME, t0, jobs.GetTimelineClockMicroseconds() );
			if ( ( cycle % 7 ) == 0 ) {
				jobs.ClearTimeline();
			}
		}
		stopToggleReader.store( true, std::memory_order_release );
		toggleReader.join();
		jobs.SetTimelineEnabled( true );
		jobs.ClearTimeline();
		const std::uint64_t tNow = jobs.GetTimelineClockMicroseconds();
		jobs.RecordTimelineSpan( "AfterReinit", JOB_TRACE_CAT_FRAME, tNow, tNow + 12 );
		std::size_t postReinitCount = 0;
		const std::string postReinitJson = jobs.FormatTimelineChromeTraceJson( &postReinitCount, nullptr, nullptr );
		TEST_REQUIRE( postReinitCount == 1 );
		TEST_REQUIRE( postReinitJson.find( "\"name\":\"AfterReinit\"" ) != std::string::npos );
		jobs.Shutdown( idJobShutdownMode::DRAIN );
	}
}

static void TestPowerProfilesAndTopologyScaling() {
	idJobPowerProfile parsed = idJobPowerProfile::PERFORMANCE;
	TEST_REQUIRE( idJobSystem::ParsePowerProfileName( "auto", parsed ) && parsed == idJobPowerProfile::AUTO );
	TEST_REQUIRE( idJobSystem::ParsePowerProfileName( "PERFORMANCE", parsed ) && parsed == idJobPowerProfile::PERFORMANCE );
	TEST_REQUIRE( idJobSystem::ParsePowerProfileName( "balanced", parsed ) && parsed == idJobPowerProfile::BALANCED );
	TEST_REQUIRE( idJobSystem::ParsePowerProfileName( "powersave", parsed ) && parsed == idJobPowerProfile::POWERSAVE );
	TEST_REQUIRE( idJobSystem::ParsePowerProfileName( "handheld", parsed ) && parsed == idJobPowerProfile::POWERSAVE );
	TEST_REQUIRE( !idJobSystem::ParsePowerProfileName( "bogus_profile", parsed ) && parsed == idJobPowerProfile::AUTO );

	// 1. High-core hybrid desktop (12P / 8E = 20 logical cores)
	idJobCpuTopology hybrid20;
	hybrid20.totalLogicalCores = 20;
	hybrid20.performanceCores = 12;
	hybrid20.efficiencyCores = 8;
	hybrid20.isHybrid = true;

	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::AUTO;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, hybrid20, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::PERFORMANCE );
		TEST_REQUIRE( cfg.workerThreads == 19 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 50 );
	}
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::BALANCED;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, hybrid20, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::BALANCED );
		TEST_REQUIRE( cfg.workerThreads == 18 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 15 );
		TEST_REQUIRE( cfg.enableHybridQoS );
	}
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::POWERSAVE;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, hybrid20, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::POWERSAVE );
		TEST_REQUIRE( cfg.workerThreads == 4 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 0 );
		TEST_REQUIRE( cfg.enableHybridQoS );
	}

	// 2. Steam Deck / 8-thread handheld host under AUTO -> resolves to POWERSAVE (0 spin, <= 4 workers)
	idJobCpuTopology deck8;
	deck8.totalLogicalCores = 8;
	deck8.performanceCores = 8;
	deck8.efficiencyCores = 0;
	deck8.isHybrid = false;
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::AUTO;
		cfg.isHandheldHost = true;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, deck8, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::POWERSAVE );
		TEST_REQUIRE( cfg.workerThreads == 4 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 0 );
	}

	// 3. Explicit jobs_numThreads override must be respected even under POWERSAVE (while still zeroing spin)
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::POWERSAVE;
		cfg.workerThreads = 6;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, deck8, 6, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::POWERSAVE );
		TEST_REQUIRE( cfg.workerThreads == 6 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 0 );
	}

	// 4. 4-core ARM64 / small desktop scaling
	idJobCpuTopology quad4;
	quad4.totalLogicalCores = 4;
	quad4.performanceCores = 4;
	quad4.efficiencyCores = 0;
	quad4.isHybrid = false;
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::AUTO;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, quad4, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::PERFORMANCE );
		TEST_REQUIRE( cfg.workerThreads == 3 );
	}
	{
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::POWERSAVE;
		const idJobPowerProfile eff = idJobSystem::ResolvePowerProfileConfig( cfg, quad4, 0, 50 );
		TEST_REQUIRE( eff == idJobPowerProfile::POWERSAVE );
		TEST_REQUIRE( cfg.workerThreads == 2 );
		TEST_REQUIRE( cfg.frameSpinMicroseconds == 0 );
	}

	// 5. Live POWERSAVE initialization verifies 0 effective spin and clean worker parking.
	{
		idJobSystem jobs;
		idJobSystemConfig cfg;
		cfg.powerProfile = idJobPowerProfile::POWERSAVE;
		cfg.frameSpinMicroseconds = 50;
		TEST_REQUIRE( jobs.Initialize( cfg ) );
		const idJobSystemMetrics m = jobs.GetMetrics();
		TEST_REQUIRE( m.resolvedPowerProfile == idJobPowerProfile::POWERSAVE );
		TEST_REQUIRE( m.effectiveSpinMicroseconds == 0 );
		TEST_REQUIRE( m.workerThreads >= 1 && m.workerThreads <= 4 );
		jobs.Shutdown( idJobShutdownMode::DRAIN );
	}
}

static void TestDeveloperProfilerMathAndWarnings() {
	using namespace openq4::profiler;

	// Scale selection boundaries
	TEST_REQUIRE( std::fabs( SelectGraphScaleMs( 0.0f ) - 16.67f ) < 0.01f );
	TEST_REQUIRE( std::fabs( SelectGraphScaleMs( 14.9f ) - 16.67f ) < 0.01f );
	TEST_REQUIRE( std::fabs( SelectGraphScaleMs( 20.0f ) - 33.33f ) < 0.01f );
	TEST_REQUIRE( std::fabs( SelectGraphScaleMs( 40.0f ) - 50.0f ) < 0.01f );
	TEST_REQUIRE( std::fabs( SelectGraphScaleMs( 75.0f ) - 100.0f ) < 0.01f );

	// Frame stats & percentiles
	float cpu[20];
	float gpu[20];
	bool gpuValid[20];
	for ( int i = 0; i < 20; ++i ) {
		cpu[ i ] = 4.0f + static_cast<float>( i ) * 0.5f; // 4.0 .. 13.5
		gpu[ i ] = 5.0f;
		gpuValid[ i ] = ( i >= 2 );
	}
	const FrameSummaryStats fs = SummarizeFrameSamples( cpu, gpu, gpuValid, 20 );
	TEST_REQUIRE( std::fabs( fs.maxCpuMs - 13.5f ) < 1e-4f );
	TEST_REQUIRE( std::fabs( fs.p95CpuMs - 13.0f ) < 1e-4f ); // ceil(20 * 0.95) - 1 = 18 -> 4 + 9 = 13.0
	TEST_REQUIRE( fs.hasGpu && std::fabs( fs.avgGpuMs - 5.0f ) < 1e-4f );
	TEST_REQUIRE( fs.fps > 100.0f && fs.fps < 130.0f );

	// Empty input & non-finite / overflow (>256) edge cases
	const FrameSummaryStats emptyFs = SummarizeFrameSamples( nullptr, nullptr, nullptr, 0 );
	TEST_REQUIRE( emptyFs.avgCpuMs == 0.0f && !emptyFs.hasGpu );
	{
		float badCpu[3] = { 10.0f, -5.0f, std::nanf( "" ) };
		const FrameSummaryStats badFs = SummarizeFrameSamples( badCpu, nullptr, nullptr, 3 );
		TEST_REQUIRE( std::isfinite( badFs.lastCpuMs ) && badFs.lastCpuMs == 0.0f );
		TEST_REQUIRE( std::fabs( badFs.maxCpuMs - 10.0f ) < 1e-4f );
	}
	{
		float manyCpu[300];
		for ( int i = 0; i < 300; ++i ) {
			manyCpu[ i ] = ( i < 44 ) ? 100.0f : 8.0f;
		}
		// Must summarize the trailing 256 samples (all 8.0ms), not the oldest 256.
		const FrameSummaryStats manyFs = SummarizeFrameSamples( manyCpu, nullptr, nullptr, 300 );
		TEST_REQUIRE( std::fabs( manyFs.avgCpuMs - 8.0f ) < 1e-4f );
		TEST_REQUIRE( std::fabs( manyFs.maxCpuMs - 8.0f ) < 1e-4f );
		TEST_REQUIRE( std::fabs( manyFs.lastCpuMs - 8.0f ) < 1e-4f );
	}

	// Timeline span projection & clipping (including narrow tracks & inverted spans)
	const TimelineSpanProjection outside = ProjectTimelineSpan( 0, 500, 1000, 10000, 50.0f, 500.0f );
	TEST_REQUIRE( !outside.visible );
	const TimelineSpanProjection half = ProjectTimelineSpan( 1000, 6000, 1000, 10000, 50.0f, 500.0f );
	TEST_REQUIRE( half.visible && std::fabs( half.x0 - 50.0f ) < 0.01f && std::fabs( half.width - 250.0f ) < 0.01f );
	const TimelineSpanProjection tiny = ProjectTimelineSpan( 10995, 10996, 1000, 10000, 50.0f, 500.0f, 2.0f );
	TEST_REQUIRE( tiny.visible && tiny.x0 >= 50.0f && tiny.x0 + tiny.width <= 550.01f );
	const TimelineSpanProjection narrow = ProjectTimelineSpan( 10999, 10990, 1000, 10000, 50.0f, 0.5f, 2.0f );
	TEST_REQUIRE( narrow.visible && narrow.x0 >= 50.0f && narrow.x0 + narrow.width <= 50.501f );

	// Lane prioritization: Main, RenderThread, busiest FG workers, then BG workers
	TimelineLaneDescriptor lanes[6] = {};
	lanes[ 0 ].threadSlot = 0; lanes[ 0 ].isWorker = 1; lanes[ 0 ].lane = JOB_LANE_FOREGROUND; lanes[ 0 ].eventCount = 1; lanes[ 0 ].busyUs = 100; std::strcpy( lanes[ 0 ].name, "FG-0" );
	lanes[ 1 ].threadSlot = 1; lanes[ 1 ].isWorker = 1; lanes[ 1 ].lane = JOB_LANE_FOREGROUND; lanes[ 1 ].eventCount = 5; lanes[ 1 ].busyUs = 900; std::strcpy( lanes[ 1 ].name, "FG-1" );
	lanes[ 2 ].threadSlot = 2; lanes[ 2 ].isWorker = 1; lanes[ 2 ].lane = JOB_LANE_BACKGROUND; lanes[ 2 ].eventCount = 2; lanes[ 2 ].busyUs = 400; std::strcpy( lanes[ 2 ].name, "BG-0" );
	lanes[ 3 ].threadSlot = 3; lanes[ 3 ].isWorker = 0; lanes[ 3 ].lane = JOB_LANE_FOREGROUND; lanes[ 3 ].eventCount = 4; lanes[ 3 ].busyUs = 5000; std::strcpy( lanes[ 3 ].name, "RenderThread" );
	lanes[ 4 ].threadSlot = 4; lanes[ 4 ].isWorker = 0; lanes[ 4 ].lane = JOB_LANE_FOREGROUND; lanes[ 4 ].eventCount = 8; lanes[ 4 ].busyUs = 6000; std::strcpy( lanes[ 4 ].name, "Main" );
	lanes[ 5 ].threadSlot = 5; lanes[ 5 ].isWorker = 1; lanes[ 5 ].lane = JOB_LANE_FOREGROUND; lanes[ 5 ].eventCount = 0; lanes[ 5 ].busyUs = 0; std::strcpy( lanes[ 5 ].name, "FG-2" );

	const int vis = SelectVisibleTimelineLanes( lanes, 6, 4 );
	TEST_REQUIRE( vis == 4 );
	TEST_REQUIRE( std::strcmp( lanes[ 0 ].name, "Main" ) == 0 );
	TEST_REQUIRE( std::strcmp( lanes[ 1 ].name, "RenderThread" ) == 0 );
	TEST_REQUIRE( std::strcmp( lanes[ 2 ].name, "FG-0" ) == 0 );
	TEST_REQUIRE( std::strcmp( lanes[ 3 ].name, "FG-1" ) == 0 );

	// WarningSummary allocation-free snapshot & case-insensitive filter
	openq4::WarningSummary ws;
	ws.Record( "Couldn't load image: textures/foo" );
	ws.Record( "Couldn't load image: textures/foo" );
	ws.Record( "Couldn't load image: textures/foo" );
	ws.Record( "Material warning: bar" );
	ws.Record( "Shader stage warning: baz" );
	ws.Record( "Shader stage warning: baz" );

	openq4::WarningSummary::TopEntryView top[4] = {};
	const auto allSnap = ws.CaptureSnapshot( "", top, 4 );
	TEST_REQUIRE( allSnap.distinctCount == 3 );
	TEST_REQUIRE( allSnap.matchedCount == 3 );
	TEST_REQUIRE( allSnap.totalOccurrences == 6 );
	TEST_REQUIRE( allSnap.topCount == 3 );
	TEST_REQUIRE( top[ 0 ].count == 3 && std::strstr( top[ 0 ].message, "textures/foo" ) != nullptr );
	TEST_REQUIRE( top[ 1 ].count == 2 && std::strstr( top[ 1 ].message, "Shader stage" ) != nullptr );

	const auto filtSnap = ws.CaptureSnapshot( "SHADER", top, 4 );
	TEST_REQUIRE( filtSnap.distinctCount == 3 );
	TEST_REQUIRE( filtSnap.matchedCount == 1 );
	TEST_REQUIRE( filtSnap.matchedOccurrences == 2 );
	TEST_REQUIRE( filtSnap.topCount == 1 );
	TEST_REQUIRE( top[ 0 ].count == 2 );

	const auto zeroMatchSnap = ws.CaptureSnapshot( "no_such_warning_xyz", top, 4 );
	TEST_REQUIRE( zeroMatchSnap.distinctCount == 3 );
	TEST_REQUIRE( zeroMatchSnap.matchedCount == 0 );
	TEST_REQUIRE( zeroMatchSnap.matchedOccurrences == 0 );
	TEST_REQUIRE( zeroMatchSnap.topCount == 0 );
}

} // namespace

int main() {
	TestZeroOverheadWhenOff();
	TestConcurrentTimelineWrapAndSnapshot();
	TestPowerProfilesAndTopologyScaling();
	TestDeveloperProfilerMathAndWarnings();
	std::printf( "openq4-timeline-profiler: PASS (4 suites)\n" );
	return 0;
}
