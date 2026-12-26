// Standalone native stress & invariant test for FrameMemoryArenaPool (REN-31).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "src/renderer/FrameMemoryArena.h"

namespace {

void Check( bool cond, const char *msg ) {
	if ( !cond ) {
		std::fprintf( stderr, "FrameMemoryArenaTest FAILED: %s\n", msg );
		std::exit( 1 );
	}
}

void TestSingleThreadInvariants() {
	openq4::FrameMemoryArenaPool pool( 8192 );
	Check( pool.TotalUsed() == 0, "fresh pool must report 0 used" );
	int stackSentinel = 123;
	Check( !pool.Contains( &stackSentinel ), "stack pointer must not be contained" );
	Check( !pool.Contains( nullptr ), "null pointer must not be contained" );

	void *a = pool.Alloc( 3, 24 );
	void *b = pool.Alloc( 3, 12000 ); // oversize > 8192 block
	void *c = pool.Alloc( 3, 64 );
	Check( ( reinterpret_cast<std::uintptr_t>( a ) & 15u ) == 0, "a 16-byte aligned" );
	Check( ( reinterpret_cast<std::uintptr_t>( b ) & 15u ) == 0, "b 16-byte aligned" );
	Check( ( reinterpret_cast<std::uintptr_t>( c ) & 15u ) == 0, "c 16-byte aligned" );
	Check( pool.Contains( a ), "contains a" );
	Check( pool.Contains( b ), "contains oversize b" );
	Check( pool.Contains( static_cast<unsigned char *>( b ) + 11999 ), "contains tail of b" );
	Check( pool.Contains( c ), "contains c" );
	Check( pool.TotalUsed() >= 24 + 12000 + 64, "TotalUsed accounts for all allocs" );

	// Overflow slot fallback (>= kMaxWorkerSlots and negative)
	void *ov0 = pool.Alloc( openq4::FrameMemoryArenaPool::kMaxWorkerSlots + 5, 128 );
	void *ov1 = pool.Alloc( -1, 10000 );
	Check( ( reinterpret_cast<std::uintptr_t>( ov0 ) & 15u ) == 0, "ov0 aligned" );
	Check( ( reinterpret_cast<std::uintptr_t>( ov1 ) & 15u ) == 0, "ov1 aligned" );
	Check( pool.Contains( ov0 ), "contains ov0" );
	Check( pool.Contains( ov1 ), "contains ov1" );

	// Reset must rewind without losing reuse, and old pointers must no longer be contained.
	pool.Reset();
	Check( pool.TotalUsed() == 0, "Reset zeroes TotalUsed" );
	Check( !pool.Contains( a ), "Reset clears Contains(a)" );
	Check( !pool.Contains( b ), "Reset clears Contains(b)" );
	Check( !pool.Contains( ov0 ), "Reset clears Contains(ov0)" );

	// Reuse across frames including splicing the existing oversize block.
	void *a2 = pool.Alloc( 3, 32 );
	void *b2 = pool.Alloc( 3, 11000 );
	Check( a2 == a, "first block must be reused without reallocation" );
	Check( b2 == b, "oversize tail block must be spliced and reused" );
	Check( pool.Contains( a2 ) && pool.Contains( b2 ), "reused pointers contained" );

	pool.Shutdown();
	Check( pool.TotalUsed() == 0, "Shutdown zeroes TotalUsed" );
	Check( !pool.Contains( a2 ), "Shutdown clears Contains" );
}

void TestMultiThreadConcurrentStress() {
	openq4::FrameMemoryArenaPool pool( 16384 );
	constexpr int kThreads = 16;
	constexpr int kFrames = 6;
	constexpr int kAllocsPerThread = 128;

	struct AllocationRecord {
		unsigned char *ptr;
		int size;
		unsigned char pattern;
	};

	for ( int frame = 0; frame < kFrames; ++frame ) {
		std::vector<std::vector<AllocationRecord>> records( kThreads );
		std::vector<std::thread> workers;
		workers.reserve( kThreads );

		for ( int t = 0; t < kThreads; ++t ) {
			workers.emplace_back( [&, t, frame]() {
				// Mix normal lock-free slots (0..13) with overflow slots (>= 128) on threads 14..15.
				const int slot = ( t < 14 ) ? ( ( t * 5 + frame ) % 64 )
					: ( openq4::FrameMemoryArenaPool::kMaxWorkerSlots + ( t - 14 ) );
				auto &local = records[t];
				local.reserve( kAllocsPerThread );

				for ( int i = 0; i < kAllocsPerThread; ++i ) {
					const int size = ( ( i % 37 ) == 0 ) ? 20000 : ( 16 + ( ( i * 73 + t * 19 ) % 1024 ) );
					void *mem = pool.Alloc( slot, size );
					Check( mem != nullptr, "concurrent Alloc returned null" );
					Check( ( reinterpret_cast<std::uintptr_t>( mem ) & 15u ) == 0, "concurrent Alloc 16-byte aligned" );
					const unsigned char pat = static_cast<unsigned char>( ( t * 31 + i * 7 + frame * 13 ) & 0xFF );
					std::memset( mem, pat, static_cast<std::size_t>( size ) );
					local.push_back( { static_cast<unsigned char *>( mem ), size, pat } );
				}
			} );
		}

		for ( auto &w : workers ) {
			w.join();
		}

		// Verify zero overlap / corruption across every thread's allocations and exact Contains coverage.
		std::int64_t expectedMinBytes = 0;
		for ( int t = 0; t < kThreads; ++t ) {
			for ( const auto &rec : records[t] ) {
				expectedMinBytes += rec.size;
				Check( pool.Contains( rec.ptr ), "Contains(start) failed after wave" );
				Check( pool.Contains( rec.ptr + rec.size - 1 ), "Contains(end) failed after wave" );
				Check( rec.ptr[0] == rec.pattern && rec.ptr[rec.size / 2] == rec.pattern
					&& rec.ptr[rec.size - 1] == rec.pattern, "memory corruption / overlap detected" );
			}
		}
		Check( pool.TotalUsed() >= expectedMinBytes, "TotalUsed under-counted concurrent allocations" );

		pool.Reset();
		Check( pool.TotalUsed() == 0, "Reset after concurrent frame must zero TotalUsed" );
		for ( int t = 0; t < kThreads; ++t ) {
			Check( !pool.Contains( records[t][0].ptr ), "Reset must invalidate old Contains checks" );
		}
	}
}

} // namespace

int main() {
	TestSingleThreadInvariants();
	TestMultiThreadConcurrentStress();
	std::printf( "FrameMemoryArenaTest PASS\n" );
	return 0;
}
