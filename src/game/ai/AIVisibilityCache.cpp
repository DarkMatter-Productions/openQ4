// openQ4 additions to the SDK game sources; see src/game/LICENSE.
//
// CORE-16: Quantized frame-throttled LRU deferred AI/bot LOS visibility cache
// and AAS-masked 8x8 target visibility grid.

#ifndef OPENQ4_STANDALONE_TEST
#include "../../idlib/precompiled.h"
#pragma hdrstop
#endif

#include "AIVisibilityCache.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace openq4 {
namespace ai {

namespace {

static inline uint64_t SplitMix64( uint64_t x ) {
	x += 0x9e3779b97f4a7c15ULL;
	x = ( x ^ ( x >> 30 ) ) * 0xbf58476d1ce4e5b9ULL;
	x = ( x ^ ( x >> 27 ) ) * 0x94d049bb133111ebULL;
	return x ^ ( x >> 31 );
}

static inline int32_t QuantizeAxis( float coord, float invCellSize ) {
	if ( !std::isfinite( coord ) ) {
		return 0;
	}
	const double scaled = std::floor( static_cast<double>( coord ) * static_cast<double>( invCellSize ) );
	if ( scaled > 2000000000.0 ) {
		return 2000000000;
	}
	if ( scaled < -2000000000.0 ) {
		return -2000000000;
	}
	return static_cast<int32_t>( scaled );
}

static inline size_t NextPowerOfTwo( size_t v ) {
	if ( v <= 16u ) {
		return 16u;
	}
	--v;
	v |= v >> 1;
	v |= v >> 2;
	v |= v >> 4;
	v |= v >> 8;
	v |= v >> 16;
	v |= v >> 32;
	return v + 1u;
}

} // namespace

uint64_t HashVisCacheKey( const VisCacheKey &key ) {
	uint64_t h = 0x243f6a8885a308d3ULL;
	const uint64_t a = ( static_cast<uint64_t>( static_cast<uint32_t>( key.fromX ) ) << 32 ) |
					   static_cast<uint32_t>( key.fromY );
	const uint64_t b = ( static_cast<uint64_t>( static_cast<uint32_t>( key.fromZ ) ) << 32 ) |
					   static_cast<uint32_t>( key.toX );
	const uint64_t c = ( static_cast<uint64_t>( static_cast<uint32_t>( key.toY ) ) << 32 ) |
					   static_cast<uint32_t>( key.toZ );
	const uint64_t d = ( static_cast<uint64_t>( static_cast<uint32_t>( key.contentMask ) ) << 32 ) |
					   static_cast<uint32_t>( key.passEntityKey );
	h = SplitMix64( h ^ a );
	h = SplitMix64( h ^ b );
	h = SplitMix64( h ^ c );
	h = SplitMix64( h ^ d );
	return ( h == 0ULL ) ? 1ULL : h;
}

VisCacheKey MakeQuantizedVisKey( const VisVec3 &from, const VisVec3 &to, float cellSize, int32_t contentMask, int32_t passEntityKey ) {
	const float safeCell = ( cellSize >= 1.0f ) ? cellSize : 1.0f;
	const float invCell = 1.0f / safeCell;
	VisCacheKey key;
	key.fromX = QuantizeAxis( from.x, invCell );
	key.fromY = QuantizeAxis( from.y, invCell );
	key.fromZ = QuantizeAxis( from.z, invCell );
	key.toX = QuantizeAxis( to.x, invCell );
	key.toY = QuantizeAxis( to.y, invCell );
	key.toZ = QuantizeAxis( to.z, invCell );
	key.contentMask = contentMask;
	key.passEntityKey = passEntityKey;
	return key;
}

VisibilityCache::VisibilityCache()
	: bucketMask( 0 )
	, entryCount( 0 )
	, tombstoneCount( 0 )
	, mruHead( -1 )
	, lruTail( -1 )
	, currentFrame( -1 )
	, budgetUsedThisFrame( 0 ) {
	Configure( VisCacheConfig() );
}

void VisibilityCache::Configure( const VisCacheConfig &cfg ) {
	VisCacheConfig sanitized = cfg;
	if ( sanitized.capacity < 16 ) {
		sanitized.capacity = 16;
	}
	if ( sanitized.capacity > 65536 ) {
		sanitized.capacity = 65536;
	}
	if ( sanitized.cellSize < 1.0f ) {
		sanitized.cellSize = 1.0f;
	}
	if ( sanitized.ttlFrames < 0 ) {
		sanitized.ttlFrames = 0;
	}
	if ( sanitized.budgetPerFrame < 1 ) {
		sanitized.budgetPerFrame = 1;
	}

	const bool capacityChanged = ( static_cast<int32_t>( entries.size() ) != sanitized.capacity );
	const bool cellChanged = ( std::fabs( config.cellSize - sanitized.cellSize ) > 1e-4f );
	config = sanitized;
	if ( capacityChanged || cellChanged ) {
		Clear();
	}
}

void VisibilityCache::Clear() {
	entries.assign( static_cast<size_t>( config.capacity ), Entry{} );
	freeSlots.clear();
	freeSlots.reserve( static_cast<size_t>( config.capacity ) );
	for ( int32_t i = config.capacity - 1; i >= 0; --i ) {
		entries[static_cast<size_t>( i )].prev = -1;
		entries[static_cast<size_t>( i )].next = -1;
		entries[static_cast<size_t>( i )].occupied = 0;
		freeSlots.push_back( i );
	}
	const size_t bucketCount = NextPowerOfTwo( static_cast<size_t>( config.capacity ) * 2u );
	buckets.assign( bucketCount, Bucket{ 0ULL, -1 } );
	bucketMask = bucketCount - 1u;
	entryCount = 0;
	tombstoneCount = 0;
	mruHead = -1;
	lruTail = -1;
	currentFrame = -1;
	budgetUsedThisFrame = 0;
	pendingRequests.clear();
	pendingHashes.clear();
	stats.Reset();
}

void VisibilityCache::BeginFrame( int32_t frameNum ) {
	if ( frameNum != currentFrame ) {
		currentFrame = frameNum;
		budgetUsedThisFrame = 0;
	}
}

void VisibilityCache::RebuildBuckets() {
	const size_t bucketCount = NextPowerOfTwo( static_cast<size_t>( config.capacity ) * 2u );
	buckets.assign( bucketCount, Bucket{ 0ULL, -1 } );
	bucketMask = bucketCount - 1u;
	tombstoneCount = 0;
	for ( int32_t i = 0; i < static_cast<int32_t>( entries.size() ); ++i ) {
		if ( entries[static_cast<size_t>( i )].occupied ) {
			InsertBucketNoRebuild( entries[static_cast<size_t>( i )].hash, i );
		}
	}
}

int32_t VisibilityCache::FindEntry( const VisCacheKey &key, uint64_t hash ) const {
	if ( buckets.empty() || entryCount == 0 ) {
		return -1;
	}
	size_t pos = static_cast<size_t>( hash ) & bucketMask;
	for ( size_t probes = 0; probes < buckets.size(); ++probes ) {
		const Bucket &b = buckets[pos];
		if ( b.entryIndex == -1 ) {
			return -1;
		}
		if ( b.entryIndex >= 0 && b.hash == hash ) {
			const Entry &e = entries[static_cast<size_t>( b.entryIndex )];
			if ( e.occupied && e.key == key ) {
				return b.entryIndex;
			}
		}
		pos = ( pos + 1u ) & bucketMask;
	}
	return -1;
}

void VisibilityCache::InsertBucketNoRebuild( uint64_t hash, int32_t entryIndex ) {
	size_t pos = static_cast<size_t>( hash ) & bucketMask;
	size_t firstTombstone = buckets.size();
	for ( size_t probes = 0; probes < buckets.size(); ++probes ) {
		Bucket &b = buckets[pos];
		if ( b.entryIndex == -1 ) {
			if ( firstTombstone < buckets.size() ) {
				buckets[firstTombstone].hash = hash;
				buckets[firstTombstone].entryIndex = entryIndex;
				if ( tombstoneCount > 0 ) {
					--tombstoneCount;
				}
			} else {
				b.hash = hash;
				b.entryIndex = entryIndex;
			}
			return;
		}
		if ( b.entryIndex == -2 && firstTombstone == buckets.size() ) {
			firstTombstone = pos;
		}
		pos = ( pos + 1u ) & bucketMask;
	}
	if ( firstTombstone < buckets.size() ) {
		buckets[firstTombstone].hash = hash;
		buckets[firstTombstone].entryIndex = entryIndex;
		if ( tombstoneCount > 0 ) {
			--tombstoneCount;
		}
	}
}

void VisibilityCache::InsertBucket( uint64_t hash, int32_t entryIndex ) {
	if ( ( entryCount + tombstoneCount + 1u ) * 4u >= buckets.size() * 3u ) {
		RebuildBuckets();
		// Store() marks entries[entryIndex].occupied = 1 before calling InsertBucket(),
		// so RebuildBuckets() already indexed this slot cleanly without duplication.
		if ( entryIndex >= 0 && static_cast<size_t>( entryIndex ) < entries.size() &&
			 entries[static_cast<size_t>( entryIndex )].occupied ) {
			return;
		}
	}
	InsertBucketNoRebuild( hash, entryIndex );
}

void VisibilityCache::RemoveBucket( uint64_t hash, int32_t entryIndex ) {
	if ( buckets.empty() ) {
		return;
	}
	size_t pos = static_cast<size_t>( hash ) & bucketMask;
	for ( size_t probes = 0; probes < buckets.size(); ++probes ) {
		Bucket &b = buckets[pos];
		if ( b.entryIndex == -1 ) {
			return;
		}
		if ( b.entryIndex == entryIndex ) {
			b.entryIndex = -2;
			b.hash = 0ULL;
			++tombstoneCount;
			return;
		}
		pos = ( pos + 1u ) & bucketMask;
	}
}

void VisibilityCache::UnlinkLRU( int32_t entryIndex ) {
	Entry &e = entries[static_cast<size_t>( entryIndex )];
	if ( e.prev >= 0 ) {
		entries[static_cast<size_t>( e.prev )].next = e.next;
	} else if ( mruHead == entryIndex ) {
		mruHead = e.next;
	}
	if ( e.next >= 0 ) {
		entries[static_cast<size_t>( e.next )].prev = e.prev;
	} else if ( lruTail == entryIndex ) {
		lruTail = e.prev;
	}
	e.prev = -1;
	e.next = -1;
}

void VisibilityCache::PushFrontMRU( int32_t entryIndex ) {
	Entry &e = entries[static_cast<size_t>( entryIndex )];
	e.prev = -1;
	e.next = mruHead;
	if ( mruHead >= 0 ) {
		entries[static_cast<size_t>( mruHead )].prev = entryIndex;
	} else {
		lruTail = entryIndex;
	}
	mruHead = entryIndex;
}

void VisibilityCache::TouchMRU( int32_t entryIndex ) {
	if ( mruHead == entryIndex ) {
		return;
	}
	UnlinkLRU( entryIndex );
	PushFrontMRU( entryIndex );
}

int32_t VisibilityCache::AllocateEntrySlot() {
	if ( !freeSlots.empty() ) {
		const int32_t slot = freeSlots.back();
		freeSlots.pop_back();
		return slot;
	}
	// Evict least-recently-used tail entry.
	const int32_t victim = lruTail;
	if ( victim < 0 ) {
		return 0;
	}
	Entry &e = entries[static_cast<size_t>( victim )];
	if ( e.occupied ) {
		RemoveBucket( e.hash, victim );
		UnlinkLRU( victim );
		e.occupied = 0;
		if ( entryCount > 0 ) {
			--entryCount;
		}
		++stats.evictions;
	}
	return victim;
}

bool VisibilityCache::QueueRequestInternal( const VisCacheRequest &req, uint64_t hash, bool enforceBudget ) {
	for ( size_t i = 0; i < pendingHashes.size(); ++i ) {
		if ( pendingHashes[i] == hash && pendingRequests[i].key == req.key ) {
			++stats.deduplicated;
			return true;
		}
	}
	if ( enforceBudget && budgetUsedThisFrame >= config.budgetPerFrame ) {
		++stats.budgetDrops;
		return false;
	}
	pendingRequests.push_back( req );
	pendingHashes.push_back( hash );
	if ( enforceBudget ) {
		++budgetUsedThisFrame;
	}
	++stats.deferredQueued;
	return true;
}

bool VisibilityCache::QueueRequest( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
									int32_t passEntity2Key, bool enforceBudget ) {
	VisCacheRequest req;
	req.key = MakeQuantizedVisKey( from, to, config.cellSize, contentMask, passEntityKey );
	req.from = from;
	req.to = to;
	req.contentMask = contentMask;
	req.passEntityKey = passEntityKey;
	req.passEntity2Key = passEntity2Key;
	const uint64_t hash = HashVisCacheKey( req.key );
	return QueueRequestInternal( req, hash, enforceBudget );
}

VisLookupStatus VisibilityCache::Query( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
										int32_t frameNum, bool &outVisible, float &outFraction, int32_t *outHitEntityNum,
										bool allowStale, int32_t passEntity2Key ) {
	BeginFrame( frameNum );
	if ( config.ttlFrames <= 0 ) {
		++stats.misses;
		++stats.syncFallbacks;
		return VisLookupStatus::MISS_SYNC_FALLBACK;
	}

	const VisCacheKey key = MakeQuantizedVisKey( from, to, config.cellSize, contentMask, passEntityKey );
	const uint64_t hash = HashVisCacheKey( key );
	const int32_t idx = FindEntry( key, hash );
	if ( idx < 0 ) {
		++stats.misses;
		++stats.syncFallbacks;
		return VisLookupStatus::MISS_SYNC_FALLBACK;
	}

	Entry &e = entries[static_cast<size_t>( idx )];
	const int32_t age = frameNum - e.frameNum;
	if ( age >= 0 && age <= config.ttlFrames ) {
		TouchMRU( idx );
		outVisible = ( e.visible != 0 );
		outFraction = e.fraction;
		if ( outHitEntityNum != nullptr ) {
			*outHitEntityNum = e.hitEntityNum;
		}
		++stats.hits;
		return VisLookupStatus::HIT_FRESH;
	}

	// Within one grace window past TTL: serve cached visibility and schedule a
	// frame-throttled background refresh on the next perception batch.
	if ( allowStale && age > config.ttlFrames && age <= config.ttlFrames * 2 ) {
		VisCacheRequest req;
		req.key = key;
		req.from = from;
		req.to = to;
		req.contentMask = contentMask;
		req.passEntityKey = passEntityKey;
		req.passEntity2Key = passEntity2Key;
		if ( QueueRequestInternal( req, hash, true ) ) {
			TouchMRU( idx );
			outVisible = ( e.visible != 0 );
			outFraction = e.fraction;
			if ( outHitEntityNum != nullptr ) {
				*outHitEntityNum = e.hitEntityNum;
			}
			++stats.staleHits;
			return VisLookupStatus::HIT_STALE_REFRESH_QUEUED;
		}
	}

	++stats.misses;
	++stats.syncFallbacks;
	return VisLookupStatus::MISS_SYNC_FALLBACK;
}

void VisibilityCache::Store( const VisCacheKey &key, bool visible, float fraction, int32_t hitEntityNum, int32_t frameNum ) {
	if ( config.ttlFrames <= 0 || entries.empty() ) {
		return;
	}
	const uint64_t hash = HashVisCacheKey( key );
	int32_t idx = FindEntry( key, hash );
	if ( idx >= 0 ) {
		Entry &e = entries[static_cast<size_t>( idx )];
		e.visible = visible ? 1u : 0u;
		e.fraction = fraction;
		e.hitEntityNum = hitEntityNum;
		e.frameNum = frameNum;
		TouchMRU( idx );
		return;
	}

	idx = AllocateEntrySlot();
	Entry &e = entries[static_cast<size_t>( idx )];
	e.key = key;
	e.hash = hash;
	e.visible = visible ? 1u : 0u;
	e.fraction = fraction;
	e.hitEntityNum = hitEntityNum;
	e.frameNum = frameNum;
	e.occupied = 1u;
	e.prev = -1;
	e.next = -1;
	++entryCount;
	InsertBucket( hash, idx );
	PushFrontMRU( idx );
}

void VisibilityCache::Store( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
							 bool visible, float fraction, int32_t hitEntityNum, int32_t frameNum ) {
	const VisCacheKey key = MakeQuantizedVisKey( from, to, config.cellSize, contentMask, passEntityKey );
	Store( key, visible, fraction, hitEntityNum, frameNum );
}

void VisibilityCache::TakePendingBatch( std::vector<VisCacheRequest> &outBatch ) {
	outBatch.swap( pendingRequests );
	pendingRequests.clear();
	pendingHashes.clear();
}

void VisibilityCache::CommitBatch( const std::vector<VisCacheRequest> &batch, const std::vector<VisCacheResult> &results, int32_t frameNum ) {
	const size_t n = ( std::min )( batch.size(), results.size() );
	for ( size_t i = 0; i < n; ++i ) {
		Store( batch[i].key, results[i].visible != 0, results[i].fraction, results[i].hitEntityNum, frameNum );
	}
	stats.deferredCommitted += static_cast<uint64_t>( n );
}

VisCacheStats VisibilityCache::GetStats() const {
	VisCacheStats out = stats;
	out.activeEntries = static_cast<uint32_t>( entryCount );
	return out;
}

bool VisibilityCache::ValidateInvariants() const {
	// 1. Verify hash table has exact 1:1 bucket mapping with zero duplicate entryIndex slots.
	std::vector<uint8_t> seen( entries.size(), 0u );
	size_t activeBuckets = 0;
	size_t actualTombstones = 0;
	for ( size_t i = 0; i < buckets.size(); ++i ) {
		const int32_t idx = buckets[i].entryIndex;
		if ( idx == -2 ) {
			++actualTombstones;
		} else if ( idx >= 0 ) {
			if ( static_cast<size_t>( idx ) >= entries.size() ) {
				return false;
			}
			if ( seen[static_cast<size_t>( idx )] != 0u ) {
				return false; // duplicate bucket entry!
			}
			if ( !entries[static_cast<size_t>( idx )].occupied ) {
				return false;
			}
			seen[static_cast<size_t>( idx )] = 1u;
			++activeBuckets;
		}
	}
	if ( activeBuckets != entryCount || actualTombstones != tombstoneCount ) {
		return false;
	}
	// 2. Verify every occupied entry is indexed and findable, and LRU list matches entryCount.
	size_t occupiedCount = 0;
	for ( size_t i = 0; i < entries.size(); ++i ) {
		if ( entries[i].occupied ) {
			if ( seen[i] == 0u || FindEntry( entries[i].key, entries[i].hash ) != static_cast<int32_t>( i ) ) {
				return false;
			}
			++occupiedCount;
		}
	}
	if ( occupiedCount != entryCount ) {
		return false;
	}
	size_t lruLen = 0;
	int32_t prev = -1;
	for ( int32_t cur = mruHead; cur >= 0; ) {
		if ( static_cast<size_t>( cur ) >= entries.size() || lruLen > entryCount ) {
			return false;
		}
		if ( entries[static_cast<size_t>( cur )].prev != prev || !entries[static_cast<size_t>( cur )].occupied ) {
			return false;
		}
		prev = cur;
		cur = entries[static_cast<size_t>( cur )].next;
		++lruLen;
	}
	return lruLen == entryCount && prev == lruTail;
}

void VisibilityCache::ResetStats() {
	stats.Reset();
}

// -----------------------------------------------------------------------------
// AAS-masked 8x8 visibility grid
// -----------------------------------------------------------------------------

bool VisibilityGrid8x8::NeedsRefresh( const VisVec3 &targetCenter, float desiredStride, int32_t frameNum, int32_t ttlFrames ) const {
	if ( targetEntityNum < 0 || ttlFrames <= 0 ) {
		return true;
	}
	if ( frameNum < validFrame || ( frameNum - validFrame ) > ttlFrames ) {
		return true;
	}
	if ( std::fabs( stride - desiredStride ) > 1e-3f ) {
		return true;
	}
	const float dx = targetCenter.x - center.x;
	const float dy = targetCenter.y - center.y;
	const float dz = targetCenter.z - center.z;
	const float moveThreshold = ( std::max )( 8.0f, stride * 0.35f );
	return ( dx * dx + dy * dy + dz * dz ) > ( moveThreshold * moveThreshold );
}

VisVec3 VisibilityGrid8x8::CellWorldPos( int cellIndex, float zOffset ) const {
	const int cx = cellIndex & 7;
	const int cy = ( cellIndex >> 3 ) & 7;
	const float ox = ( static_cast<float>( cx ) - 3.5f ) * stride;
	const float oy = ( static_cast<float>( cy ) - 3.5f ) * stride;
	return VisVec3( center.x + ox, center.y + oy, center.z + zOffset );
}

bool VisibilityGrid8x8::WorldPosToCell( const VisVec3 &pos, int &outCellIndex, float maxZDelta ) const {
	if ( stride <= 0.0f ) {
		return false;
	}
	if ( std::fabs( pos.z - center.z ) > maxZDelta ) {
		return false;
	}
	const float relX = ( pos.x - center.x ) / stride + 4.0f;
	const float relY = ( pos.y - center.y ) / stride + 4.0f;
	if ( relX < 0.0f || relX >= 8.0f || relY < 0.0f || relY >= 8.0f ) {
		return false;
	}
	const int cx = static_cast<int>( std::floor( relX ) );
	const int cy = static_cast<int>( std::floor( relY ) );
	if ( cx < 0 || cx >= 8 || cy < 0 || cy >= 8 ) {
		return false;
	}
	outCellIndex = ( cy << 3 ) | cx;
	return true;
}

bool VisibilityGrid8x8::QueryPoint( const VisVec3 &viewerPos, int32_t frameNum, int32_t ttlFrames, bool &outVisible, float maxZDelta ) const {
	if ( targetEntityNum < 0 || ttlFrames <= 0 ) {
		return false;
	}
	if ( frameNum < validFrame || ( frameNum - validFrame ) > ttlFrames ) {
		return false;
	}
	int cellIndex = -1;
	if ( !WorldPosToCell( viewerPos, cellIndex, maxZDelta ) ) {
		return false;
	}
	const uint64_t bit = 1ULL << static_cast<unsigned int>( cellIndex );
	if ( ( aasValidMask & bit ) == 0ULL || ( evaluatedMask & bit ) == 0ULL ) {
		return false;
	}
	outVisible = ( ( visibleMask & bit ) != 0ULL );
	return true;
}

VisibilityGridPool::VisibilityGridPool()
	: gridHits( 0 )
	, gridMisses( 0 )
	, gridCellsEvaluated( 0 )
	, gridCellsSkippedByAAS( 0 ) {
	Clear();
}

void VisibilityGridPool::Clear() {
	for ( int i = 0; i < MAX_GRIDS; ++i ) {
		grids[i].Reset();
	}
	ResetStats();
}

void VisibilityGridPool::ResetStats() {
	gridHits = 0;
	gridMisses = 0;
	gridCellsEvaluated = 0;
	gridCellsSkippedByAAS = 0;
}

VisibilityGrid8x8 *VisibilityGridPool::FindGrid( int32_t targetEntityNum ) {
	if ( targetEntityNum < 0 ) {
		return nullptr;
	}
	for ( int i = 0; i < MAX_GRIDS; ++i ) {
		if ( grids[i].targetEntityNum == targetEntityNum ) {
			return &grids[i];
		}
	}
	return nullptr;
}

const VisibilityGrid8x8 *VisibilityGridPool::FindGrid( int32_t targetEntityNum ) const {
	if ( targetEntityNum < 0 ) {
		return nullptr;
	}
	for ( int i = 0; i < MAX_GRIDS; ++i ) {
		if ( grids[i].targetEntityNum == targetEntityNum ) {
			return &grids[i];
		}
	}
	return nullptr;
}

int32_t VisibilityGridPool::AcquireOrFindGrid( int32_t targetEntityNum, int32_t frameNum ) {
	if ( targetEntityNum < 0 ) {
		return -1;
	}
	int32_t emptySlot = -1;
	int32_t oldestSlot = 0;
	int32_t oldestFrame = grids[0].validFrame;
	for ( int32_t i = 0; i < MAX_GRIDS; ++i ) {
		if ( grids[i].targetEntityNum == targetEntityNum ) {
			return i;
		}
		if ( grids[i].targetEntityNum < 0 && emptySlot < 0 ) {
			emptySlot = i;
		}
		if ( grids[i].validFrame < oldestFrame ) {
			oldestFrame = grids[i].validFrame;
			oldestSlot = i;
		}
	}
	const int32_t slot = ( emptySlot >= 0 ) ? emptySlot : oldestSlot;
	grids[slot].Reset();
	grids[slot].targetEntityNum = targetEntityNum;
	grids[slot].validFrame = frameNum - 1000000;
	return slot;
}

VisibilityGrid8x8 *VisibilityGridPool::GetGridBySlot( int32_t slot ) {
	if ( slot < 0 || slot >= MAX_GRIDS ) {
		return nullptr;
	}
	return &grids[slot];
}

const VisibilityGrid8x8 *VisibilityGridPool::GetGridBySlot( int32_t slot ) const {
	if ( slot < 0 || slot >= MAX_GRIDS ) {
		return nullptr;
	}
	return &grids[slot];
}

bool VisibilityGridPool::QueryTargetVisibility( int32_t targetEntityNum, const VisVec3 &viewerPos, int32_t frameNum,
												int32_t ttlFrames, bool &outVisible, float maxZDelta ) {
	const VisibilityGrid8x8 *grid = FindGrid( targetEntityNum );
	if ( grid != nullptr && grid->QueryPoint( viewerPos, frameNum, ttlFrames, outVisible, maxZDelta ) ) {
		++gridHits;
		return true;
	}
	++gridMisses;
	return false;
}

uint32_t VisibilityGridPool::GetActiveGridCount( int32_t frameNum, int32_t ttlFrames ) const {
	uint32_t count = 0;
	for ( int i = 0; i < MAX_GRIDS; ++i ) {
		if ( grids[i].targetEntityNum >= 0 && frameNum >= grids[i].validFrame && ( frameNum - grids[i].validFrame ) <= ttlFrames ) {
			++count;
		}
	}
	return count;
}

} // namespace ai
} // namespace openq4
