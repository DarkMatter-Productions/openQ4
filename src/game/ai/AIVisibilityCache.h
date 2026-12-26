// openQ4 additions to the SDK game sources; see src/game/LICENSE.
//
// CORE-16: Quantized frame-throttled LRU deferred AI/bot LOS visibility cache
// and AAS-masked 8x8 target visibility grid.
//
// Design invariants:
//   - Transient runtime state only: never serialized into campaign savegames or
//     network snapshots; cleared on map load/restore.
//   - Deterministic commit: worker threads evaluate raycasts into flat result
//     arrays indexed by submission order; the main thread commits results into
//     the LRU cache and 8x8 bitmasks in strict ascending order.
//   - Exact synchronous fallback: whenever caching is disabled, the cache misses
//     cold without a pre-populated entry, or the per-frame refresh budget is
//     exhausted on an expired entry, callers run an exact trace immediately.

#ifndef OPENQ4_AI_VISIBILITY_CACHE_H
#define OPENQ4_AI_VISIBILITY_CACHE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace openq4 {
namespace ai {

struct VisVec3 {
	float x;
	float y;
	float z;

	VisVec3() : x( 0.0f ), y( 0.0f ), z( 0.0f ) {}
	VisVec3( float inX, float inY, float inZ ) : x( inX ), y( inY ), z( inZ ) {}
};

struct VisCacheKey {
	int32_t fromX;
	int32_t fromY;
	int32_t fromZ;
	int32_t toX;
	int32_t toY;
	int32_t toZ;
	int32_t contentMask;
	int32_t passEntityKey;

	bool operator==( const VisCacheKey &rhs ) const {
		return fromX == rhs.fromX && fromY == rhs.fromY && fromZ == rhs.fromZ &&
			toX == rhs.toX && toY == rhs.toY && toZ == rhs.toZ &&
			contentMask == rhs.contentMask && passEntityKey == rhs.passEntityKey;
	}
};

struct VisCacheRequest {
	VisCacheKey	key;
	VisVec3		from;
	VisVec3		to;
	int32_t		contentMask;
	int32_t		passEntityKey;
	int32_t		passEntity2Key;
};

struct VisCacheResult {
	float		fraction;
	int32_t		hitEntityNum;
	uint8_t		visible;
};

enum class VisLookupStatus : uint8_t {
	HIT_FRESH = 0,
	HIT_STALE_REFRESH_QUEUED = 1,
	MISS_SYNC_FALLBACK = 2
};

struct VisCacheConfig {
	int32_t		capacity;
	float		cellSize;
	int32_t		ttlFrames;
	int32_t		budgetPerFrame;

	VisCacheConfig()
		: capacity( 1024 )
		, cellSize( 16.0f )
		, ttlFrames( 3 )
		, budgetPerFrame( 64 ) {
	}
};

struct VisCacheStats {
	uint64_t	hits;
	uint64_t	staleHits;
	uint64_t	misses;
	uint64_t	syncFallbacks;
	uint64_t	deferredQueued;
	uint64_t	deferredCommitted;
	uint64_t	deduplicated;
	uint64_t	evictions;
	uint64_t	budgetDrops;
	uint64_t	gridHits;
	uint64_t	gridMisses;
	uint64_t	gridCellsEvaluated;
	uint64_t	gridCellsSkippedByAAS;
	uint32_t	activeEntries;
	uint32_t	activeGrids;

	VisCacheStats() {
		Reset();
	}

	void Reset() {
		hits = 0;
		staleHits = 0;
		misses = 0;
		syncFallbacks = 0;
		deferredQueued = 0;
		deferredCommitted = 0;
		deduplicated = 0;
		evictions = 0;
		budgetDrops = 0;
		gridHits = 0;
		gridMisses = 0;
		gridCellsEvaluated = 0;
		gridCellsSkippedByAAS = 0;
		activeEntries = 0;
		activeGrids = 0;
	}
};

uint64_t HashVisCacheKey( const VisCacheKey &key );
VisCacheKey MakeQuantizedVisKey( const VisVec3 &from, const VisVec3 &to, float cellSize, int32_t contentMask, int32_t passEntityKey );

class VisibilityCache {
public:
	VisibilityCache();

	void Configure( const VisCacheConfig &cfg );
	const VisCacheConfig &GetConfig() const { return config; }

	void Clear();
	void BeginFrame( int32_t frameNum );

	// Look up a quantized visibility query.
	// - HIT_FRESH: outVisible/outFraction valid from fresh entry (age <= ttlFrames).
	// - HIT_STALE_REFRESH_QUEUED: entry was between (ttlFrames, 2*ttlFrames]; returns
	//   last known value and schedules a deduplicated refresh if within frame budget.
	// - MISS_SYNC_FALLBACK: caller should perform an exact trace and call Store().
	VisLookupStatus Query( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
						   int32_t frameNum, bool &outVisible, float &outFraction, int32_t *outHitEntityNum = nullptr,
						   bool allowStale = true, int32_t passEntity2Key = -1 );

	// Store a freshly evaluated LOS result into the LRU cache (main thread only).
	void Store( const VisCacheKey &key, bool visible, float fraction, int32_t hitEntityNum, int32_t frameNum );
	void Store( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
				bool visible, float fraction, int32_t hitEntityNum, int32_t frameNum );

	// Queue a request for the frame's parallel batch (deduplicated against existing
	// pending keys; enforces budgetPerFrame when enforceBudget is true).
	bool QueueRequest( const VisVec3 &from, const VisVec3 &to, int32_t contentMask, int32_t passEntityKey,
					   int32_t passEntity2Key = -1, bool enforceBudget = true );

	// Extract pending requests for parallel evaluation and deterministically commit results.
	void TakePendingBatch( std::vector<VisCacheRequest> &outBatch );
	void CommitBatch( const std::vector<VisCacheRequest> &batch, const std::vector<VisCacheResult> &results, int32_t frameNum );

	size_t GetPendingCount() const { return pendingRequests.size(); }
	size_t GetEntryCount() const { return entryCount; }
	bool ValidateInvariants() const;
	VisCacheStats GetStats() const;
	void ResetStats();

private:
	struct Entry {
		VisCacheKey	key;
		uint64_t	hash;
		float		fraction;
		int32_t		hitEntityNum;
		int32_t		frameNum;
		int32_t		prev;		// toward MRU head
		int32_t		next;		// toward LRU tail
		uint8_t		visible;
		uint8_t		occupied;
	};

	struct Bucket {
		uint64_t	hash;
		int32_t		entryIndex;	// -1 = empty, -2 = tombstone
	};

	void RebuildBuckets();
	int32_t FindEntry( const VisCacheKey &key, uint64_t hash ) const;
	void InsertBucketNoRebuild( uint64_t hash, int32_t entryIndex );
	void InsertBucket( uint64_t hash, int32_t entryIndex );
	void RemoveBucket( uint64_t hash, int32_t entryIndex );
	void TouchMRU( int32_t entryIndex );
	void UnlinkLRU( int32_t entryIndex );
	void PushFrontMRU( int32_t entryIndex );
	int32_t AllocateEntrySlot();
	bool QueueRequestInternal( const VisCacheRequest &req, uint64_t hash, bool enforceBudget );

	VisCacheConfig				config;
	std::vector<Entry>			entries;
	std::vector<int32_t>		freeSlots;
	std::vector<Bucket>			buckets;
	size_t						bucketMask;
	size_t						entryCount;
	size_t						tombstoneCount;
	int32_t						mruHead;
	int32_t						lruTail;
	int32_t						currentFrame;
	int32_t						budgetUsedThisFrame;

	std::vector<VisCacheRequest> pendingRequests;
	std::vector<uint64_t>		pendingHashes;
	VisCacheStats				stats;
};

// AAS-masked 8x8 horizontal visibility grid centered on a tracked target entity.
// Each bit i (0..63) represents cell (cx = i & 7, cy = i >> 3). Only cells marked
// reachable in aasValidMask are raycast during the parallel perception wave.
struct VisibilityGrid8x8 {
	static const int GRID_DIM = 8;
	static const int GRID_CELLS = 64;

	int32_t		targetEntityNum;
	int32_t		validFrame;
	float		stride;
	VisVec3		center;			// target eye/center position at grid build time
	uint64_t	aasValidMask;	// bit i = 1 if cell i lies in a valid AAS area
	uint64_t	visibleMask;	// bit i = 1 if cell i has clear LOS to center
	uint64_t	evaluatedMask;	// bit i = 1 if cell i was actually evaluated

	VisibilityGrid8x8() {
		Reset();
	}

	void Reset() {
		targetEntityNum = -1;
		validFrame = -1000000;
		stride = 64.0f;
		center = VisVec3();
		aasValidMask = 0ULL;
		visibleMask = 0ULL;
		evaluatedMask = 0ULL;
	}

	bool NeedsRefresh( const VisVec3 &targetCenter, float desiredStride, int32_t frameNum, int32_t ttlFrames ) const;
	VisVec3 CellWorldPos( int cellIndex, float zOffset = 0.0f ) const;
	bool WorldPosToCell( const VisVec3 &pos, int &outCellIndex, float maxZDelta = 96.0f ) const;
	bool QueryPoint( const VisVec3 &viewerPos, int32_t frameNum, int32_t ttlFrames, bool &outVisible, float maxZDelta = 96.0f ) const;
};

struct VisGridCellJob {
	int32_t		gridSlot;
	int32_t		cellIndex;
	int32_t		targetEntityNum;
	VisVec3		from;
	VisVec3		to;
};

class VisibilityGridPool {
public:
	static const int MAX_GRIDS = 16;

	VisibilityGridPool();

	void Clear();
	int32_t AcquireOrFindGrid( int32_t targetEntityNum, int32_t frameNum );
	VisibilityGrid8x8 *FindGrid( int32_t targetEntityNum );
	const VisibilityGrid8x8 *FindGrid( int32_t targetEntityNum ) const;
	VisibilityGrid8x8 *GetGridBySlot( int32_t slot );
	const VisibilityGrid8x8 *GetGridBySlot( int32_t slot ) const;

	// Query across tracked grids for targetEntityNum. Returns true on a valid
	// AAS-masked hit and sets outVisible.
	bool QueryTargetVisibility( int32_t targetEntityNum, const VisVec3 &viewerPos, int32_t frameNum,
								int32_t ttlFrames, bool &outVisible, float maxZDelta = 96.0f );

	uint32_t GetActiveGridCount( int32_t frameNum, int32_t ttlFrames ) const;
	uint64_t GetGridHits() const { return gridHits; }
	uint64_t GetGridMisses() const { return gridMisses; }
	void AddGridEvalCounts( uint64_t evaluated, uint64_t skippedByAAS ) {
		gridCellsEvaluated += evaluated;
		gridCellsSkippedByAAS += skippedByAAS;
	}
	uint64_t GetGridCellsEvaluated() const { return gridCellsEvaluated; }
	uint64_t GetGridCellsSkippedByAAS() const { return gridCellsSkippedByAAS; }
	void ResetStats();

private:
	VisibilityGrid8x8	grids[MAX_GRIDS];
	uint64_t			gridHits;
	uint64_t			gridMisses;
	uint64_t			gridCellsEvaluated;
	uint64_t			gridCellsSkippedByAAS;
};

} // namespace ai
} // namespace openq4

#endif // OPENQ4_AI_VISIBILITY_CACHE_H
