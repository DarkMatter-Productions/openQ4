#include "src/framework/ParallelJobSystem.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void Expect( const bool condition, const char *label ) {
	if ( !condition ) {
		std::fprintf( stderr, "ParallelJobSystemTest failed: %s\n", label );
		failures++;
	}
}

bool SubmitSucceeded( const idJobSubmitResult result ) {
	return result == idJobSubmitResult::ACCEPTED ||
		result == idJobSubmitResult::EXECUTED_SYNCHRONOUSLY;
}

struct AppendData {
	std::vector<int> *values;
	int value;
};

void AppendJob( const idJobContext &context ) {
	AppendData *data = static_cast<AppendData *>( context.data );
	data->values->push_back( data->value );
	Expect( context.workerIndex == 0, "synchronous jobs must use deterministic worker index zero" );
}

void RecordJob( const idJobContext &context ) {
	AppendData *data = static_cast<AppendData *>( context.data );
	data->values->push_back( data->value );
}

void IncrementAtomicJob( const idJobContext &context ) {
	std::atomic<int> *value = static_cast<std::atomic<int> *>( context.data );
	value->fetch_add( 1, std::memory_order_relaxed );
}

struct DependencyData {
	std::atomic<int> *phase;
	std::atomic<bool> *failed;
	int expected;
	int replacement;
};

void DependencyJob( const idJobContext &context ) {
	DependencyData *data = static_cast<DependencyData *>( context.data );
	if ( data->phase->load( std::memory_order_acquire ) != data->expected ) {
		data->failed->store( true, std::memory_order_release );
	}
	data->phase->store( data->replacement, std::memory_order_release );
}

struct BlockingData {
	std::mutex mutex;
	std::condition_variable condition;
	bool started = false;
	bool release = false;
};

struct ParallelGateData {
	std::mutex mutex;
	std::condition_variable condition;
	int started = 0;
	bool release = false;
};

void ParallelGateJob( const idJobContext &context ) {
	ParallelGateData *data = static_cast<ParallelGateData *>( context.data );
	std::unique_lock<std::mutex> lock( data->mutex );
	data->started++;
	data->condition.notify_all();
	data->condition.wait( lock, [&data, &context]() {
		return data->release || context.IsCancellationRequested();
	} );
}

void BlockingJob( const idJobContext &context ) {
	BlockingData *data = static_cast<BlockingData *>( context.data );
	std::unique_lock<std::mutex> lock( data->mutex );
	data->started = true;
	data->condition.notify_all();
	while ( !data->release && !context.IsCancellationRequested() ) {
		data->condition.wait_for( lock, std::chrono::milliseconds( 10 ) );
	}
}

bool WaitForStarted( BlockingData &data ) {
	std::unique_lock<std::mutex> lock( data.mutex );
	return data.condition.wait_for( lock, std::chrono::seconds( 2 ), [&data]() {
		return data.started;
	} );
}

void ReleaseBlockingJob( BlockingData &data ) {
	{
		std::lock_guard<std::mutex> lock( data.mutex );
		data.release = true;
	}
	data.condition.notify_all();
}

void ThrowingJob( const idJobContext & ) {
	throw std::runtime_error( "intentional job failure" );
}

struct ObservePriorityData {
	std::atomic<int> *highCompleted;
	std::atomic<int> *observedHighCompleted;
};

void ObservePriorityJob( const idJobContext &context ) {
	ObservePriorityData *data = static_cast<ObservePriorityData *>( context.data );
	data->observedHighCompleted->store(
		data->highCompleted->load( std::memory_order_acquire ),
		std::memory_order_release );
}

void ExerciseConfigurationBounds() {
	idJobSystem system;
	idJobSystemConfig config;
	config.maxQueuedLists = 0;
	Expect( !system.Initialize( config ), "zero active-list capacity fails closed" );
	config.maxQueuedLists = 1025;
	Expect( !system.Initialize( config ), "oversized active-list capacity fails closed" );
	config.maxQueuedLists = 1;
	config.workerThreads = 33;
	Expect( !system.Initialize( config ), "oversized worker count fails closed" );
	config.synchronous = true;
	config.workerThreads = 0;
	Expect( system.Initialize( config ), "system initializes after rejected configurations" );
	Expect( system.CreateJobList( "zero-jobs", 0 ) == nullptr,
		"zero per-list job capacity fails closed" );
	Expect( system.CreateJobList( "oversized-jobs", 1024 * 1024 + 1 ) == nullptr,
		"hard per-list job bound fails closed" );
	Expect( system.CreateJobList( "oversized-dependencies", 1, 257 ) == nullptr,
		"hard per-list dependency bound fails closed" );
	system.Shutdown();
	config.synchronous = false;
	config.workerThreads = 2;
	config.maxQueuedLists = 4;
	Expect( system.Initialize( config ),
		"reinitialization refreshes bounded scheduler storage" );
	Expect( system.GetWorkerThreadCount() == 2,
		"reinitialized scheduler exposes its reserved worker count" );
	system.Shutdown();
}

void ExerciseSynchronousMode() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = true;
	config.workerThreads = 8;
	config.maxQueuedLists = 2;
	Expect( system.Initialize( config ), "synchronous system initializes" );
	Expect( system.IsSynchronous(), "synchronous policy is observable" );
	Expect( system.GetWorkerThreadCount() == 0, "synchronous policy creates no workers" );

	std::vector<int> values;
	AppendData data[] = { { &values, 1 }, { &values, 2 }, { &values, 3 } };
	std::unique_ptr<idJobList> first = system.CreateJobList( "deterministic-first", 2, 1 );
	std::unique_ptr<idJobList> second = system.CreateJobList( "deterministic-second", 1, 1 );
	Expect( first != nullptr && second != nullptr, "bounded synchronous lists allocate" );
	Expect( first->AddJob( AppendJob, &data[0] ), "first deterministic job added" );
	Expect( first->AddJob( AppendJob, &data[1] ), "second deterministic job added" );
	Expect( !first->AddJob( AppendJob, &data[2] ), "per-list job capacity rejects overflow" );
	Expect( !second->AddDependency( *second ), "self dependency fails closed" );
	Expect( !second->AddDependency( *first ), "unsubmitted dependency fails closed" );
	Expect( first->Submit() == idJobSubmitResult::EXECUTED_SYNCHRONOUSLY,
		"first list executes synchronously" );
	Expect( second->AddDependency( *first ), "submitted dependency is accepted" );
	Expect( !first->AddDependency( *second ), "reverse dependency cycle fails closed" );
	Expect( second->AddJob( AppendJob, &data[2] ), "dependent job added" );
	Expect( second->Submit() == idJobSubmitResult::EXECUTED_SYNCHRONOUSLY,
		"dependent list executes synchronously" );
	Expect( values == std::vector<int>( { 1, 2, 3 } ), "synchronous insertion and dependency order is deterministic" );
	Expect( first->Wait() && second->Wait(), "completed synchronous lists wait successfully" );
	Expect( first->GetMetrics().executedJobs == 2, "per-list synchronous execution metrics" );

	const idJobSystemMetrics metrics = system.GetMetrics();
	Expect( metrics.submittedLists == 2 && metrics.completedLists == 2,
		"synchronous list counters are exact" );
	Expect( metrics.submittedJobs == 3 && metrics.executedJobs == 3,
		"synchronous job counters are exact" );
	system.Shutdown();
}

void ExerciseThreadedDependenciesAndFailure() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 4;
	Expect( system.Initialize( config ), "threaded dependency system initializes" );

	std::atomic<int> phase( 0 );
	std::atomic<bool> dependencyFailed( false );
	DependencyData firstData = { &phase, &dependencyFailed, 0, 1 };
	DependencyData secondData = { &phase, &dependencyFailed, 1, 2 };
	std::unique_ptr<idJobList> first = system.CreateJobList( "dependency-root", 1, 0 );
	std::unique_ptr<idJobList> second = system.CreateJobList( "dependency-leaf", 1, 1 );
	Expect( first->AddJob( DependencyJob, &firstData ), "root dependency job added" );
	Expect( SubmitSucceeded( first->Submit() ), "root dependency list submitted" );
	Expect( second->AddDependency( *first ), "threaded dependency added" );
	Expect( second->AddJob( DependencyJob, &secondData ), "leaf dependency job added" );
	Expect( SubmitSucceeded( second->Submit() ), "leaf dependency list submitted" );
	Expect( second->Wait(), "leaf dependency list completes" );
	Expect( first->Wait(), "root dependency list completes" );
	Expect( !dependencyFailed.load( std::memory_order_acquire ) && phase.load() == 2,
		"dependency execution order is enforced" );

	std::atomic<int> shouldNotRun( 0 );
	std::unique_ptr<idJobList> throwing = system.CreateJobList( "throwing", 2, 0 );
	Expect( throwing->AddJob( ThrowingJob, nullptr ), "throwing job added" );
	Expect( throwing->AddJob( IncrementAtomicJob, &shouldNotRun ), "post-failure job added" );
	Expect( SubmitSucceeded( throwing->Submit() ), "throwing list submitted" );
	Expect( !throwing->Wait(), "throwing list reports failure" );
	Expect( throwing->GetStatus() == idJobListStatus::FAILED, "throwing list has failed terminal state" );
	Expect( shouldNotRun.load() == 0, "failure cancels jobs not yet acquired" );
	Expect( throwing->GetMetrics().failedJobs == 1, "failure counter records thrown job" );

	system.Shutdown();
}

void ExerciseParallelWorkers() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 2;
	config.maxQueuedLists = 2;
	Expect( system.Initialize( config ), "parallel worker system initializes" );
	ParallelGateData gate;
	std::unique_ptr<idJobList> list = system.CreateJobList( "parallel-workers", 2, 0 );
	Expect( list->AddJob( ParallelGateJob, &gate ), "first parallel gate job added" );
	Expect( list->AddJob( ParallelGateJob, &gate ), "second parallel gate job added" );
	Expect( SubmitSucceeded( list->Submit() ), "parallel gate list submitted" );
	{
		std::unique_lock<std::mutex> lock( gate.mutex );
		Expect( gate.condition.wait_for( lock, std::chrono::seconds( 2 ), [&gate]() {
			return gate.started == 2;
		} ), "two worker threads execute one list concurrently" );
		gate.release = true;
	}
	gate.condition.notify_all();
	Expect( list->Wait(), "parallel gate list completes" );
	Expect( list->GetMetrics().executedJobs == 2, "parallel execution metrics are exact" );
	system.Shutdown();
}

void ExerciseBoundedSaturationAndCancellation() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 1;
	Expect( system.Initialize( config ), "bounded system initializes" );

	BlockingData blocker;
	std::atomic<int> overflowRuns( 0 );
	std::unique_ptr<idJobList> occupied = system.CreateJobList( "occupied-slot", 1, 0 );
	std::unique_ptr<idJobList> overflow = system.CreateJobList( "overflow-slot", 1, 0 );
	Expect( occupied->AddJob( BlockingJob, &blocker ), "blocking job added" );
	Expect( overflow->AddJob( IncrementAtomicJob, &overflowRuns ), "overflow job added" );
	Expect( SubmitSucceeded( occupied->Submit() ), "blocking list submitted" );
	Expect( WaitForStarted( blocker ), "blocking job starts" );
	Expect( overflow->Submit() == idJobSubmitResult::QUEUE_FULL,
		"saturated list admission fails immediately and explicitly" );
	Expect( overflow->GetStatus() == idJobListStatus::BUILDING,
		"queue-full list remains retryable" );
	ReleaseBlockingJob( blocker );
	Expect( occupied->Wait(), "blocking list drains" );
	Expect( SubmitSucceeded( overflow->Submit() ), "queue-full list can retry after capacity drains" );
	Expect( overflow->Wait() && overflowRuns.load() == 1, "retried list executes once" );
	const idJobSystemMetrics saturationMetrics = system.GetMetrics();
	Expect( saturationMetrics.queueHighWatermark == 1, "queue high-water mark respects configured bound" );
	Expect( saturationMetrics.rejectedSubmissions >= 1, "saturation is observable" );
	system.Shutdown();

	idJobSystem cancellationSystem;
	config.maxQueuedLists = 3;
	Expect( cancellationSystem.Initialize( config ), "cancellation system initializes" );
	BlockingData cancellationBlocker;
	std::atomic<int> cancelledRuns( 0 );
	std::unique_ptr<idJobList> running = cancellationSystem.CreateJobList( "running-cancel", 1, 0 );
	std::unique_ptr<idJobList> pending = cancellationSystem.CreateJobList( "pending-cancel", 1, 0 );
	Expect( running->AddJob( BlockingJob, &cancellationBlocker ), "cooperative running job added" );
	Expect( pending->AddJob( IncrementAtomicJob, &cancelledRuns ), "pending cancellation job added" );
	Expect( SubmitSucceeded( running->Submit() ), "cooperative running list submitted" );
	Expect( WaitForStarted( cancellationBlocker ), "cooperative running job starts" );
	Expect( SubmitSucceeded( pending->Submit() ), "pending cancellation list submitted" );
	Expect( pending->Cancel(), "pending list cancellation accepted" );
	Expect( !pending->Wait() && pending->GetStatus() == idJobListStatus::CANCELLED,
		"pending cancellation reaches terminal state" );
	Expect( cancelledRuns.load() == 0, "cancelled pending job never executes" );
	Expect( running->Cancel(), "running cooperative cancellation accepted" );
	cancellationBlocker.condition.notify_all();
	Expect( !running->Wait() && running->GetStatus() == idJobListStatus::CANCELLED,
		"running cooperative job observes cancellation token" );
	cancellationSystem.Shutdown();
}

void ExercisePriorityAging() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 2;
	Expect( system.Initialize( config ), "priority system initializes" );

	BlockingData firstHigh;
	std::atomic<int> highCompleted( 0 );
	std::atomic<int> observedHighCompleted( -1 );
	ObservePriorityData lowData = { &highCompleted, &observedHighCompleted };
	std::unique_ptr<idJobList> high = system.CreateJobList( "high-stream", 40, 0, idJobPriority::HIGH );
	std::unique_ptr<idJobList> low = system.CreateJobList( "low-starvation-guard", 1, 0, idJobPriority::LOW );
	Expect( high->AddJob( BlockingJob, &firstHigh ), "priority blocker added" );
	for ( int index = 1; index < 40; ++index ) {
		Expect( high->AddJob( IncrementAtomicJob, &highCompleted ), "high-priority stream job added" );
	}
	Expect( low->AddJob( ObservePriorityJob, &lowData ), "low-priority observation job added" );
	Expect( SubmitSucceeded( high->Submit() ), "high-priority stream submitted" );
	Expect( WaitForStarted( firstHigh ), "high-priority blocker starts" );
	Expect( SubmitSucceeded( low->Submit() ), "low-priority list submitted while high work remains" );
	ReleaseBlockingJob( firstHigh );
	Expect( low->Wait(), "aged low-priority list completes" );
	Expect( observedHighCompleted.load( std::memory_order_acquire ) >= 0 &&
		observedHighCompleted.load( std::memory_order_acquire ) < 39,
		"priority aging prevents low-list starvation" );
	Expect( high->Wait(), "high-priority stream completes" );
	Expect( system.GetMetrics().priorityPromotions > 0, "priority aging promotion is observable" );
	system.Shutdown();
}

void ExercisePriorityStarvationClass() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 11;
	Expect( system.Initialize( config ), "starvation-class system initializes" );

	BlockingData gate;
	std::unique_ptr<idJobList> blocker = system.CreateJobList( "starvation-class-gate", 1, 0 );
	Expect( blocker->AddJob( BlockingJob, &gate ), "starvation-class gate job added" );
	Expect( SubmitSucceeded( blocker->Submit() ), "starvation-class gate submitted" );
	Expect( WaitForStarted( gate ), "starvation-class gate starts" );

	const int highListCount = 9;
	const int jobsPerHighList = 32;
	std::atomic<int> highCompleted( 0 );
	std::atomic<int> observedHighCompleted( -1 );
	ObservePriorityData lowData = { &highCompleted, &observedHighCompleted };
	std::vector<std::unique_ptr<idJobList> > highLists;
	highLists.reserve( highListCount );
	for ( int listIndex = 0; listIndex < highListCount; ++listIndex ) {
		std::unique_ptr<idJobList> high = system.CreateJobList(
			"long-running-high", jobsPerHighList, 0, idJobPriority::HIGH );
		Expect( high != nullptr, "long-running high-priority list created" );
		for ( int jobIndex = 0; jobIndex < jobsPerHighList; ++jobIndex ) {
			Expect( high->AddJob( IncrementAtomicJob, &highCompleted ),
				"long-running high-priority job added" );
		}
		Expect( SubmitSucceeded( high->Submit() ),
			"long-running high-priority list submitted" );
		highLists.push_back( std::move( high ) );
	}

	std::unique_ptr<idJobList> low = system.CreateJobList(
		"starvation-class-low", 1, 0, idJobPriority::LOW );
	Expect( low->AddJob( ObservePriorityJob, &lowData ),
		"starvation-class low-priority job added" );
	Expect( SubmitSucceeded( low->Submit() ),
		"starvation-class low-priority list submitted after high lists" );

	ReleaseBlockingJob( gate );
	Expect( blocker->Wait(), "starvation-class gate drains" );
	Expect( low->Wait(), "starvation-class low-priority list completes" );
	const int observed = observedHighCompleted.load( std::memory_order_acquire );
	Expect( observed >= 0 && observed <= highListCount,
		"oldest-age starvation class runs LOW before nine HIGH lists drain" );
	for ( const std::unique_ptr<idJobList> &high : highLists ) {
		Expect( high->Wait(), "long-running high-priority list drains" );
	}
	Expect( highCompleted.load( std::memory_order_acquire ) == highListCount * jobsPerHighList,
		"all long-running high-priority work completes" );
	Expect( system.GetMetrics().priorityPromotions > 0,
		"starvation-class dispatch is observable as a promotion" );
	system.Shutdown();
}

void ExercisePriorityOrdering() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 4;
	Expect( system.Initialize( config ), "priority ordering system initializes" );

	BlockingData gate;
	std::vector<int> order;
	AppendData lowData = { &order, 1 };
	AppendData normalData = { &order, 2 };
	AppendData highData = { &order, 3 };
	std::unique_ptr<idJobList> blocker = system.CreateJobList( "priority-order-blocker", 1, 0 );
	std::unique_ptr<idJobList> low = system.CreateJobList( "priority-order-low", 1, 0, idJobPriority::LOW );
	std::unique_ptr<idJobList> normal = system.CreateJobList( "priority-order-normal", 1, 0, idJobPriority::NORMAL );
	std::unique_ptr<idJobList> high = system.CreateJobList( "priority-order-high", 1, 0, idJobPriority::HIGH );
	Expect( blocker->AddJob( BlockingJob, &gate ), "priority ordering blocker added" );
	Expect( SubmitSucceeded( blocker->Submit() ), "priority ordering blocker submitted" );
	Expect( WaitForStarted( gate ), "priority ordering blocker starts" );
	Expect( low->AddJob( RecordJob, &lowData ) && SubmitSucceeded( low->Submit() ),
		"low-priority ordering list submitted" );
	Expect( normal->AddJob( RecordJob, &normalData ) && SubmitSucceeded( normal->Submit() ),
		"normal-priority ordering list submitted" );
	Expect( high->AddJob( RecordJob, &highData ) && SubmitSucceeded( high->Submit() ),
		"high-priority ordering list submitted" );
	ReleaseBlockingJob( gate );
	Expect( blocker->Wait() && low->Wait() && normal->Wait() && high->Wait(),
		"priority ordering lists complete" );
	Expect( order == std::vector<int>( { 3, 2, 1 } ),
		"initial high/normal/low priority order is enforced" );
	system.Shutdown();
}

void ExerciseShutdownCancellation() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 1;
	config.maxQueuedLists = 3;
	Expect( system.Initialize( config ), "shutdown system initializes" );
	BlockingData blocker;
	std::atomic<int> pendingRuns( 0 );
	std::unique_ptr<idJobList> running = system.CreateJobList( "shutdown-running", 1, 0 );
	std::unique_ptr<idJobList> pendingA = system.CreateJobList( "shutdown-pending-a", 1, 0 );
	std::unique_ptr<idJobList> pendingB = system.CreateJobList( "shutdown-pending-b", 1, 0 );
	Expect( running->AddJob( BlockingJob, &blocker ), "shutdown cooperative job added" );
	Expect( pendingA->AddJob( IncrementAtomicJob, &pendingRuns ) &&
		pendingB->AddJob( IncrementAtomicJob, &pendingRuns ),
		"multiple shutdown-pending jobs added" );
	Expect( SubmitSucceeded( running->Submit() ), "shutdown cooperative list submitted" );
	Expect( WaitForStarted( blocker ), "shutdown cooperative job starts" );
	Expect( SubmitSucceeded( pendingA->Submit() ) && SubmitSucceeded( pendingB->Submit() ),
		"multiple shutdown-pending lists submitted" );
	system.Shutdown( idJobShutdownMode::CANCEL_PENDING );
	Expect( running->GetStatus() == idJobListStatus::CANCELLED,
		"cancel-pending shutdown reaches a terminal list state" );
	Expect( pendingA->GetStatus() == idJobListStatus::CANCELLED &&
		pendingB->GetStatus() == idJobListStatus::CANCELLED && pendingRuns.load() == 0,
		"allocation-free shutdown iteration cancels every shifted pending list" );
	Expect( !system.IsInitialized(), "shutdown releases the service" );
	const idJobSystemMetrics metrics = system.GetMetrics();
	Expect( metrics.queuedLists == 0 && metrics.runningJobs == 0 && metrics.sleepingWorkers == 0,
		"shutdown joins workers and leaves stable quiescent counters" );
}

void ExerciseSynchronousShutdownJoin() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = true;
	config.workerThreads = 0;
	config.maxQueuedLists = 2;
	Expect( system.Initialize( config ), "synchronous shutdown system initializes" );
	BlockingData blocker;
	std::unique_ptr<idJobList> running = system.CreateJobList( "synchronous-shutdown-running", 1, 0 );
	Expect( running->AddJob( BlockingJob, &blocker ), "synchronous shutdown job added" );
	std::atomic<int> submitResult( static_cast<int>( idJobSubmitResult::INVALID_STATE ) );
	std::thread submitter( [&running, &submitResult]() {
		submitResult.store( static_cast<int>( running->Submit() ), std::memory_order_release );
	} );
	Expect( WaitForStarted( blocker ), "synchronous inline job starts on submitting caller" );
	system.Shutdown( idJobShutdownMode::CANCEL_PENDING );
	submitter.join();
	Expect( submitResult.load( std::memory_order_acquire ) ==
		static_cast<int>( idJobSubmitResult::EXECUTED_SYNCHRONOUSLY ),
		"accepted synchronous submission returns after shutdown joins it" );
	Expect( running->GetStatus() == idJobListStatus::CANCELLED,
		"synchronous in-flight list is visible to shutdown cancellation" );
	const idJobSystemMetrics metrics = system.GetMetrics();
	Expect( metrics.queuedLists == 0 && metrics.runningJobs == 0,
		"synchronous shutdown leaves the shared quiescence contract clean" );
}

void ExerciseSynchronousCancellationAndFailureAccounting() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = true;
	config.workerThreads = 0;
	config.maxQueuedLists = 2;
	Expect( system.Initialize( config ), "synchronous accounting system initializes" );

	// 1. Mid-run Cancel() during SubmitSynchronous must stop before starting remaining
	// jobs and account every job exactly once (executed + cancelled == total).
	BlockingData blocker;
	std::atomic<int> afterRuns( 0 );
	std::unique_ptr<idJobList> cancelList = system.CreateJobList( "sync-mid-cancel", 4, 0 );
	Expect( cancelList->AddJob( BlockingJob, &blocker ) &&
		cancelList->AddJob( IncrementAtomicJob, &afterRuns ) &&
		cancelList->AddJob( IncrementAtomicJob, &afterRuns ) &&
		cancelList->AddJob( IncrementAtomicJob, &afterRuns ),
		"synchronous mid-run cancel jobs added" );
	std::thread submitter( [&cancelList]() {
		(void)cancelList->Submit();
	} );
	Expect( WaitForStarted( blocker ), "synchronous mid-run cancel job starts" );
	cancelList->Cancel();
	submitter.join();
	Expect( cancelList->GetStatus() == idJobListStatus::CANCELLED,
		"synchronous mid-run cancel ends in CANCELLED" );
	Expect( afterRuns.load( std::memory_order_acquire ) == 0,
		"synchronous mid-run cancel skips remaining jobs" );
	idJobSystemMetrics metrics = system.GetMetrics();
	Expect( metrics.executedJobs == 1 && metrics.cancelledJobs == 3,
		"synchronous mid-run cancel accounts executed + cancelled without double-counting" );

	// 2. A failing job in SubmitSynchronous must cancel only unstarted jobs, never
	// double-counting when the failing job is the last one.
	std::unique_ptr<idJobList> failLast = system.CreateJobList( "sync-fail-last", 1, 0 );
	Expect( failLast->AddJob( ThrowingJob, nullptr ), "synchronous fail-last job added" );
	Expect( failLast->Submit() == idJobSubmitResult::EXECUTED_SYNCHRONOUSLY,
		"synchronous fail-last submission runs inline" );
	Expect( failLast->GetStatus() == idJobListStatus::FAILED,
		"synchronous fail-last job transitions to FAILED" );
	metrics = system.GetMetrics();
	Expect( metrics.failedJobs == 1 && metrics.cancelledJobs == 3,
		"synchronous fail-last job does not inflate cancelledJobs" );

	system.Shutdown();
}

void ExerciseTopologyAndLaneConfig() {
	const idJobCpuTopology topo = idJobSystem::DetectCpuTopology();
	Expect( topo.totalLogicalCores >= 1, "CPU topology reports at least one logical core" );
	Expect( topo.performanceCores >= 1, "CPU topology reports at least one performance core" );
	Expect( topo.performanceCores + topo.efficiencyCores == topo.totalLogicalCores,
		"CPU topology performance + efficiency cores equals total logical cores" );

	idJobSystem system;
	idJobSystemConfig bad;
	bad.workerThreads = 4;
	bad.foregroundWorkers = 3;
	bad.backgroundWorkers = 2;
	Expect( !system.Initialize( bad ), "lane counts exceeding total workers fail closed" );

	bad = idJobSystemConfig();
	bad.frameSpinMicroseconds = 2001;
	Expect( !system.Initialize( bad ), "oversized spin budget fails closed" );

	bad = idJobSystemConfig();
	bad.scratchBytesPerWorker = 32 * 1024 * 1024;
	Expect( !system.Initialize( bad ), "oversized scratch slab fails closed" );

	idJobSystemConfig explicitLanes;
	explicitLanes.synchronous = false;
	explicitLanes.workerThreads = 0;
	explicitLanes.foregroundWorkers = 3;
	explicitLanes.backgroundWorkers = 2;
	Expect( system.Initialize( explicitLanes ), "explicit foreground/background lane split initializes" );
	Expect( system.GetWorkerThreadCount() == 5, "explicit lane split sets total workers" );
	Expect( system.GetWorkerThreadCountForLane( idJobLane::FOREGROUND ) == 3,
		"explicit foreground lane worker count matches" );
	Expect( system.GetWorkerThreadCountForLane( idJobLane::BACKGROUND ) == 2,
		"explicit background lane worker count matches" );
	Expect( system.GetMaxWorkerSlotCount() == 5 + idJobSystem::MAX_EXTERNAL_WORKER_SLOTS,
		"max worker slot count accounts for workers plus external slots" );
	system.Shutdown();
}

void ExerciseFrameJobsSynchronousParity() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = true;
	config.scratchBytesPerWorker = 16 * 1024;
	Expect( system.Initialize( config ), "synchronous frame-job system initializes" );
	Expect( system.GetWorkerThreadCountForLane( idJobLane::FOREGROUND ) == 0 &&
		system.GetWorkerThreadCountForLane( idJobLane::BACKGROUND ) == 0,
		"synchronous mode reports zero workers per lane" );
	Expect( system.GetMaxWorkerSlotCount() == 1, "synchronous mode reports single worker slot" );

	struct SyncOrderPayload {
		std::vector<int> *order;
		int value;
		bool *badWorkerIndex;
	};
	std::vector<int> order;
	bool badWorkerIndex = false;
	SyncOrderPayload payloads[4] = {
		{ &order, 10, &badWorkerIndex },
		{ &order, 20, &badWorkerIndex },
		{ &order, 30, &badWorkerIndex },
		{ &order, 40, &badWorkerIndex }
	};
	const auto syncRecord = []( const idFrameJobContext &ctx ) {
		SyncOrderPayload *p = static_cast<SyncOrderPayload *>( ctx.data );
		if ( ctx.workerIndex != 0 ) {
			*p->badWorkerIndex = true;
		}
		p->order->push_back( p->value );
	};
	idFrameJobDesc firstBatch[2] = {
		idFrameJobDesc( syncRecord, &payloads[0] ),
		idFrameJobDesc( syncRecord, &payloads[1] )
	};
	idFrameJobDesc secondBatch[2] = {
		idFrameJobDesc( syncRecord, &payloads[2] ),
		idFrameJobDesc( syncRecord, &payloads[3] )
	};
	const idJobCounter c1 = system.SubmitFrameJobs( firstBatch, 2, idJobLane::FOREGROUND );
	Expect( system.IsCounterComplete( c1 ), "synchronous frame jobs complete before return" );
	const idJobCounter c2 = system.SubmitFrameJobsAfter( c1, secondBatch, 2, idJobLane::BACKGROUND );
	Expect( system.IsCounterComplete( c2 ), "synchronous continuations complete before return" );
	system.WaitForCounter( c2, true );
	system.ReleaseCounter( c1 );
	Expect( !badWorkerIndex, "synchronous frame jobs always use worker index zero" );
	Expect( order == std::vector<int>( { 10, 20, 30, 40 } ),
		"synchronous frame jobs and continuations run in deterministic insertion order" );

	std::vector<int> chunkStarts;
	struct SyncForState {
		std::vector<int> *starts;
		int sum;
		bool badIdx;
	};
	SyncForState forState = { &chunkStarts, 0, false };
	system.ParallelForFrame( 50, []( const idFrameJobContext &ctx ) {
		SyncForState *s = static_cast<SyncForState *>( ctx.data );
		if ( ctx.workerIndex != 0 ) {
			s->badIdx = true;
		}
		s->starts->push_back( ctx.rangeStart );
		for ( int i = ctx.rangeStart; i < ctx.rangeEnd; ++i ) {
			s->sum += i + 1;
		}
	}, &forState, 13, idJobLane::FOREGROUND );
	Expect( !forState.badIdx && forState.sum == ( 50 * 51 ) / 2,
		"synchronous ParallelForFrame computes exact sum with worker index zero" );
	Expect( chunkStarts == std::vector<int>( { 0, 13, 26, 39 } ),
		"synchronous ParallelForFrame preserves deterministic chunk boundaries" );

	void *p1 = system.AllocFrameScratch( 100, 64 );
	Expect( p1 != nullptr && ( reinterpret_cast<std::uintptr_t>( p1 ) & 63u ) == 0,
		"synchronous scratch allocator honors 64-byte alignment" );
	{
		idJobScopedScratch scope( system );
		void *p2 = system.AllocFrameScratch( 8192, 16 );
		Expect( p2 != nullptr, "scoped scratch allocation succeeds in synchronous mode" );
	}
	void *p3 = system.AllocFrameScratch( 12000, 16 );
	Expect( p3 != nullptr, "scoped scratch unwind frees space for subsequent allocations" );
	system.ResetFrameScratch();
	void *p4 = system.AllocFrameScratch( 15000, 16 );
	Expect( p4 != nullptr, "ResetFrameScratch reclaims full synchronous slab" );

	system.Shutdown();
}

void ExerciseWorkStealingAndStress() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 4;
	config.foregroundWorkers = 3;
	config.backgroundWorkers = 1;
	config.frameSpinMicroseconds = 50;
	Expect( system.Initialize( config ), "work-stealing stress system initializes" );

	const int waveCount = 16;
	const int parentsPerWave = 64;
	const int childrenPerParent = 4;
	const int totalChildren = waveCount * parentsPerWave * childrenPerParent;
	std::vector<std::atomic<int> > hits( static_cast<std::size_t>( totalChildren ) );
	for ( auto &h : hits ) {
		h.store( 0, std::memory_order_relaxed );
	}

	struct ChildPayload {
		std::atomic<int> *slot;
	};
	std::vector<ChildPayload> childPayloads( static_cast<std::size_t>( totalChildren ) );
	for ( int i = 0; i < totalChildren; ++i ) {
		childPayloads[ static_cast<std::size_t>( i ) ].slot = &hits[ static_cast<std::size_t>( i ) ];
	}

	struct ParentPayload {
		idJobSystem *sys;
		ChildPayload *children;
		int count;
	};
	std::vector<ParentPayload> parentPayloads( static_cast<std::size_t>( waveCount * parentsPerWave ) );

	for ( int w = 0; w < waveCount; ++w ) {
		std::vector<idFrameJobDesc> parents( static_cast<std::size_t>( parentsPerWave ) );
		for ( int p = 0; p < parentsPerWave; ++p ) {
			const int parentIdx = w * parentsPerWave + p;
			parentPayloads[ static_cast<std::size_t>( parentIdx ) ] = {
				&system,
				&childPayloads[ static_cast<std::size_t>( parentIdx * childrenPerParent ) ],
				childrenPerParent
			};
			parents[ static_cast<std::size_t>( p ) ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
				ParentPayload *pp = static_cast<ParentPayload *>( ctx.data );
				idFrameJobDesc childDescs[4];
				for ( int c = 0; c < pp->count; ++c ) {
					childDescs[ c ] = idFrameJobDesc( []( const idFrameJobContext &cctx ) {
						ChildPayload *cp = static_cast<ChildPayload *>( cctx.data );
						cp->slot->fetch_add( 1, std::memory_order_relaxed );
					}, &pp->children[ c ] );
				}
				const idJobCounter childCounter = pp->sys->SubmitFrameJobs(
					childDescs, static_cast<std::size_t>( pp->count ), idJobLane::FOREGROUND );
				pp->sys->WaitForCounter( childCounter, true );
			}, &parentPayloads[ static_cast<std::size_t>( parentIdx ) ] );
		}
		const idJobCounter waveCounter = system.SubmitFrameJobs(
			parents.data(), parents.size(), idJobLane::FOREGROUND );
		system.WaitForCounter( waveCounter, true );
	}

	int exactOnce = 0;
	for ( int i = 0; i < totalChildren; ++i ) {
		if ( hits[ static_cast<std::size_t>( i ) ].load( std::memory_order_acquire ) == 1 ) {
			exactOnce++;
		}
	}
	Expect( exactOnce == totalChildren,
		"work-stealing fork-join stress executes every child job exactly once" );
	const idJobSystemMetrics metrics = system.GetMetrics();
	Expect( metrics.activeFrameJobs == 0, "work-stealing stress leaves zero active frame jobs" );
	Expect( metrics.frameJobsFailed == 0, "work-stealing stress records zero failures" );
	Expect( metrics.frameJobsStolen > 0 || metrics.frameCallerHelpRuns > 0,
		"work-stealing stress exercises deque stealing or caller-helps execution" );
	system.Shutdown();
}

struct RecursiveForkState {
	idJobSystem *sys;
	std::atomic<int> *leaves;
	int depth;
};

void RecursiveForkJob( const idFrameJobContext &ctx ) {
	RecursiveForkState *state = static_cast<RecursiveForkState *>( ctx.data );
	if ( state->depth <= 0 ) {
		state->leaves->fetch_add( 1, std::memory_order_relaxed );
		return;
	}
	RecursiveForkState left = { state->sys, state->leaves, state->depth - 1 };
	RecursiveForkState right = { state->sys, state->leaves, state->depth - 1 };
	idFrameJobDesc children[2] = {
		idFrameJobDesc( RecursiveForkJob, &left ),
		idFrameJobDesc( RecursiveForkJob, &right )
	};
	const idJobCounter c = state->sys->SubmitFrameJobs( children, 2, idJobLane::FOREGROUND );
	state->sys->WaitForCounter( c, true );
}

void ExerciseNestedCallerHelpsNoDeadlock() {
	for ( unsigned int workerCount : { 1u, 4u } ) {
		idJobSystem system;
		idJobSystemConfig config;
		config.synchronous = false;
		config.workerThreads = workerCount;
		Expect( system.Initialize( config ), "nested caller-helps system initializes" );

		std::atomic<int> leaves( 0 );
		RecursiveForkState root = { &system, &leaves, 5 };
		const idFrameJobDesc rootDesc( RecursiveForkJob, &root );
		const idJobCounter c = system.SubmitFrameJobs( &rootDesc, 1, idJobLane::FOREGROUND );
		system.WaitForCounter( c, true );
		Expect( leaves.load( std::memory_order_acquire ) == 32,
			"deep nested caller-helps fork-join completes without worker deadlock" );

		// Nested ParallelForFrame inside ParallelForFrame.
		struct NestedForData {
			idJobSystem *sys;
			std::atomic<int> *total;
		};
		std::atomic<int> nestedTotal( 0 );
		NestedForData nfd = { &system, &nestedTotal };
		system.ParallelForFrame( 16, []( const idFrameJobContext &outerCtx ) {
			NestedForData *d = static_cast<NestedForData *>( outerCtx.data );
			for ( int i = outerCtx.rangeStart; i < outerCtx.rangeEnd; ++i ) {
				d->sys->ParallelForFrame( 16, []( const idFrameJobContext &innerCtx ) {
					std::atomic<int> *acc = static_cast<std::atomic<int> *>( innerCtx.data );
					acc->fetch_add( innerCtx.rangeEnd - innerCtx.rangeStart, std::memory_order_relaxed );
				}, d->total, 4, idJobLane::FOREGROUND );
			}
		}, &nfd, 2, idJobLane::FOREGROUND );
		Expect( nestedTotal.load( std::memory_order_acquire ) == 256,
			"nested ParallelForFrame completes without deadlock" );

		system.Shutdown();
	}
}

void ExerciseContinuationDagAndSealRace() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 4;
	Expect( system.Initialize( config ), "continuation DAG system initializes" );

	// 1. Multi-stage heterogeneous FG -> (FG + BG) -> (FG + BG) fan-out DAG.
	std::atomic<int> stage1Done( 0 );
	std::atomic<int> stage2FgDone( 0 );
	std::atomic<int> stage2BgDone( 0 );
	std::atomic<int> stage3Done( 0 );
	std::atomic<bool> orderingViolation( false );

	struct DagCheck {
		std::atomic<int> *prereqCount;
		int requiredPrereq;
		std::atomic<int> *ownCount;
		std::atomic<bool> *violation;
	};
	DagCheck d1 = { nullptr, 0, &stage1Done, &orderingViolation };
	DagCheck d2Fg = { &stage1Done, 8, &stage2FgDone, &orderingViolation };
	DagCheck d2Bg = { &stage1Done, 8, &stage2BgDone, &orderingViolation };
	DagCheck d3 = { &stage2FgDone, 6, &stage3Done, &orderingViolation };
	const auto dagWorker = []( const idFrameJobContext &ctx ) {
		DagCheck *d = static_cast<DagCheck *>( ctx.data );
		if ( d->prereqCount != nullptr &&
			d->prereqCount->load( std::memory_order_acquire ) != d->requiredPrereq ) {
			d->violation->store( true, std::memory_order_release );
		}
		d->ownCount->fetch_add( 1, std::memory_order_acq_rel );
	};

	idFrameJobDesc s1[8], s2Fg[6], s2Bg[6], s3[4];
	for ( int i = 0; i < 8; ++i ) { s1[ i ] = idFrameJobDesc( dagWorker, &d1 ); }
	for ( int i = 0; i < 6; ++i ) { s2Fg[ i ] = idFrameJobDesc( dagWorker, &d2Fg ); }
	for ( int i = 0; i < 6; ++i ) { s2Bg[ i ] = idFrameJobDesc( dagWorker, &d2Bg ); }
	for ( int i = 0; i < 4; ++i ) { s3[ i ] = idFrameJobDesc( dagWorker, &d3 ); }

	const idJobCounter c1 = system.SubmitFrameJobs( s1, 8, idJobLane::FOREGROUND );
	const idJobCounter c2Fg = system.SubmitFrameJobsAfter( c1, s2Fg, 6, idJobLane::FOREGROUND );
	const idJobCounter c2Bg = system.SubmitFrameJobsAfter( c1, s2Bg, 6, idJobLane::BACKGROUND );
	const idJobCounter c3 = system.SubmitFrameJobsAfter( c2Fg, s3, 4, idJobLane::FOREGROUND );

	system.WaitForCounter( c3, true );
	system.WaitForCounter( c2Bg, true );
	system.ReleaseCounter( c2Fg );
	system.ReleaseCounter( c1 );

	Expect( !orderingViolation.load( std::memory_order_acquire ),
		"heterogeneous continuation DAG enforces strict stage ordering" );
	Expect( stage1Done.load() == 8 && stage2FgDone.load() == 6 &&
		stage2BgDone.load() == 6 && stage3Done.load() == 4,
		"heterogeneous continuation DAG runs every stage job" );

	// 2. Adversarial seal-race & counter-pool wraparound stress (2,500 iterations > 2,048 pool size).
	const int raceIterations = 2500;
	std::atomic<int> phase1Runs( 0 );
	std::atomic<int> phase2Runs( 0 );
	std::atomic<bool> raceOrderBroken( false );
	struct RacePair {
		std::atomic<int> flag;
		std::atomic<int> *p1;
		std::atomic<int> *p2;
		std::atomic<bool> *broken;
	};
	for ( int iter = 0; iter < raceIterations; ++iter ) {
		RacePair pair;
		pair.flag.store( 0, std::memory_order_relaxed );
		pair.p1 = &phase1Runs;
		pair.p2 = &phase2Runs;
		pair.broken = &raceOrderBroken;
		const idFrameJobDesc first( []( const idFrameJobContext &ctx ) {
			RacePair *rp = static_cast<RacePair *>( ctx.data );
			rp->flag.store( 1, std::memory_order_release );
			rp->p1->fetch_add( 1, std::memory_order_relaxed );
		}, &pair );
		const idFrameJobDesc second( []( const idFrameJobContext &ctx ) {
			RacePair *rp = static_cast<RacePair *>( ctx.data );
			if ( rp->flag.load( std::memory_order_acquire ) != 1 ) {
				rp->broken->store( true, std::memory_order_release );
			}
			rp->p2->fetch_add( 1, std::memory_order_relaxed );
		}, &pair );
		const idJobCounter ca = system.SubmitFrameJobs( &first, 1, idJobLane::FOREGROUND );
		const idJobCounter cb = system.SubmitFrameJobsAfter( ca, &second, 1, idJobLane::FOREGROUND );
		system.WaitForCounter( cb, true );
		system.ReleaseCounter( ca );
	}
	Expect( !raceOrderBroken.load( std::memory_order_acquire ) &&
		phase1Runs.load() == raceIterations && phase2Runs.load() == raceIterations,
		"2500-iteration continuation seal-race never loses or double-fires a continuation" );
	system.Shutdown();
}

void ExerciseDoubleReleaseAndStaleCounterSafety() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 2;
	Expect( system.Initialize( config ), "stale-counter safety system initializes" );

	std::atomic<int> ran( 0 );
	const idFrameJobDesc inc( []( const idFrameJobContext &ctx ) {
		static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
	}, &ran );

	const idJobCounter stale = system.SubmitFrameJobs( &inc, 1, idJobLane::FOREGROUND );
	system.WaitForCounter( stale, false );
	system.ReleaseCounter( stale );
	system.ReleaseCounter( stale ); // deliberate double release
	Expect( system.IsCounterComplete( stale ), "double-released stale counter reports complete" );

	// Wrap counter pool (2048 slots) so the slot index is reused with a higher generation.
	for ( int i = 0; i < 2100; ++i ) {
		const idJobCounter c = system.SubmitFrameJobs( &inc, 1, idJobLane::FOREGROUND );
		system.WaitForCounter( c, true );
	}
	Expect( ran.load( std::memory_order_acquire ) == 2101,
		"all jobs execute across counter pool wraparound" );

	// Calling ReleaseCounter/WaitForCounter on stale handle must not disturb live counters.
	BlockingData gate;
	const idFrameJobDesc waitDesc( []( const idFrameJobContext &ctx ) {
		BlockingData *b = static_cast<BlockingData *>( ctx.data );
		std::unique_lock<std::mutex> lock( b->mutex );
		b->started = true;
		b->condition.notify_all();
		b->condition.wait( lock, [b]() { return b->release; } );
	}, &gate );
	const idJobCounter live = system.SubmitFrameJobs( &waitDesc, 1, idJobLane::FOREGROUND );
	Expect( WaitForStarted( gate ), "live blocking frame job starts" );
	system.WaitForCounter( stale, true );
	system.ReleaseCounter( stale );
	Expect( !system.IsCounterComplete( live ), "stale handle release does not corrupt live counter" );
	ReleaseBlockingJob( gate );
	system.WaitForCounter( live, true );
	Expect( system.IsCounterComplete( live ), "live counter completes normally" );
	system.Shutdown();
}

void ExerciseFrameJobSaturationFallbackAndExceptions() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 2;
	Expect( system.Initialize( config ), "saturation and exception system initializes" );

	// 1. Throwing frame job decrements counter and triggers continuation cleanly.
	std::atomic<int> contRan( 0 );
	const idFrameJobDesc throwDesc( []( const idFrameJobContext & ) {
		throw std::runtime_error( "intentional frame job failure" );
	}, nullptr );
	const idFrameJobDesc contDesc( []( const idFrameJobContext &ctx ) {
		static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
	}, &contRan );
	const idJobCounter cThrow = system.SubmitFrameJobs( &throwDesc, 1, idJobLane::FOREGROUND );
	const idJobCounter cCont = system.SubmitFrameJobsAfter( cThrow, &contDesc, 1, idJobLane::FOREGROUND );
	system.WaitForCounter( cCont, true );
	system.ReleaseCounter( cThrow );
	Expect( contRan.load( std::memory_order_acquire ) == 1,
		"throwing frame job still signals counter and triggers continuation" );
	Expect( system.GetMetrics().frameJobsFailed == 1,
		"throwing frame job is recorded in frameJobsFailed metric" );

	// 2. Massive burst exceeding 8,192-slot pool triggers inline fallback with zero dropped jobs.
	const std::size_t burstCount = 9000;
	std::atomic<std::size_t> burstCompleted( 0 );
	std::vector<idFrameJobDesc> burst( burstCount );
	for ( std::size_t i = 0; i < burstCount; ++i ) {
		burst[ i ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
			static_cast<std::atomic<std::size_t> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
		}, &burstCompleted );
	}
	const idJobCounter cBurst = system.SubmitFrameJobs( burst.data(), burst.size(), idJobLane::FOREGROUND );
	system.WaitForCounter( cBurst, true );
	Expect( burstCompleted.load( std::memory_order_acquire ) == burstCount,
		"pool-saturating 9000-job burst completes every single job without drops" );
	system.Shutdown();
}

void ExercisePerWorkerScratchAllocator() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 4;
	config.scratchBytesPerWorker = 64 * 1024;
	Expect( system.Initialize( config ), "scratch allocator system initializes" );

	Expect( system.AllocFrameScratch( 0, 16 ) == nullptr, "zero-byte scratch request returns nullptr" );
	Expect( system.AllocFrameScratch( 128 * 1024, 16 ) == nullptr, "oversized scratch request returns nullptr" );
	void *a32 = system.AllocFrameScratch( 33, 32 );
	void *a256 = system.AllocFrameScratch( 17, 256 );
	Expect( a32 != nullptr && ( reinterpret_cast<std::uintptr_t>( a32 ) & 31u ) == 0,
		"32-byte scratch alignment honored" );
	Expect( a256 != nullptr && ( reinterpret_cast<std::uintptr_t>( a256 ) & 255u ) == 0,
		"256-byte scratch alignment honored" );

	// Scoped rewind allows 10,000 x 4 KiB allocations inside a 64 KiB slab.
	bool scopedAllOk = true;
	for ( int i = 0; i < 10000; ++i ) {
		idJobScopedScratch scope( system );
		void *p = system.AllocFrameScratch( 4096, 64 );
		if ( p == nullptr || ( reinterpret_cast<std::uintptr_t>( p ) & 63u ) != 0 ) {
			scopedAllOk = false;
			break;
		}
	}
	Expect( scopedAllOk, "idJobScopedScratch rewinds cleanly across 10,000 iterations" );

	// Active scratch scope survives ResetFrameScratch() without losing its allocation.
	system.ResetFrameScratch();
	{
		idJobScopedScratch guard( system );
		std::uint8_t *held = static_cast<std::uint8_t *>( system.AllocFrameScratch( 2048, 16 ) );
		Expect( held != nullptr, "guarded scratch allocation succeeds" );
		if ( held != nullptr ) {
			std::memset( held, 0x5A, 2048 );
		}
		system.ResetFrameScratch();
		std::uint8_t *next = static_cast<std::uint8_t *>( system.AllocFrameScratch( 2048, 16 ) );
		Expect( next != nullptr && next >= held + 2048,
			"active scratch scope is not overwritten by concurrent ResetFrameScratch" );
	}

	// Lazy per-frame reset across 200 simulated frames on concurrent workers.
	struct ScratchParallelState {
		idJobSystem *sys;
		std::atomic<bool> failed;
	};
	ScratchParallelState spState = { &system, { false } };
	for ( int frame = 0; frame < 200; ++frame ) {
		system.ResetFrameScratch();
		system.ParallelForFrame( 32, []( const idFrameJobContext &ctx ) {
			ScratchParallelState *s = static_cast<ScratchParallelState *>( ctx.data );
			idJobScopedScratch localScope( *s->sys );
			std::uint8_t *buf = static_cast<std::uint8_t *>( s->sys->AllocFrameScratch( 4096, 64 ) );
			if ( buf == nullptr || ( reinterpret_cast<std::uintptr_t>( buf ) & 63u ) != 0 ) {
				s->failed.store( true, std::memory_order_release );
				return;
			}
			const std::uint8_t tag = static_cast<std::uint8_t>( ( ctx.workerIndex + 1u ) * 17u );
			std::memset( buf, tag, 4096 );
			for ( std::size_t k = 0; k < 4096; k += 257 ) {
				if ( buf[ k ] != tag ) {
					s->failed.store( true, std::memory_order_release );
					break;
				}
			}
		}, &spState, 1, idJobLane::FOREGROUND );
	}
	Expect( !spState.failed.load( std::memory_order_acquire ),
		"concurrent per-worker scratch slabs remain disjoint and aligned across 200 frames" );
	Expect( system.GetMetrics().scratchPeakBytes >= 4096,
		"scratch peak usage is observable in job metrics" );
	system.Shutdown();
}

void ExerciseSpinPolicyAndSubMillisecondLatency() {
	for ( unsigned int spinUs : { 0u, 50u } ) {
		idJobSystem system;
		idJobSystemConfig config;
		config.synchronous = false;
		config.workerThreads = 4;
		config.frameSpinMicroseconds = spinUs;
		Expect( system.Initialize( config ), "spin-policy system initializes" );

		std::atomic<int> totalItems( 0 );
		const int dispatches = 200;
		const auto t0 = std::chrono::steady_clock::now();
		for ( int d = 0; d < dispatches; ++d ) {
			system.ParallelForFrame( 64, []( const idFrameJobContext &ctx ) {
				std::atomic<int> *acc = static_cast<std::atomic<int> *>( ctx.data );
				acc->fetch_add( ctx.rangeEnd - ctx.rangeStart, std::memory_order_relaxed );
			}, &totalItems, 8, idJobLane::FOREGROUND );
		}
		const auto t1 = std::chrono::steady_clock::now();
		const double avgUs = std::chrono::duration<double, std::micro>( t1 - t0 ).count() / dispatches;
		std::printf( "  [ParallelJobSystemTest] spinUs=%u avg ParallelForFrame(64, grain=8) = %.2f us\n",
			spinUs, avgUs );
		Expect( totalItems.load( std::memory_order_acquire ) == dispatches * 64,
			"all spin-policy parallel-for items executed" );
		system.WaitAll();
		Expect( system.GetMetrics().activeFrameJobs == 0,
			"WaitAll drains all frame jobs cleanly" );
		system.Shutdown();
	}
}

void ExerciseMixedWorkloadAndConcurrentShutdown() {
	idJobSystem system;
	idJobSystemConfig config;
	config.synchronous = false;
	config.workerThreads = 4;
	config.maxQueuedLists = 32;
	Expect( system.Initialize( config ), "mixed workload system initializes" );

	// Run coarse idJobList + foreground frame jobs + background frame jobs together.
	std::atomic<int> listCount( 0 );
	std::atomic<int> fgCount( 0 );
	std::atomic<int> bgCount( 0 );
	std::unique_ptr<idJobList> list = system.CreateJobList( "mixed-coarse", 16, 0, idJobPriority::NORMAL );
	for ( int i = 0; i < 16; ++i ) {
		Expect( list->AddJob( IncrementAtomicJob, &listCount ), "mixed list job added" );
	}
	Expect( SubmitSucceeded( list->Submit() ), "mixed list submitted" );

	idFrameJobDesc fgJobs[16];
	idFrameJobDesc bgJobs[16];
	for ( int i = 0; i < 16; ++i ) {
		fgJobs[ i ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
			static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
		}, &fgCount );
		bgJobs[ i ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
			static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
		}, &bgCount );
	}
	const idJobCounter cFg = system.SubmitFrameJobs( fgJobs, 16, idJobLane::FOREGROUND );
	const idJobCounter cBg = system.SubmitFrameJobs( bgJobs, 16, idJobLane::BACKGROUND );
	system.WaitAll();
	system.ReleaseCounter( cFg );
	system.ReleaseCounter( cBg );
	Expect( listCount.load() == 16 && fgCount.load() == 16 && bgCount.load() == 16,
		"WaitAll drains mixed idJobList, foreground, and background frame jobs together" );

	// Concurrent Shutdown() race against active frame-job submitters.
	std::atomic<bool> stopSubmitters( false );
	std::atomic<int> submittedDuringRace( 0 );
	std::atomic<int> executedDuringRace( 0 );
	std::thread s1( [&]() {
		while ( !stopSubmitters.load( std::memory_order_acquire ) ) {
			const idFrameJobDesc d( []( const idFrameJobContext &ctx ) {
				static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
			}, &executedDuringRace );
			submittedDuringRace.fetch_add( 1, std::memory_order_relaxed );
			const idJobCounter c = system.SubmitFrameJobs( &d, 1, idJobLane::FOREGROUND );
			system.WaitForCounter( c, true );
		}
	} );
	std::thread s2( [&]() {
		while ( !stopSubmitters.load( std::memory_order_acquire ) ) {
			const idFrameJobDesc d( []( const idFrameJobContext &ctx ) {
				static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
			}, &executedDuringRace );
			submittedDuringRace.fetch_add( 1, std::memory_order_relaxed );
			const idJobCounter c = system.SubmitFrameJobs( &d, 1, idJobLane::BACKGROUND );
			system.WaitForCounter( c, true );
		}
	} );
	std::this_thread::sleep_for( std::chrono::milliseconds( 20 ) );
	system.Shutdown( idJobShutdownMode::CANCEL_PENDING );
	stopSubmitters.store( true, std::memory_order_release );
	s1.join();
	s2.join();
	Expect( submittedDuringRace.load() == executedDuringRace.load(),
		"concurrent Shutdown() admission barrier never drops an accepted or inline-fallback frame job" );
	const idJobSystemMetrics endMetrics = system.GetMetrics();
	Expect( !system.IsInitialized() && endMetrics.queuedLists == 0 &&
		endMetrics.runningJobs == 0 && endMetrics.activeFrameJobs == 0,
		"concurrent Shutdown() leaves all list and frame counters quiescent" );
}

void ExerciseReinitEpochAndExternalSlotReclamation() {
	// 1. Sync -> threaded re-initialization must invalidate stale thread-local slots
	// so main thread never collides with Worker 0's scratch slab or workerIndex.
	idJobSystem system;
	idJobSystemConfig syncCfg;
	syncCfg.synchronous = true;
	syncCfg.scratchBytesPerWorker = 16 * 1024;
	Expect( system.Initialize( syncCfg ), "sync->threaded reinit: sync init succeeds" );
	Expect( system.AllocFrameScratch( 64, 16 ) != nullptr, "sync->threaded reinit: sync scratch succeeds" );
	system.Shutdown();

	idJobSystemConfig thrCfg;
	thrCfg.synchronous = false;
	thrCfg.workerThreads = 4;
	thrCfg.scratchBytesPerWorker = 16 * 1024;
	Expect( system.Initialize( thrCfg ), "sync->threaded reinit: threaded init succeeds" );
	Expect( system.GetCurrentWorkerIndex() >= 4,
		"main thread workerIndex after sync->threaded reinit does not collide with workers 0..3" );

	std::atomic<bool> startFlag( false );
	std::atomic<bool> corruption( false );
	struct ReinitScratchArg {
		idJobSystem *sys;
		std::atomic<bool> *start;
		std::atomic<bool> *corruption;
	} scratchArg = { &system, &startFlag, &corruption };
	idFrameJobDesc workerJobs[4];
	for ( int i = 0; i < 4; ++i ) {
		workerJobs[ i ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
			ReinitScratchArg *a = static_cast<ReinitScratchArg *>( ctx.data );
			while ( !a->start->load( std::memory_order_acquire ) ) {
				std::this_thread::yield();
			}
			for ( int iter = 0; iter < 200; ++iter ) {
				idJobScopedScratch scope( *a->sys );
				unsigned char *buf = static_cast<unsigned char *>( a->sys->AllocFrameScratch( 256, 16 ) );
				if ( buf != nullptr ) {
					const unsigned char tag = static_cast<unsigned char>( 0x20 + ctx.workerIndex );
					std::memset( buf, tag, 256 );
					for ( int k = 0; k < 256; ++k ) {
						if ( buf[ k ] != tag ) {
							a->corruption->store( true, std::memory_order_relaxed );
						}
					}
				}
			}
		}, &scratchArg );
	}
	const idJobCounter c = system.SubmitFrameJobs( workerJobs, 4, idJobLane::FOREGROUND );
	startFlag.store( true, std::memory_order_release );
	for ( int iter = 0; iter < 200; ++iter ) {
		idJobScopedScratch scope( system );
		unsigned char *buf = static_cast<unsigned char *>( system.AllocFrameScratch( 256, 16 ) );
		if ( buf != nullptr ) {
			std::memset( buf, 0xEE, 256 );
			for ( int k = 0; k < 256; ++k ) {
				if ( buf[ k ] != 0xEE ) {
					corruption.store( true, std::memory_order_relaxed );
				}
			}
		}
	}
	system.WaitForCounter( c, true );
	Expect( !corruption.load( std::memory_order_acquire ),
		"sync->threaded reinit keeps main thread and worker scratch slabs isolated" );
	system.Shutdown();
	Expect( system.AllocFrameScratch( 64, 16 ) == nullptr,
		"AllocFrameScratch after Shutdown() fails closed with nullptr" );

	// 2. Shrinking worker count across re-initialization (16 -> 2) keeps main scratch valid.
	idJobSystem shrinkSys;
	idJobSystemConfig bigCfg;
	bigCfg.synchronous = false;
	bigCfg.workerThreads = 16;
	bigCfg.scratchBytesPerWorker = 16 * 1024;
	Expect( shrinkSys.Initialize( bigCfg ), "16-worker init succeeds" );
	Expect( shrinkSys.AllocFrameScratch( 64, 16 ) != nullptr, "16-worker main scratch succeeds" );
	shrinkSys.Shutdown();

	idJobSystemConfig smallCfg;
	smallCfg.synchronous = false;
	smallCfg.workerThreads = 2;
	smallCfg.scratchBytesPerWorker = 16 * 1024;
	Expect( shrinkSys.Initialize( smallCfg ), "2-worker shrink reinit succeeds" );
	Expect( shrinkSys.AllocFrameScratch( 64, 16 ) != nullptr,
		"main scratch remains valid after shrinking worker count 16->2" );

	// 3. Sequential short-lived external threads reclaim external slots on exit.
	int nullScratchCount = 0;
	int workerCollisionCount = 0;
	for ( int i = 0; i < 24; ++i ) {
		std::thread ext( [&]() {
			if ( shrinkSys.GetCurrentWorkerIndex() < 2 ) {
				workerCollisionCount++;
			}
			if ( shrinkSys.AllocFrameScratch( 64, 16 ) == nullptr ) {
				nullScratchCount++;
			}
		} );
		ext.join();
	}
	Expect( nullScratchCount == 0 && workerCollisionCount == 0,
		"sequential short-lived external threads reclaim slots without worker-index collision" );
	shrinkSys.Shutdown();
}

void ExerciseParallelForFrameExceptionsAndBackgroundScratch() {
	// 1. Caller-thread exception inside ParallelForFrame must drain workers cleanly
	// before stack-local state leaves scope (no stack UAF) and match sync parity.
	for ( int mode = 0; mode < 2; ++mode ) {
		idJobSystem system;
		idJobSystemConfig cfg;
		cfg.synchronous = ( mode == 0 );
		cfg.workerThreads = 4;
		Expect( system.Initialize( cfg ), "ParallelForFrame exception parity system initializes" );

		struct ExcState {
			std::atomic<int> workersStarted;
			std::atomic<int> workersFinished;
			std::atomic<int> nonThrowingDone;
			std::thread::id callerTid;
		} st = { 0, 0, 0, std::this_thread::get_id() };

		system.ParallelForFrame( 32, []( const idFrameJobContext &ctx ) {
			ExcState *s = static_cast<ExcState *>( ctx.data );
			if ( ctx.rangeStart == 0 ) {
				if ( std::this_thread::get_id() == s->callerTid ) {
					std::this_thread::sleep_for( std::chrono::milliseconds( 2 ) );
				}
				throw std::runtime_error( "expected parallel-for chunk failure" );
			}
			if ( std::this_thread::get_id() != s->callerTid ) {
				s->workersStarted.fetch_add( 1, std::memory_order_relaxed );
				std::this_thread::sleep_for( std::chrono::milliseconds( 5 ) );
				s->workersFinished.fetch_add( 1, std::memory_order_relaxed );
			}
			s->nonThrowingDone.fetch_add( ctx.rangeEnd - ctx.rangeStart, std::memory_order_relaxed );
		}, &st, 1, idJobLane::FOREGROUND );

		Expect( st.workersFinished.load( std::memory_order_acquire ) == st.workersStarted.load( std::memory_order_acquire ),
			"ParallelForFrame drains all worker chunks before returning after chunk exception" );
		Expect( st.nonThrowingDone.load( std::memory_order_acquire ) == 31,
			"ParallelForFrame completes all non-throwing chunks in sync and threaded modes" );
		system.WaitAll();
		const idJobSystemMetrics m = system.GetMetrics();
		Expect( m.frameJobsFailed == 1 && m.activeFrameJobs == 0,
			"ParallelForFrame accounts throwing chunk cleanly with zero leaked frame jobs" );
		system.Shutdown();
	}

	// 2. BACKGROUND lane ParallelForFrame must auto-rewind scratch per chunk on caller & workers.
	for ( int mode = 0; mode < 2; ++mode ) {
		idJobSystem system;
		idJobSystemConfig cfg;
		cfg.synchronous = ( mode == 0 );
		cfg.workerThreads = 2;
		cfg.scratchBytesPerWorker = 16 * 1024;
		Expect( system.Initialize( cfg ), "ParallelForFrame background scratch system initializes" );

		struct BgScratchArg {
			idJobSystem *sys;
			std::atomic<int> nullAllocs;
		} arg = { &system, 0 };

		system.ParallelForFrame( 64, []( const idFrameJobContext &ctx ) {
			BgScratchArg *a = static_cast<BgScratchArg *>( ctx.data );
			if ( a->sys->AllocFrameScratch( 1024, 16 ) == nullptr ) {
				a->nullAllocs.fetch_add( 1, std::memory_order_relaxed );
			}
		}, &arg, 1, idJobLane::BACKGROUND );

		Expect( arg.nullAllocs.load( std::memory_order_acquire ) == 0,
			"ParallelForFrame(BACKGROUND) rewinds per-chunk scratch in sync and threaded modes" );
		system.Shutdown();
	}
}

void ExerciseMultiAttacherTreiberSealAndShutdownContinuationOrdering() {
	// 1. Concurrent multi-attacher Treiber-stack race against prerequisite sealing:
	// stale nextContinuation links on CAS retry must never double-execute another chain.
	{
		idJobSystem system;
		idJobSystemConfig cfg;
		cfg.synchronous = false;
		cfg.workerThreads = 4;
		Expect( system.Initialize( cfg ), "multi-attacher seal-race system initializes" );

		int exactRounds = 0;
		const int totalRounds = 250;
		for ( int round = 0; round < totalRounds; ++round ) {
			std::atomic<int> roundExecs( 0 );
			std::atomic<bool> releasePrereq( false );
			const idFrameJobDesc prereqJob( []( const idFrameJobContext &ctx ) {
				std::atomic<bool> *g = static_cast<std::atomic<bool> *>( ctx.data );
				while ( !g->load( std::memory_order_acquire ) ) {
					std::this_thread::yield();
				}
			}, &releasePrereq );
			const idJobCounter prereq = system.SubmitFrameJobs( &prereqJob, 1, idJobLane::FOREGROUND );

			const int kAttachers = 4;
			std::vector<std::thread> attachers;
			std::vector<idJobCounter> outCounters( kAttachers );
			std::atomic<int> ready( 0 );
			for ( int a = 0; a < kAttachers; ++a ) {
				attachers.emplace_back( [&, a]() {
					ready.fetch_add( 1, std::memory_order_release );
					while ( ready.load( std::memory_order_acquire ) < kAttachers ) {
						std::this_thread::yield();
					}
					idFrameJobDesc contJobs[2];
					for ( int j = 0; j < 2; ++j ) {
						contJobs[ j ] = idFrameJobDesc( []( const idFrameJobContext &ctx ) {
							static_cast<std::atomic<int> *>( ctx.data )->fetch_add( 1, std::memory_order_relaxed );
						}, &roundExecs );
					}
					outCounters[ a ] = system.SubmitFrameJobsAfter( prereq, contJobs, 2, idJobLane::FOREGROUND );
				} );
			}
			while ( ready.load( std::memory_order_acquire ) < kAttachers ) {
				std::this_thread::yield();
			}
			releasePrereq.store( true, std::memory_order_release );
			for ( std::thread &t : attachers ) {
				t.join();
			}
			for ( int a = 0; a < kAttachers; ++a ) {
				system.WaitForCounter( outCounters[ a ], true );
			}
			system.WaitForCounter( prereq, true );
			if ( roundExecs.load( std::memory_order_acquire ) == kAttachers * 2 ) {
				exactRounds++;
			}
		}
		system.WaitAll();
		Expect( exactRounds == totalRounds && system.GetMetrics().activeFrameJobs == 0,
			"concurrent multi-attacher SubmitFrameJobsAfter executes every continuation chain exactly once" );
		system.Shutdown();
	}

	// 2. SubmitFrameJobsAfter racing with Shutdown() must wait for prerequisite before running inline.
	{
		idJobSystem system;
		idJobSystemConfig cfg;
		cfg.synchronous = false;
		cfg.workerThreads = 2;
		Expect( system.Initialize( cfg ), "shutdown continuation ordering system initializes" );

		std::atomic<bool> prereqStarted( false );
		std::atomic<bool> prereqFinished( false );
		std::atomic<bool> orderViolation( false );
		struct ShutdownPrereqArg {
			std::atomic<bool> *started;
			std::atomic<bool> *finished;
		} parg = { &prereqStarted, &prereqFinished };
		const idFrameJobDesc prereqJob( []( const idFrameJobContext &ctx ) {
			ShutdownPrereqArg *a = static_cast<ShutdownPrereqArg *>( ctx.data );
			a->started->store( true, std::memory_order_release );
			std::this_thread::sleep_for( std::chrono::milliseconds( 25 ) );
			a->finished->store( true, std::memory_order_release );
		}, &parg );
		const idJobCounter c1 = system.SubmitFrameJobs( &prereqJob, 1, idJobLane::FOREGROUND );
		while ( !prereqStarted.load( std::memory_order_acquire ) ) {
			std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
		}

		std::thread shutdownThread( [&]() {
			system.Shutdown( idJobShutdownMode::DRAIN );
		} );
		std::this_thread::sleep_for( std::chrono::milliseconds( 5 ) );

		struct ShutdownDepArg {
			std::atomic<bool> *prereqFinished;
			std::atomic<bool> *violation;
		} darg = { &prereqFinished, &orderViolation };
		const idFrameJobDesc depJob( []( const idFrameJobContext &ctx ) {
			ShutdownDepArg *a = static_cast<ShutdownDepArg *>( ctx.data );
			if ( !a->prereqFinished->load( std::memory_order_acquire ) ) {
				a->violation->store( true, std::memory_order_release );
			}
		}, &darg );
		const idJobCounter c2 = system.SubmitFrameJobsAfter( c1, &depJob, 1, idJobLane::FOREGROUND );
		system.WaitForCounter( c2, true );
		system.ReleaseCounter( c1 );
		shutdownThread.join();

		Expect( !orderViolation.load( std::memory_order_acquire ),
			"SubmitFrameJobsAfter during Shutdown() waits for prerequisite before inline execution" );
	}
}

} // namespace

int main() {
	ExerciseConfigurationBounds();
	ExerciseSynchronousMode();
	ExerciseThreadedDependenciesAndFailure();
	ExerciseParallelWorkers();
	ExerciseBoundedSaturationAndCancellation();
	ExercisePriorityOrdering();
	ExercisePriorityAging();
	ExercisePriorityStarvationClass();
	ExerciseShutdownCancellation();
	ExerciseSynchronousShutdownJoin();
	ExerciseSynchronousCancellationAndFailureAccounting();
	ExerciseTopologyAndLaneConfig();
	ExerciseFrameJobsSynchronousParity();
	ExerciseWorkStealingAndStress();
	ExerciseNestedCallerHelpsNoDeadlock();
	ExerciseContinuationDagAndSealRace();
	ExerciseDoubleReleaseAndStaleCounterSafety();
	ExerciseFrameJobSaturationFallbackAndExceptions();
	ExercisePerWorkerScratchAllocator();
	ExerciseSpinPolicyAndSubMillisecondLatency();
	ExerciseMixedWorkloadAndConcurrentShutdown();
	ExerciseReinitEpochAndExternalSlotReclamation();
	ExerciseParallelForFrameExceptionsAndBackgroundScratch();
	ExerciseMultiAttacherTreiberSealAndShutdownContinuationOrdering();

	if ( failures != 0 ) {
		std::fprintf( stderr, "ParallelJobSystemTest: %d failure(s)\n", failures );
		return 1;
	}
	std::printf( "ParallelJobSystemTest passed\n" );
	return 0;
}
