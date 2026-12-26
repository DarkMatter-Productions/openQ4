/*
===========================================================================

openQ4 portable parallel job system

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

The coarse idJobList scheduling model is informed by id Software's Doom 3 BFG
idParallelJobList, released under GPLv3.  This implementation is original
openQ4 code combining sleepable bounded coarse lists with a lock-free
work-stealing Chase-Lev frame-job scheduler, atomic counters/continuations,
caller-helps waits, QoS worker lanes, and per-worker linear scratch slabs.

===========================================================================
*/

#include "ParallelJobSystem.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#ifdef snprintf
#undef snprintf
#endif
#ifdef vsnprintf
#undef vsnprintf
#endif
#include <cstring>
#ifdef strcmp
#undef strcmp
#endif
#ifdef strncmp
#undef strncmp
#endif
#include <exception>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined( _WIN32 )
#include <cwchar>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined( _M_X64 ) || defined( _M_IX86 ) || defined( __x86_64__ ) || defined( __i386__ )
#include <immintrin.h>
#elif defined( _M_ARM64 )
#include <intrin.h>
#endif

#if defined( __APPLE__ )
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/sysctl.h>
#elif defined( __linux__ )
#include <pthread.h>
#include <sys/time.h>
#include <sys/resource.h>
#elif defined( __FreeBSD__ )
#include <pthread.h>
#include <pthread_np.h>
#endif

namespace {

const unsigned int MAX_JOB_WORKERS = 32;
const std::size_t MAX_JOB_LIST_CAPACITY = 1024;
const std::size_t MAX_JOBS_PER_LIST = 1024 * 1024;
const std::size_t MAX_DEPENDENCIES_PER_LIST = 256;
const std::size_t MAX_JOB_LIST_NAME = 63;
const std::uint64_t JOB_LIST_STARVATION_THRESHOLD = 8;

const std::size_t FRAME_DEQUE_CAPACITY = 4096;
const std::size_t FRAME_INJECTION_FG_CAPACITY = 8192;
const std::size_t FRAME_INJECTION_BG_CAPACITY = 4096;
const std::size_t FRAME_JOB_POOL_CAPACITY = 8192;
const std::size_t FRAME_COUNTER_POOL_CAPACITY = 2048;
const std::size_t DEFAULT_SCRATCH_BYTES_PER_WORKER = 256 * 1024;
const std::size_t MAX_SCRATCH_BYTES_PER_WORKER = 16 * 1024 * 1024;
const unsigned int DEFAULT_FRAME_SPIN_MICROSECONDS = 50;
const unsigned int MAX_FRAME_SPIN_MICROSECONDS = 2000;
const std::size_t TIMELINE_EVENTS_PER_SLOT = 512;
const std::size_t TIMELINE_EVENTS_MASK = TIMELINE_EVENTS_PER_SLOT - 1;
const unsigned int MAX_TIMELINE_SLOTS = MAX_JOB_WORKERS + idJobSystem::MAX_EXTERNAL_WORKER_SLOTS;
static_assert( ( TIMELINE_EVENTS_PER_SLOT & TIMELINE_EVENTS_MASK ) == 0 && TIMELINE_EVENTS_PER_SLOT >= 16,
	"TIMELINE_EVENTS_PER_SLOT must be a power of two" );

const std::uint32_t INVALID_SLOT_INDEX = 0xFFFFFFFFu;
const std::uint32_t CONTINUATION_SEALED = 0xFFFFFFFFu;
const std::uint32_t CONTINUATION_EMPTY = 0xFFFFFFFEu;

void PackInlineName24( const char *src, std::uint64_t &w0, std::uint64_t &w1, std::uint64_t &w2 ) {
	char buf[24] = {};
	if ( src != nullptr ) {
		std::size_t len = 0;
		while ( len < 23 && src[ len ] != '\0' ) {
			buf[ len ] = src[ len ];
			++len;
		}
		buf[ len ] = '\0';
	}
	std::memcpy( &w0, buf + 0, 8 );
	std::memcpy( &w1, buf + 8, 8 );
	std::memcpy( &w2, buf + 16, 8 );
}

void UnpackInlineName24( const std::uint64_t w0, const std::uint64_t w1, const std::uint64_t w2, char out[24] ) {
	std::memcpy( out + 0, &w0, 8 );
	std::memcpy( out + 8, &w1, 8 );
	std::memcpy( out + 16, &w2, 8 );
	out[ 23 ] = '\0';
}

inline std::uint64_t PackTimelineMeta( const std::uint8_t category, const std::uint8_t flags,
	const std::uint8_t lane, const std::uint8_t isWorker,
	const std::uint16_t timelineGen, const std::uint16_t threadSlot ) {
	return static_cast<std::uint64_t>( category ) |
		( static_cast<std::uint64_t>( flags ) << 8 ) |
		( static_cast<std::uint64_t>( lane ) << 16 ) |
		( static_cast<std::uint64_t>( isWorker ) << 24 ) |
		( static_cast<std::uint64_t>( timelineGen ) << 32 ) |
		( static_cast<std::uint64_t>( threadSlot ) << 48 );
}

void AppendJsonEscaped( std::string &out, const char *text ) {
	if ( text == nullptr ) {
		return;
	}
	for ( const unsigned char *p = reinterpret_cast<const unsigned char *>( text ); *p != '\0'; ++p ) {
		const unsigned char c = *p;
		switch ( c ) {
			case '\"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if ( c < 0x20 ) {
					char hex[8];
					std::snprintf( hex, sizeof( hex ), "\\u%04x", static_cast<unsigned int>( c ) );
					out += hex;
				} else {
					out.push_back( static_cast<char>( c ) );
				}
				break;
		}
	}
}

std::atomic<std::uint64_t> g_nextJobSystemInstanceId( 1 );

inline void JobCpuPause() {
#if defined( _M_X64 ) || defined( _M_IX86 ) || defined( __x86_64__ ) || defined( __i386__ )
	_mm_pause();
#elif defined( _M_ARM64 )
	__yield();
#elif defined( __aarch64__ ) || ( defined( __arm__ ) && defined( __ARM_ARCH ) && __ARM_ARCH >= 7 )
	asm volatile( "yield" ::: "memory" );
#else
	std::atomic_signal_fence( std::memory_order_seq_cst );
#endif
}

inline std::uint64_t PackContinuationState( const std::uint32_t gen, const std::uint32_t head ) {
	return ( static_cast<std::uint64_t>( gen ) << 32 ) | static_cast<std::uint64_t>( head );
}

#if defined( __linux__ )
unsigned int CountLinuxCpuListFile( const char *path ) {
	std::ifstream listFile( path );
	std::string text;
	if ( !std::getline( listFile, text ) || text.empty() ) {
		return 0;
	}
	unsigned int total = 0;
	std::size_t pos = 0;
	while ( pos < text.size() ) {
		while ( pos < text.size() && ( text[ pos ] == ' ' || text[ pos ] == '\t' || text[ pos ] == ',' ) ) {
			pos++;
		}
		if ( pos >= text.size() || text[ pos ] < '0' || text[ pos ] > '9' ) {
			break;
		}
		unsigned int startCpu = 0;
		while ( pos < text.size() && text[ pos ] >= '0' && text[ pos ] <= '9' ) {
			startCpu = startCpu * 10u + static_cast<unsigned int>( text[ pos ] - '0' );
			pos++;
		}
		unsigned int endCpu = startCpu;
		if ( pos < text.size() && text[ pos ] == '-' ) {
			pos++;
			if ( pos >= text.size() || text[ pos ] < '0' || text[ pos ] > '9' ) {
				return 0;
			}
			endCpu = 0;
			while ( pos < text.size() && text[ pos ] >= '0' && text[ pos ] <= '9' ) {
				endCpu = endCpu * 10u + static_cast<unsigned int>( text[ pos ] - '0' );
				pos++;
			}
		}
		if ( endCpu < startCpu || ( endCpu - startCpu ) > 1024u ) {
			return 0;
		}
		total += ( endCpu - startCpu ) + 1u;
		while ( pos < text.size() && text[ pos ] != ',' ) {
			pos++;
		}
	}
	return total;
}
#endif

std::uint64_t JobClockMicroseconds() {
	return static_cast<std::uint64_t>( std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch() ).count() );
}

bool JobStatusIsTerminal( const idJobListStatus status ) {
	return status == idJobListStatus::COMPLETED ||
		status == idJobListStatus::CANCELLED ||
		status == idJobListStatus::FAILED;
}

bool JobStatusIsDependencyFailure( const idJobListStatus status ) {
	return status == idJobListStatus::CANCELLED || status == idJobListStatus::FAILED;
}

int JobPriorityRank( const idJobPriority priority ) {
	return static_cast<int>( priority );
}

std::size_t NormalizeAlignment( const std::size_t requested ) {
	std::size_t align = requested < 16 ? 16 : requested;
	if ( align > 4096 ) {
		align = 4096;
	}
	if ( ( align & ( align - 1 ) ) == 0 ) {
		return align;
	}
	std::size_t pow2 = 16;
	while ( pow2 < align && pow2 < 4096 ) {
		pow2 <<= 1;
	}
	return pow2;
}

idJobCpuTopology DetectCpuTopologyInternal() {
	idJobCpuTopology topo;
	const unsigned int hwThreads = std::thread::hardware_concurrency();
	topo.totalLogicalCores = hwThreads > 0 ? hwThreads : 1;
	topo.performanceCores = topo.totalLogicalCores;
	topo.efficiencyCores = 0;
	topo.isHybrid = false;

#if defined( _WIN32 ) && defined( _WIN32_WINNT ) && ( _WIN32_WINNT >= 0x0A00 )
	using GetCpuSetInfoFn = BOOL ( WINAPI * )( PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG );
	HMODULE kernel32 = GetModuleHandleA( "kernel32.dll" );
	if ( kernel32 != nullptr ) {
		FARPROC rawProc = GetProcAddress( kernel32, "GetSystemCpuSetInformation" );
		if ( rawProc != nullptr ) {
			GetCpuSetInfoFn getCpuSets = nullptr;
			static_assert( sizeof( getCpuSets ) == sizeof( rawProc ), "function pointer size mismatch" );
			std::memcpy( &getCpuSets, &rawProc, sizeof( getCpuSets ) );
			ULONG requiredBytes = 0;
			(void)getCpuSets( nullptr, 0, &requiredBytes, GetCurrentProcess(), 0 );
			if ( requiredBytes > 0 && requiredBytes <= 1024 * 1024 ) {
				std::vector<std::uint8_t> buffer( requiredBytes );
				if ( getCpuSets( reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>( buffer.data() ),
						requiredBytes, &requiredBytes, GetCurrentProcess(), 0 ) ) {
					unsigned int total = 0;
					BYTE minClass = 255;
					BYTE maxClass = 0;
					ULONG offset = 0;
					while ( offset + sizeof( DWORD ) * 2 <= requiredBytes ) {
						const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>( buffer.data() + offset );
						if ( info->Size == 0 || offset + info->Size > requiredBytes ) {
							break;
						}
						if ( info->Type == CpuSetInformation ) {
							total++;
							const BYTE eff = info->CpuSet.EfficiencyClass;
							if ( eff < minClass ) {
								minClass = eff;
							}
							if ( eff > maxClass ) {
								maxClass = eff;
							}
						}
						offset += info->Size;
					}
					if ( total > 0 ) {
						topo.totalLogicalCores = total;
						if ( maxClass > minClass ) {
							unsigned int pCount = 0;
							offset = 0;
							while ( offset + sizeof( DWORD ) * 2 <= requiredBytes ) {
								const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>( buffer.data() + offset );
								if ( info->Size == 0 || offset + info->Size > requiredBytes ) {
									break;
								}
								if ( info->Type == CpuSetInformation && info->CpuSet.EfficiencyClass == maxClass ) {
									pCount++;
								}
								offset += info->Size;
							}
							topo.performanceCores = pCount;
							topo.efficiencyCores = total - pCount;
							topo.isHybrid = ( topo.performanceCores > 0 && topo.efficiencyCores > 0 );
						} else {
							topo.performanceCores = total;
							topo.efficiencyCores = 0;
							topo.isHybrid = false;
						}
					}
				}
			}
		}
	}
#elif defined( __APPLE__ )
	std::uint32_t perf0 = 0;
	std::uint32_t perf1 = 0;
	std::size_t sz0 = sizeof( perf0 );
	std::size_t sz1 = sizeof( perf1 );
	if ( sysctlbyname( "hw.perflevel0.logicalcpu", &perf0, &sz0, nullptr, 0 ) == 0 && perf0 > 0 ) {
		if ( sysctlbyname( "hw.perflevel1.logicalcpu", &perf1, &sz1, nullptr, 0 ) == 0 && perf1 > 0 ) {
			topo.performanceCores = perf0;
			topo.efficiencyCores = perf1;
			topo.totalLogicalCores = perf0 + perf1;
			topo.isHybrid = true;
		} else {
			topo.performanceCores = perf0;
			topo.efficiencyCores = 0;
			topo.totalLogicalCores = perf0;
			topo.isHybrid = false;
		}
	}
#elif defined( __linux__ )
	unsigned int minCap = ( std::numeric_limits<unsigned int>::max )();
	unsigned int maxCap = 0;
	std::vector<unsigned int> capacities;
	capacities.reserve( topo.totalLogicalCores );
	for ( unsigned int cpu = 0; cpu < topo.totalLogicalCores && cpu < 256; ++cpu ) {
		char path[128];
		std::snprintf( path, sizeof( path ), "/sys/devices/system/cpu/cpu%u/cpu_capacity", cpu );
		std::ifstream capFile( path );
		unsigned int cap = 0;
		if ( capFile >> cap && cap > 0 ) {
			capacities.push_back( cap );
			if ( cap < minCap ) {
				minCap = cap;
			}
			if ( cap > maxCap ) {
				maxCap = cap;
			}
		}
	}
	if ( capacities.size() == topo.totalLogicalCores && maxCap > minCap ) {
		unsigned int pCount = 0;
		for ( unsigned int cap : capacities ) {
			if ( cap == maxCap ) {
				pCount++;
			}
		}
		topo.performanceCores = pCount;
		topo.efficiencyCores = topo.totalLogicalCores - pCount;
		topo.isHybrid = ( topo.performanceCores > 0 && topo.efficiencyCores > 0 );
	} else {
		// x86-64 Linux hybrid Intel CPUs expose PMU core/atom CPU lists in sysfs.
		const unsigned int pCount = CountLinuxCpuListFile( "/sys/devices/cpu_core/cpus" );
		const unsigned int eCount = CountLinuxCpuListFile( "/sys/devices/cpu_atom/cpus" );
		if ( pCount > 0 && eCount > 0 ) {
			topo.performanceCores = pCount;
			topo.efficiencyCores = eCount;
			topo.totalLogicalCores = pCount + eCount;
			topo.isHybrid = true;
		}
	}
#endif

	return topo;
}

void ResolveWorkerLaneSplit( const unsigned int totalWorkers, const idJobCpuTopology &topology,
	const unsigned int requestedFg, const unsigned int requestedBg,
	unsigned int &outFg, unsigned int &outBg ) {
	if ( totalWorkers == 0 ) {
		outFg = 0;
		outBg = 0;
		return;
	}
	if ( requestedFg > 0 || requestedBg > 0 ) {
		if ( requestedFg > 0 && requestedBg > 0 ) {
			outFg = requestedFg;
			outBg = requestedBg;
		} else if ( requestedFg > 0 ) {
			outFg = requestedFg;
			outBg = totalWorkers > requestedFg ? ( totalWorkers - requestedFg ) : 0;
		} else {
			outBg = requestedBg;
			outFg = totalWorkers > requestedBg ? ( totalWorkers - requestedBg ) : 0;
		}
		return;
	}
	if ( totalWorkers == 1 ) {
		outFg = 1;
		outBg = 0;
		return;
	}
	if ( totalWorkers == 2 ) {
		outFg = 1;
		outBg = 1;
		return;
	}
	if ( topology.isHybrid && topology.performanceCores > 0 && topology.efficiencyCores > 0 ) {
		// Reserve one P-core thread for the main thread, place remaining P-core
		// threads in the foreground frame lane, and assign E-core capacity to
		// the background lane.
		const unsigned int idealFg = topology.performanceCores > 1 ? ( topology.performanceCores - 1 ) : 1;
		outFg = ( std::min )( idealFg, totalWorkers - 1 );
		if ( outFg == 0 ) {
			outFg = 1;
		}
		outBg = totalWorkers - outFg;
		return;
	}
	unsigned int bg = ( std::max )( 1u, totalWorkers / 4u );
	if ( bg > 4u ) {
		bg = 4u;
	}
	if ( bg >= totalWorkers ) {
		bg = totalWorkers - 1;
	}
	outBg = bg;
	outFg = totalWorkers - bg;
}

void ConfigureWorkerThreadOs( const idJobLane lane, const unsigned int workerIndex, const bool enableHybridQoS ) {
#if defined( _WIN32 )
	HMODULE kernel32 = GetModuleHandleA( "kernel32.dll" );
	if ( kernel32 != nullptr ) {
		using SetThreadDescFn = HRESULT ( WINAPI * )( HANDLE, PCWSTR );
		FARPROC descProc = GetProcAddress( kernel32, "SetThreadDescription" );
		if ( descProc != nullptr ) {
			SetThreadDescFn setDesc = nullptr;
			static_assert( sizeof( setDesc ) == sizeof( descProc ), "function pointer size mismatch" );
			std::memcpy( &setDesc, &descProc, sizeof( setDesc ) );
			wchar_t nameBuf[32];
			std::swprintf( nameBuf, 32, L"oq4-%ls-%u",
				lane == idJobLane::FOREGROUND ? L"fg" : L"bg", workerIndex );
			(void)setDesc( GetCurrentThread(), nameBuf );
		}
		if ( enableHybridQoS && lane == idJobLane::BACKGROUND ) {
			SetThreadPriority( GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL );
#if defined( THREAD_POWER_THROTTLING_CURRENT_VERSION )
			using SetThreadInfoFn = BOOL ( WINAPI * )( HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD );
			FARPROC infoProc = GetProcAddress( kernel32, "SetThreadInformation" );
			if ( infoProc != nullptr ) {
				SetThreadInfoFn setInfo = nullptr;
				static_assert( sizeof( setInfo ) == sizeof( infoProc ), "function pointer size mismatch" );
				std::memcpy( &setInfo, &infoProc, sizeof( setInfo ) );
				THREAD_POWER_THROTTLING_STATE throttling = {};
				throttling.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
				throttling.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
				throttling.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
				(void)setInfo( GetCurrentThread(), ThreadPowerThrottling, &throttling, sizeof( throttling ) );
			}
#endif
		}
	}
#elif defined( __APPLE__ )
	char nameBuf[32];
	std::snprintf( nameBuf, sizeof( nameBuf ), "oq4-%s-%u",
		lane == idJobLane::FOREGROUND ? "fg" : "bg", workerIndex );
	pthread_setname_np( nameBuf );
	if ( enableHybridQoS ) {
		pthread_set_qos_class_self_np(
			lane == idJobLane::FOREGROUND ? QOS_CLASS_USER_INITIATED : QOS_CLASS_UTILITY, 0 );
	}
#elif defined( __linux__ )
#if defined( _GNU_SOURCE ) || defined( __ANDROID__ )
	char nameBuf[16];
	std::snprintf( nameBuf, sizeof( nameBuf ), "oq4-%s-%u",
		lane == idJobLane::FOREGROUND ? "fg" : "bg", workerIndex );
	(void)pthread_setname_np( pthread_self(), nameBuf );
#else
	(void)workerIndex;
#endif
	if ( enableHybridQoS && lane == idJobLane::BACKGROUND ) {
		(void)setpriority( PRIO_PROCESS, 0, 5 );
	}
#elif defined( __FreeBSD__ )
	char nameBuf[16];
	std::snprintf( nameBuf, sizeof( nameBuf ), "oq4-%s-%u",
		lane == idJobLane::FOREGROUND ? "fg" : "bg", workerIndex );
	pthread_set_name_np( pthread_self(), nameBuf );
	(void)enableHybridQoS;
#else
	(void)lane;
	(void)workerIndex;
	(void)enableHybridQoS;
#endif
}

void ReleaseExternalSlotForImpl( idJobSystemImpl *impl, std::uint64_t boundEpoch, unsigned int extIndex );

struct ThreadJobIdentity {
	std::weak_ptr<idJobSystemImpl> owner;
	std::uint64_t instanceId = 0;
	std::uint64_t initEpoch = 0;
	unsigned int workerIndex = 0;
	unsigned int laneIndex = 0;
	unsigned int scratchSlot = 0;
	unsigned int externalBitIndex = 0;
	bool isWorker = false;
	bool hasSlot = false;
	bool ownsExternalBit = false;
	std::uint64_t threadNameStampedEpoch = 0;
	char threadName[24] = {};

	void ReleaseExternalSlot() {
		if ( ownsExternalBit ) {
			if ( std::shared_ptr<idJobSystemImpl> locked = owner.lock() ) {
				ReleaseExternalSlotForImpl( locked.get(), initEpoch, externalBitIndex );
			}
			owner.reset();
			ownsExternalBit = false;
		}
		instanceId = 0;
		initEpoch = 0;
		workerIndex = 0;
		laneIndex = 0;
		scratchSlot = 0;
		externalBitIndex = 0;
		isWorker = false;
		hasSlot = false;
		threadNameStampedEpoch = 0;
	}

	~ThreadJobIdentity() {
		ReleaseExternalSlot();
	}
};

thread_local ThreadJobIdentity tl_jobIdentity;

#if defined( _MSC_VER )
#pragma warning( push )
#pragma warning( disable : 4324 ) // intentional cache-line alignment padding to avoid false sharing
#endif

// Fixed-capacity lock-free Chase-Lev work-stealing deque (Le et al., PPoPP 2013).
// Atomic slot cells make speculative thief reads data-race-free under C++20/TSan.
class ChaseLevDeque {
public:
	static constexpr std::size_t CAPACITY = FRAME_DEQUE_CAPACITY;
	static constexpr std::size_t MASK = CAPACITY - 1;
	static_assert( ( CAPACITY & MASK ) == 0 && CAPACITY >= 2, "ChaseLevDeque capacity must be power of two" );

	ChaseLevDeque()
		: top( 0 )
		, bottom( 0 )
		, slots( new std::atomic<std::uint32_t>[CAPACITY] ) {
		Reset();
	}

	void Reset() {
		top.store( 0, std::memory_order_relaxed );
		bottom.store( 0, std::memory_order_relaxed );
		for ( std::size_t i = 0; i < CAPACITY; ++i ) {
			slots[ i ].store( INVALID_SLOT_INDEX, std::memory_order_relaxed );
		}
	}

	bool PushBottom( const std::uint32_t value ) {
		const std::int64_t b = bottom.load( std::memory_order_relaxed );
		const std::int64_t t = top.load( std::memory_order_acquire );
		if ( b - t >= static_cast<std::int64_t>( CAPACITY ) ) {
			return false;
		}
		slots[ static_cast<std::size_t>( b ) & MASK ].store( value, std::memory_order_relaxed );
		bottom.store( b + 1, std::memory_order_release );
		return true;
	}

	bool PopBottom( std::uint32_t &out ) {
		const std::int64_t b = bottom.load( std::memory_order_relaxed ) - 1;
		bottom.store( b, std::memory_order_relaxed );
		std::atomic_thread_fence( std::memory_order_seq_cst );
		std::int64_t t = top.load( std::memory_order_relaxed );
		if ( t <= b ) {
			const std::uint32_t value = slots[ static_cast<std::size_t>( b ) & MASK ].load( std::memory_order_relaxed );
			if ( t == b ) {
				if ( !top.compare_exchange_strong( t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed ) ) {
					bottom.store( b + 1, std::memory_order_relaxed );
					return false;
				}
				bottom.store( b + 1, std::memory_order_relaxed );
			}
			out = value;
			return true;
		}
		bottom.store( b + 1, std::memory_order_relaxed );
		return false;
	}

	bool StealTop( std::uint32_t &out ) {
		std::int64_t t = top.load( std::memory_order_acquire );
		std::atomic_thread_fence( std::memory_order_seq_cst );
		const std::int64_t b = bottom.load( std::memory_order_acquire );
		if ( t < b ) {
			const std::uint32_t value = slots[ static_cast<std::size_t>( t ) & MASK ].load( std::memory_order_relaxed );
			if ( !top.compare_exchange_strong( t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed ) ) {
				return false;
			}
			out = value;
			return true;
		}
		return false;
	}

private:
	alignas( 64 ) std::atomic<std::int64_t> top;
	alignas( 64 ) std::atomic<std::int64_t> bottom;
	std::unique_ptr<std::atomic<std::uint32_t>[]> slots;
};

// Bounded lock-free MPMC ring queue (Vyukov) for external submission and slot pools.
template<std::size_t Capacity>
class BoundedMpmcRing {
public:
	static constexpr std::size_t MASK = Capacity - 1;
	static_assert( ( Capacity & MASK ) == 0 && Capacity >= 2, "BoundedMpmcRing capacity must be power of two" );

	BoundedMpmcRing()
		: enqueuePos( 0 )
		, dequeuePos( 0 )
		, cells( new Cell[Capacity] ) {
		Reset();
	}

	void Reset() {
		for ( std::size_t i = 0; i < Capacity; ++i ) {
			cells[ i ].sequence.store( i, std::memory_order_relaxed );
			cells[ i ].value = 0;
		}
		enqueuePos.store( 0, std::memory_order_relaxed );
		dequeuePos.store( 0, std::memory_order_relaxed );
	}

	bool TryEnqueue( const std::uint32_t value ) {
		std::size_t pos = enqueuePos.load( std::memory_order_relaxed );
		for ( ;; ) {
			Cell &cell = cells[ pos & MASK ];
			const std::size_t seq = cell.sequence.load( std::memory_order_acquire );
			const std::intptr_t diff = static_cast<std::intptr_t>( seq ) - static_cast<std::intptr_t>( pos );
			if ( diff == 0 ) {
				if ( enqueuePos.compare_exchange_weak( pos, pos + 1, std::memory_order_relaxed ) ) {
					cell.value = value;
					cell.sequence.store( pos + 1, std::memory_order_release );
					return true;
				}
			} else if ( diff < 0 ) {
				return false;
			} else {
				pos = enqueuePos.load( std::memory_order_relaxed );
			}
		}
	}

	bool TryDequeue( std::uint32_t &out ) {
		std::size_t pos = dequeuePos.load( std::memory_order_relaxed );
		for ( ;; ) {
			Cell &cell = cells[ pos & MASK ];
			const std::size_t seq = cell.sequence.load( std::memory_order_acquire );
			const std::intptr_t diff = static_cast<std::intptr_t>( seq ) - static_cast<std::intptr_t>( pos + 1 );
			if ( diff == 0 ) {
				if ( dequeuePos.compare_exchange_weak( pos, pos + 1, std::memory_order_relaxed ) ) {
					out = cell.value;
					cell.sequence.store( pos + MASK + 1, std::memory_order_release );
					return true;
				}
			} else if ( diff < 0 ) {
				return false;
			} else {
				pos = dequeuePos.load( std::memory_order_relaxed );
			}
		}
	}

private:
	struct Cell {
		std::atomic<std::size_t> sequence;
		std::uint32_t value;
	};

	alignas( 64 ) std::atomic<std::size_t> enqueuePos;
	alignas( 64 ) std::atomic<std::size_t> dequeuePos;
	std::unique_ptr<Cell[]> cells;
};

struct idJobRecord {
	idJobFunction function;
	void *data;
};

struct idJobWork {
	std::shared_ptr<idJobListState> list;
	idJobRecord job;
	unsigned int workerIndex;
};

struct alignas( 64 ) FrameJobSlot {
	idFrameJobFunction function;
	void *data;
	int rangeStart;
	int rangeEnd;
	std::uint32_t counterIndex;
	std::uint32_t nextContinuation;
	idJobLane lane;
	std::uint8_t traceCategory;
	std::uint64_t debugName0;
	std::uint64_t debugName1;
	std::uint64_t debugName2;
};

// All-atomic seqlock cell: wait-free single-producer writes and 100% C++20/TSan
// data-race-free concurrent reader snapshots even across ring wrap-around.
struct alignas( 64 ) TimelineCell {
	std::atomic<std::uint64_t> seq;
	std::atomic<std::uint64_t> startUs;
	std::atomic<std::uint64_t> endUs;
	std::atomic<std::uint64_t> packedMeta;
	std::atomic<std::uint64_t> name0;
	std::atomic<std::uint64_t> name1;
	std::atomic<std::uint64_t> name2;

	TimelineCell()
		: seq( 0 )
		, startUs( 0 )
		, endUs( 0 )
		, packedMeta( 0 )
		, name0( 0 )
		, name1( 0 )
		, name2( 0 ) {
	}
};

struct alignas( 64 ) TimelineSlotBuffer {
	std::atomic<std::uint64_t> writeIndex;
	std::atomic<std::uint64_t> nameSeq;
	std::atomic<std::uint64_t> name0;
	std::atomic<std::uint64_t> name1;
	std::atomic<std::uint64_t> name2;
	std::atomic<std::uint8_t> lane;
	std::atomic<std::uint8_t> isWorker;
	std::unique_ptr<TimelineCell[]> cells;

	TimelineSlotBuffer()
		: writeIndex( 0 )
		, nameSeq( 0 )
		, name0( 0 )
		, name1( 0 )
		, name2( 0 )
		, lane( 0 )
		, isWorker( 0 )
		, cells( new TimelineCell[TIMELINE_EVENTS_PER_SLOT] ) {
	}

	void SetNameAtomic( const char *name, const std::uint8_t laneVal, const std::uint8_t workerVal ) {
		std::uint64_t w0 = 0, w1 = 0, w2 = 0;
		PackInlineName24( name, w0, w1, w2 );
		const std::uint64_t s = nameSeq.load( std::memory_order_relaxed );
		nameSeq.store( s + 1u, std::memory_order_relaxed );
		std::atomic_thread_fence( std::memory_order_release );
		name0.store( w0, std::memory_order_relaxed );
		name1.store( w1, std::memory_order_relaxed );
		name2.store( w2, std::memory_order_relaxed );
		lane.store( laneVal, std::memory_order_relaxed );
		isWorker.store( workerVal, std::memory_order_relaxed );
		nameSeq.store( s + 2u, std::memory_order_release );
	}

	bool ReadNameAtomic( char outName[24], std::uint8_t &outLane, std::uint8_t &outIsWorker ) const {
		for ( int attempt = 0; attempt < 4; ++attempt ) {
			const std::uint64_t s1 = nameSeq.load( std::memory_order_acquire );
			if ( s1 == 0 || ( s1 & 1u ) != 0u ) {
				continue;
			}
			const std::uint64_t w0 = name0.load( std::memory_order_relaxed );
			const std::uint64_t w1 = name1.load( std::memory_order_relaxed );
			const std::uint64_t w2 = name2.load( std::memory_order_relaxed );
			const std::uint8_t l = lane.load( std::memory_order_relaxed );
			const std::uint8_t w = isWorker.load( std::memory_order_relaxed );
			std::atomic_thread_fence( std::memory_order_acquire );
			const std::uint64_t s2 = nameSeq.load( std::memory_order_relaxed );
			if ( s1 == s2 ) {
				UnpackInlineName24( w0, w1, w2, outName );
				outLane = l;
				outIsWorker = w;
				return outName[ 0 ] != '\0';
			}
		}
		outName[ 0 ] = '\0';
		return false;
	}
};

struct alignas( 64 ) CounterSlot {
	std::atomic<std::uint32_t> generation;
	std::atomic<std::int32_t> remaining;
	std::atomic<std::uint64_t> continuationState;
	std::atomic<std::uint8_t> lane;
	std::atomic<bool> inUse;
	std::atomic<bool> completed;

	CounterSlot()
		: generation( 1 )
		, remaining( 0 )
		, continuationState( PackContinuationState( 1u, CONTINUATION_SEALED ) )
		, lane( 0 )
		, inUse( false )
		, completed( true ) {
	}
};

struct alignas( 64 ) ScratchSlab {
	std::uint8_t *base;
	std::size_t capacity;
	std::size_t offset;
	std::uint64_t generation;
	std::uint32_t scopeDepth;
	std::atomic<std::size_t> peakBytes;

	ScratchSlab()
		: base( nullptr )
		, capacity( 0 )
		, offset( 0 )
		, generation( 0 )
		, scopeDepth( 0 )
		, peakBytes( 0 ) {
	}
};

struct WorkerSlotState {
	ChaseLevDeque deque;
	idJobLane lane;
	unsigned int workerIndex;
	std::uint32_t stealRng;

	WorkerSlotState()
		: lane( idJobLane::FOREGROUND )
		, workerIndex( 0 )
		, stealRng( 0x9E3779B9u ) {
	}
};

inline std::uint32_t NextStealSeed( std::uint32_t &state ) {
	std::uint32_t x = state;
	if ( x == 0 ) {
		x = 0x9E3779B9u;
	}
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	state = x;
	return x;
}

} // namespace

struct idJobListState {
	std::weak_ptr<idJobSystemImpl> owner;
	std::string name;
	std::size_t maxJobs;
	std::size_t maxDependencies;
	idJobPriority priority;
	std::vector<idJobRecord> jobs;
	std::vector<std::shared_ptr<idJobListState> > dependencies;
	std::shared_ptr<std::atomic<bool> > cancellationFlag;
	std::condition_variable completionCondition;
	idJobListStatus status;
	std::size_t nextJob;
	std::size_t runningJobs;
	std::uint64_t submitSequence;
	std::uint64_t submitTimeMicroseconds;
	std::uint64_t startTimeMicroseconds;
	std::uint64_t finishTimeMicroseconds;
	std::uint64_t waitTimeMicroseconds;
	std::uint64_t executionTimeMicroseconds;
	std::uint64_t executedJobs;
	std::uint64_t cancelledJobs;
	std::uint64_t failedJobs;
	std::uint64_t schedulingAge;
	bool failureObserved;

	idJobListState( const std::shared_ptr<idJobSystemImpl> &owner_, const char *name_,
		const std::size_t maxJobs_, const std::size_t maxDependencies_, const idJobPriority priority_ )
		: owner( owner_ )
		, name( name_ != nullptr ? name_ : "unnamed" )
		, maxJobs( maxJobs_ )
		, maxDependencies( maxDependencies_ )
		, priority( priority_ )
		, cancellationFlag( std::make_shared<std::atomic<bool> >( false ) )
		, status( idJobListStatus::BUILDING )
		, nextJob( 0 )
		, runningJobs( 0 )
		, submitSequence( 0 )
		, submitTimeMicroseconds( 0 )
		, startTimeMicroseconds( 0 )
		, finishTimeMicroseconds( 0 )
		, waitTimeMicroseconds( 0 )
		, executionTimeMicroseconds( 0 )
		, executedJobs( 0 )
		, cancelledJobs( 0 )
		, failedJobs( 0 )
		, schedulingAge( 0 )
		, failureObserved( false ) {
		if ( name.size() > MAX_JOB_LIST_NAME ) {
			name.resize( MAX_JOB_LIST_NAME );
		}
		jobs.reserve( maxJobs );
		dependencies.reserve( maxDependencies );
	}
};

struct idJobSystemImpl : public std::enable_shared_from_this<idJobSystemImpl> {
	const std::uint64_t instanceId;

	mutable std::mutex mutex;
	std::condition_variable workCondition;
	std::condition_variable allDoneCondition;
	std::vector<std::thread> workers;
	std::vector<std::shared_ptr<idJobListState> > activeLists;
	idJobSystemConfig config;
	idJobSystemMetrics metrics;
	idJobCpuTopology topology;
	idJobPowerProfile requestedPowerProfile;
	idJobPowerProfile resolvedPowerProfile;
	unsigned int foregroundWorkers;
	unsigned int backgroundWorkers;
	bool initialized;
	bool accepting;
	bool stopping;
	std::uint64_t nextSubmitSequence;

	// Lock-free high-frequency frame-job scheduler state (CORE-18).
	std::atomic<bool> initializedAtomic;
	std::atomic<bool> synchronousAtomic;
	std::atomic<bool> acceptingAtomic;
	std::atomic<bool> stoppingAtomic;
	std::atomic<std::size_t> activeListCountAtomic;
	std::atomic<std::uint32_t> waitingAllCount;

	std::unique_ptr<WorkerSlotState[]> workerSlots;
	unsigned int workerSlotCount;

	BoundedMpmcRing<FRAME_INJECTION_FG_CAPACITY> fgInjectionQueue;
	BoundedMpmcRing<FRAME_INJECTION_BG_CAPACITY> bgInjectionQueue;
	BoundedMpmcRing<FRAME_JOB_POOL_CAPACITY> freeFrameJobSlots;
	BoundedMpmcRing<FRAME_COUNTER_POOL_CAPACITY> freeCounterSlots;
	std::unique_ptr<FrameJobSlot[]> frameJobSlots;
	std::unique_ptr<CounterSlot[]> counterSlots;

	alignas( 64 ) std::atomic<std::int64_t> pendingFrameJobsFg;
	alignas( 64 ) std::atomic<std::int64_t> pendingFrameJobsBg;
	alignas( 64 ) std::atomic<std::int64_t> activeFrameJobs;
	alignas( 64 ) std::atomic<std::uint32_t> sleepingFgWorkers;
	alignas( 64 ) std::atomic<std::uint32_t> sleepingBgWorkers;

	mutable std::mutex frameWaitMutex;
	std::condition_variable frameWaitCondition;
	alignas( 64 ) std::atomic<std::uint32_t> frameCounterWaiters;

	// Per-worker and external-thread linear frame scratch slabs.
	std::unique_ptr<std::uint8_t[]> scratchStorage;
	std::unique_ptr<ScratchSlab[]> scratchSlabs;
	unsigned int totalScratchSlots;
	std::size_t scratchBytesPerSlot;
	std::atomic<std::uint64_t> scratchGeneration;
	std::atomic<std::uint64_t> activeEpoch;
	std::uint64_t nextEpoch;
	mutable std::mutex externalSlotMutex;
	std::uint32_t externalSlotMask;

	// Lock-free frame-job telemetry counters.
	alignas( 64 ) std::atomic<std::uint64_t> frameJobsSubmittedMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameJobsExecutedMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameJobsExecutedInlineMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameJobsFailedMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameJobsStolenMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameContinuationsTriggeredMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameInlineFallbacksMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameSpinHitsMetric;
	alignas( 64 ) std::atomic<std::uint64_t> frameCallerHelpRunsMetric;

	// Lock-free per-thread timeline ring buffers (CORE-20 / TOOL-06).
	// Allocated lazily on first enable so default-off runs pay zero memory and zero CPU.
	mutable std::mutex timelineInitMutex;
	std::unique_ptr<TimelineSlotBuffer[]> timelineBuffers;
	std::atomic<bool> timelineReadyAtomic;
	alignas( 64 ) std::atomic<bool> timelineEnabledAtomic;
	std::atomic<std::uint64_t> timelineGeneration;
	alignas( 64 ) std::atomic<std::uint64_t> timelineEventsRecordedMetric;

	idJobSystemImpl()
		: instanceId( g_nextJobSystemInstanceId.fetch_add( 1, std::memory_order_relaxed ) )
		, requestedPowerProfile( idJobPowerProfile::AUTO )
		, resolvedPowerProfile( idJobPowerProfile::PERFORMANCE )
		, foregroundWorkers( 0 )
		, backgroundWorkers( 0 )
		, initialized( false )
		, accepting( false )
		, stopping( false )
		, nextSubmitSequence( 1 )
		, initializedAtomic( false )
		, synchronousAtomic( true )
		, acceptingAtomic( false )
		, stoppingAtomic( false )
		, activeListCountAtomic( 0 )
		, waitingAllCount( 0 )
		, workerSlotCount( 0 )
		, pendingFrameJobsFg( 0 )
		, pendingFrameJobsBg( 0 )
		, activeFrameJobs( 0 )
		, sleepingFgWorkers( 0 )
		, sleepingBgWorkers( 0 )
		, frameCounterWaiters( 0 )
		, totalScratchSlots( 0 )
		, scratchBytesPerSlot( 0 )
		, scratchGeneration( 1 )
		, activeEpoch( 0 )
		, nextEpoch( 0 )
		, externalSlotMask( 0 )
		, frameJobsSubmittedMetric( 0 )
		, frameJobsExecutedMetric( 0 )
		, frameJobsExecutedInlineMetric( 0 )
		, frameJobsFailedMetric( 0 )
		, frameJobsStolenMetric( 0 )
		, frameContinuationsTriggeredMetric( 0 )
		, frameInlineFallbacksMetric( 0 )
		, frameSpinHitsMetric( 0 )
		, frameCallerHelpRunsMetric( 0 )
		, timelineReadyAtomic( false )
		, timelineEnabledAtomic( false )
		, timelineGeneration( 1 )
		, timelineEventsRecordedMetric( 0 ) {
	}

	void ResetFrameSchedulerLocked() {
		fgInjectionQueue.Reset();
		bgInjectionQueue.Reset();
		freeFrameJobSlots.Reset();
		freeCounterSlots.Reset();

		if ( frameJobSlots == nullptr ) {
			frameJobSlots.reset( new FrameJobSlot[FRAME_JOB_POOL_CAPACITY] );
		}
		if ( counterSlots == nullptr ) {
			counterSlots.reset( new CounterSlot[FRAME_COUNTER_POOL_CAPACITY] );
		}

		for ( std::uint32_t i = 0; i < static_cast<std::uint32_t>( FRAME_JOB_POOL_CAPACITY ); ++i ) {
			frameJobSlots[ i ] = {};
			frameJobSlots[ i ].counterIndex = INVALID_SLOT_INDEX;
			frameJobSlots[ i ].nextContinuation = CONTINUATION_EMPTY;
			(void)freeFrameJobSlots.TryEnqueue( i );
		}
		for ( std::uint32_t i = 0; i < static_cast<std::uint32_t>( FRAME_COUNTER_POOL_CAPACITY ); ++i ) {
			std::uint32_t nextGen = counterSlots[ i ].generation.load( std::memory_order_relaxed ) + 1;
			if ( nextGen == 0 ) {
				nextGen = 1;
			}
			counterSlots[ i ].generation.store( nextGen, std::memory_order_relaxed );
			counterSlots[ i ].remaining.store( 0, std::memory_order_relaxed );
			counterSlots[ i ].continuationState.store(
				PackContinuationState( nextGen, CONTINUATION_SEALED ), std::memory_order_relaxed );
			counterSlots[ i ].lane.store( 0, std::memory_order_relaxed );
			counterSlots[ i ].inUse.store( false, std::memory_order_relaxed );
			counterSlots[ i ].completed.store( true, std::memory_order_relaxed );
			(void)freeCounterSlots.TryEnqueue( i );
		}

		workerSlotCount = config.synchronous ? 0 : config.workerThreads;
		if ( workerSlotCount > 0 ) {
			workerSlots.reset( new WorkerSlotState[workerSlotCount] );
			for ( unsigned int i = 0; i < workerSlotCount; ++i ) {
				workerSlots[ i ].deque.Reset();
				workerSlots[ i ].workerIndex = i;
				workerSlots[ i ].lane = ( i < foregroundWorkers ) ? idJobLane::FOREGROUND : idJobLane::BACKGROUND;
				workerSlots[ i ].stealRng = 0x9E3779B9u ^ ( ( i + 1u ) * 0x85EBCA6Bu );
			}
		} else {
			workerSlots.reset();
		}

		pendingFrameJobsFg.store( 0, std::memory_order_relaxed );
		pendingFrameJobsBg.store( 0, std::memory_order_relaxed );
		activeFrameJobs.store( 0, std::memory_order_relaxed );
		sleepingFgWorkers.store( 0, std::memory_order_relaxed );
		sleepingBgWorkers.store( 0, std::memory_order_relaxed );
		frameCounterWaiters.store( 0, std::memory_order_relaxed );

		frameJobsSubmittedMetric.store( 0, std::memory_order_relaxed );
		frameJobsExecutedMetric.store( 0, std::memory_order_relaxed );
		frameJobsExecutedInlineMetric.store( 0, std::memory_order_relaxed );
		frameJobsFailedMetric.store( 0, std::memory_order_relaxed );
		frameJobsStolenMetric.store( 0, std::memory_order_relaxed );
		frameContinuationsTriggeredMetric.store( 0, std::memory_order_relaxed );
		frameInlineFallbacksMetric.store( 0, std::memory_order_relaxed );
		frameSpinHitsMetric.store( 0, std::memory_order_relaxed );
		frameCallerHelpRunsMetric.store( 0, std::memory_order_relaxed );

		timelineGeneration.fetch_add( 1, std::memory_order_release );
		timelineEventsRecordedMetric.store( 0, std::memory_order_relaxed );
		{
			std::lock_guard<std::mutex> tlLock( timelineInitMutex );
			if ( timelineReadyAtomic.load( std::memory_order_acquire ) && timelineBuffers != nullptr ) {
				StampWorkerTimelineNames();
			}
		}

		// Allocate cache-line-aligned per-worker and external-thread scratch slabs.
		{
			std::lock_guard<std::mutex> extLock( externalSlotMutex );
			externalSlotMask = 0;
			scratchBytesPerSlot = ( config.scratchBytesPerWorker + 63u ) & ~static_cast<std::size_t>( 63u );
			totalScratchSlots = workerSlotCount + idJobSystem::MAX_EXTERNAL_WORKER_SLOTS;
			scratchGeneration.fetch_add( 1, std::memory_order_relaxed );

			if ( scratchBytesPerSlot > 0 && totalScratchSlots > 0 ) {
				const std::size_t totalBytes = static_cast<std::size_t>( totalScratchSlots ) * scratchBytesPerSlot + 64u;
				scratchStorage.reset( new std::uint8_t[totalBytes] );
				scratchSlabs.reset( new ScratchSlab[totalScratchSlots] );
				std::uintptr_t rawAddr = reinterpret_cast<std::uintptr_t>( scratchStorage.get() );
				std::uintptr_t alignedAddr = ( rawAddr + 63u ) & ~static_cast<std::uintptr_t>( 63u );
				std::uint8_t *basePtr = reinterpret_cast<std::uint8_t *>( alignedAddr );
				const std::uint64_t gen = scratchGeneration.load( std::memory_order_relaxed );
				for ( unsigned int i = 0; i < totalScratchSlots; ++i ) {
					scratchSlabs[ i ].base = basePtr + static_cast<std::size_t>( i ) * scratchBytesPerSlot;
					scratchSlabs[ i ].capacity = scratchBytesPerSlot;
					scratchSlabs[ i ].offset = 0;
					scratchSlabs[ i ].generation = gen;
					scratchSlabs[ i ].scopeDepth = 0;
					scratchSlabs[ i ].peakBytes.store( 0, std::memory_order_relaxed );
				}
			} else {
				scratchStorage.reset();
				scratchSlabs.reset();
				totalScratchSlots = 0;
			}
		}
	}

	bool IsCurrentThreadWorker() const {
		const std::uint64_t epoch = activeEpoch.load( std::memory_order_acquire );
		return epoch != 0 &&
			tl_jobIdentity.instanceId == instanceId &&
			tl_jobIdentity.initEpoch == epoch &&
			tl_jobIdentity.isWorker;
	}

	bool ResolveCallingThreadSlot( unsigned int &outSlot, unsigned int &outWorkerIndex ) {
		const std::uint64_t epoch = activeEpoch.load( std::memory_order_acquire );
		if ( epoch == 0 || !initializedAtomic.load( std::memory_order_acquire ) ) {
			return false;
		}
		if ( tl_jobIdentity.instanceId == instanceId &&
			tl_jobIdentity.initEpoch == epoch &&
			tl_jobIdentity.hasSlot ) {
			outSlot = tl_jobIdentity.scratchSlot;
			outWorkerIndex = synchronousAtomic.load( std::memory_order_relaxed ) ? 0u : tl_jobIdentity.workerIndex;
			return true;
		}
		if ( tl_jobIdentity.ownsExternalBit ) {
			tl_jobIdentity.ReleaseExternalSlot();
		}
		std::lock_guard<std::mutex> extLock( externalSlotMutex );
		const std::uint64_t lockedEpoch = activeEpoch.load( std::memory_order_acquire );
		if ( lockedEpoch == 0 || !initializedAtomic.load( std::memory_order_acquire ) ) {
			return false;
		}
		unsigned int extIndex = idJobSystem::MAX_EXTERNAL_WORKER_SLOTS;
		for ( unsigned int bit = 0; bit < idJobSystem::MAX_EXTERNAL_WORKER_SLOTS; ++bit ) {
			if ( ( externalSlotMask & ( 1u << bit ) ) == 0u ) {
				externalSlotMask |= ( 1u << bit );
				extIndex = bit;
				break;
			}
		}
		if ( extIndex >= idJobSystem::MAX_EXTERNAL_WORKER_SLOTS ) {
			return false;
		}
		const unsigned int assignedSlot = workerSlotCount + extIndex;
		if ( scratchSlabs != nullptr && assignedSlot < totalScratchSlots ) {
			scratchSlabs[ assignedSlot ].offset = 0;
			scratchSlabs[ assignedSlot ].scopeDepth = 0;
			scratchSlabs[ assignedSlot ].generation = scratchGeneration.load( std::memory_order_acquire );
		}
		tl_jobIdentity.owner = shared_from_this();
		tl_jobIdentity.instanceId = instanceId;
		tl_jobIdentity.initEpoch = lockedEpoch;
		tl_jobIdentity.workerIndex = assignedSlot;
		tl_jobIdentity.laneIndex = static_cast<unsigned int>( idJobLane::FOREGROUND );
		tl_jobIdentity.scratchSlot = assignedSlot;
		tl_jobIdentity.externalBitIndex = extIndex;
		tl_jobIdentity.isWorker = false;
		tl_jobIdentity.hasSlot = true;
		tl_jobIdentity.ownsExternalBit = true;
		tl_jobIdentity.threadNameStampedEpoch = 0;
		outSlot = assignedSlot;
		outWorkerIndex = synchronousAtomic.load( std::memory_order_relaxed ) ? 0u : assignedSlot;
		return true;
	}

	void StampWorkerTimelineNames() {
		if ( timelineBuffers == nullptr ) {
			return;
		}
		for ( unsigned int i = 0; i < MAX_TIMELINE_SLOTS; ++i ) {
			if ( i < workerSlotCount ) {
				const bool isFg = ( i < foregroundWorkers );
				char buf[24];
				std::snprintf( buf, sizeof( buf ), isFg ? "FG-%u" : "BG-%u",
					isFg ? i : ( i - foregroundWorkers ) );
				timelineBuffers[ i ].SetNameAtomic( buf,
					static_cast<std::uint8_t>( isFg ? idJobLane::FOREGROUND : idJobLane::BACKGROUND ), 1u );
			} else {
				timelineBuffers[ i ].SetNameAtomic( "", static_cast<std::uint8_t>( idJobLane::FOREGROUND ), 0u );
			}
		}
	}

	void EnsureTimelineBuffersAllocated() {
		if ( timelineReadyAtomic.load( std::memory_order_acquire ) ) {
			return;
		}
		std::lock_guard<std::mutex> sysLock( mutex );
		std::lock_guard<std::mutex> lock( timelineInitMutex );
		if ( timelineBuffers == nullptr ) {
			timelineBuffers.reset( new TimelineSlotBuffer[MAX_TIMELINE_SLOTS] );
			StampWorkerTimelineNames();
		}
		timelineReadyAtomic.store( true, std::memory_order_release );
	}

	void SetTimelineEnabled( const bool enabled ) {
		if ( enabled ) {
			EnsureTimelineBuffersAllocated();
			timelineEnabledAtomic.store( true, std::memory_order_release );
		} else {
			timelineEnabledAtomic.store( false, std::memory_order_release );
		}
	}

	void ClearTimeline() {
		timelineGeneration.fetch_add( 1, std::memory_order_release );
		timelineEventsRecordedMetric.store( 0, std::memory_order_relaxed );
	}

	void SetCurrentThreadTimelineName( const char *name ) {
		if ( name == nullptr ) {
			tl_jobIdentity.threadName[ 0 ] = '\0';
			tl_jobIdentity.threadNameStampedEpoch = 0;
			return;
		}
		std::size_t len = 0;
		while ( len < 23 && name[ len ] != '\0' ) {
			tl_jobIdentity.threadName[ len ] = name[ len ];
			++len;
		}
		tl_jobIdentity.threadName[ len ] = '\0';
		tl_jobIdentity.threadNameStampedEpoch = 0;
		if ( timelineReadyAtomic.load( std::memory_order_acquire ) && timelineBuffers != nullptr ) {
			unsigned int slotIndex = 0;
			unsigned int workerIdx = 0;
			if ( ResolveCallingThreadSlot( slotIndex, workerIdx ) && slotIndex < MAX_TIMELINE_SLOTS ) {
				const std::uint8_t laneVal = static_cast<std::uint8_t>( tl_jobIdentity.laneIndex );
				const std::uint8_t workerVal = tl_jobIdentity.isWorker ? 1u : 0u;
				timelineBuffers[ slotIndex ].SetNameAtomic( tl_jobIdentity.threadName, laneVal, workerVal );
				tl_jobIdentity.threadNameStampedEpoch = tl_jobIdentity.initEpoch;
			}
		}
	}

	void RecordTimelineSpanPacked( const std::uint64_t name0, const std::uint64_t name1, const std::uint64_t name2,
		const std::uint8_t category, const std::uint64_t startUs, std::uint64_t endUs,
		const std::uint8_t flags, const idJobLane laneHint ) {
		if ( !timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
			return;
		}
		if ( !timelineReadyAtomic.load( std::memory_order_acquire ) || timelineBuffers == nullptr ) {
			return;
		}
		unsigned int slotIndex = 0;
		unsigned int workerIdx = 0;
		if ( !ResolveCallingThreadSlot( slotIndex, workerIdx ) || slotIndex >= MAX_TIMELINE_SLOTS ) {
			return;
		}
		const bool isWorker = tl_jobIdentity.isWorker;
		if ( !isWorker && tl_jobIdentity.threadName[ 0 ] != '\0' &&
			tl_jobIdentity.threadNameStampedEpoch != tl_jobIdentity.initEpoch ) {
			timelineBuffers[ slotIndex ].SetNameAtomic( tl_jobIdentity.threadName,
				static_cast<std::uint8_t>( idJobLane::FOREGROUND ), 0u );
			tl_jobIdentity.threadNameStampedEpoch = tl_jobIdentity.initEpoch;
		}
		if ( endUs < startUs ) {
			endUs = startUs;
		}
		const std::uint16_t gen16 = static_cast<std::uint16_t>(
			timelineGeneration.load( std::memory_order_acquire ) & 0xFFFFu );
		TimelineSlotBuffer &buf = timelineBuffers[ slotIndex ];
		const std::uint64_t idx = buf.writeIndex.load( std::memory_order_relaxed );
		TimelineCell &cell = buf.cells[ static_cast<std::size_t>( idx ) & TIMELINE_EVENTS_MASK ];
		const std::uint64_t seq = cell.seq.load( std::memory_order_relaxed );
		cell.seq.store( seq + 1u, std::memory_order_relaxed );
		std::atomic_thread_fence( std::memory_order_release );
		cell.startUs.store( startUs, std::memory_order_relaxed );
		cell.endUs.store( endUs, std::memory_order_relaxed );
		cell.packedMeta.store(
			PackTimelineMeta( category, flags, static_cast<std::uint8_t>( laneHint ),
				isWorker ? 1u : 0u, gen16, static_cast<std::uint16_t>( slotIndex ) ),
			std::memory_order_relaxed );
		cell.name0.store( name0, std::memory_order_relaxed );
		cell.name1.store( name1, std::memory_order_relaxed );
		cell.name2.store( name2, std::memory_order_relaxed );
		cell.seq.store( seq + 2u, std::memory_order_release );
		buf.writeIndex.store( idx + 1u, std::memory_order_release );
		timelineEventsRecordedMetric.fetch_add( 1, std::memory_order_relaxed );
	}

	void RecordTimelineSpan( const char *name, const std::uint8_t category,
		const std::uint64_t startUs, const std::uint64_t endUs, const std::uint8_t flags,
		const idJobLane laneHint ) {
		if ( !timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
			return;
		}
		std::uint64_t w0 = 0, w1 = 0, w2 = 0;
		PackInlineName24( ( name != nullptr && name[ 0 ] != '\0' ) ? name : "Span", w0, w1, w2 );
		RecordTimelineSpanPacked( w0, w1, w2, category, startUs, endUs, flags, laneHint );
	}

	idJobTimelineSnapshot SnapshotTimelineEvents( jobTimelineEvent_t *outEvents, const std::size_t maxEvents,
		idJobTimelineThreadInfo *outThreads, const std::size_t maxThreads,
		std::size_t *outThreadCount, const std::uint64_t windowMicroseconds ) const {
		idJobTimelineSnapshot snap;
		snap.captureClockUs = JobClockMicroseconds();
		snap.totalEventsRecorded = timelineEventsRecordedMetric.load( std::memory_order_relaxed );
		{
			std::lock_guard<std::mutex> lock( mutex );
			snap.foregroundWorkers = ( initialized && !config.synchronous ) ? foregroundWorkers : 0u;
			snap.backgroundWorkers = ( initialized && !config.synchronous ) ? backgroundWorkers : 0u;
		}
		if ( outThreadCount != nullptr ) {
			*outThreadCount = 0;
		}
		if ( !timelineReadyAtomic.load( std::memory_order_acquire ) || timelineBuffers == nullptr ) {
			return snap;
		}

		const std::uint16_t activeGen16 = static_cast<std::uint16_t>(
			timelineGeneration.load( std::memory_order_acquire ) & 0xFFFFu );
		const std::uint64_t cutoffUs = ( windowMicroseconds > 0 && snap.captureClockUs > windowMicroseconds )
			? ( snap.captureClockUs - windowMicroseconds ) : 0u;
		const unsigned int activeWorkers = snap.foregroundWorkers + snap.backgroundWorkers;

		std::size_t writtenEvents = 0;
		std::size_t writtenThreads = 0;
		bool hasBounds = false;

		// Build scan order: external threads (Main, RenderThread, etc.) first, then
		// foreground workers, then background workers. Also pre-count slots that have
		// any recorded events so bounded snapshots (e.g. live TOOL-06 overlay) give
		// every active thread a fair share instead of letting one chatty worker starve
		// Main/RenderThread or peer lanes.
		unsigned int scanOrder[MAX_TIMELINE_SLOTS];
		std::uint64_t slotEndIdx[MAX_TIMELINE_SLOTS];
		bool slotActive[MAX_TIMELINE_SLOTS];
		unsigned int scanCount = 0;
		unsigned int activeEventSlotCount = 0;
		for ( unsigned int slot = activeWorkers; slot < MAX_TIMELINE_SLOTS; ++slot ) {
			scanOrder[ scanCount++ ] = slot;
		}
		for ( unsigned int slot = 0; slot < activeWorkers && slot < MAX_TIMELINE_SLOTS; ++slot ) {
			scanOrder[ scanCount++ ] = slot;
		}
		for ( unsigned int si = 0; si < scanCount; ++si ) {
			const unsigned int slot = scanOrder[ si ];
			const TimelineSlotBuffer &buf = timelineBuffers[ slot ];
			const std::uint64_t endIdx = buf.writeIndex.load( std::memory_order_acquire );
			slotEndIdx[ si ] = endIdx;
			bool hasRecent = false;
			if ( endIdx > 0u ) {
				const TimelineCell &newest = buf.cells[ static_cast<std::size_t>( endIdx - 1u ) & TIMELINE_EVENTS_MASK ];
				const std::uint64_t s1 = newest.seq.load( std::memory_order_acquire );
				if ( ( s1 & 1u ) != 0u ) {
					hasRecent = true;
				} else if ( s1 != 0u ) {
					const std::uint64_t endUs = newest.endUs.load( std::memory_order_relaxed );
					const std::uint64_t meta = newest.packedMeta.load( std::memory_order_relaxed );
					std::atomic_thread_fence( std::memory_order_acquire );
					const std::uint64_t s2 = newest.seq.load( std::memory_order_relaxed );
					if ( s1 != s2 ) {
						hasRecent = true;
					} else {
						const std::uint16_t cellGen = static_cast<std::uint16_t>( ( meta >> 32 ) & 0xFFFFu );
						if ( cellGen == activeGen16 && ( cutoffUs == 0u || endUs >= cutoffUs ) ) {
							hasRecent = true;
						}
					}
				}
			}
			slotActive[ si ] = hasRecent;
			if ( hasRecent ) {
				activeEventSlotCount++;
			}
		}

		unsigned int activeSlotsVisited = 0;
		for ( unsigned int si = 0; si < scanCount; ++si ) {
			const unsigned int slot = scanOrder[ si ];
			const TimelineSlotBuffer &buf = timelineBuffers[ slot ];
			const std::uint64_t endIdx = slotEndIdx[ si ];
			const std::uint64_t beginIdx = endIdx > TIMELINE_EVENTS_PER_SLOT ? ( endIdx - TIMELINE_EVENTS_PER_SLOT ) : 0u;
			bool slotHasEvent = false;

			std::size_t slotEventLimit = TIMELINE_EVENTS_PER_SLOT;
			if ( slotActive[ si ] ) {
				const unsigned int remainingActiveSlots = ( activeEventSlotCount > activeSlotsVisited )
					? ( activeEventSlotCount - activeSlotsVisited ) : 1u;
				activeSlotsVisited++;
				if ( outEvents != nullptr && maxEvents > 0 ) {
					const std::size_t remainingEvents = ( maxEvents > writtenEvents ) ? ( maxEvents - writtenEvents ) : 0u;
					const std::size_t fairShare = ( remainingEvents + remainingActiveSlots - 1u ) / remainingActiveSlots;
					slotEventLimit = ( std::min )( static_cast<std::size_t>( TIMELINE_EVENTS_PER_SLOT ), fairShare );
				}
			}

			std::size_t slotCopied = 0;
			if ( slotActive[ si ] ) {
			for ( std::uint64_t rev = endIdx; rev > beginIdx; --rev ) {
				const std::uint64_t idx = rev - 1u;
				const TimelineCell &cell = buf.cells[ static_cast<std::size_t>( idx ) & TIMELINE_EVENTS_MASK ];
				const std::uint64_t s1 = cell.seq.load( std::memory_order_acquire );
				if ( s1 == 0 || ( s1 & 1u ) != 0u ) {
					continue;
				}
				const std::uint64_t startUs = cell.startUs.load( std::memory_order_relaxed );
				const std::uint64_t endUs = cell.endUs.load( std::memory_order_relaxed );
				const std::uint64_t meta = cell.packedMeta.load( std::memory_order_relaxed );
				const std::uint64_t w0 = cell.name0.load( std::memory_order_relaxed );
				const std::uint64_t w1 = cell.name1.load( std::memory_order_relaxed );
				const std::uint64_t w2 = cell.name2.load( std::memory_order_relaxed );
				std::atomic_thread_fence( std::memory_order_acquire );
				const std::uint64_t s2 = cell.seq.load( std::memory_order_relaxed );
				if ( s1 != s2 ) {
					continue;
				}
				const std::uint16_t cellGen = static_cast<std::uint16_t>( ( meta >> 32 ) & 0xFFFFu );
				if ( cellGen != activeGen16 ) {
					break;
				}
				if ( cutoffUs > 0 && endUs < cutoffUs ) {
					break;
				}
				slotHasEvent = true;
				if ( outEvents != nullptr ) {
					if ( writtenEvents >= maxEvents || slotCopied >= slotEventLimit ) {
						break;
					}
					jobTimelineEvent_t &ev = outEvents[ writtenEvents++ ];
					ev.startUs = startUs;
					ev.endUs = endUs;
					ev.category = static_cast<std::uint8_t>( meta & 0xFFu );
					ev.flags = static_cast<std::uint8_t>( ( meta >> 8 ) & 0xFFu );
					ev.lane = static_cast<std::uint8_t>( ( meta >> 16 ) & 0xFFu );
					ev.isWorker = static_cast<std::uint8_t>( ( meta >> 24 ) & 0xFFu );
					ev.threadSlot = slot;
					UnpackInlineName24( w0, w1, w2, ev.name );
					slotCopied++;
				}
				if ( !hasBounds ) {
					snap.minTimestampUs = startUs;
					snap.maxTimestampUs = endUs;
					hasBounds = true;
				} else {
					if ( startUs < snap.minTimestampUs ) {
						snap.minTimestampUs = startUs;
					}
					if ( endUs > snap.maxTimestampUs ) {
						snap.maxTimestampUs = endUs;
					}
				}
			}
			}

			if ( outThreads != nullptr && writtenThreads < maxThreads &&
				( slot < activeWorkers || slotHasEvent ) ) {
				idJobTimelineThreadInfo &info = outThreads[ writtenThreads++ ];
				info.threadSlot = slot;
				std::uint8_t laneVal = 0;
				std::uint8_t workerVal = ( slot < activeWorkers ) ? 1u : 0u;
				if ( !buf.ReadNameAtomic( info.name, laneVal, workerVal ) || info.name[ 0 ] == '\0' ) {
					if ( slot < snap.foregroundWorkers ) {
						std::snprintf( info.name, sizeof( info.name ), "FG-%u", slot );
						laneVal = static_cast<std::uint8_t>( idJobLane::FOREGROUND );
						workerVal = 1u;
					} else if ( slot < activeWorkers ) {
						std::snprintf( info.name, sizeof( info.name ), "BG-%u", slot - snap.foregroundWorkers );
						laneVal = static_cast<std::uint8_t>( idJobLane::BACKGROUND );
						workerVal = 1u;
					} else {
						const unsigned int extIdx = slot - activeWorkers;
						if ( extIdx == 0 ) {
							std::snprintf( info.name, sizeof( info.name ), "Main" );
						} else {
							std::snprintf( info.name, sizeof( info.name ), "Ext-%u", extIdx );
						}
						laneVal = static_cast<std::uint8_t>( idJobLane::FOREGROUND );
						workerVal = 0u;
					}
				}
				info.lane = ( laneVal == static_cast<std::uint8_t>( idJobLane::BACKGROUND ) )
					? idJobLane::BACKGROUND : idJobLane::FOREGROUND;
				info.isWorker = ( workerVal != 0u );
			}
		}

		if ( outEvents != nullptr && writtenEvents > 1 ) {
			std::sort( outEvents, outEvents + writtenEvents,
				[]( const jobTimelineEvent_t &a, const jobTimelineEvent_t &b ) {
					if ( a.startUs != b.startUs ) {
						return a.startUs < b.startUs;
					}
					if ( a.threadSlot != b.threadSlot ) {
						return a.threadSlot < b.threadSlot;
					}
					return a.endUs < b.endUs;
				} );
		}

		snap.eventCount = writtenEvents;
		if ( outThreadCount != nullptr ) {
			*outThreadCount = writtenThreads;
		}
		return snap;
	}

	std::string FormatTimelineChromeTraceJson( std::size_t *outEventCount,
		std::size_t *outThreadCount, std::uint64_t *outSpanMicroseconds ) const {
		std::vector<jobTimelineEvent_t> events( MAX_TIMELINE_SLOTS * TIMELINE_EVENTS_PER_SLOT );
		std::array<idJobTimelineThreadInfo, MAX_TIMELINE_SLOTS> threads;
		std::size_t threadCount = 0;
		const idJobTimelineSnapshot snap = SnapshotTimelineEvents(
			events.data(), events.size(), threads.data(), threads.size(), &threadCount, 0 );
		events.resize( snap.eventCount );

		const std::uint64_t spanUs = ( snap.eventCount > 0 && snap.maxTimestampUs >= snap.minTimestampUs )
			? ( snap.maxTimestampUs - snap.minTimestampUs ) : 0u;
		if ( outEventCount != nullptr ) {
			*outEventCount = snap.eventCount;
		}
		if ( outThreadCount != nullptr ) {
			*outThreadCount = threadCount;
		}
		if ( outSpanMicroseconds != nullptr ) {
			*outSpanMicroseconds = spanUs;
		}

		std::string json;
		json.reserve( 1024 + snap.eventCount * 160 + threadCount * 128 );
		json += "{\"displayTimeUnit\":\"ms\",\"metadata\":{\"engine\":\"openQ4\",\"schema\":\"core20-timeline-v1\",\"fgWorkers\":";
		json += std::to_string( snap.foregroundWorkers );
		json += ",\"bgWorkers\":";
		json += std::to_string( snap.backgroundWorkers );
		json += "},\"traceEvents\":[";

		bool first = true;
		auto appendComma = [&]() {
			if ( !first ) {
				json.push_back( ',' );
			}
			first = false;
		};

		appendComma();
		json += "{\"ph\":\"M\",\"pid\":1,\"tid\":0,\"name\":\"process_name\",\"args\":{\"name\":\"openQ4\"}}";

		for ( std::size_t i = 0; i < threadCount; ++i ) {
			const idJobTimelineThreadInfo &t = threads[ i ];
			int sortIndex = 90 + static_cast<int>( t.threadSlot );
			if ( !t.isWorker ) {
				const std::string_view nameView( t.name );
				if ( nameView == "Main" ) {
					sortIndex = 0;
				} else if ( nameView == "RenderThread" ) {
					sortIndex = 1;
				} else {
					sortIndex = 5 + static_cast<int>( i );
				}
			} else if ( t.lane == idJobLane::FOREGROUND ) {
				sortIndex = 10 + static_cast<int>( t.threadSlot );
			} else {
				sortIndex = 50 + static_cast<int>( t.threadSlot );
			}

			appendComma();
			json += "{\"ph\":\"M\",\"pid\":1,\"tid\":";
			json += std::to_string( t.threadSlot + 1u );
			json += ",\"name\":\"thread_name\",\"args\":{\"name\":\"";
			AppendJsonEscaped( json, t.name );
			json += "\"}}";

			appendComma();
			json += "{\"ph\":\"M\",\"pid\":1,\"tid\":";
			json += std::to_string( t.threadSlot + 1u );
			json += ",\"name\":\"thread_sort_index\",\"args\":{\"sort_index\":";
			json += std::to_string( sortIndex );
			json += "}}";
		}

		const std::uint64_t baseUs = ( snap.eventCount > 0 ) ? snap.minTimestampUs : 0u;
		for ( const jobTimelineEvent_t &ev : events ) {
			const std::uint64_t relStart = ( ev.startUs >= baseUs ) ? ( ev.startUs - baseUs ) : 0u;
			const std::uint64_t dur = ( ev.endUs >= ev.startUs ) ? ( ev.endUs - ev.startUs ) : 0u;
			appendComma();
			json += "{\"ph\":\"X\",\"pid\":1,\"tid\":";
			json += std::to_string( ev.threadSlot + 1u );
			json += ",\"name\":\"";
			AppendJsonEscaped( json, ev.name[ 0 ] != '\0' ? ev.name : "Job" );
			json += "\",\"cat\":\"";
			AppendJsonEscaped( json, idJobTraceCategoryName( ev.category ) );
			json += "\",\"ts\":";
			json += std::to_string( relStart );
			json += ",\"dur\":";
			json += std::to_string( dur );
			json += ",\"args\":{\"lane\":\"";
			json += ( ev.lane == JOB_LANE_BACKGROUND ) ? "bg" : "fg";
			json += "\",\"stolen\":";
			json += ( ( ev.flags & JOB_TRACE_FLAG_STOLEN ) != 0u ) ? "true" : "false";
			json += ",\"callerHelp\":";
			json += ( ( ev.flags & JOB_TRACE_FLAG_CALLER_HELP ) != 0u ) ? "true" : "false";
			json += ",\"inline\":";
			json += ( ( ev.flags & JOB_TRACE_FLAG_INLINE ) != 0u ) ? "true" : "false";
			json += "}}";
		}

		json += "]}\n";
		return json;
	}

	unsigned int GetCallingWorkerIndexFast() {
		if ( synchronousAtomic.load( std::memory_order_relaxed ) ) {
			return 0;
		}
		unsigned int slot = 0;
		unsigned int workerIdx = 0;
		if ( ResolveCallingThreadSlot( slot, workerIdx ) ) {
			return workerIdx;
		}
		if ( initializedAtomic.load( std::memory_order_acquire ) && workerSlotCount > 0 ) {
			return workerSlotCount + idJobSystem::MAX_EXTERNAL_WORKER_SLOTS - 1u;
		}
		return 0;
	}

	void *AllocScratch( const std::size_t bytes, const std::size_t alignment ) {
		if ( bytes == 0 || scratchSlabs == nullptr || scratchBytesPerSlot == 0 ) {
			return nullptr;
		}
		unsigned int slotIndex = 0;
		unsigned int workerIdx = 0;
		if ( !ResolveCallingThreadSlot( slotIndex, workerIdx ) || slotIndex >= totalScratchSlots ) {
			return nullptr;
		}
		ScratchSlab &slab = scratchSlabs[ slotIndex ];
		const std::uint64_t currentGen = scratchGeneration.load( std::memory_order_acquire );
		if ( slab.scopeDepth == 0 && slab.generation != currentGen ) {
			slab.offset = 0;
			slab.generation = currentGen;
		}
		const std::size_t align = NormalizeAlignment( alignment );
		const std::uintptr_t mask = static_cast<std::uintptr_t>( align - 1u );
		if ( slab.offset > slab.capacity ) {
			return nullptr;
		}
		const std::uintptr_t baseAddr = reinterpret_cast<std::uintptr_t>( slab.base );
		const std::uintptr_t currentAddr = baseAddr + slab.offset;
		const std::uintptr_t alignedAddr = ( currentAddr + mask ) & ~mask;
		if ( alignedAddr < currentAddr ) {
			return nullptr;
		}
		const std::size_t aligned = static_cast<std::size_t>( alignedAddr - baseAddr );
		if ( aligned > slab.capacity || bytes > slab.capacity - aligned ) {
			return nullptr;
		}
		void *ptr = slab.base + aligned;
		slab.offset = aligned + bytes;
		const std::size_t prevPeak = slab.peakBytes.load( std::memory_order_relaxed );
		if ( slab.offset > prevPeak ) {
			slab.peakBytes.store( slab.offset, std::memory_order_relaxed );
		}
		return ptr;
	}

	idJobScratchMark BeginScratchScope() {
		idJobScratchMark mark;
		if ( scratchSlabs == nullptr || scratchBytesPerSlot == 0 ) {
			return mark;
		}
		unsigned int slotIndex = 0;
		unsigned int workerIdx = 0;
		if ( !ResolveCallingThreadSlot( slotIndex, workerIdx ) || slotIndex >= totalScratchSlots ) {
			return mark;
		}
		ScratchSlab &slab = scratchSlabs[ slotIndex ];
		const std::uint64_t currentGen = scratchGeneration.load( std::memory_order_acquire );
		if ( slab.scopeDepth == 0 && slab.generation != currentGen ) {
			slab.offset = 0;
			slab.generation = currentGen;
		}
		mark.offset = slab.offset;
		mark.generation = slab.generation;
		mark.slotIndex = slotIndex;
		mark.valid = true;
		slab.scopeDepth++;
		return mark;
	}

	void EndScratchScope( const idJobScratchMark &mark ) {
		if ( !mark.valid || scratchSlabs == nullptr || mark.slotIndex >= totalScratchSlots ) {
			return;
		}
		unsigned int slotIndex = 0;
		unsigned int workerIdx = 0;
		if ( !ResolveCallingThreadSlot( slotIndex, workerIdx ) || slotIndex != mark.slotIndex ) {
			return;
		}
		ScratchSlab &slab = scratchSlabs[ slotIndex ];
		if ( slab.scopeDepth > 0 ) {
			slab.scopeDepth--;
			if ( slab.generation == mark.generation && mark.offset <= slab.capacity ) {
				slab.offset = mark.offset;
			}
		}
	}

	void WakeWorkersForFrameWork( const idJobLane lane, const std::size_t count ) {
		const std::uint32_t fgSleep = sleepingFgWorkers.load( std::memory_order_seq_cst );
		const std::uint32_t bgSleep = sleepingBgWorkers.load( std::memory_order_seq_cst );
		if ( fgSleep + bgSleep > 0 ) {
			{
				std::lock_guard<std::mutex> lock( mutex );
			}
			if ( count <= 1 && ( ( lane == idJobLane::FOREGROUND && bgSleep == 0 ) ||
				( lane == idJobLane::BACKGROUND && fgSleep == 0 ) ) ) {
				workCondition.notify_one();
			} else {
				workCondition.notify_all();
			}
		}
		if ( frameCounterWaiters.load( std::memory_order_seq_cst ) > 0 ) {
			{
				std::lock_guard<std::mutex> waitLock( frameWaitMutex );
			}
			frameWaitCondition.notify_all();
		}
	}

	bool TryPushFrameJobSlot( const std::uint32_t slotIndex, const idJobLane lane ) {
		std::atomic<std::int64_t> &pending = ( lane == idJobLane::FOREGROUND )
			? pendingFrameJobsFg : pendingFrameJobsBg;
		pending.fetch_add( 1, std::memory_order_seq_cst );

		bool pushed = false;
		if ( IsCurrentThreadWorker() &&
			tl_jobIdentity.workerIndex < workerSlotCount &&
			workerSlots[ tl_jobIdentity.workerIndex ].lane == lane ) {
			pushed = workerSlots[ tl_jobIdentity.workerIndex ].deque.PushBottom( slotIndex );
		}
		if ( !pushed ) {
			pushed = ( lane == idJobLane::FOREGROUND )
				? fgInjectionQueue.TryEnqueue( slotIndex )
				: bgInjectionQueue.TryEnqueue( slotIndex );
		}
		if ( !pushed ) {
			pending.fetch_sub( 1, std::memory_order_relaxed );
			return false;
		}
		return true;
	}

	bool TryStealFromLaneRange( const unsigned int beginIdx, const unsigned int endIdx,
		const unsigned int selfWorkerIndex, std::uint32_t &rngState, std::uint32_t &outSlot ) {
		if ( beginIdx >= endIdx || workerSlots == nullptr ) {
			return false;
		}
		const unsigned int span = endIdx - beginIdx;
		const unsigned int startOffset = NextStealSeed( rngState ) % span;
		for ( unsigned int i = 0; i < span; ++i ) {
			const unsigned int victim = beginIdx + ( ( startOffset + i ) % span );
			if ( victim == selfWorkerIndex ) {
				continue;
			}
			if ( workerSlots[ victim ].deque.StealTop( outSlot ) ) {
				return true;
			}
		}
		return false;
	}

	bool TryAcquireFrameWork( const unsigned int selfWorkerIndex, const idJobLane preferredLane,
		const bool isWorker, std::uint32_t &rngState, std::uint32_t &outSlot, bool &outStolen ) {
		outStolen = false;
		if ( workerSlots == nullptr || workerSlotCount == 0 ) {
			return false;
		}

		// 1. Own Chase-Lev deque (LIFO locality, zero contention).
		if ( isWorker && selfWorkerIndex < workerSlotCount ) {
			if ( workerSlots[ selfWorkerIndex ].deque.PopBottom( outSlot ) ) {
				const idJobLane slotLane = frameJobSlots[ outSlot ].lane;
				if ( slotLane == idJobLane::FOREGROUND ) {
					pendingFrameJobsFg.fetch_sub( 1, std::memory_order_relaxed );
				} else {
					pendingFrameJobsBg.fetch_sub( 1, std::memory_order_relaxed );
				}
				return true;
			}
		}

		const unsigned int fgBegin = 0;
		const unsigned int fgEnd = foregroundWorkers;
		const unsigned int bgBegin = foregroundWorkers;
		const unsigned int bgEnd = workerSlotCount;
		const unsigned int skipIdx = isWorker ? selfWorkerIndex : workerSlotCount;

		if ( preferredLane == idJobLane::FOREGROUND ) {
			if ( pendingFrameJobsFg.load( std::memory_order_acquire ) > 0 ) {
				if ( fgInjectionQueue.TryDequeue( outSlot ) ) {
					pendingFrameJobsFg.fetch_sub( 1, std::memory_order_relaxed );
					return true;
				}
				if ( TryStealFromLaneRange( fgBegin, fgEnd, skipIdx, rngState, outSlot ) ) {
					pendingFrameJobsFg.fetch_sub( 1, std::memory_order_relaxed );
					outStolen = true;
					return true;
				}
			}
			// Work-conserving fallback to background lane when foreground is empty.
			if ( pendingFrameJobsBg.load( std::memory_order_acquire ) > 0 ) {
				if ( bgInjectionQueue.TryDequeue( outSlot ) ) {
					pendingFrameJobsBg.fetch_sub( 1, std::memory_order_relaxed );
					return true;
				}
				if ( TryStealFromLaneRange( bgBegin, bgEnd, skipIdx, rngState, outSlot ) ) {
					pendingFrameJobsBg.fetch_sub( 1, std::memory_order_relaxed );
					outStolen = true;
					return true;
				}
			}
		} else {
			if ( pendingFrameJobsBg.load( std::memory_order_acquire ) > 0 ) {
				if ( bgInjectionQueue.TryDequeue( outSlot ) ) {
					pendingFrameJobsBg.fetch_sub( 1, std::memory_order_relaxed );
					return true;
				}
				if ( TryStealFromLaneRange( bgBegin, bgEnd, skipIdx, rngState, outSlot ) ) {
					pendingFrameJobsBg.fetch_sub( 1, std::memory_order_relaxed );
					outStolen = true;
					return true;
				}
			}
			// Work-conserving assist on foreground bursts when background is empty.
			if ( pendingFrameJobsFg.load( std::memory_order_acquire ) > 0 ) {
				if ( fgInjectionQueue.TryDequeue( outSlot ) ) {
					pendingFrameJobsFg.fetch_sub( 1, std::memory_order_relaxed );
					return true;
				}
				if ( TryStealFromLaneRange( fgBegin, fgEnd, skipIdx, rngState, outSlot ) ) {
					pendingFrameJobsFg.fetch_sub( 1, std::memory_order_relaxed );
					outStolen = true;
					return true;
				}
			}
		}

		return false;
	}

	void EnqueueContinuationChain( std::uint32_t headSlot, const unsigned int callerWorkerIdx, const bool isWorker ) {
		std::size_t pushedFg = 0;
		std::size_t pushedBg = 0;
		std::size_t triggered = 0;

		while ( headSlot != CONTINUATION_EMPTY && headSlot != CONTINUATION_SEALED &&
			headSlot < FRAME_JOB_POOL_CAPACITY ) {
			const std::uint32_t slotIndex = headSlot;
			headSlot = frameJobSlots[ slotIndex ].nextContinuation;
			frameJobSlots[ slotIndex ].nextContinuation = CONTINUATION_EMPTY;
			triggered++;

			const idJobLane slotLane = frameJobSlots[ slotIndex ].lane;
			if ( TryPushFrameJobSlot( slotIndex, slotLane ) ) {
				if ( slotLane == idJobLane::FOREGROUND ) {
					pushedFg++;
				} else {
					pushedBg++;
				}
			} else {
				// Queue saturation fallback: run inline immediately so work is never dropped.
				frameInlineFallbacksMetric.fetch_add( 1, std::memory_order_relaxed );
				ExecuteFrameJobSlot( slotIndex, callerWorkerIdx, !isWorker, false );
			}
		}

		if ( triggered > 0 ) {
			frameContinuationsTriggeredMetric.fetch_add( triggered, std::memory_order_relaxed );
		}
		if ( pushedFg > 0 ) {
			WakeWorkersForFrameWork( idJobLane::FOREGROUND, pushedFg );
		}
		if ( pushedBg > 0 ) {
			WakeWorkersForFrameWork( idJobLane::BACKGROUND, pushedBg );
		}
	}

	void NotifyCounterJobCompleted( const std::uint32_t counterIndex,
		const unsigned int callerWorkerIdx, const bool isWorker ) {
		if ( counterIndex >= FRAME_COUNTER_POOL_CAPACITY ) {
			return;
		}
		CounterSlot &counter = counterSlots[ counterIndex ];
		if ( counter.remaining.fetch_sub( 1, std::memory_order_acq_rel ) == 1 ) {
			const std::uint32_t gen = counter.generation.load( std::memory_order_relaxed );
			const std::uint64_t prevState = counter.continuationState.exchange(
				PackContinuationState( gen, CONTINUATION_SEALED ), std::memory_order_acq_rel );
			const std::uint32_t contHead = static_cast<std::uint32_t>( prevState & 0xFFFFFFFFu );
			if ( contHead != CONTINUATION_EMPTY && contHead != CONTINUATION_SEALED ) {
				EnqueueContinuationChain( contHead, callerWorkerIdx, isWorker );
			}
			// Publish completion strictly after sealing continuations so ReleaseCounter
			// can never recycle this slot while continuationState is still accessed.
			counter.completed.store( true, std::memory_order_seq_cst );
			if ( frameCounterWaiters.load( std::memory_order_seq_cst ) > 0 ) {
				{
					std::lock_guard<std::mutex> waitLock( frameWaitMutex );
				}
				frameWaitCondition.notify_all();
			}
		}
	}

	void DecrementActiveFrameJobs( const std::int64_t amount = 1 ) {
		if ( activeFrameJobs.fetch_sub( amount, std::memory_order_seq_cst ) == amount ) {
			if ( waitingAllCount.load( std::memory_order_seq_cst ) > 0 ) {
				std::lock_guard<std::mutex> lock( mutex );
				allDoneCondition.notify_all();
			}
		}
	}

	void ExecuteFrameJobSlot( const std::uint32_t slotIndex, const unsigned int workerIndex,
		const bool isCallerHelp, const bool wasStolen ) {
		const FrameJobSlot localJob = frameJobSlots[ slotIndex ];
		frameJobSlots[ slotIndex ].function = nullptr;
		frameJobSlots[ slotIndex ].data = nullptr;
		frameJobSlots[ slotIndex ].counterIndex = INVALID_SLOT_INDEX;
		frameJobSlots[ slotIndex ].nextContinuation = CONTINUATION_EMPTY;
		(void)freeFrameJobSlots.TryEnqueue( slotIndex );

		const bool scopeScratch = ( localJob.lane == idJobLane::BACKGROUND );
		idJobScratchMark scratchMark;
		if ( scopeScratch ) {
			scratchMark = BeginScratchScope();
		}

		const bool traceOn = timelineEnabledAtomic.load( std::memory_order_relaxed );
		const std::uint64_t traceStartUs = traceOn ? JobClockMicroseconds() : 0u;

		bool failed = false;
		if ( localJob.function != nullptr ) {
			try {
				idFrameJobContext ctx;
				ctx.data = localJob.data;
				ctx.rangeStart = localJob.rangeStart;
				ctx.rangeEnd = localJob.rangeEnd;
				ctx.workerIndex = workerIndex;
				ctx.laneIndex = static_cast<unsigned int>( localJob.lane );
				localJob.function( ctx );
			} catch ( ... ) {
				failed = true;
			}
		}

		if ( traceOn ) {
			const std::uint64_t traceEndUs = JobClockMicroseconds();
			std::uint8_t flags = JOB_TRACE_FLAG_NONE;
			if ( wasStolen ) {
				flags |= JOB_TRACE_FLAG_STOLEN;
			}
			if ( isCallerHelp ) {
				flags |= JOB_TRACE_FLAG_CALLER_HELP;
			}
			std::uint8_t cat = localJob.traceCategory;
			if ( cat == JOB_TRACE_CAT_JOB_FG && localJob.lane == idJobLane::BACKGROUND ) {
				cat = JOB_TRACE_CAT_JOB_BG;
			}
			if ( localJob.debugName0 != 0u ) {
				RecordTimelineSpanPacked( localJob.debugName0, localJob.debugName1, localJob.debugName2,
					cat, traceStartUs, traceEndUs, flags, localJob.lane );
			} else {
				RecordTimelineSpan( localJob.lane == idJobLane::BACKGROUND ? "BgJob" : "FrameJob",
					cat, traceStartUs, traceEndUs, flags, localJob.lane );
			}
		}

		if ( scopeScratch ) {
			EndScratchScope( scratchMark );
		}

		frameJobsExecutedMetric.fetch_add( 1, std::memory_order_relaxed );
		if ( failed ) {
			frameJobsFailedMetric.fetch_add( 1, std::memory_order_relaxed );
		}
		if ( isCallerHelp ) {
			frameCallerHelpRunsMetric.fetch_add( 1, std::memory_order_relaxed );
		}

		const bool isWorker = IsCurrentThreadWorker();
		if ( localJob.counterIndex != INVALID_SLOT_INDEX ) {
			NotifyCounterJobCompleted( localJob.counterIndex, workerIndex, isWorker );
		}
		DecrementActiveFrameJobs();
	}

	bool DecodeCounterHandle( const idJobCounter counter, std::uint32_t &outIndex, std::uint32_t &outGen ) const {
		if ( counter.handle == 0 || counterSlots == nullptr ) {
			return false;
		}
		const std::uint32_t low = static_cast<std::uint32_t>( counter.handle & 0xFFFFFFFFu );
		const std::uint32_t high = static_cast<std::uint32_t>( counter.handle >> 32 );
		if ( low == 0 || high == 0 ) {
			return false;
		}
		const std::uint32_t idx = low - 1u;
		if ( idx >= FRAME_COUNTER_POOL_CAPACITY ) {
			return false;
		}
		outIndex = idx;
		outGen = high;
		return true;
	}

	bool AllocateCounter( const std::int32_t initialRemaining, const idJobLane lane,
		std::uint32_t &outIndex, idJobCounter &outHandle ) {
		std::uint32_t idx = INVALID_SLOT_INDEX;
		if ( !freeCounterSlots.TryDequeue( idx ) || idx >= FRAME_COUNTER_POOL_CAPACITY ) {
			return false;
		}
		CounterSlot &slot = counterSlots[ idx ];
		const std::uint32_t gen = slot.generation.load( std::memory_order_acquire );
		slot.remaining.store( initialRemaining, std::memory_order_relaxed );
		slot.continuationState.store(
			PackContinuationState( gen, initialRemaining > 0 ? CONTINUATION_EMPTY : CONTINUATION_SEALED ),
			std::memory_order_release );
		slot.lane.store( static_cast<std::uint8_t>( lane ), std::memory_order_relaxed );
		slot.completed.store( initialRemaining <= 0, std::memory_order_relaxed );
		slot.inUse.store( true, std::memory_order_release );
		outIndex = idx;
		outHandle = idJobCounter( ( static_cast<std::uint64_t>( gen ) << 32 ) | static_cast<std::uint64_t>( idx + 1u ) );
		return true;
	}

	void ExecuteJobsInline( const idFrameJobDesc *jobs, const std::size_t count,
		const idJobLane lane, const bool recordFallback ) {
		const unsigned int workerIdx = GetCallingWorkerIndexFast();
		frameJobsSubmittedMetric.fetch_add( count, std::memory_order_relaxed );
		if ( recordFallback ) {
			frameInlineFallbacksMetric.fetch_add( count, std::memory_order_relaxed );
		}
		for ( std::size_t i = 0; i < count; ++i ) {
			if ( jobs[ i ].function == nullptr ) {
				continue;
			}
			const bool scopeScratch = ( lane == idJobLane::BACKGROUND );
			idJobScratchMark scratchMark;
			if ( scopeScratch ) {
				scratchMark = BeginScratchScope();
			}
			const bool traceOn = timelineEnabledAtomic.load( std::memory_order_relaxed );
			const std::uint64_t traceStartUs = traceOn ? JobClockMicroseconds() : 0u;
			bool failed = false;
			try {
				idFrameJobContext ctx;
				ctx.data = jobs[ i ].data;
				ctx.rangeStart = jobs[ i ].rangeStart;
				ctx.rangeEnd = jobs[ i ].rangeEnd;
				ctx.workerIndex = workerIdx;
				ctx.laneIndex = static_cast<unsigned int>( lane );
				jobs[ i ].function( ctx );
			} catch ( ... ) {
				failed = true;
			}
			if ( traceOn ) {
				const std::uint64_t traceEndUs = JobClockMicroseconds();
				const char *label = ( jobs[ i ].debugName != nullptr && jobs[ i ].debugName[ 0 ] != '\0' )
					? jobs[ i ].debugName : "InlineJob";
				std::uint8_t cat = jobs[ i ].traceCategory;
				if ( cat == JOB_TRACE_CAT_JOB_FG && lane == idJobLane::BACKGROUND ) {
					cat = JOB_TRACE_CAT_JOB_BG;
				}
				RecordTimelineSpan( label, cat, traceStartUs, traceEndUs, JOB_TRACE_FLAG_INLINE, lane );
			}
			if ( scopeScratch ) {
				EndScratchScope( scratchMark );
			}
			frameJobsExecutedMetric.fetch_add( 1, std::memory_order_relaxed );
			frameJobsExecutedInlineMetric.fetch_add( 1, std::memory_order_relaxed );
			if ( failed ) {
				frameJobsFailedMetric.fetch_add( 1, std::memory_order_relaxed );
			}
		}
	}

	idJobCounter SubmitFrameJobs( const idFrameJobDesc *jobs, const std::size_t count, const idJobLane lane ) {
		if ( jobs == nullptr || count == 0 ) {
			return idJobCounter();
		}
		if ( !initializedAtomic.load( std::memory_order_acquire ) ||
			synchronousAtomic.load( std::memory_order_acquire ) ||
			!acceptingAtomic.load( std::memory_order_acquire ) ||
			workerSlotCount == 0 ) {
			ExecuteJobsInline( jobs, count, lane, false );
			return idJobCounter();
		}

		std::size_t validCount = 0;
		for ( std::size_t i = 0; i < count; ++i ) {
			if ( jobs[ i ].function != nullptr ) {
				validCount++;
			}
		}
		if ( validCount == 0 ) {
			return idJobCounter();
		}

		if ( validCount > static_cast<std::size_t>( ( std::numeric_limits<std::int32_t>::max )() ) ) {
			ExecuteJobsInline( jobs, count, lane, true );
			return idJobCounter();
		}

		// Lock-free Dekker admission barrier with Shutdown(): increment activeFrameJobs
		// before verifying acceptingAtomic so Shutdown() either observes these jobs and
		// drains them before joining workers, or we see !acceptingAtomic and run inline.
		activeFrameJobs.fetch_add( static_cast<std::int64_t>( validCount ), std::memory_order_seq_cst );
		if ( !acceptingAtomic.load( std::memory_order_seq_cst ) ||
			synchronousAtomic.load( std::memory_order_acquire ) ||
			workerSlotCount == 0 ) {
			DecrementActiveFrameJobs( static_cast<std::int64_t>( validCount ) );
			ExecuteJobsInline( jobs, count, lane, false );
			return idJobCounter();
		}

		std::uint32_t counterIndex = INVALID_SLOT_INDEX;
		idJobCounter counterHandle;
		if ( !AllocateCounter( static_cast<std::int32_t>( validCount ), lane, counterIndex, counterHandle ) ) {
			DecrementActiveFrameJobs( static_cast<std::int64_t>( validCount ) );
			ExecuteJobsInline( jobs, count, lane, true );
			return idJobCounter();
		}

		frameJobsSubmittedMetric.fetch_add( validCount, std::memory_order_relaxed );

		const bool isWorker = IsCurrentThreadWorker();
		unsigned int callerWorkerIdx = 0;
		bool resolvedCallerWorkerIdx = false;
		std::size_t pushedCount = 0;

		for ( std::size_t i = 0; i < count; ++i ) {
			if ( jobs[ i ].function == nullptr ) {
				continue;
			}
			std::uint32_t slotIndex = INVALID_SLOT_INDEX;
			if ( freeFrameJobSlots.TryDequeue( slotIndex ) && slotIndex < FRAME_JOB_POOL_CAPACITY ) {
				FrameJobSlot &slot = frameJobSlots[ slotIndex ];
				slot.function = jobs[ i ].function;
				slot.data = jobs[ i ].data;
				slot.rangeStart = jobs[ i ].rangeStart;
				slot.rangeEnd = jobs[ i ].rangeEnd;
				slot.counterIndex = counterIndex;
				slot.nextContinuation = CONTINUATION_EMPTY;
				slot.lane = lane;
				slot.traceCategory = jobs[ i ].traceCategory;
				if ( timelineEnabledAtomic.load( std::memory_order_relaxed ) && jobs[ i ].debugName != nullptr ) {
					PackInlineName24( jobs[ i ].debugName, slot.debugName0, slot.debugName1, slot.debugName2 );
				} else {
					slot.debugName0 = 0;
					slot.debugName1 = 0;
					slot.debugName2 = 0;
				}

				if ( TryPushFrameJobSlot( slotIndex, lane ) ) {
					pushedCount++;
					continue;
				}
				// Deque & injection queue saturated: reclaim slot and run inline.
				slot.function = nullptr;
				slot.counterIndex = INVALID_SLOT_INDEX;
				(void)freeFrameJobSlots.TryEnqueue( slotIndex );
			}

			// Pool or queue saturated: execute inline immediately so no work is dropped.
			if ( !resolvedCallerWorkerIdx ) {
				callerWorkerIdx = GetCallingWorkerIndexFast();
				resolvedCallerWorkerIdx = true;
			}
			frameInlineFallbacksMetric.fetch_add( 1, std::memory_order_relaxed );
			const bool scopeScratch = ( lane == idJobLane::BACKGROUND );
			idJobScratchMark scratchMark;
			if ( scopeScratch ) {
				scratchMark = BeginScratchScope();
			}
			bool failed = false;
			try {
				idFrameJobContext ctx;
				ctx.data = jobs[ i ].data;
				ctx.rangeStart = jobs[ i ].rangeStart;
				ctx.rangeEnd = jobs[ i ].rangeEnd;
				ctx.workerIndex = callerWorkerIdx;
				ctx.laneIndex = static_cast<unsigned int>( lane );
				jobs[ i ].function( ctx );
			} catch ( ... ) {
				failed = true;
			}
			if ( scopeScratch ) {
				EndScratchScope( scratchMark );
			}
			frameJobsExecutedMetric.fetch_add( 1, std::memory_order_relaxed );
			frameJobsExecutedInlineMetric.fetch_add( 1, std::memory_order_relaxed );
			if ( failed ) {
				frameJobsFailedMetric.fetch_add( 1, std::memory_order_relaxed );
			}
			NotifyCounterJobCompleted( counterIndex, callerWorkerIdx, isWorker );
			DecrementActiveFrameJobs();
		}

		if ( pushedCount > 0 ) {
			WakeWorkersForFrameWork( lane, pushedCount );
		}
		return counterHandle;
	}

	idJobCounter SubmitFrameJobsAfter( const idJobCounter prerequisite,
		const idFrameJobDesc *jobs, const std::size_t count, const idJobLane lane ) {
		if ( jobs == nullptr || count == 0 ) {
			return idJobCounter();
		}
		if ( !initializedAtomic.load( std::memory_order_acquire ) ||
			synchronousAtomic.load( std::memory_order_acquire ) ||
			!acceptingAtomic.load( std::memory_order_acquire ) ||
			workerSlotCount == 0 ) {
			WaitForCounter( prerequisite, false );
			ExecuteJobsInline( jobs, count, lane, false );
			return idJobCounter();
		}

		std::uint32_t prereqIdx = INVALID_SLOT_INDEX;
		std::uint32_t prereqGen = 0;
		if ( !DecodeCounterHandle( prerequisite, prereqIdx, prereqGen ) ) {
			return SubmitFrameJobs( jobs, count, lane );
		}
		CounterSlot &prereq = counterSlots[ prereqIdx ];
		if ( !prereq.inUse.load( std::memory_order_acquire ) ||
			prereq.generation.load( std::memory_order_acquire ) != prereqGen ||
			prereq.completed.load( std::memory_order_acquire ) ) {
			return SubmitFrameJobs( jobs, count, lane );
		}

		std::size_t validCount = 0;
		for ( std::size_t i = 0; i < count; ++i ) {
			if ( jobs[ i ].function != nullptr ) {
				validCount++;
			}
		}
		if ( validCount == 0 ) {
			return idJobCounter();
		}
		if ( validCount > static_cast<std::size_t>( ( std::numeric_limits<std::int32_t>::max )() ) ) {
			WaitForCounter( prerequisite, false );
			ExecuteJobsInline( jobs, count, lane, true );
			return idJobCounter();
		}

		activeFrameJobs.fetch_add( static_cast<std::int64_t>( validCount ), std::memory_order_seq_cst );
		if ( !acceptingAtomic.load( std::memory_order_seq_cst ) ||
			synchronousAtomic.load( std::memory_order_acquire ) ||
			workerSlotCount == 0 ) {
			DecrementActiveFrameJobs( static_cast<std::int64_t>( validCount ) );
			WaitForCounter( prerequisite, false );
			ExecuteJobsInline( jobs, count, lane, false );
			return idJobCounter();
		}

		std::uint32_t outCounterIndex = INVALID_SLOT_INDEX;
		idJobCounter outCounterHandle;
		if ( !AllocateCounter( static_cast<std::int32_t>( validCount ), lane, outCounterIndex, outCounterHandle ) ) {
			DecrementActiveFrameJobs( static_cast<std::int64_t>( validCount ) );
			WaitForCounter( prerequisite, false );
			return SubmitFrameJobs( jobs, count, lane );
		}

		// Build a singly-linked continuation chain in submission order.
		std::uint32_t chainHead = CONTINUATION_EMPTY;
		std::uint32_t chainTail = CONTINUATION_EMPTY;
		std::size_t allocated = 0;

		for ( std::size_t i = 0; i < count; ++i ) {
			if ( jobs[ i ].function == nullptr ) {
				continue;
			}
			std::uint32_t slotIndex = INVALID_SLOT_INDEX;
			if ( !freeFrameJobSlots.TryDequeue( slotIndex ) || slotIndex >= FRAME_JOB_POOL_CAPACITY ) {
				// Release partially allocated slots and fall back after prerequisite completes.
				while ( chainHead != CONTINUATION_EMPTY ) {
					const std::uint32_t next = frameJobSlots[ chainHead ].nextContinuation;
					frameJobSlots[ chainHead ].function = nullptr;
					frameJobSlots[ chainHead ].counterIndex = INVALID_SLOT_INDEX;
					frameJobSlots[ chainHead ].nextContinuation = CONTINUATION_EMPTY;
					(void)freeFrameJobSlots.TryEnqueue( chainHead );
					chainHead = next;
				}
				const std::uint32_t outGen = static_cast<std::uint32_t>( outCounterHandle.handle >> 32 );
				counterSlots[ outCounterIndex ].remaining.store( 0, std::memory_order_relaxed );
				counterSlots[ outCounterIndex ].continuationState.store(
					PackContinuationState( outGen, CONTINUATION_SEALED ), std::memory_order_relaxed );
				counterSlots[ outCounterIndex ].completed.store( true, std::memory_order_release );
				ReleaseCounter( outCounterHandle );
				DecrementActiveFrameJobs( static_cast<std::int64_t>( validCount ) );
				WaitForCounter( prerequisite, false );
				return SubmitFrameJobs( jobs, count, lane );
			}
			FrameJobSlot &slot = frameJobSlots[ slotIndex ];
			slot.function = jobs[ i ].function;
			slot.data = jobs[ i ].data;
			slot.rangeStart = jobs[ i ].rangeStart;
			slot.rangeEnd = jobs[ i ].rangeEnd;
			slot.counterIndex = outCounterIndex;
			slot.nextContinuation = CONTINUATION_EMPTY;
			slot.lane = lane;
			slot.traceCategory = jobs[ i ].traceCategory;
			if ( timelineEnabledAtomic.load( std::memory_order_relaxed ) && jobs[ i ].debugName != nullptr ) {
				PackInlineName24( jobs[ i ].debugName, slot.debugName0, slot.debugName1, slot.debugName2 );
			} else {
				slot.debugName0 = 0;
				slot.debugName1 = 0;
				slot.debugName2 = 0;
			}
			if ( chainHead == CONTINUATION_EMPTY ) {
				chainHead = slotIndex;
				chainTail = slotIndex;
			} else {
				frameJobSlots[ chainTail ].nextContinuation = slotIndex;
				chainTail = slotIndex;
			}
			allocated++;
		}

		frameJobsSubmittedMetric.fetch_add( allocated, std::memory_order_relaxed );

		// Atomically attach the chain to prerequisite's generation-tagged continuation stack.
		// If prerequisite already sealed or its CounterSlot has been recycled to a newer
		// generation, reset chainTail's link (clearing any tentative link from a failed CAS)
		// and enqueue our standalone chain immediately.
		std::uint64_t state = prereq.continuationState.load( std::memory_order_acquire );
		for ( ;; ) {
			const std::uint32_t stateGen = static_cast<std::uint32_t>( state >> 32 );
			const std::uint32_t stateHead = static_cast<std::uint32_t>( state & 0xFFFFFFFFu );
			if ( stateGen != prereqGen || stateHead == CONTINUATION_SEALED ) {
				frameJobSlots[ chainTail ].nextContinuation = CONTINUATION_EMPTY;
				const unsigned int callerWorkerIdx = GetCallingWorkerIndexFast();
				const bool isWorker = IsCurrentThreadWorker();
				EnqueueContinuationChain( chainHead, callerWorkerIdx, isWorker );
				break;
			}
			frameJobSlots[ chainTail ].nextContinuation = stateHead;
			const std::uint64_t desired = PackContinuationState( prereqGen, chainHead );
			if ( prereq.continuationState.compare_exchange_weak(
					state, desired, std::memory_order_acq_rel, std::memory_order_acquire ) ) {
				break;
			}
		}

		return outCounterHandle;
	}

	bool IsCounterComplete( const idJobCounter counter ) const {
		std::uint32_t idx = INVALID_SLOT_INDEX;
		std::uint32_t gen = 0;
		if ( !DecodeCounterHandle( counter, idx, gen ) ) {
			return true;
		}
		const CounterSlot &slot = counterSlots[ idx ];
		if ( !slot.inUse.load( std::memory_order_acquire ) ||
			slot.generation.load( std::memory_order_acquire ) != gen ) {
			return true;
		}
		return slot.completed.load( std::memory_order_acquire );
	}

	void WaitForCounter( const idJobCounter counter, const bool releaseAfterWait ) {
		std::uint32_t idx = INVALID_SLOT_INDEX;
		std::uint32_t gen = 0;
		if ( !DecodeCounterHandle( counter, idx, gen ) ) {
			return;
		}
		CounterSlot &slot = counterSlots[ idx ];
		if ( !slot.inUse.load( std::memory_order_acquire ) ||
			slot.generation.load( std::memory_order_acquire ) != gen ) {
			return;
		}
		if ( slot.completed.load( std::memory_order_acquire ) ) {
			if ( releaseAfterWait ) {
				ReleaseCounter( counter );
			}
			return;
		}

		const idJobLane preferredLane = static_cast<idJobLane>( slot.lane.load( std::memory_order_relaxed ) );
		const unsigned int callerWorkerIdx = GetCallingWorkerIndexFast();
		const bool isWorker = IsCurrentThreadWorker();
		std::uint32_t localRng = 0xA511E9B3u ^ ( callerWorkerIdx * 0x9E3779B9u );
		const unsigned int spinBudgetUs = config.frameSpinMicroseconds;
		const bool traceOn = timelineEnabledAtomic.load( std::memory_order_relaxed );
		const std::uint64_t waitTraceStartUs = traceOn ? JobClockMicroseconds() : 0u;

		while ( slot.generation.load( std::memory_order_acquire ) == gen &&
			!slot.completed.load( std::memory_order_acquire ) ) {
			std::uint32_t stolenSlot = INVALID_SLOT_INDEX;
			bool wasStolen = false;
			if ( TryAcquireFrameWork( callerWorkerIdx, preferredLane, isWorker, localRng, stolenSlot, wasStolen ) ) {
				if ( wasStolen ) {
					frameJobsStolenMetric.fetch_add( 1, std::memory_order_relaxed );
				}
				ExecuteFrameJobSlot( stolenSlot, callerWorkerIdx, !isWorker, wasStolen );
				continue;
			}

			// Brief bounded architectural pause before parking on condition variable.
			if ( spinBudgetUs > 0 ) {
				const std::uint64_t spinStart = JobClockMicroseconds();
				bool wokeWithWork = false;
				for ( unsigned int spinIter = 0; ; ++spinIter ) {
					if ( slot.completed.load( std::memory_order_acquire ) ||
						slot.generation.load( std::memory_order_acquire ) != gen ) {
						wokeWithWork = true;
						break;
					}
					if ( pendingFrameJobsFg.load( std::memory_order_acquire ) > 0 ||
						pendingFrameJobsBg.load( std::memory_order_acquire ) > 0 ) {
						wokeWithWork = true;
						break;
					}
					for ( int p = 0; p < 16; ++p ) {
						JobCpuPause();
					}
					if ( ( spinIter & 3u ) == 3u && ( JobClockMicroseconds() - spinStart ) >= spinBudgetUs ) {
						break;
					}
				}
				if ( wokeWithWork ) {
					continue;
				}
			}

			if ( stoppingAtomic.load( std::memory_order_acquire ) ) {
				break;
			}

			// Park cleanly until the counter completes or stealable work arrives.
			std::unique_lock<std::mutex> waitLock( frameWaitMutex );
			frameCounterWaiters.fetch_add( 1, std::memory_order_seq_cst );
			frameWaitCondition.wait( waitLock, [this, &slot, gen]() {
				return slot.generation.load( std::memory_order_seq_cst ) != gen ||
					slot.completed.load( std::memory_order_seq_cst ) ||
					pendingFrameJobsFg.load( std::memory_order_seq_cst ) > 0 ||
					pendingFrameJobsBg.load( std::memory_order_seq_cst ) > 0 ||
					stoppingAtomic.load( std::memory_order_seq_cst );
			} );
			frameCounterWaiters.fetch_sub( 1, std::memory_order_relaxed );
		}

		if ( traceOn ) {
			const std::uint64_t waitTraceEndUs = JobClockMicroseconds();
			if ( waitTraceEndUs > waitTraceStartUs ) {
				RecordTimelineSpan( "CounterWait", JOB_TRACE_CAT_WAIT,
					waitTraceStartUs, waitTraceEndUs, JOB_TRACE_FLAG_NONE, preferredLane );
			}
		}

		if ( releaseAfterWait ) {
			ReleaseCounter( counter );
		}
	}

	void ReleaseCounter( const idJobCounter counter ) {
		std::uint32_t idx = INVALID_SLOT_INDEX;
		std::uint32_t gen = 0;
		if ( !DecodeCounterHandle( counter, idx, gen ) ) {
			return;
		}
		CounterSlot &slot = counterSlots[ idx ];
		if ( !slot.inUse.load( std::memory_order_acquire ) ||
			slot.generation.load( std::memory_order_acquire ) != gen ) {
			return;
		}
		if ( !slot.completed.load( std::memory_order_acquire ) ) {
			WaitForCounter( counter, false );
		}
		std::uint32_t nextGen = gen + 1u;
		if ( nextGen == 0 ) {
			nextGen = 1u;
		}
		std::uint32_t expectedGen = gen;
		if ( slot.generation.compare_exchange_strong(
				expectedGen, nextGen, std::memory_order_acq_rel, std::memory_order_acquire ) ) {
			slot.continuationState.store(
				PackContinuationState( nextGen, CONTINUATION_SEALED ), std::memory_order_release );
			slot.inUse.store( false, std::memory_order_release );
			(void)freeCounterSlots.TryEnqueue( idx );
		}
	}

	void ParallelForFrame( const int count, const idFrameJobFunction function, void *data,
		const int minGrain, const idJobLane lane,
		const char *debugName = nullptr, const std::uint8_t traceCategory = JOB_TRACE_CAT_JOB_FG ) {
		if ( count <= 0 || function == nullptr ) {
			return;
		}
		const int grain = minGrain > 1 ? minGrain : 1;
		const int totalChunks = 1 + ( count - 1 ) / grain;
		const bool scopeScratch = ( lane == idJobLane::BACKGROUND );
		const std::uint8_t resolvedCat = ( traceCategory == JOB_TRACE_CAT_JOB_FG && lane == idJobLane::BACKGROUND )
			? static_cast<std::uint8_t>( JOB_TRACE_CAT_JOB_BG ) : traceCategory;

		const bool syncMode = !initializedAtomic.load( std::memory_order_acquire ) ||
			synchronousAtomic.load( std::memory_order_acquire ) ||
			!acceptingAtomic.load( std::memory_order_acquire ) ||
			workerSlotCount == 0;
		if ( syncMode || totalChunks <= 1 ) {
			const unsigned int workerIdx = GetCallingWorkerIndexFast();
			const bool traceOn = timelineEnabledAtomic.load( std::memory_order_relaxed );
			const std::uint64_t traceStartUs = traceOn ? JobClockMicroseconds() : 0u;
			frameJobsSubmittedMetric.fetch_add( static_cast<std::uint64_t>( totalChunks ), std::memory_order_relaxed );
			for ( std::int64_t start = 0; start < count; start += grain ) {
				const int end = static_cast<int>( ( std::min )( start + grain, static_cast<std::int64_t>( count ) ) );
				idJobScratchMark scratchMark;
				if ( scopeScratch ) {
					scratchMark = BeginScratchScope();
				}
				bool failed = false;
				try {
					idFrameJobContext ctx;
					ctx.data = data;
					ctx.rangeStart = static_cast<int>( start );
					ctx.rangeEnd = end;
					ctx.workerIndex = workerIdx;
					ctx.laneIndex = static_cast<unsigned int>( lane );
					function( ctx );
				} catch ( ... ) {
					failed = true;
				}
				if ( scopeScratch ) {
					EndScratchScope( scratchMark );
				}
				frameJobsExecutedMetric.fetch_add( 1, std::memory_order_relaxed );
				frameJobsExecutedInlineMetric.fetch_add( 1, std::memory_order_relaxed );
				if ( failed ) {
					frameJobsFailedMetric.fetch_add( 1, std::memory_order_relaxed );
				}
			}
			if ( traceOn ) {
				const std::uint64_t traceEndUs = JobClockMicroseconds();
				RecordTimelineSpan( ( debugName != nullptr && debugName[ 0 ] != '\0' ) ? debugName : "ParallelFor",
					resolvedCat, traceStartUs, traceEndUs, JOB_TRACE_FLAG_INLINE, lane );
			}
			return;
		}

		struct ParallelForState {
			idJobSystemImpl *owner;
			int count;
			int grain;
			idFrameJobFunction function;
			void *data;
			bool scopeScratch;
			std::atomic<std::int64_t> nextIndex;
		};

		ParallelForState state;
		state.owner = this;
		state.count = count;
		state.grain = grain;
		state.function = function;
		state.data = data;
		state.scopeScratch = scopeScratch;
		state.nextIndex.store( 0, std::memory_order_relaxed );

		const auto chunkWorker = []( const idFrameJobContext &ctx ) {
			ParallelForState *s = static_cast<ParallelForState *>( ctx.data );
			for ( ;; ) {
				const std::int64_t start = s->nextIndex.fetch_add( s->grain, std::memory_order_relaxed );
				if ( start >= s->count ) {
					break;
				}
				const int end = static_cast<int>( ( std::min )( start + s->grain, static_cast<std::int64_t>( s->count ) ) );
				idJobScratchMark scratchMark;
				if ( s->scopeScratch ) {
					scratchMark = s->owner->BeginScratchScope();
				}
				bool failed = false;
				try {
					idFrameJobContext itemCtx;
					itemCtx.data = s->data;
					itemCtx.rangeStart = static_cast<int>( start );
					itemCtx.rangeEnd = end;
					itemCtx.workerIndex = ctx.workerIndex;
					itemCtx.laneIndex = ctx.laneIndex;
					s->function( itemCtx );
				} catch ( ... ) {
					failed = true;
				}
				if ( s->scopeScratch ) {
					s->owner->EndScratchScope( scratchMark );
				}
				if ( failed ) {
					s->owner->frameJobsFailedMetric.fetch_add( 1, std::memory_order_relaxed );
				}
			}
		};

		const unsigned int targetWorkers = ( lane == idJobLane::FOREGROUND )
			? ( foregroundWorkers > 0 ? foregroundWorkers : workerSlotCount )
			: ( backgroundWorkers > 0 ? backgroundWorkers : workerSlotCount );
		const unsigned int dispatchCount = ( std::min )(
			( std::min )( targetWorkers, MAX_JOB_WORKERS ),
			static_cast<unsigned int>( totalChunks - 1 ) );

		std::array<idFrameJobDesc, MAX_JOB_WORKERS> descs;
		for ( unsigned int i = 0; i < dispatchCount; ++i ) {
			descs[ i ] = idFrameJobDesc( chunkWorker, &state, 0, count, debugName, resolvedCat );
		}

		const idJobCounter counter = SubmitFrameJobs( descs.data(), dispatchCount, lane );

		// Unconditionally drain all workers and release `counter` before stack-local
		// `state` leaves scope, eliminating stack-use-after-return on any unwind.
		struct CounterDrainGuard {
			idJobSystemImpl *owner;
			idJobCounter counter;
			~CounterDrainGuard() {
				owner->WaitForCounter( counter, true );
			}
		} drainGuard = { this, counter };

		// Caller immediately participates in chunk claiming alongside workers.
		const unsigned int callerWorkerIdx = GetCallingWorkerIndexFast();
		const bool traceOn = timelineEnabledAtomic.load( std::memory_order_relaxed );
		const std::uint64_t callerStartUs = traceOn ? JobClockMicroseconds() : 0u;
		idFrameJobContext callerCtx;
		callerCtx.data = &state;
		callerCtx.rangeStart = 0;
		callerCtx.rangeEnd = count;
		callerCtx.workerIndex = callerWorkerIdx;
		callerCtx.laneIndex = static_cast<unsigned int>( lane );
		chunkWorker( callerCtx );
		if ( traceOn ) {
			const std::uint64_t callerEndUs = JobClockMicroseconds();
			RecordTimelineSpan( ( debugName != nullptr && debugName[ 0 ] != '\0' ) ? debugName : "ParallelFor",
				resolvedCat, callerStartUs, callerEndUs, JOB_TRACE_FLAG_CALLER_HELP, lane );
		}
	}

	bool DependenciesReadyLocked( const idJobListState &list ) const {
		for ( const std::shared_ptr<idJobListState> &dependency : list.dependencies ) {
			if ( dependency == nullptr || dependency->status != idJobListStatus::COMPLETED ) {
				return false;
			}
		}
		return true;
	}

	bool DependencyFailedLocked( const idJobListState &list ) const {
		for ( const std::shared_ptr<idJobListState> &dependency : list.dependencies ) {
			if ( dependency == nullptr || JobStatusIsDependencyFailure( dependency->status ) ) {
				return true;
			}
		}
		return false;
	}

	void RemoveActiveLocked( const std::shared_ptr<idJobListState> &list ) {
		const auto found = std::find( activeLists.begin(), activeLists.end(), list );
		if ( found != activeLists.end() ) {
			activeLists.erase( found );
		}
		metrics.queuedLists = activeLists.size();
		activeListCountAtomic.store( activeLists.size(), std::memory_order_release );
		if ( activeLists.empty() && activeFrameJobs.load( std::memory_order_acquire ) == 0 ) {
			allDoneCondition.notify_all();
		}
	}

	void FinishLocked( const std::shared_ptr<idJobListState> &list, const idJobListStatus status ) {
		if ( list == nullptr || JobStatusIsTerminal( list->status ) ) {
			return;
		}
		list->status = status;
		list->finishTimeMicroseconds = JobClockMicroseconds();
		if ( status == idJobListStatus::COMPLETED ) {
			metrics.completedLists++;
		} else if ( status == idJobListStatus::CANCELLED ) {
			metrics.cancelledLists++;
		} else if ( status == idJobListStatus::FAILED ) {
			metrics.failedLists++;
		}
		RemoveActiveLocked( list );
		list->completionCondition.notify_all();
	}

	void RequestCancellationLocked( const std::shared_ptr<idJobListState> &list ) {
		if ( list == nullptr || JobStatusIsTerminal( list->status ) ) {
			return;
		}
		list->cancellationFlag->store( true, std::memory_order_release );
		if ( list->status == idJobListStatus::BUILDING ) {
			list->status = idJobListStatus::CANCELLED;
			list->finishTimeMicroseconds = JobClockMicroseconds();
			list->cancelledJobs = list->jobs.size();
			list->completionCondition.notify_all();
			return;
		}
		if ( list->nextJob < list->jobs.size() ) {
			const std::uint64_t cancelled = static_cast<std::uint64_t>( list->jobs.size() - list->nextJob );
			list->cancelledJobs += cancelled;
			metrics.cancelledJobs += cancelled;
			list->nextJob = list->jobs.size();
		}
		list->status = idJobListStatus::CANCELLING;
		if ( list->runningJobs == 0 ) {
			FinishLocked( list, idJobListStatus::CANCELLED );
		}
	}

	std::size_t RefreshWaitingListsLocked() {
		std::size_t promotedJobs = 0;
		std::size_t index = 0;
		while ( index < activeLists.size() ) {
			const std::shared_ptr<idJobListState> list = activeLists[ index ];
			if ( list == nullptr || list->status != idJobListStatus::WAITING ) {
				index++;
				continue;
			}
			if ( DependencyFailedLocked( *list ) ) {
				RequestCancellationLocked( list );
			} else if ( DependenciesReadyLocked( *list ) ) {
				list->status = idJobListStatus::READY;
				if ( list->jobs.empty() ) {
					FinishLocked( list, idJobListStatus::COMPLETED );
				} else {
					promotedJobs += list->jobs.size() - list->nextJob;
				}
			}
			// FinishLocked erases the current element.  In that case, inspect the
			// element shifted into this slot without allocating a snapshot vector.
			if ( index < activeLists.size() && activeLists[ index ] == list ) {
				index++;
			}
		}
		return promotedJobs;
	}

	bool HasRunnableWorkLocked() {
		RefreshWaitingListsLocked();
		for ( const std::shared_ptr<idJobListState> &list : activeLists ) {
			if ( list != nullptr &&
				( list->status == idJobListStatus::READY || list->status == idJobListStatus::RUNNING ) &&
				list->nextJob < list->jobs.size() ) {
				return true;
			}
		}
		return false;
	}

	bool AcquireWorkLocked( const unsigned int workerIndex, idJobWork &work ) {
		RefreshWaitingListsLocked();
		std::shared_ptr<idJobListState> selected;
		bool selectedIsStarved = false;
		for ( const std::shared_ptr<idJobListState> &candidate : activeLists ) {
			if ( candidate == nullptr ||
				( candidate->status != idJobListStatus::READY && candidate->status != idJobListStatus::RUNNING ) ||
				candidate->nextJob >= candidate->jobs.size() ) {
				continue;
			}
			// Once any runnable list reaches the starvation threshold, scheduling
			// switches to a primary oldest-waiter class.  Base priority is ignored
			// inside that class so a ring of earlier HIGH lists cannot permanently
			// pin a later LOW list at a tied, capped score.
			const bool candidateIsStarved = candidate->schedulingAge >= JOB_LIST_STARVATION_THRESHOLD;
			bool preferCandidate = selected == nullptr;
			if ( selected != nullptr ) {
				if ( candidateIsStarved != selectedIsStarved ) {
					preferCandidate = candidateIsStarved;
				} else if ( candidateIsStarved ) {
					preferCandidate = candidate->schedulingAge > selected->schedulingAge ||
						( candidate->schedulingAge == selected->schedulingAge &&
							candidate->submitSequence < selected->submitSequence );
				} else {
					const int candidatePriority = JobPriorityRank( candidate->priority );
					const int selectedPriority = JobPriorityRank( selected->priority );
					preferCandidate = candidatePriority > selectedPriority ||
						( candidatePriority == selectedPriority &&
							( candidate->schedulingAge > selected->schedulingAge ||
								( candidate->schedulingAge == selected->schedulingAge &&
									candidate->submitSequence < selected->submitSequence ) ) );
				}
			}
			if ( preferCandidate ) {
				selected = candidate;
				selectedIsStarved = candidateIsStarved;
			}
		}
		if ( selected == nullptr ) {
			return false;
		}
		for ( const std::shared_ptr<idJobListState> &candidate : activeLists ) {
			if ( candidate == nullptr || candidate == selected ||
				( candidate->status != idJobListStatus::READY && candidate->status != idJobListStatus::RUNNING ) ||
				candidate->nextJob >= candidate->jobs.size() ) {
				continue;
			}
			if ( candidate->schedulingAge != ( std::numeric_limits<std::uint64_t>::max )() ) {
				candidate->schedulingAge++;
			}
		}
		if ( selectedIsStarved ) {
			metrics.priorityPromotions++;
		}
		selected->schedulingAge = 0;

		work.list = selected;
		work.job = selected->jobs[ selected->nextJob++ ];
		work.workerIndex = workerIndex;
		selected->runningJobs++;
		metrics.runningJobs++;
		if ( selected->startTimeMicroseconds == 0 ) {
			selected->startTimeMicroseconds = JobClockMicroseconds();
		}
		selected->status = idJobListStatus::RUNNING;
		return true;
	}

	void CompleteWorkLocked( const idJobWork &work, const std::uint64_t elapsedMicroseconds, const bool failed ) {
		const std::shared_ptr<idJobListState> &list = work.list;
		if ( list == nullptr ) {
			return;
		}
		if ( list->runningJobs > 0 ) {
			list->runningJobs--;
		}
		if ( metrics.runningJobs > 0 ) {
			metrics.runningJobs--;
		}
		list->executionTimeMicroseconds += elapsedMicroseconds;
		metrics.totalExecutionMicroseconds += elapsedMicroseconds;
		list->executedJobs++;
		metrics.executedJobs++;
		if ( failed ) {
			list->failureObserved = true;
			list->failedJobs++;
			metrics.failedJobs++;
			list->cancellationFlag->store( true, std::memory_order_release );
			if ( list->nextJob < list->jobs.size() ) {
				const std::uint64_t cancelled = static_cast<std::uint64_t>( list->jobs.size() - list->nextJob );
				list->cancelledJobs += cancelled;
				metrics.cancelledJobs += cancelled;
				list->nextJob = list->jobs.size();
			}
			list->status = idJobListStatus::CANCELLING;
		}

		if ( list->runningJobs == 0 && list->nextJob >= list->jobs.size() ) {
			if ( list->failureObserved ) {
				FinishLocked( list, idJobListStatus::FAILED );
			} else if ( list->cancellationFlag->load( std::memory_order_acquire ) ) {
				FinishLocked( list, idJobListStatus::CANCELLED );
			} else {
				FinishLocked( list, idJobListStatus::COMPLETED );
			}
		}
		const std::size_t promotedJobs = RefreshWaitingListsLocked();
		if ( promotedJobs == 1 ) {
			workCondition.notify_one();
		} else if ( promotedJobs > 1 ) {
			workCondition.notify_all();
		}
	}

	void WorkerMain( const unsigned int workerIndex ) {
		const idJobLane lane = ( workerIndex < foregroundWorkers )
			? idJobLane::FOREGROUND : idJobLane::BACKGROUND;
		ConfigureWorkerThreadOs( lane, workerIndex, config.enableHybridQoS );

		tl_jobIdentity.ReleaseExternalSlot();
		tl_jobIdentity.instanceId = instanceId;
		tl_jobIdentity.initEpoch = activeEpoch.load( std::memory_order_acquire );
		tl_jobIdentity.workerIndex = workerIndex;
		tl_jobIdentity.laneIndex = static_cast<unsigned int>( lane );
		tl_jobIdentity.scratchSlot = workerIndex;
		tl_jobIdentity.externalBitIndex = 0;
		tl_jobIdentity.isWorker = true;
		tl_jobIdentity.hasSlot = true;
		tl_jobIdentity.ownsExternalBit = false;

		struct IdentityResetGuard {
			~IdentityResetGuard() {
				tl_jobIdentity.ReleaseExternalSlot();
			}
		} identityGuard;

		std::uint32_t &rngState = workerSlots[ workerIndex ].stealRng;
		std::atomic<std::uint32_t> &laneSleepers = ( lane == idJobLane::FOREGROUND )
			? sleepingFgWorkers : sleepingBgWorkers;
		const unsigned int spinBudgetUs = ( lane == idJobLane::FOREGROUND )
			? config.frameSpinMicroseconds : 0u;
		bool hadRecentFrameWork = false;

		for ( ;; ) {
			// 1. Lock-free fast path: work-stealing frame jobs.
			std::uint32_t frameSlot = INVALID_SLOT_INDEX;
			bool wasStolen = false;
			if ( TryAcquireFrameWork( workerIndex, lane, true, rngState, frameSlot, wasStolen ) ) {
				if ( wasStolen ) {
					frameJobsStolenMetric.fetch_add( 1, std::memory_order_relaxed );
				}
				ExecuteFrameJobSlot( frameSlot, workerIndex, false, wasStolen );
				hadRecentFrameWork = ( lane == idJobLane::FOREGROUND );
				continue;
			}

			// 2. Coarse idJobList work (only lock mutex when active lists exist).
			if ( activeListCountAtomic.load( std::memory_order_acquire ) > 0 ) {
				idJobWork work = {};
				bool gotListWork = false;
				{
					std::lock_guard<std::mutex> lock( mutex );
					gotListWork = AcquireWorkLocked( workerIndex, work );
				}
				if ( gotListWork ) {
					hadRecentFrameWork = false;
					const idJobScratchMark scratchMark = BeginScratchScope();
					const std::uint64_t start = JobClockMicroseconds();
					bool failed = false;
					try {
						idJobContext context = {};
						context.data = work.job.data;
						context.workerIndex = workerIndex;
						context.cancellation = idJobCancellationToken( work.list->cancellationFlag );
						work.job.function( context );
					} catch ( ... ) {
						failed = true;
					}
					const std::uint64_t end = JobClockMicroseconds();
					const std::uint64_t elapsed = end - start;
					if ( timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
						RecordTimelineSpan( work.list != nullptr ? work.list->name.c_str() : "JobList",
							JOB_TRACE_CAT_JOB_BG, start, end, JOB_TRACE_FLAG_NONE, lane );
					}
					EndScratchScope( scratchMark );

					std::lock_guard<std::mutex> lock( mutex );
					CompleteWorkLocked( work, elapsed, failed );
					continue;
				}
			}

			// 3. Adaptive bounded spin-pause for foreground workers right after frame bursts.
			if ( hadRecentFrameWork && spinBudgetUs > 0 ) {
				const std::uint64_t spinStart = JobClockMicroseconds();
				bool caughtFrameWork = false;
				for ( unsigned int spinIter = 0; ; ++spinIter ) {
					if ( stoppingAtomic.load( std::memory_order_acquire ) ||
						activeListCountAtomic.load( std::memory_order_acquire ) > 0 ) {
						break;
					}
					if ( pendingFrameJobsFg.load( std::memory_order_acquire ) > 0 ||
						pendingFrameJobsBg.load( std::memory_order_acquire ) > 0 ) {
						if ( TryAcquireFrameWork( workerIndex, lane, true, rngState, frameSlot, wasStolen ) ) {
							frameSpinHitsMetric.fetch_add( 1, std::memory_order_relaxed );
							if ( wasStolen ) {
								frameJobsStolenMetric.fetch_add( 1, std::memory_order_relaxed );
							}
							ExecuteFrameJobSlot( frameSlot, workerIndex, false, wasStolen );
							caughtFrameWork = true;
							break;
						}
					}
					for ( int p = 0; p < 16; ++p ) {
						JobCpuPause();
					}
					if ( ( spinIter & 3u ) == 3u && ( JobClockMicroseconds() - spinStart ) >= spinBudgetUs ) {
						break;
					}
				}
				if ( caughtFrameWork ) {
					continue;
				}
				hadRecentFrameWork = false;
			}

			// 4. Park cleanly on sleepable condition variable (0% idle CPU).
			idJobWork work = {};
			bool gotListWork = false;
			{
				std::unique_lock<std::mutex> lock( mutex );
				metrics.sleepingWorkers++;
				laneSleepers.fetch_add( 1, std::memory_order_seq_cst );
				workCondition.wait( lock, [this]() {
					return stopping ||
						pendingFrameJobsFg.load( std::memory_order_seq_cst ) > 0 ||
						pendingFrameJobsBg.load( std::memory_order_seq_cst ) > 0 ||
						HasRunnableWorkLocked();
				} );
				laneSleepers.fetch_sub( 1, std::memory_order_relaxed );
				metrics.sleepingWorkers--;
				metrics.workerWakeups++;
				if ( stopping &&
					pendingFrameJobsFg.load( std::memory_order_seq_cst ) == 0 &&
					pendingFrameJobsBg.load( std::memory_order_seq_cst ) == 0 &&
					activeFrameJobs.load( std::memory_order_seq_cst ) == 0 &&
					!HasRunnableWorkLocked() ) {
					return;
				}
				// Always give foreground/background frame work priority before taking coarse list work.
				if ( pendingFrameJobsFg.load( std::memory_order_acquire ) > 0 ||
					pendingFrameJobsBg.load( std::memory_order_acquire ) > 0 ) {
					continue;
				}
				gotListWork = AcquireWorkLocked( workerIndex, work );
			}

			if ( !gotListWork ) {
				continue;
			}

			const idJobScratchMark scratchMark = BeginScratchScope();
			const std::uint64_t start = JobClockMicroseconds();
			bool failed = false;
			try {
				idJobContext context = {};
				context.data = work.job.data;
				context.workerIndex = workerIndex;
				context.cancellation = idJobCancellationToken( work.list->cancellationFlag );
				work.job.function( context );
			} catch ( ... ) {
				failed = true;
			}
			const std::uint64_t end = JobClockMicroseconds();
			const std::uint64_t elapsed = end - start;
			if ( timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
				RecordTimelineSpan( work.list != nullptr ? work.list->name.c_str() : "JobList",
					JOB_TRACE_CAT_JOB_BG, start, end, JOB_TRACE_FLAG_NONE, lane );
			}
			EndScratchScope( scratchMark );

			std::lock_guard<std::mutex> lock( mutex );
			CompleteWorkLocked( work, elapsed, failed );
		}
	}

	idJobSubmitResult Submit( const std::shared_ptr<idJobListState> &list ) {
		std::unique_lock<std::mutex> lock( mutex );
		if ( config.synchronous ) {
			return SubmitSynchronousLocked( list, lock );
		}
		return SubmitThreadedLocked( list );
	}

	idJobSubmitResult SubmitSynchronousLocked( const std::shared_ptr<idJobListState> &list, std::unique_lock<std::mutex> &admissionLock ) {
		if ( !initialized || !accepting ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::SYSTEM_UNAVAILABLE;
		}
		if ( list == nullptr || list->status != idJobListStatus::BUILDING ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::INVALID_STATE;
		}
		for ( const std::shared_ptr<idJobListState> &dependency : list->dependencies ) {
			if ( dependency == nullptr || dependency->owner.lock().get() != this ||
				dependency->status == idJobListStatus::BUILDING ) {
				metrics.rejectedSubmissions++;
				return idJobSubmitResult::INVALID_DEPENDENCY;
			}
			if ( JobStatusIsDependencyFailure( dependency->status ) ) {
				metrics.rejectedSubmissions++;
				return idJobSubmitResult::DEPENDENCY_FAILED;
			}
		}
		if ( activeLists.size() >= config.maxQueuedLists ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::QUEUE_FULL;
		}

		list->submitSequence = nextSubmitSequence++;
		list->submitTimeMicroseconds = JobClockMicroseconds();
		list->status = idJobListStatus::WAITING;
		metrics.submittedLists++;
		metrics.submittedJobs += list->jobs.size();
		activeLists.push_back( list );
		metrics.queuedLists = activeLists.size();
		activeListCountAtomic.store( activeLists.size(), std::memory_order_release );
		metrics.queueHighWatermark = ( std::max )( metrics.queueHighWatermark, metrics.queuedLists );
		workCondition.notify_all();

		// Synchronous lists still participate in the global active/quiescence
		// contract.  Concurrent callers sleep until their deterministic submit
		// sequence reaches the front; shutdown and CancelAll can therefore observe,
		// cancel, and join every inline job just like worker-owned work.
		workCondition.wait( admissionLock, [this, &list]() {
			return JobStatusIsTerminal( list->status ) ||
				( !activeLists.empty() && activeLists.front() == list );
		} );
		if ( JobStatusIsTerminal( list->status ) ) {
			return idJobSubmitResult::EXECUTED_SYNCHRONOUSLY;
		}
		if ( DependencyFailedLocked( *list ) ) {
			RequestCancellationLocked( list );
			workCondition.notify_all();
			return idJobSubmitResult::DEPENDENCY_FAILED;
		}
		if ( !DependenciesReadyLocked( *list ) ) {
			// Dependencies are admitted before dependents.  Reaching the head while
			// one is still non-terminal would violate that ordering contract.
			list->failureObserved = true;
			FinishLocked( list, idJobListStatus::FAILED );
			workCondition.notify_all();
			return idJobSubmitResult::INVALID_DEPENDENCY;
		}
		list->status = idJobListStatus::RUNNING;
		list->startTimeMicroseconds = JobClockMicroseconds();
		list->runningJobs = 1;
		metrics.runningJobs++;
		admissionLock.unlock();

		for ( std::size_t jobIndex = 0; jobIndex < list->jobs.size(); ++jobIndex ) {
			const idJobRecord &job = list->jobs[ jobIndex ];
			{
				std::lock_guard<std::mutex> lock( mutex );
				if ( list->cancellationFlag->load( std::memory_order_acquire ) ||
					 list->nextJob >= list->jobs.size() ) {
					break;
				}
				// Mark the job acquired before invoking user work so a concurrent
				// cancellation accounts only jobs that have not started.
				list->nextJob = jobIndex + 1;
			}
			const idJobScratchMark scratchMark = BeginScratchScope();
			const std::uint64_t start = JobClockMicroseconds();
			bool failed = false;
			try {
				idJobContext context = {};
				context.data = job.data;
				context.workerIndex = 0;
				context.cancellation = idJobCancellationToken( list->cancellationFlag );
				job.function( context );
			} catch ( ... ) {
				failed = true;
			}
			const std::uint64_t end = JobClockMicroseconds();
			const std::uint64_t elapsed = end - start;
			if ( timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
				RecordTimelineSpan( list != nullptr ? list->name.c_str() : "JobList",
					JOB_TRACE_CAT_JOB_BG, start, end, JOB_TRACE_FLAG_INLINE, idJobLane::BACKGROUND );
			}
			EndScratchScope( scratchMark );
			std::lock_guard<std::mutex> lock( mutex );
			list->executionTimeMicroseconds += elapsed;
			metrics.totalExecutionMicroseconds += elapsed;
			list->executedJobs++;
			metrics.executedJobs++;
			if ( failed ) {
				list->failureObserved = true;
				list->cancellationFlag->store( true, std::memory_order_release );
				list->failedJobs++;
				metrics.failedJobs++;
				if ( list->nextJob < list->jobs.size() ) {
					const std::uint64_t cancelled = static_cast<std::uint64_t>( list->jobs.size() - list->nextJob );
					list->cancelledJobs += cancelled;
					metrics.cancelledJobs += cancelled;
					list->nextJob = list->jobs.size();
				}
				break;
			}
		}

		{
			std::lock_guard<std::mutex> lock( mutex );
			list->runningJobs = 0;
			if ( metrics.runningJobs > 0 ) {
				metrics.runningJobs--;
			}
			if ( list->failureObserved ) {
				FinishLocked( list, idJobListStatus::FAILED );
			} else if ( list->cancellationFlag->load( std::memory_order_acquire ) ) {
				FinishLocked( list, idJobListStatus::CANCELLED );
			} else {
				FinishLocked( list, idJobListStatus::COMPLETED );
			}
			RefreshWaitingListsLocked();
			workCondition.notify_all();
		}
		return idJobSubmitResult::EXECUTED_SYNCHRONOUSLY;
	}

	idJobSubmitResult SubmitThreadedLocked( const std::shared_ptr<idJobListState> &list ) {
		if ( !initialized || !accepting ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::SYSTEM_UNAVAILABLE;
		}
		if ( list == nullptr || list->status != idJobListStatus::BUILDING ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::INVALID_STATE;
		}
		for ( const std::shared_ptr<idJobListState> &dependency : list->dependencies ) {
			if ( dependency == nullptr || dependency->owner.lock().get() != this ||
				dependency->status == idJobListStatus::BUILDING ) {
				metrics.rejectedSubmissions++;
				return idJobSubmitResult::INVALID_DEPENDENCY;
			}
			if ( JobStatusIsDependencyFailure( dependency->status ) ) {
				metrics.rejectedSubmissions++;
				return idJobSubmitResult::DEPENDENCY_FAILED;
			}
		}
		if ( activeLists.size() >= config.maxQueuedLists ) {
			metrics.rejectedSubmissions++;
			return idJobSubmitResult::QUEUE_FULL;
		}

		list->submitSequence = nextSubmitSequence++;
		list->submitTimeMicroseconds = JobClockMicroseconds();
		list->status = DependenciesReadyLocked( *list ) ? idJobListStatus::READY : idJobListStatus::WAITING;
		metrics.submittedLists++;
		metrics.submittedJobs += list->jobs.size();
		activeLists.push_back( list );
		metrics.queuedLists = activeLists.size();
		activeListCountAtomic.store( activeLists.size(), std::memory_order_release );
		metrics.queueHighWatermark = ( std::max )( metrics.queueHighWatermark, metrics.queuedLists );

		if ( list->jobs.empty() && list->status == idJobListStatus::READY ) {
			FinishLocked( list, idJobListStatus::COMPLETED );
			const std::size_t promotedJobs = RefreshWaitingListsLocked();
			if ( promotedJobs == 1 ) {
				workCondition.notify_one();
			} else if ( promotedJobs > 1 ) {
				workCondition.notify_all();
			}
		} else if ( list->status == idJobListStatus::READY ) {
			if ( list->jobs.size() == 1 ) {
				workCondition.notify_one();
			} else {
				workCondition.notify_all();
			}
		}
		return idJobSubmitResult::ACCEPTED;
	}
};

#if defined( _MSC_VER )
#pragma warning( pop )
#endif

namespace {

void ReleaseExternalSlotForImpl( idJobSystemImpl *impl, const std::uint64_t boundEpoch, const unsigned int extIndex ) {
	if ( impl == nullptr || extIndex >= idJobSystem::MAX_EXTERNAL_WORKER_SLOTS ) {
		return;
	}
	std::lock_guard<std::mutex> extLock( impl->externalSlotMutex );
	if ( impl->activeEpoch.load( std::memory_order_acquire ) != boundEpoch ) {
		return;
	}
	const unsigned int slotIndex = impl->workerSlotCount + extIndex;
	if ( impl->scratchSlabs != nullptr && slotIndex < impl->totalScratchSlots ) {
		impl->scratchSlabs[ slotIndex ].offset = 0;
		impl->scratchSlabs[ slotIndex ].scopeDepth = 0;
	}
	impl->externalSlotMask &= ~( 1u << extIndex );
}

} // namespace

idJobCancellationToken::idJobCancellationToken() {
}

idJobCancellationToken::idJobCancellationToken( const std::shared_ptr<std::atomic<bool> > &flag_ )
	: flag( flag_ ) {
}

bool idJobCancellationToken::IsCancellationRequested() const {
	return flag != nullptr && flag->load( std::memory_order_acquire );
}

idJobCancellationToken::operator bool() const {
	return flag != nullptr;
}

idJobTimelineThreadInfo::idJobTimelineThreadInfo()
	: threadSlot( 0 )
	, lane( idJobLane::FOREGROUND )
	, isWorker( false ) {
	name[ 0 ] = '\0';
}

idJobTimelineSnapshot::idJobTimelineSnapshot()
	: captureClockUs( 0 )
	, minTimestampUs( 0 )
	, maxTimestampUs( 0 )
	, totalEventsRecorded( 0 )
	, foregroundWorkers( 0 )
	, backgroundWorkers( 0 )
	, eventCount( 0 ) {
}

idJobCpuTopology::idJobCpuTopology()
	: totalLogicalCores( 1 )
	, performanceCores( 1 )
	, efficiencyCores( 0 )
	, isHybrid( false ) {
}

idJobSystemConfig::idJobSystemConfig()
	: workerThreads( 0 )
	, maxQueuedLists( 64 )
	, synchronous( false )
	, foregroundWorkers( 0 )
	, backgroundWorkers( 0 )
	, frameSpinMicroseconds( DEFAULT_FRAME_SPIN_MICROSECONDS )
	, scratchBytesPerWorker( DEFAULT_SCRATCH_BYTES_PER_WORKER )
	, enableHybridQoS( true )
	, powerProfile( idJobPowerProfile::AUTO )
	, isHandheldHost( false )
	, isLowPowerHost( false ) {
}

idJobListMetrics::idJobListMetrics()
	: status( idJobListStatus::BUILDING )
	, jobCapacity( 0 )
	, dependencyCapacity( 0 )
	, submittedJobs( 0 )
	, executedJobs( 0 )
	, cancelledJobs( 0 )
	, failedJobs( 0 )
	, submitTimeMicroseconds( 0 )
	, startTimeMicroseconds( 0 )
	, finishTimeMicroseconds( 0 )
	, waitTimeMicroseconds( 0 )
	, executionTimeMicroseconds( 0 ) {
}

idJobSystemMetrics::idJobSystemMetrics()
	: submittedLists( 0 )
	, rejectedSubmissions( 0 )
	, completedLists( 0 )
	, cancelledLists( 0 )
	, failedLists( 0 )
	, submittedJobs( 0 )
	, executedJobs( 0 )
	, cancelledJobs( 0 )
	, failedJobs( 0 )
	, workerWakeups( 0 )
	, priorityPromotions( 0 )
	, totalExecutionMicroseconds( 0 )
	, totalWaitMicroseconds( 0 )
	, queuedLists( 0 )
	, queueHighWatermark( 0 )
	, runningJobs( 0 )
	, sleepingWorkers( 0 )
	, workerThreads( 0 )
	, synchronous( false )
	, accepting( false )
	, frameJobsSubmitted( 0 )
	, frameJobsExecuted( 0 )
	, frameJobsExecutedInline( 0 )
	, frameJobsFailed( 0 )
	, frameJobsStolen( 0 )
	, frameContinuationsTriggered( 0 )
	, frameInlineFallbacks( 0 )
	, frameSpinHits( 0 )
	, frameCallerHelpRuns( 0 )
	, activeFrameJobs( 0 )
	, scratchBytesPerWorker( 0 )
	, scratchPeakBytes( 0 )
	, foregroundWorkers( 0 )
	, backgroundWorkers( 0 )
	, topology()
	, requestedPowerProfile( idJobPowerProfile::AUTO )
	, resolvedPowerProfile( idJobPowerProfile::PERFORMANCE )
	, effectiveSpinMicroseconds( DEFAULT_FRAME_SPIN_MICROSECONDS )
	, timelineEnabled( false )
	, timelineEventsRecorded( 0 ) {
}

idJobSystem::idJobSystem()
	: impl( std::make_shared<idJobSystemImpl>() ) {
}

idJobSystem::~idJobSystem() {
	Shutdown( idJobShutdownMode::CANCEL_PENDING );
	impl.reset();
}

bool idJobSystem::Initialize( const idJobSystemConfig &requestedConfig ) {
	if ( impl == nullptr ) {
		impl = std::make_shared<idJobSystemImpl>();
	}
	if ( requestedConfig.maxQueuedLists == 0 || requestedConfig.maxQueuedLists > MAX_JOB_LIST_CAPACITY ||
		requestedConfig.workerThreads > MAX_JOB_WORKERS ||
		requestedConfig.foregroundWorkers > MAX_JOB_WORKERS ||
		requestedConfig.backgroundWorkers > MAX_JOB_WORKERS ||
		requestedConfig.frameSpinMicroseconds > MAX_FRAME_SPIN_MICROSECONDS ||
		requestedConfig.scratchBytesPerWorker > MAX_SCRATCH_BYTES_PER_WORKER ) {
		return false;
	}

	std::unique_lock<std::mutex> lock( impl->mutex );
	if ( impl->initialized ) {
		return false;
	}
	if ( !impl->activeLists.empty() || !impl->workers.empty() ) {
		return false;
	}

	idJobSystemConfig resolved = requestedConfig;
	const idJobCpuTopology topo = DetectCpuTopologyInternal();
	const idJobPowerProfile requestedProfile = resolved.powerProfile;
	const idJobPowerProfile resolvedProfile = ResolvePowerProfileConfig(
		resolved,
		topo,
		static_cast<int>( requestedConfig.workerThreads ),
		static_cast<int>( requestedConfig.frameSpinMicroseconds ) );
	if ( !resolved.synchronous ) {
		if ( resolved.workerThreads == 0 ) {
			if ( resolved.foregroundWorkers > 0 || resolved.backgroundWorkers > 0 ) {
				const unsigned int sum = resolved.foregroundWorkers + resolved.backgroundWorkers;
				if ( sum == 0 || sum > MAX_JOB_WORKERS ) {
					return false;
				}
				resolved.workerThreads = sum;
			} else {
				resolved.workerThreads = ResolveWorkerThreadCount( 0 );
			}
		} else {
			if ( resolved.foregroundWorkers + resolved.backgroundWorkers > resolved.workerThreads ) {
				return false;
			}
		}
	} else {
		if ( resolved.workerThreads == 0 ) {
			resolved.workerThreads = ResolveWorkerThreadCount( 0 );
		}
	}

	unsigned int fgWorkers = 0;
	unsigned int bgWorkers = 0;
	if ( !resolved.synchronous ) {
		ResolveWorkerLaneSplit( resolved.workerThreads, topo,
			resolved.foregroundWorkers, resolved.backgroundWorkers, fgWorkers, bgWorkers );
		if ( fgWorkers + bgWorkers != resolved.workerThreads ) {
			return false;
		}
	}

	impl->config = resolved;
	impl->topology = topo;
	impl->requestedPowerProfile = requestedProfile;
	impl->resolvedPowerProfile = resolvedProfile;
	impl->foregroundWorkers = fgWorkers;
	impl->backgroundWorkers = bgWorkers;

	try {
		// All scheduler-owned vectors and lock-free pools are preallocated before
		// admission or worker creation begins.  Accepted submissions and teardown
		// therefore require no container growth and allocation failure remains an
		// Initialize error.
		impl->activeLists.reserve( impl->config.maxQueuedLists );
		if ( !impl->config.synchronous ) {
			impl->workers.reserve( impl->config.workerThreads );
		}
		impl->ResetFrameSchedulerLocked();
	} catch ( ... ) {
		return false;
	}

	impl->metrics = idJobSystemMetrics();
	impl->metrics.synchronous = impl->config.synchronous;
	impl->metrics.workerThreads = impl->config.synchronous ? 0 : impl->config.workerThreads;
	impl->metrics.foregroundWorkers = impl->foregroundWorkers;
	impl->metrics.backgroundWorkers = impl->backgroundWorkers;
	impl->metrics.scratchBytesPerWorker = impl->scratchBytesPerSlot;
	impl->metrics.topology = impl->topology;
	impl->metrics.requestedPowerProfile = impl->requestedPowerProfile;
	impl->metrics.resolvedPowerProfile = impl->resolvedPowerProfile;
	impl->metrics.effectiveSpinMicroseconds = impl->config.frameSpinMicroseconds;
	impl->metrics.accepting = true;
	impl->accepting = true;
	impl->stopping = false;
	impl->initialized = true;
	impl->nextSubmitSequence = 1;
	impl->activeListCountAtomic.store( 0, std::memory_order_relaxed );
	impl->synchronousAtomic.store( impl->config.synchronous, std::memory_order_release );
	impl->stoppingAtomic.store( false, std::memory_order_release );
	impl->acceptingAtomic.store( true, std::memory_order_release );
	{
		std::lock_guard<std::mutex> extLock( impl->externalSlotMutex );
		const std::uint64_t newEpoch = ++impl->nextEpoch;
		impl->externalSlotMask = 0;
		impl->activeEpoch.store( newEpoch, std::memory_order_release );
	}
	impl->initializedAtomic.store( true, std::memory_order_release );

	if ( !impl->config.synchronous ) {
		try {
			for ( unsigned int workerIndex = 0; workerIndex < impl->config.workerThreads; ++workerIndex ) {
				const std::shared_ptr<idJobSystemImpl> workerImpl = impl;
				impl->workers.emplace_back( [workerImpl, workerIndex]() {
					workerImpl->WorkerMain( workerIndex );
				} );
			}
		} catch ( ... ) {
			impl->accepting = false;
			impl->acceptingAtomic.store( false, std::memory_order_seq_cst );
			impl->metrics.accepting = false;
			impl->stopping = true;
			impl->stoppingAtomic.store( true, std::memory_order_seq_cst );
			impl->workCondition.notify_all();
			std::vector<std::thread> startedWorkers = std::move( impl->workers );
			{
				std::lock_guard<std::mutex> extLock( impl->externalSlotMutex );
				impl->activeEpoch.store( 0, std::memory_order_seq_cst );
				impl->externalSlotMask = 0;
			}
			impl->initialized = false;
			impl->initializedAtomic.store( false, std::memory_order_seq_cst );
			lock.unlock();
			for ( std::thread &worker : startedWorkers ) {
				if ( worker.joinable() ) {
					worker.join();
				}
			}
			return false;
		}
	}
	return true;
}

void idJobSystem::Shutdown( const idJobShutdownMode mode ) {
	if ( impl == nullptr ) {
		return;
	}
	std::vector<std::thread> workers;
	{
		std::unique_lock<std::mutex> lock( impl->mutex );
		if ( !impl->initialized ) {
			return;
		}
		impl->accepting = false;
		impl->acceptingAtomic.store( false, std::memory_order_seq_cst );
		impl->metrics.accepting = false;
		if ( mode == idJobShutdownMode::CANCEL_PENDING ) {
			std::size_t index = 0;
			while ( index < impl->activeLists.size() ) {
				const std::shared_ptr<idJobListState> list = impl->activeLists[ index ];
				impl->RequestCancellationLocked( list );
				if ( index < impl->activeLists.size() && impl->activeLists[ index ] == list ) {
					index++;
				}
			}
		}
		impl->waitingAllCount.fetch_add( 1, std::memory_order_seq_cst );
		impl->workCondition.notify_all();
		impl->allDoneCondition.wait( lock, [this]() {
			return impl->activeLists.empty() &&
				impl->activeFrameJobs.load( std::memory_order_seq_cst ) == 0;
		} );
		impl->waitingAllCount.fetch_sub( 1, std::memory_order_relaxed );
		impl->stopping = true;
		impl->stoppingAtomic.store( true, std::memory_order_seq_cst );
		impl->workCondition.notify_all();
		{
			std::lock_guard<std::mutex> waitLock( impl->frameWaitMutex );
			impl->frameWaitCondition.notify_all();
		}
		workers = std::move( impl->workers );
		{
			std::lock_guard<std::mutex> extLock( impl->externalSlotMutex );
			impl->activeEpoch.store( 0, std::memory_order_seq_cst );
			impl->externalSlotMask = 0;
		}
		impl->initialized = false;
		impl->initializedAtomic.store( false, std::memory_order_seq_cst );
	}
	for ( std::thread &worker : workers ) {
		if ( worker.joinable() ) {
			worker.join();
		}
	}
}

void idJobSystem::CancelAll() {
	if ( impl == nullptr ) {
		return;
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	std::size_t index = 0;
	while ( index < impl->activeLists.size() ) {
		const std::shared_ptr<idJobListState> list = impl->activeLists[ index ];
		impl->RequestCancellationLocked( list );
		if ( index < impl->activeLists.size() && impl->activeLists[ index ] == list ) {
			index++;
		}
	}
	impl->RefreshWaitingListsLocked();
	impl->workCondition.notify_all();
}

void idJobSystem::WaitAll() {
	if ( impl == nullptr ) {
		return;
	}
	const std::uint64_t start = JobClockMicroseconds();
	std::unique_lock<std::mutex> lock( impl->mutex );
	impl->waitingAllCount.fetch_add( 1, std::memory_order_seq_cst );
	impl->allDoneCondition.wait( lock, [this]() {
		return impl->activeLists.empty() &&
			impl->activeFrameJobs.load( std::memory_order_seq_cst ) == 0;
	} );
	impl->waitingAllCount.fetch_sub( 1, std::memory_order_relaxed );
	impl->metrics.totalWaitMicroseconds += JobClockMicroseconds() - start;
}

bool idJobSystem::IsInitialized() const {
	return impl != nullptr && impl->initializedAtomic.load( std::memory_order_acquire );
}

bool idJobSystem::IsSynchronous() const {
	if ( impl == nullptr ) {
		return true;
	}
	return !impl->initializedAtomic.load( std::memory_order_acquire ) ||
		impl->synchronousAtomic.load( std::memory_order_acquire );
}

unsigned int idJobSystem::GetWorkerThreadCount() const {
	if ( impl == nullptr ) {
		return 0;
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	return impl->initialized && !impl->config.synchronous ? impl->config.workerThreads : 0;
}

unsigned int idJobSystem::GetWorkerThreadCountForLane( const idJobLane lane ) const {
	if ( impl == nullptr ) {
		return 0;
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	if ( !impl->initialized || impl->config.synchronous ) {
		return 0;
	}
	return lane == idJobLane::FOREGROUND ? impl->foregroundWorkers : impl->backgroundWorkers;
}

unsigned int idJobSystem::GetMaxWorkerSlotCount() const {
	if ( impl == nullptr ) {
		return 1;
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	if ( !impl->initialized || impl->config.synchronous ) {
		return 1;
	}
	return impl->workerSlotCount + MAX_EXTERNAL_WORKER_SLOTS;
}

unsigned int idJobSystem::GetCurrentWorkerIndex() const {
	if ( impl == nullptr ) {
		return 0;
	}
	return impl->GetCallingWorkerIndexFast();
}

idJobCpuTopology idJobSystem::GetCpuTopology() const {
	if ( impl == nullptr ) {
		return DetectCpuTopologyInternal();
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	return impl->initialized ? impl->topology : DetectCpuTopologyInternal();
}

idJobSystemMetrics idJobSystem::GetMetrics() const {
	if ( impl == nullptr ) {
		return idJobSystemMetrics();
	}
	std::lock_guard<std::mutex> lock( impl->mutex );
	idJobSystemMetrics snapshot = impl->metrics;
	snapshot.queuedLists = impl->activeLists.size();
	snapshot.workerThreads = impl->initialized && !impl->config.synchronous ? impl->config.workerThreads : 0;
	snapshot.foregroundWorkers = impl->initialized && !impl->config.synchronous ? impl->foregroundWorkers : 0;
	snapshot.backgroundWorkers = impl->initialized && !impl->config.synchronous ? impl->backgroundWorkers : 0;
	snapshot.synchronous = impl->config.synchronous;
	snapshot.accepting = impl->accepting;
	snapshot.topology = impl->topology;
	snapshot.requestedPowerProfile = impl->requestedPowerProfile;
	snapshot.resolvedPowerProfile = impl->resolvedPowerProfile;
	snapshot.effectiveSpinMicroseconds = impl->config.frameSpinMicroseconds;
	snapshot.timelineEnabled = impl->timelineEnabledAtomic.load( std::memory_order_acquire );
	snapshot.timelineEventsRecorded = impl->timelineEventsRecordedMetric.load( std::memory_order_relaxed );

	snapshot.frameJobsSubmitted = impl->frameJobsSubmittedMetric.load( std::memory_order_relaxed );
	snapshot.frameJobsExecuted = impl->frameJobsExecutedMetric.load( std::memory_order_relaxed );
	snapshot.frameJobsExecutedInline = impl->frameJobsExecutedInlineMetric.load( std::memory_order_relaxed );
	snapshot.frameJobsFailed = impl->frameJobsFailedMetric.load( std::memory_order_relaxed );
	snapshot.frameJobsStolen = impl->frameJobsStolenMetric.load( std::memory_order_relaxed );
	snapshot.frameContinuationsTriggered = impl->frameContinuationsTriggeredMetric.load( std::memory_order_relaxed );
	snapshot.frameInlineFallbacks = impl->frameInlineFallbacksMetric.load( std::memory_order_relaxed );
	snapshot.frameSpinHits = impl->frameSpinHitsMetric.load( std::memory_order_relaxed );
	snapshot.frameCallerHelpRuns = impl->frameCallerHelpRunsMetric.load( std::memory_order_relaxed );
	const std::int64_t activeFrames = impl->activeFrameJobs.load( std::memory_order_acquire );
	snapshot.activeFrameJobs = activeFrames > 0 ? static_cast<std::uint64_t>( activeFrames ) : 0;
	snapshot.scratchBytesPerWorker = impl->scratchBytesPerSlot;
	std::size_t peak = 0;
	if ( impl->scratchSlabs != nullptr ) {
		for ( unsigned int i = 0; i < impl->totalScratchSlots; ++i ) {
			peak = ( std::max )( peak, impl->scratchSlabs[ i ].peakBytes.load( std::memory_order_relaxed ) );
		}
	}
	snapshot.scratchPeakBytes = peak;
	return snapshot;
}

std::unique_ptr<idJobList> idJobSystem::CreateJobList( const char *name,
		const std::size_t maxJobs, const std::size_t maxDependencies,
		const idJobPriority priority ) {
	if ( impl == nullptr || maxJobs == 0 || maxJobs > MAX_JOBS_PER_LIST ||
		maxDependencies > MAX_DEPENDENCIES_PER_LIST ) {
		return std::unique_ptr<idJobList>();
	}
	{
		std::lock_guard<std::mutex> lock( impl->mutex );
		if ( !impl->initialized || !impl->accepting ) {
			return std::unique_ptr<idJobList>();
		}
	}
	try {
		return std::unique_ptr<idJobList>( new idJobList( std::make_shared<idJobListState>(
			impl, name, maxJobs, maxDependencies, priority ) ) );
	} catch ( ... ) {
		return std::unique_ptr<idJobList>();
	}
}

idJobCounter idJobSystem::SubmitFrameJobs( const idFrameJobDesc *jobs, const std::size_t count, const idJobLane lane ) {
	if ( impl == nullptr ) {
		return idJobCounter();
	}
	return impl->SubmitFrameJobs( jobs, count, lane );
}

idJobCounter idJobSystem::SubmitFrameJobsAfter( const idJobCounter prerequisite,
		const idFrameJobDesc *jobs, const std::size_t count, const idJobLane lane ) {
	if ( impl == nullptr ) {
		return idJobCounter();
	}
	return impl->SubmitFrameJobsAfter( prerequisite, jobs, count, lane );
}

void idJobSystem::WaitForCounter( const idJobCounter counter, const bool releaseAfterWait ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->WaitForCounter( counter, releaseAfterWait );
}

bool idJobSystem::IsCounterComplete( const idJobCounter counter ) const {
	if ( impl == nullptr ) {
		return true;
	}
	return impl->IsCounterComplete( counter );
}

void idJobSystem::ReleaseCounter( const idJobCounter counter ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->ReleaseCounter( counter );
}

void idJobSystem::ParallelForFrame( const int count, const idFrameJobFunction function, void *data,
		const int minGrain, const idJobLane lane, const char *debugName, const std::uint8_t traceCategory ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->ParallelForFrame( count, function, data, minGrain, lane, debugName, traceCategory );
}

void *idJobSystem::AllocFrameScratch( const std::size_t bytes, const std::size_t alignment ) {
	if ( impl == nullptr ) {
		return nullptr;
	}
	return impl->AllocScratch( bytes, alignment );
}

idJobScratchMark idJobSystem::BeginScratchScope() {
	if ( impl == nullptr ) {
		return idJobScratchMark();
	}
	return impl->BeginScratchScope();
}

void idJobSystem::EndScratchScope( const idJobScratchMark &mark ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->EndScratchScope( mark );
}

void idJobSystem::ResetFrameScratch() {
	if ( impl == nullptr ) {
		return;
	}
	impl->scratchGeneration.fetch_add( 1, std::memory_order_release );
}

void idJobSystem::SetTimelineEnabled( const bool enabled ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->SetTimelineEnabled( enabled );
}

bool idJobSystem::IsTimelineEnabled() const {
	return impl != nullptr && impl->timelineEnabledAtomic.load( std::memory_order_relaxed );
}

void idJobSystem::ClearTimeline() {
	if ( impl == nullptr ) {
		return;
	}
	impl->ClearTimeline();
}

std::uint64_t idJobSystem::GetTimelineClockMicroseconds() const {
	return JobClockMicroseconds();
}

void idJobSystem::SetCurrentThreadTimelineName( const char *name ) {
	if ( impl == nullptr ) {
		return;
	}
	impl->SetCurrentThreadTimelineName( name );
}

void idJobSystem::RecordTimelineSpan( const char *name, const std::uint8_t category,
		const std::uint64_t startUs, const std::uint64_t endUs, const std::uint8_t flags ) {
	if ( impl == nullptr || !impl->timelineEnabledAtomic.load( std::memory_order_relaxed ) ) {
		return;
	}
	const idJobLane laneHint = ( tl_jobIdentity.laneIndex == static_cast<unsigned int>( idJobLane::BACKGROUND ) )
		? idJobLane::BACKGROUND : idJobLane::FOREGROUND;
	impl->RecordTimelineSpan( name, category, startUs, endUs, flags, laneHint );
}

idJobTimelineSnapshot idJobSystem::SnapshotTimelineEvents( jobTimelineEvent_t *outEvents, const std::size_t maxEvents,
		idJobTimelineThreadInfo *outThreads, const std::size_t maxThreads,
		std::size_t *outThreadCount, const std::uint64_t windowMicroseconds ) const {
	if ( impl == nullptr ) {
		if ( outThreadCount != nullptr ) {
			*outThreadCount = 0;
		}
		return idJobTimelineSnapshot();
	}
	return impl->SnapshotTimelineEvents( outEvents, maxEvents, outThreads, maxThreads, outThreadCount, windowMicroseconds );
}

std::string idJobSystem::FormatTimelineChromeTraceJson( std::size_t *outEventCount,
		std::size_t *outThreadCount, std::uint64_t *outSpanMicroseconds ) const {
	if ( impl == nullptr ) {
		if ( outEventCount != nullptr ) {
			*outEventCount = 0;
		}
		if ( outThreadCount != nullptr ) {
			*outThreadCount = 0;
		}
		if ( outSpanMicroseconds != nullptr ) {
			*outSpanMicroseconds = 0;
		}
		return "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[]}\n";
	}
	return impl->FormatTimelineChromeTraceJson( outEventCount, outThreadCount, outSpanMicroseconds );
}

unsigned int idJobSystem::ResolveWorkerThreadCount( const int requestedThreads ) {
	if ( requestedThreads > 0 ) {
		return ( std::min )( static_cast<unsigned int>( requestedThreads ), MAX_JOB_WORKERS );
	}
	const unsigned int hardwareThreads = std::thread::hardware_concurrency();
	if ( hardwareThreads <= 1 ) {
		return 1;
	}
	return ( std::min )( hardwareThreads - 1, MAX_JOB_WORKERS );
}

idJobCpuTopology idJobSystem::DetectCpuTopology() {
	return DetectCpuTopologyInternal();
}

idJobPowerProfile idJobSystem::ResolvePowerProfileConfig( idJobSystemConfig &config,
		const idJobCpuTopology &topology, const int requestedThreads, const int requestedSpinUs ) {
	idJobPowerProfile effective = config.powerProfile;
	if ( effective == idJobPowerProfile::AUTO ) {
		effective = ( config.isHandheldHost || config.isLowPowerHost )
			? idJobPowerProfile::POWERSAVE
			: idJobPowerProfile::PERFORMANCE;
	}

	const unsigned int clampedSpin = requestedSpinUs <= 0
		? 0u
		: ( std::min )( static_cast<unsigned int>( requestedSpinUs ), MAX_FRAME_SPIN_MICROSECONDS );
	const unsigned int totalCores = topology.totalLogicalCores > 0 ? topology.totalLogicalCores : 1u;
	const bool hasExplicitSplit = ( config.foregroundWorkers > 0 || config.backgroundWorkers > 0 );

	if ( effective == idJobPowerProfile::POWERSAVE ) {
		// Handheld / battery / Steam Deck budget: zero busy-spin burn (immediate CV park),
		// EcoQoS enabled, and capped automatic worker count unless user explicitly requested threads.
		config.frameSpinMicroseconds = 0u;
		config.enableHybridQoS = true;
		if ( !config.synchronous && requestedThreads <= 0 && !hasExplicitSplit ) {
			unsigned int capped = ( totalCores <= 2u ) ? 1u : ( std::max )( 2u, totalCores / 2u );
			if ( capped > 4u ) {
				capped = 4u;
			}
			if ( capped >= totalCores && totalCores > 1u ) {
				capped = totalCores - 1u;
			}
			config.workerThreads = ( std::min )( capped, MAX_JOB_WORKERS );
		}
	} else if ( effective == idJobPowerProfile::BALANCED ) {
		config.frameSpinMicroseconds = ( std::min )( clampedSpin, 15u );
		config.enableHybridQoS = true;
		if ( !config.synchronous && requestedThreads <= 0 && !hasExplicitSplit ) {
			unsigned int balanced = ( totalCores <= 2u ) ? 1u
				: ( totalCores >= 8u ? ( totalCores - 2u ) : ( totalCores - 1u ) );
			if ( balanced > MAX_JOB_WORKERS ) {
				balanced = MAX_JOB_WORKERS;
			}
			config.workerThreads = balanced;
		}
	} else {
		config.frameSpinMicroseconds = clampedSpin;
		if ( !config.synchronous && requestedThreads <= 0 && !hasExplicitSplit && config.workerThreads == 0 ) {
			const unsigned int autoWorkers = ( totalCores <= 1u ) ? 1u : ( totalCores - 1u );
			config.workerThreads = ( std::min )( autoWorkers, MAX_JOB_WORKERS );
		}
	}

	return effective;
}

bool idJobSystem::ParsePowerProfileName( const char *name, idJobPowerProfile &outProfile ) {
	if ( name == nullptr || name[ 0 ] == '\0' ) {
		outProfile = idJobPowerProfile::AUTO;
		return false;
	}
	std::string lower;
	for ( const unsigned char *p = reinterpret_cast<const unsigned char *>( name ); *p != '\0'; ++p ) {
		lower.push_back( static_cast<char>( std::tolower( *p ) ) );
	}
	if ( lower == "auto" || lower == "default" || lower == "0" ) {
		outProfile = idJobPowerProfile::AUTO;
		return true;
	}
	if ( lower == "performance" || lower == "perf" || lower == "desktop" || lower == "1" ) {
		outProfile = idJobPowerProfile::PERFORMANCE;
		return true;
	}
	if ( lower == "balanced" || lower == "2" ) {
		outProfile = idJobPowerProfile::BALANCED;
		return true;
	}
	if ( lower == "powersave" || lower == "power" || lower == "handheld" || lower == "battery" || lower == "lowpower" || lower == "3" ) {
		outProfile = idJobPowerProfile::POWERSAVE;
		return true;
	}
	outProfile = idJobPowerProfile::AUTO;
	return false;
}

idJobList::idJobList( const std::shared_ptr<idJobListState> &state_ )
	: state( state_ ) {
}

idJobList::~idJobList() {
	if ( state != nullptr ) {
		Cancel();
		Wait();
	}
}

idJobList::idJobList( idJobList &&other ) noexcept
	: state( std::move( other.state ) ) {
}

idJobList &idJobList::operator=( idJobList &&other ) noexcept {
	if ( this != &other ) {
		if ( state != nullptr ) {
			Cancel();
			Wait();
		}
		state = std::move( other.state );
	}
	return *this;
}

bool idJobList::AddJob( const idJobFunction function, void *data ) {
	if ( state == nullptr || function == nullptr ) {
		return false;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	if ( owner == nullptr ) {
		return false;
	}
	std::lock_guard<std::mutex> lock( owner->mutex );
	if ( state->status != idJobListStatus::BUILDING || state->jobs.size() >= state->maxJobs ) {
		return false;
	}
	state->jobs.push_back( { function, data } );
	return true;
}

bool idJobList::AddDependency( const idJobList &dependency ) {
	if ( state == nullptr || dependency.state == nullptr || state == dependency.state ) {
		return false;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	const std::shared_ptr<idJobSystemImpl> dependencyOwner = dependency.state->owner.lock();
	if ( owner == nullptr || owner != dependencyOwner ) {
		return false;
	}
	std::lock_guard<std::mutex> lock( owner->mutex );
	if ( state->status != idJobListStatus::BUILDING ||
		state->dependencies.size() >= state->maxDependencies ||
		dependency.state->status == idJobListStatus::BUILDING ) {
		return false;
	}
	if ( std::find( state->dependencies.begin(), state->dependencies.end(), dependency.state ) != state->dependencies.end() ) {
		return false;
	}
	state->dependencies.push_back( dependency.state );
	return true;
}

idJobSubmitResult idJobList::Submit() {
	if ( state == nullptr ) {
		return idJobSubmitResult::INVALID_STATE;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	if ( owner == nullptr ) {
		return idJobSubmitResult::SYSTEM_UNAVAILABLE;
	}
	return owner->Submit( state );
}

bool idJobList::Cancel() {
	if ( state == nullptr ) {
		return false;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	if ( owner == nullptr ) {
		state->cancellationFlag->store( true, std::memory_order_release );
		return false;
	}
	std::lock_guard<std::mutex> lock( owner->mutex );
	if ( JobStatusIsTerminal( state->status ) ) {
		return false;
	}
	owner->RequestCancellationLocked( state );
	owner->RefreshWaitingListsLocked();
	owner->workCondition.notify_all();
	return true;
}

bool idJobList::Wait() {
	if ( state == nullptr ) {
		return false;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	if ( owner == nullptr ) {
		return state->status == idJobListStatus::COMPLETED;
	}
	const std::uint64_t start = JobClockMicroseconds();
	std::unique_lock<std::mutex> lock( owner->mutex );
	if ( state->status == idJobListStatus::BUILDING ) {
		return false;
	}
	state->completionCondition.wait( lock, [this]() {
		return JobStatusIsTerminal( state->status );
	} );
	const std::uint64_t waited = JobClockMicroseconds() - start;
	state->waitTimeMicroseconds += waited;
	owner->metrics.totalWaitMicroseconds += waited;
	return state->status == idJobListStatus::COMPLETED;
}

bool idJobList::TryWait() const {
	return state != nullptr && JobStatusIsTerminal( GetStatus() );
}

idJobListStatus idJobList::GetStatus() const {
	if ( state == nullptr ) {
		return idJobListStatus::FAILED;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	if ( owner == nullptr ) {
		return state->status;
	}
	std::lock_guard<std::mutex> lock( owner->mutex );
	return state->status;
}

idJobListMetrics idJobList::GetMetrics() const {
	idJobListMetrics snapshot;
	if ( state == nullptr ) {
		snapshot.status = idJobListStatus::FAILED;
		return snapshot;
	}
	const std::shared_ptr<idJobSystemImpl> owner = state->owner.lock();
	std::unique_lock<std::mutex> lock;
	if ( owner != nullptr ) {
		lock = std::unique_lock<std::mutex>( owner->mutex );
	}
	snapshot.status = state->status;
	snapshot.jobCapacity = state->maxJobs;
	snapshot.dependencyCapacity = state->maxDependencies;
	snapshot.submittedJobs = state->submitTimeMicroseconds != 0 ? state->jobs.size() : 0;
	snapshot.executedJobs = state->executedJobs;
	snapshot.cancelledJobs = state->cancelledJobs;
	snapshot.failedJobs = state->failedJobs;
	snapshot.submitTimeMicroseconds = state->submitTimeMicroseconds;
	snapshot.startTimeMicroseconds = state->startTimeMicroseconds;
	snapshot.finishTimeMicroseconds = state->finishTimeMicroseconds;
	snapshot.waitTimeMicroseconds = state->waitTimeMicroseconds;
	snapshot.executionTimeMicroseconds = state->executionTimeMicroseconds;
	return snapshot;
}

idJobCancellationToken idJobList::GetCancellationToken() const {
	return state != nullptr ? idJobCancellationToken( state->cancellationFlag ) : idJobCancellationToken();
}

const char *idJobList::GetName() const {
	return state != nullptr ? state->name.c_str() : "<invalid>";
}

const char *idJobListStatusName( const idJobListStatus status ) {
	switch ( status ) {
		case idJobListStatus::BUILDING: return "building";
		case idJobListStatus::WAITING: return "waiting";
		case idJobListStatus::READY: return "ready";
		case idJobListStatus::RUNNING: return "running";
		case idJobListStatus::COMPLETED: return "completed";
		case idJobListStatus::CANCELLING: return "cancelling";
		case idJobListStatus::CANCELLED: return "cancelled";
		case idJobListStatus::FAILED: return "failed";
	}
	return "unknown";
}

const char *idJobSubmitResultName( const idJobSubmitResult result ) {
	switch ( result ) {
		case idJobSubmitResult::ACCEPTED: return "accepted";
		case idJobSubmitResult::EXECUTED_SYNCHRONOUSLY: return "executed-synchronously";
		case idJobSubmitResult::QUEUE_FULL: return "queue-full";
		case idJobSubmitResult::INVALID_STATE: return "invalid-state";
		case idJobSubmitResult::INVALID_DEPENDENCY: return "invalid-dependency";
		case idJobSubmitResult::DEPENDENCY_FAILED: return "dependency-failed";
		case idJobSubmitResult::SYSTEM_UNAVAILABLE: return "system-unavailable";
	}
	return "unknown";
}

const char *idJobPowerProfileName( const idJobPowerProfile profile ) {
	switch ( profile ) {
		case idJobPowerProfile::AUTO: return "auto";
		case idJobPowerProfile::PERFORMANCE: return "performance";
		case idJobPowerProfile::BALANCED: return "balanced";
		case idJobPowerProfile::POWERSAVE: return "powersave";
	}
	return "unknown";
}

const char *idJobTraceCategoryName( const std::uint8_t category ) {
	switch ( category ) {
		case JOB_TRACE_CAT_JOB_FG: return "job.fg";
		case JOB_TRACE_CAT_JOB_BG: return "job.bg";
		case JOB_TRACE_CAT_WAIT: return "job.wait";
		case JOB_TRACE_CAT_FRAME: return "engine.frame";
		case JOB_TRACE_CAT_RENDER: return "render";
		case JOB_TRACE_CAT_VULKAN: return "vulkan";
		case JOB_TRACE_CAT_SIM: return "sim";
		case JOB_TRACE_CAT_BSE: return "bse";
		default: return "other";
	}
}

idJobSystem jobSystem;
