/*
===========================================================================

openQ4 lock-free per-worker frame memory arena pool (REN-31)

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

===========================================================================
*/

#ifndef __FRAME_MEMORY_ARENA_H__
#define __FRAME_MEMORY_ARENA_H__

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>

namespace openq4 {

#if defined( _MSC_VER )
#pragma warning( push )
#pragma warning( disable : 4324 ) // intentional cache-line alignment padding
#endif

// Per-worker lock-free bump allocator slabs attached to each frameData_t slot.
//
// Each active job worker owns a cache-line-isolated WorkerArena indexed by its
// unique job-system workerIndex, so parallel renderer front-end waves allocate
// 16-byte-aligned frame-lifetime memory (shader registers, culled draws, etc.)
// with zero locks and zero cross-core cache-line bouncing on the fast path.
//
// Memory blocks stay allocated across frames and are rewound in Reset() when
// the parent frameData_t slot recycles after its consumer finishes.
class FrameMemoryArenaPool {
public:
	static constexpr int kMaxWorkerSlots = 128;
	static constexpr int kDefaultBlockBytes = 256 * 1024;
	static constexpr std::size_t kAlignment = 16;

	explicit FrameMemoryArenaPool( int blockBytes = kDefaultBlockBytes )
		: defaultBlockBytes_( blockBytes > 4096 ? blockBytes : 4096 ) {
		for ( int i = 0; i < kMaxWorkerSlots; ++i ) {
			slots_[i].head = nullptr;
			slots_[i].alloc = nullptr;
			slots_[i].touched = false;
		}
	}

	~FrameMemoryArenaPool() {
		Shutdown();
	}

	FrameMemoryArenaPool( const FrameMemoryArenaPool & ) = delete;
	FrameMemoryArenaPool &operator=( const FrameMemoryArenaPool & ) = delete;

	static int AlignSize( int bytes ) {
		return ( bytes + 16 ) & ~15;
	}

	// Allocates 16-byte-aligned frame memory for the given worker slot.
	// Caller must validate bytes >= 0 && bytes <= INT_MAX - 16.
	void *Alloc( int workerSlot, int bytes ) {
		const int alignedBytes = AlignSize( bytes );

		if ( workerSlot >= 0 && workerSlot < kMaxWorkerSlots ) {
			WorkerArena &arena = slots_[workerSlot];
			if ( !arena.touched ) {
				arena.touched = true;
				RecordTouchedSlot( workerSlot );
			}
			return AllocFromChain( arena.head, arena.alloc, alignedBytes );
		}

		std::lock_guard<std::mutex> lock( overflowMutex_ );
		if ( !overflowTouched_.load( std::memory_order_relaxed ) ) {
			overflowTouched_.store( true, std::memory_order_release );
		}
		return AllocFromChain( overflowHead_, overflowAlloc_, alignedBytes );
	}

	// True if data lies within any live allocation handed out this frame.
	// Safe to call once all parallel waves targeting this frameData_t slot
	// have completed (e.g., from main thread after RunFrameParallelFor or from
	// the Vulkan render thread owning an immutable completed frameData_t slot).
	bool Contains( const void *data ) const {
		if ( data == nullptr ) {
			return false;
		}
		const int maxSlot = maxTouchedSlot_.load( std::memory_order_acquire );
		const bool hasOverflow = overflowTouched_.load( std::memory_order_acquire );
		if ( maxSlot < 0 && !hasOverflow ) {
			return false;
		}

		const std::uintptr_t address = reinterpret_cast<std::uintptr_t>( data );
		for ( int i = 0; i <= maxSlot; ++i ) {
			const WorkerArena &arena = slots_[i];
			if ( !arena.touched ) {
				continue;
			}
			if ( ChainContains( arena.head, arena.alloc, address ) ) {
				return true;
			}
		}
		if ( hasOverflow ) {
			if ( ChainContains( overflowHead_, overflowAlloc_, address ) ) {
				return true;
			}
		}
		return false;
	}

	// Total bytes allocated across all worker arenas in this frame.
	int TotalUsed() const {
		const int maxSlot = maxTouchedSlot_.load( std::memory_order_acquire );
		const bool hasOverflow = overflowTouched_.load( std::memory_order_acquire );
		if ( maxSlot < 0 && !hasOverflow ) {
			return 0;
		}

		std::int64_t total = 0;
		for ( int i = 0; i <= maxSlot; ++i ) {
			const WorkerArena &arena = slots_[i];
			if ( !arena.touched ) {
				continue;
			}
			total += ChainUsed( arena.head, arena.alloc );
		}
		if ( hasOverflow ) {
			total += ChainUsed( overflowHead_, overflowAlloc_ );
		}
		return total > 0x7FFFFFFFLL ? 0x7FFFFFFF : static_cast<int>( total );
	}

	// Rewinds all active worker arenas for reuse on the next frame without
	// releasing backing blocks. Must be called when no workers are allocating
	// from this pool.
	void Reset() {
		const int maxSlot = maxTouchedSlot_.load( std::memory_order_acquire );
		for ( int i = 0; i <= maxSlot; ++i ) {
			WorkerArena &arena = slots_[i];
			if ( !arena.touched ) {
				continue;
			}
			for ( Block *b = arena.head; b != nullptr; b = b->next ) {
				b->used = 0;
			}
			arena.alloc = arena.head;
			arena.touched = false;
		}
		maxTouchedSlot_.store( -1, std::memory_order_release );

		if ( overflowTouched_.load( std::memory_order_acquire ) ) {
			for ( Block *b = overflowHead_; b != nullptr; b = b->next ) {
				b->used = 0;
			}
			overflowAlloc_ = overflowHead_;
			overflowTouched_.store( false, std::memory_order_release );
		}
	}

	// Frees all backing blocks. Must be called when no workers are active.
	void Shutdown() {
		for ( int i = 0; i < kMaxWorkerSlots; ++i ) {
			FreeChain( slots_[i].head );
			slots_[i].head = nullptr;
			slots_[i].alloc = nullptr;
			slots_[i].touched = false;
		}
		maxTouchedSlot_.store( -1, std::memory_order_relaxed );

		FreeChain( overflowHead_ );
		overflowHead_ = nullptr;
		overflowAlloc_ = nullptr;
		overflowTouched_.store( false, std::memory_order_relaxed );
	}

private:
	struct Block {
		Block *next;
		int size;
		int used;
		alignas( 16 ) unsigned char base[4];
	};
	static_assert( offsetof( Block, base ) % 16 == 0, "Block payload must remain 16-byte aligned" );

	struct alignas( 64 ) WorkerArena {
		Block *head;
		Block *alloc;
		bool touched;
	};

	static Block *AllocateBlock( int size ) {
		const std::size_t totalBytes = offsetof( Block, base ) + static_cast<std::size_t>( size );
		void *raw = ::operator new( totalBytes, std::align_val_t( kAlignment ) );
		Block *block = static_cast<Block *>( raw );
		block->next = nullptr;
		block->size = size;
		block->used = 0;
		return block;
	}

	static void FreeChain( Block *head ) {
		while ( head != nullptr ) {
			Block *next = head->next;
			::operator delete( head, std::align_val_t( kAlignment ) );
			head = next;
		}
	}

	void *AllocFromChain( Block *&head, Block *&alloc, int alignedBytes ) {
		if ( alloc != nullptr && alloc->size - alloc->used >= alignedBytes ) {
			void *buf = alloc->base + alloc->used;
			alloc->used += alignedBytes;
			return buf;
		}

		if ( alloc != nullptr ) {
			// Reuse a sufficiently large already-allocated tail block, splicing
			// it right after alloc so active blocks stay in [head .. alloc].
			Block *prev = alloc;
			Block *scan = prev->next;
			while ( scan != nullptr && scan->size < alignedBytes ) {
				prev = scan;
				scan = scan->next;
			}
			if ( scan != nullptr ) {
				if ( prev != alloc ) {
					prev->next = scan->next;
					scan->next = alloc->next;
					alloc->next = scan;
				}
				alloc = scan;
				alloc->used = alignedBytes;
				return alloc->base;
			}
		}

		const int blockSize = ( std::max )( defaultBlockBytes_, alignedBytes );
		Block *fresh = AllocateBlock( blockSize );
		if ( head == nullptr ) {
			head = fresh;
			alloc = fresh;
		} else {
			fresh->next = alloc->next;
			alloc->next = fresh;
			alloc = fresh;
		}
		fresh->used = alignedBytes;
		return fresh->base;
	}

	static bool ChainContains( const Block *head, const Block *alloc, std::uintptr_t address ) {
		if ( head == nullptr || alloc == nullptr ) {
			return false;
		}
		for ( const Block *block = head; block != nullptr; block = block->next ) {
			const std::uintptr_t base = reinterpret_cast<std::uintptr_t>( block->base );
			if ( address >= base && address - base < static_cast<std::uintptr_t>( block->used ) ) {
				return true;
			}
			if ( block == alloc ) {
				break;
			}
		}
		return false;
	}

	static std::int64_t ChainUsed( const Block *head, const Block *alloc ) {
		if ( head == nullptr || alloc == nullptr ) {
			return 0;
		}
		std::int64_t used = 0;
		for ( const Block *block = head; block != nullptr; block = block->next ) {
			used += block->used;
			if ( block == alloc ) {
				break;
			}
		}
		return used;
	}

	void RecordTouchedSlot( int slot ) {
		int cur = maxTouchedSlot_.load( std::memory_order_relaxed );
		while ( slot > cur && !maxTouchedSlot_.compare_exchange_weak( cur, slot,
				std::memory_order_release, std::memory_order_relaxed ) ) {
		}
	}

	int defaultBlockBytes_;
	WorkerArena slots_[kMaxWorkerSlots];
	alignas( 64 ) std::atomic<int> maxTouchedSlot_{ -1 };
	std::mutex overflowMutex_;
	Block *overflowHead_ = nullptr;
	Block *overflowAlloc_ = nullptr;
	std::atomic<bool> overflowTouched_{ false };
};

#if defined( _MSC_VER )
#pragma warning( pop )
#endif

} // namespace openq4

#endif /* !__FRAME_MEMORY_ARENA_H__ */
