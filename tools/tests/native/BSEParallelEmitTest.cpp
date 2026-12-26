// Standalone native parity & TSan/ASan stress test for two-phase gather/prefix-sum BSE emission (CORE-15).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "src/bse/BSE_ParallelEmit.h"

namespace {

void Check( bool cond, const char *msg ) {
	if ( !cond ) {
		std::fprintf( stderr, "BSEParallelEmitTest FAILED: %s\n", msg );
		std::exit( 1 );
	}
}

struct TestVert {
	float x, y, z;
	float u, v;
	uint32_t color;
};

struct TestParticle {
	bool alive;
	float px, py, pz;
	float size;
	uint32_t color;
	int modelVerts;
	int modelIndexes;
};

void EmitQuadAt( const TestParticle &p, int baseVert, int baseIndex, TestVert *verts, uint32_t *indexes ) {
	verts[baseVert + 0] = { p.px - p.size, p.py, p.pz, 0.0f, 0.0f, p.color };
	verts[baseVert + 1] = { p.px, p.py - p.size, p.pz, 1.0f, 0.0f, p.color };
	verts[baseVert + 2] = { p.px + p.size, p.py, p.pz, 1.0f, 1.0f, p.color };
	verts[baseVert + 3] = { p.px, p.py + p.size, p.pz, 0.0f, 1.0f, p.color };
	indexes[baseIndex + 0] = static_cast<uint32_t>( baseVert + 0 );
	indexes[baseIndex + 1] = static_cast<uint32_t>( baseVert + 1 );
	indexes[baseIndex + 2] = static_cast<uint32_t>( baseVert + 2 );
	indexes[baseIndex + 3] = static_cast<uint32_t>( baseVert + 0 );
	indexes[baseIndex + 4] = static_cast<uint32_t>( baseVert + 2 );
	indexes[baseIndex + 5] = static_cast<uint32_t>( baseVert + 3 );
}

void EmitLinkedAt( const TestParticle &p, int baseVert, int baseIndex, TestVert *verts, uint32_t *indexes ) {
	verts[baseVert + 0] = { p.px, p.py + p.size, p.pz, 0.5f, 0.0f, p.color };
	verts[baseVert + 1] = { p.px, p.py - p.size, p.pz, 0.5f, 1.0f, p.color };
	if ( baseVert > 0 ) {
		indexes[baseIndex + 0] = static_cast<uint32_t>( baseVert - 2 );
		indexes[baseIndex + 1] = static_cast<uint32_t>( baseVert - 1 );
		indexes[baseIndex + 2] = static_cast<uint32_t>( baseVert + 0 );
		indexes[baseIndex + 3] = static_cast<uint32_t>( baseVert - 1 );
		indexes[baseIndex + 4] = static_cast<uint32_t>( baseVert + 1 );
		indexes[baseIndex + 5] = static_cast<uint32_t>( baseVert + 0 );
	}
}

void TestSpriteParityAndTruncation( int count, int maxVerts, int maxIndexes ) {
	std::vector<TestParticle> particles( static_cast<size_t>( count ) );
	for ( int i = 0; i < count; ++i ) {
		particles[i] = {
			( i % 5 ) != 0,
			static_cast<float>( i ) * 1.25f,
			static_cast<float>( i % 17 ) - 8.0f,
			static_cast<float>( i / 17 ) * 0.5f,
			2.0f + static_cast<float>( i % 7 ) * 0.25f,
			0xFF000000u | static_cast<uint32_t>( ( i * 73 ) & 0xFFFFFFu ),
			4,
			6
		};
	}

	// Reference serial emission.
	std::vector<TestVert> refVerts( static_cast<size_t>( maxVerts ) );
	std::vector<uint32_t> refIndexes( static_cast<size_t>( maxIndexes ) );
	int refNumVerts = 0, refNumIndexes = 0, refRendered = 0;
	for ( int i = 0; i < count; ++i ) {
		if ( 4 > maxVerts - refNumVerts || 6 > maxIndexes - refNumIndexes ) {
			break;
		}
		if ( !particles[i].alive ) {
			continue;
		}
		EmitQuadAt( particles[i], refNumVerts, refNumIndexes, refVerts.data(), refIndexes.data() );
		refNumVerts += 4;
		refNumIndexes += 6;
		refRendered++;
	}

	// Two-phase gather/prefix-sum + parallel write.
	std::vector<openq4::bse::ParticleEmitSpan> spans( static_cast<size_t>( count ) );
	const auto totals = openq4::bse::BuildParticleEmitPrefixPlan(
		count, 4, 6, false, maxVerts, maxIndexes,
		[&]( int idx, int, int &v, int &ix ) -> bool {
			if ( !particles[idx].alive ) return false;
			v = 4;
			ix = 6;
			return true;
		},
		spans.data() );

	Check( totals.emittedCount == refRendered, "sprite emitted count parity" );
	Check( totals.totalVerts == refNumVerts, "sprite totalVerts parity" );
	Check( totals.totalIndexes == refNumIndexes, "sprite totalIndexes parity" );

	std::vector<TestVert> parVerts( static_cast<size_t>( maxVerts ) );
	std::vector<uint32_t> parIndexes( static_cast<size_t>( maxIndexes ) );
	constexpr int kWorkers = 8;
	std::vector<std::thread> threads;
	for ( int t = 0; t < kWorkers; ++t ) {
		const int start = ( totals.emittedCount * t ) / kWorkers;
		const int end = ( totals.emittedCount * ( t + 1 ) ) / kWorkers;
		threads.emplace_back( [&, start, end]() {
			for ( int i = start; i < end; ++i ) {
				const auto &span = spans[i];
				EmitQuadAt( particles[span.sourceIndex], span.baseVert, span.baseIndex,
					parVerts.data(), parIndexes.data() );
			}
		} );
	}
	for ( auto &th : threads ) th.join();

	if ( refNumVerts > 0 ) {
		Check( std::memcmp( refVerts.data(), parVerts.data(), static_cast<size_t>( refNumVerts ) * sizeof( TestVert ) ) == 0,
			"sprite vertex buffer must be bit-identical" );
	}
	if ( refNumIndexes > 0 ) {
		Check( std::memcmp( refIndexes.data(), parIndexes.data(), static_cast<size_t>( refNumIndexes ) * sizeof( uint32_t ) ) == 0,
			"sprite index buffer must be bit-identical" );
	}
}

void TestLinkedStripParity( int count, int maxVerts, int maxIndexes ) {
	std::vector<TestParticle> particles( static_cast<size_t>( count ) );
	for ( int i = 0; i < count; ++i ) {
		particles[i] = {
			( i % 7 ) != 3,
			static_cast<float>( i ) * 3.0f,
			std::sin( static_cast<float>( i ) * 0.1f ) * 10.0f,
			0.0f,
			1.5f,
			0xFF123456u + static_cast<uint32_t>( i ),
			2,
			6
		};
	}

	std::vector<TestVert> refVerts( static_cast<size_t>( maxVerts ) );
	std::vector<uint32_t> refIndexes( static_cast<size_t>( maxIndexes ) );
	int refNumVerts = 0, refNumIndexes = 0, refRendered = 0;
	for ( int i = 0; i < count; ++i ) {
		const int reqIdx = ( refNumVerts == 0 ) ? 0 : 6;
		if ( 2 > maxVerts - refNumVerts || reqIdx > maxIndexes - refNumIndexes ) {
			break;
		}
		if ( !particles[i].alive ) {
			continue;
		}
		EmitLinkedAt( particles[i], refNumVerts, refNumIndexes, refVerts.data(), refIndexes.data() );
		if ( refNumVerts > 0 ) {
			refNumIndexes += 6;
		}
		refNumVerts += 2;
		refRendered++;
	}

	std::vector<openq4::bse::ParticleEmitSpan> spans( static_cast<size_t>( count ) );
	const auto totals = openq4::bse::BuildParticleEmitPrefixPlan(
		count, 2, 6, true, maxVerts, maxIndexes,
		[&]( int idx, int runningVerts, int &v, int &ix ) -> bool {
			if ( !particles[idx].alive ) return false;
			v = 2;
			ix = ( runningVerts > 0 ) ? 6 : 0;
			return true;
		},
		spans.data() );

	Check( totals.emittedCount == refRendered, "linked emitted count parity" );
	Check( totals.totalVerts == refNumVerts, "linked totalVerts parity" );
	Check( totals.totalIndexes == refNumIndexes, "linked totalIndexes parity" );

	std::vector<TestVert> parVerts( static_cast<size_t>( maxVerts ) );
	std::vector<uint32_t> parIndexes( static_cast<size_t>( maxIndexes ) );
	constexpr int kWorkers = 8;
	std::vector<std::thread> threads;
	for ( int t = 0; t < kWorkers; ++t ) {
		const int start = ( totals.emittedCount * t ) / kWorkers;
		const int end = ( totals.emittedCount * ( t + 1 ) ) / kWorkers;
		threads.emplace_back( [&, start, end]() {
			for ( int i = start; i < end; ++i ) {
				const auto &span = spans[i];
				EmitLinkedAt( particles[span.sourceIndex], span.baseVert, span.baseIndex,
					parVerts.data(), parIndexes.data() );
			}
		} );
	}
	for ( auto &th : threads ) th.join();

	if ( refNumVerts > 0 ) {
		Check( std::memcmp( refVerts.data(), parVerts.data(), static_cast<size_t>( refNumVerts ) * sizeof( TestVert ) ) == 0,
			"linked vertex buffer must be bit-identical" );
	}
	if ( refNumIndexes > 0 ) {
		Check( std::memcmp( refIndexes.data(), parIndexes.data(), static_cast<size_t>( refNumIndexes ) * sizeof( uint32_t ) ) == 0,
			"linked index buffer must be bit-identical" );
	}
}

void TestVariableSizeModelParity() {
	// Variable per-particle model counts + dead/oversize particles.
	const int counts[][2] = { {12, 18}, {0, 0}, {24, 36}, {100, 150}, {8, 12}, {16, 24} };
	std::vector<openq4::bse::ParticleEmitSpan> spans( 6 );
	const auto totals = openq4::bse::BuildParticleEmitPrefixPlan(
		6, 4, 6, false, 64, 96,
		[&]( int idx, int, int &v, int &ix ) -> bool {
			v = counts[idx][0];
			ix = counts[idx][1];
			return v > 0 && ix > 0;
		},
		spans.data() );
	// Expected: idx 0 (12v,18i), skip idx 1 (0), idx 2 (24v,36i -> 36v,54i),
	// skip idx 3 (100v > remaining 28v), idx 4 (8v,12i -> 44v,66i), idx 5 (16v,24i -> 60v,90i).
	Check( totals.emittedCount == 4, "variable model emittedCount" );
	Check( totals.totalVerts == 60 && totals.totalIndexes == 90, "variable model totals" );
	Check( spans[0].sourceIndex == 0 && spans[0].baseVert == 0 && spans[0].baseIndex == 0, "span 0" );
	Check( spans[1].sourceIndex == 2 && spans[1].baseVert == 12 && spans[1].baseIndex == 18, "span 1" );
	Check( spans[2].sourceIndex == 4 && spans[2].baseVert == 36 && spans[2].baseIndex == 54, "span 2" );
	Check( spans[3].sourceIndex == 5 && spans[3].baseVert == 44 && spans[3].baseIndex == 66, "span 3" );
}

} // namespace

int main() {
	TestSpriteParityAndTruncation( 1, 16, 24 );
	TestSpriteParityAndTruncation( 63, 512, 768 );
	TestSpriteParityAndTruncation( 2048, 8192, 12288 );
	TestSpriteParityAndTruncation( 512, 200, 294 ); // hard capacity truncation mid-batch
	TestLinkedStripParity( 1, 8, 12 );
	TestLinkedStripParity( 512, 2048, 6144 );
	TestLinkedStripParity( 512, 100, 294 ); // linked strip truncation
	TestVariableSizeModelParity();
	std::printf( "BSEParallelEmitTest PASS\n" );
	return 0;
}
