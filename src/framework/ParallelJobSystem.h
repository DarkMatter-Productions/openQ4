/*
===========================================================================

openQ4 portable parallel job system

The job-list architecture is informed by id Software's GPLv3 Doom 3 BFG
idParallelJobList design.  This implementation is original openQ4 code: it
uses portable C++ sleepable synchronization, explicit bounds and cooperative
cancellation instead of carrying over BFG's platform-specific worker code or
spin-wait behavior.

===========================================================================
*/

#ifndef __PARALLEL_JOB_SYSTEM_H__
#define __PARALLEL_JOB_SYSTEM_H__

#include "JobTypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

class idJobList;
struct idJobListState;
struct idJobSystemImpl;

class idJobCancellationToken {
public:
	idJobCancellationToken();

	bool				IsCancellationRequested() const;
	explicit			operator bool() const;

private:
	explicit idJobCancellationToken( const std::shared_ptr<std::atomic<bool> > &flag );

	std::shared_ptr<std::atomic<bool> > flag;

	friend class idJobList;
	friend class idJobSystem;
	friend struct idJobListState;
	friend struct idJobSystemImpl;
};

struct idJobContext {
	void *				data;
	unsigned int		workerIndex;
	idJobCancellationToken cancellation;

	bool IsCancellationRequested() const {
		return cancellation.IsCancellationRequested();
	}
};

typedef void ( *idJobFunction )( const idJobContext &context );

enum class idJobPriority {
	LOW = 0,
	NORMAL,
	HIGH
};

enum class idJobListStatus {
	BUILDING = 0,
	WAITING,
	READY,
	RUNNING,
	COMPLETED,
	CANCELLING,
	CANCELLED,
	FAILED
};

enum class idJobSubmitResult {
	ACCEPTED = 0,
	EXECUTED_SYNCHRONOUSLY,
	QUEUE_FULL,
	INVALID_STATE,
	INVALID_DEPENDENCY,
	DEPENDENCY_FAILED,
	SYSTEM_UNAVAILABLE
};

enum class idJobShutdownMode {
	DRAIN = 0,
	CANCEL_PENDING
};

enum class idJobLane : std::uint8_t {
	FOREGROUND = 0,
	BACKGROUND = 1
};

struct idJobCpuTopology {
	unsigned int		totalLogicalCores;
	unsigned int		performanceCores;
	unsigned int		efficiencyCores;
	bool				isHybrid;

	idJobCpuTopology();
};

struct idJobCounter {
	std::uint64_t		handle;

	idJobCounter() : handle( 0 ) {}
	explicit idJobCounter( const std::uint64_t value ) : handle( value ) {}

	bool IsValid() const {
		return handle != 0;
	}
};

struct idJobScratchMark {
	std::size_t			offset;
	std::uint64_t		generation;
	unsigned int		slotIndex;
	bool				valid;

	idJobScratchMark()
		: offset( 0 )
		, generation( 0 )
		, slotIndex( 0 )
		, valid( false ) {
	}
};

struct idJobSystemConfig {
	unsigned int		workerThreads;
	std::size_t			maxQueuedLists;
	bool				synchronous;
	unsigned int		foregroundWorkers;
	unsigned int		backgroundWorkers;
	unsigned int		frameSpinMicroseconds;
	std::size_t			scratchBytesPerWorker;
	bool				enableHybridQoS;

	idJobSystemConfig();
};

struct idJobListMetrics {
	idJobListStatus		status;
	std::size_t		jobCapacity;
	std::size_t		dependencyCapacity;
	std::uint64_t		submittedJobs;
	std::uint64_t		executedJobs;
	std::uint64_t		cancelledJobs;
	std::uint64_t		failedJobs;
	std::uint64_t		submitTimeMicroseconds;
	std::uint64_t		startTimeMicroseconds;
	std::uint64_t		finishTimeMicroseconds;
	std::uint64_t		waitTimeMicroseconds;
	std::uint64_t		executionTimeMicroseconds;

	idJobListMetrics();
};

struct idJobSystemMetrics {
	std::uint64_t		submittedLists;
	std::uint64_t		rejectedSubmissions;
	std::uint64_t		completedLists;
	std::uint64_t		cancelledLists;
	std::uint64_t		failedLists;
	std::uint64_t		submittedJobs;
	std::uint64_t		executedJobs;
	std::uint64_t		cancelledJobs;
	std::uint64_t		failedJobs;
	std::uint64_t		workerWakeups;
	std::uint64_t		priorityPromotions;
	std::uint64_t		totalExecutionMicroseconds;
	std::uint64_t		totalWaitMicroseconds;
	std::size_t		queuedLists;
	std::size_t		queueHighWatermark;
	std::size_t		runningJobs;
	std::size_t		sleepingWorkers;
	unsigned int		workerThreads;
	bool				synchronous;
	bool				accepting;

	// High-frequency frame-job, work-stealing, lane, and scratch metrics (CORE-18).
	std::uint64_t		frameJobsSubmitted;
	std::uint64_t		frameJobsExecuted;
	std::uint64_t		frameJobsExecutedInline;
	std::uint64_t		frameJobsFailed;
	std::uint64_t		frameJobsStolen;
	std::uint64_t		frameContinuationsTriggered;
	std::uint64_t		frameInlineFallbacks;
	std::uint64_t		frameSpinHits;
	std::uint64_t		frameCallerHelpRuns;
	std::uint64_t		activeFrameJobs;
	std::size_t			scratchBytesPerWorker;
	std::size_t			scratchPeakBytes;
	unsigned int		foregroundWorkers;
	unsigned int		backgroundWorkers;
	idJobCpuTopology	topology;

	idJobSystemMetrics();
};

class idJobSystem {
public:
	static constexpr unsigned int MAX_EXTERNAL_WORKER_SLOTS = 16;

	idJobSystem();
	~idJobSystem();

	idJobSystem( const idJobSystem & ) = delete;
	idJobSystem &operator=( const idJobSystem & ) = delete;

	bool				Initialize( const idJobSystemConfig &config );
	void				Shutdown( idJobShutdownMode mode = idJobShutdownMode::DRAIN );
	void				CancelAll();
	void				WaitAll();

	bool				IsInitialized() const;
	bool				IsSynchronous() const;
	unsigned int		GetWorkerThreadCount() const;
	unsigned int		GetWorkerThreadCountForLane( idJobLane lane ) const;
	unsigned int		GetMaxWorkerSlotCount() const;
	unsigned int		GetCurrentWorkerIndex() const;
	idJobCpuTopology	GetCpuTopology() const;
	idJobSystemMetrics	GetMetrics() const;

	// Coarse-batch list API (level load, audio decode, retained UI rasterization).
	std::unique_ptr<idJobList> CreateJobList( const char *name,
		std::size_t maxJobs, std::size_t maxDependencies = 0,
		idJobPriority priority = idJobPriority::NORMAL );

	// High-frequency zero-allocation frame-job API (CORE-18).
	idJobCounter		SubmitFrameJobs( const idFrameJobDesc *jobs, std::size_t count,
		idJobLane lane = idJobLane::FOREGROUND );
	idJobCounter		SubmitFrameJobsAfter( idJobCounter prerequisite,
		const idFrameJobDesc *jobs, std::size_t count,
		idJobLane lane = idJobLane::FOREGROUND );
	void				WaitForCounter( idJobCounter counter, bool releaseAfterWait = true );
	bool				IsCounterComplete( idJobCounter counter ) const;
	void				ReleaseCounter( idJobCounter counter );
	void				ParallelForFrame( int count, idFrameJobFunction function, void *data,
		int minGrain = 1, idJobLane lane = idJobLane::FOREGROUND );

	// Per-worker linear frame scratch allocator (16-byte+ aligned, lazy frame reset).
	void *				AllocFrameScratch( std::size_t bytes, std::size_t alignment = 16 );
	idJobScratchMark	BeginScratchScope();
	void				EndScratchScope( const idJobScratchMark &mark );
	void				ResetFrameScratch();

	static unsigned int ResolveWorkerThreadCount( int requestedThreads );
	static idJobCpuTopology DetectCpuTopology();

private:
	std::shared_ptr<idJobSystemImpl> impl;

	friend class idJobList;
};

class idJobScopedScratch {
public:
	explicit idJobScopedScratch( idJobSystem &system_ )
		: system( system_ )
		, mark( system_.BeginScratchScope() ) {
	}

	~idJobScopedScratch() {
		system.EndScratchScope( mark );
	}

	idJobScopedScratch( const idJobScopedScratch & ) = delete;
	idJobScopedScratch &operator=( const idJobScopedScratch & ) = delete;

private:
	idJobSystem &		system;
	idJobScratchMark	mark;
};

class idJobList {
public:
	~idJobList();

	idJobList( const idJobList & ) = delete;
	idJobList &operator=( const idJobList & ) = delete;
	idJobList( idJobList &&other ) noexcept;
	idJobList &operator=( idJobList &&other ) noexcept;

	bool				AddJob( idJobFunction function, void *data );
	bool				AddDependency( const idJobList &dependency );
	idJobSubmitResult	Submit();
	bool				Cancel();
	bool				Wait();
	bool				TryWait() const;

	idJobListStatus		GetStatus() const;
	idJobListMetrics		GetMetrics() const;
	idJobCancellationToken GetCancellationToken() const;
	const char *		GetName() const;

private:
	explicit idJobList( const std::shared_ptr<idJobListState> &state );

	std::shared_ptr<idJobListState> state;

	friend class idJobSystem;
};

extern idJobSystem jobSystem;

const char *idJobListStatusName( idJobListStatus status );
const char *idJobSubmitResultName( idJobSubmitResult result );

#endif
