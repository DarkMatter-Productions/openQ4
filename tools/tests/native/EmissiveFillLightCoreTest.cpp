#include "src/renderer/EmissiveFillLightCore.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int g_failures = 0;

#define CHECK( cond, msg ) do { \
	if ( !( cond ) ) { \
		std::fprintf( stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg ); \
		g_failures++; \
	} \
} while ( 0 )

static uint16_t PackRgb565( int r5, int g6, int b5 ) {
	return static_cast<uint16_t>( ( ( r5 & 31 ) << 11 ) | ( ( g6 & 63 ) << 5 ) | ( b5 & 31 ) );
}

static void TestImageSummaries() {
	// 1. Mostly black 16x16 texture with a 10% bright cyan strip
	std::vector<unsigned char> rgba( 16 * 16 * 4, 0 );
	for ( int y = 0; y < 16; ++y ) {
		for ( int x = 0; x < 16; ++x ) {
			const size_t off = static_cast<size_t>( ( y * 16 + x ) * 4 );
			rgba[off + 3] = 255;
			if ( y == 7 || y == 8 ) { // 32/256 = 12.5% bright cyan
				rgba[off + 0] = 20;
				rgba[off + 1] = 220;
				rgba[off + 2] = 255;
			}
		}
	}
	openq4::EmissiveImageSummary_t sum;
	openq4::EmissiveFill_ComputeRgba8Summary( rgba.data(), 16, 16, sum );
	CHECK( sum.valid, "RGBA8 summary should be valid" );
	CHECK( std::fabs( sum.coverage - 0.125f ) < 0.01f, "RGBA8 coverage should match 12.5% strip" );
	CHECK( sum.brightRgb[2] > 0.9f && sum.brightRgb[1] > 0.8f && sum.brightRgb[0] < 0.12f,
		"RGBA8 brightRgb should preserve vivid cyan hue" );
	CHECK( sum.avgRgb[2] < 0.2f && sum.avgRgb[2] > 0.08f,
		"RGBA8 avgRgb should reflect sparse coverage flux" );

	// 2. DXT1 opaque 4-color block (orange) + DXT1 punchthrough block
	unsigned char dxt1[8];
	const uint16_t orange0 = PackRgb565( 31, 32, 0 );
	const uint16_t orange1 = PackRgb565( 24, 16, 0 );
	dxt1[0] = static_cast<unsigned char>( orange0 & 0xFF );
	dxt1[1] = static_cast<unsigned char>( ( orange0 >> 8 ) & 0xFF );
	dxt1[2] = static_cast<unsigned char>( orange1 & 0xFF );
	dxt1[3] = static_cast<unsigned char>( ( orange1 >> 8 ) & 0xFF );
	dxt1[4] = dxt1[5] = dxt1[6] = dxt1[7] = 0x00; // all index 0 -> c0
	openq4::EmissiveImageSummary_t dxt1Sum;
	openq4::EmissiveFill_ComputeDxt1Summary( dxt1, 4, 4, 8, dxt1Sum );
	CHECK( dxt1Sum.valid, "DXT1 summary should be valid" );
	CHECK( dxt1Sum.brightRgb[0] > 0.95f && dxt1Sum.brightRgb[1] > 0.45f && dxt1Sum.brightRgb[2] < 0.05f,
		"DXT1 orange color decode mismatch" );

	// 3. DXT5 block with 50% alpha and green endpoints
	unsigned char dxt5[16];
	std::memset( dxt5, 0, sizeof( dxt5 ) );
	dxt5[0] = 128; // a0 = 0.5
	dxt5[1] = 128; // a1 = 0.5
	const uint16_t green = PackRgb565( 0, 63, 0 );
	dxt5[8] = static_cast<unsigned char>( green & 0xFF );
	dxt5[9] = static_cast<unsigned char>( ( green >> 8 ) & 0xFF );
	dxt5[10] = static_cast<unsigned char>( green & 0xFF );
	dxt5[11] = static_cast<unsigned char>( ( green >> 8 ) & 0xFF );
	openq4::EmissiveImageSummary_t dxt5Sum;
	openq4::EmissiveFill_ComputeDxt5Summary( dxt5, 4, 4, 16, dxt5Sum );
	CHECK( dxt5Sum.valid, "DXT5 summary should be valid" );
	CHECK( std::fabs( dxt5Sum.avgAlpha - 0.5f ) < 0.02f, "DXT5 alpha decode should match 0.5" );
	CHECK( dxt5Sum.brightRgb[1] > 0.95f && dxt5Sum.brightRgb[0] < 0.02f && dxt5Sum.brightRgb[2] < 0.02f,
		"DXT5 green color decode mismatch" );

	// 4. Bounds/null guards
	openq4::EmissiveImageSummary_t badSum;
	openq4::EmissiveFill_ComputeDxt5Summary( dxt5, 4, 4, 8, badSum );
	CHECK( !badSum.valid, "Truncated DXT5 payload must produce invalid summary" );
	openq4::EmissiveFill_ComputeRgba8Summary( nullptr, 16, 16, badSum );
	CHECK( !badSum.valid, "Null RGBA8 pointer must produce invalid summary" );
}

static void TestColorShaping() {
	// Soft-knee overbright compression (stock console rgb 9)
	const float overbright[3] = { 9.0f, 3.0f, 0.5f };
	float shaped[3] = {};
	const float luma = openq4::EmissiveFill_ShapeColor( overbright, 0.5f, 1.0f, 1.25f, shaped );
	CHECK( luma > 0.1f && shaped[0] <= 1.25f, "Overbright emitter must stay below channel cap" );
	CHECK( shaped[0] > shaped[1] && shaped[1] > shaped[2], "Overbright compression must preserve hue order" );

	// Saturation = 0 produces neutral gray
	float gray[3] = {};
	const float raw[3] = { 1.0f, 0.3f, 0.1f };
	const float grayLuma = openq4::EmissiveFill_ShapeColor( raw, 0.8f, 0.0f, 1.25f, gray );
	CHECK( grayLuma > 0.05f, "Desaturated emitter should remain lit" );
	CHECK( std::fabs( gray[0] - gray[1] ) < 1e-4f && std::fabs( gray[1] - gray[2] ) < 1e-4f,
		"Saturation=0 must produce exact grayscale" );

	// Saturation > 1 increases chromatic spread while preserving Rec.709 luminance
	float sat1[3] = {}, satHigh[3] = {};
	const float l1 = openq4::EmissiveFill_ShapeColor( raw, 0.6f, 1.0f, 2.0f, sat1 );
	const float l2 = openq4::EmissiveFill_ShapeColor( raw, 0.6f, 1.6f, 2.0f, satHigh );
	CHECK( std::fabs( l1 - l2 ) < 1e-3f, "Saturation scaling should preserve luminance when unclipped" );
	CHECK( ( satHigh[0] - satHigh[2] ) > ( sat1[0] - sat1[2] ), "Higher saturation should widen channel spread" );

	// Dim/off emitter rejected cleanly
	const float dim[3] = { 0.002f, 0.002f, 0.002f };
	CHECK( openq4::EmissiveFill_ShapeColor( dim, 0.5f, 1.0f, 1.25f, shaped ) == 0.0f,
		"Sub-threshold dim emitter should reject cleanly" );
}

static void TestLookupTextures() {
	// Projection texture: exact zero border for TR_CLAMP_TO_ZERO, bright soft center
	const int ps = openq4::EMISSIVE_FILL_PROJ_TEX_SIZE;
	std::vector<unsigned char> proj( static_cast<size_t>( ps * ps * 4 ), 99 );
	openq4::EmissiveFill_GenerateProjectionTexture( proj.data(), ps );
	for ( int i = 0; i < ps; ++i ) {
		CHECK( proj[static_cast<size_t>( i * 4 )] == 0, "Top projection border must be 0" );
		CHECK( proj[static_cast<size_t>( ( ( ps - 1 ) * ps + i ) * 4 )] == 0, "Bottom projection border must be 0" );
		CHECK( proj[static_cast<size_t>( ( i * ps ) * 4 )] == 0, "Left projection border must be 0" );
		CHECK( proj[static_cast<size_t>( ( i * ps + ( ps - 1 ) ) * 4 )] == 0, "Right projection border must be 0" );
	}
	const unsigned char centerVal = proj[static_cast<size_t>( ( ( ps / 2 ) * ps + ( ps / 2 ) ) * 4 )];
	const unsigned char midVal = proj[static_cast<size_t>( ( ( ps / 2 ) * ps + ( ps / 4 ) ) * 4 )];
	CHECK( centerVal >= 250, "Projection center must be near peak brightness" );
	CHECK( midVal > 20 && midVal < centerVal, "Projection must taper smoothly from center to rim" );

	// Falloff texture: exact zero borders + exponent monotonic steepening
	const int fw = openq4::EMISSIVE_FILL_FALLOFF_TEX_WIDTH;
	const int fh = openq4::EMISSIVE_FILL_FALLOFF_TEX_HEIGHT;
	std::vector<unsigned char> falloff1( static_cast<size_t>( fw * fh * 4 ), 99 );
	std::vector<unsigned char> falloff3( static_cast<size_t>( fw * fh * 4 ), 99 );
	openq4::EmissiveFill_GenerateFalloffTexture( falloff1.data(), fw, fh, 1.0f );
	openq4::EmissiveFill_GenerateFalloffTexture( falloff3.data(), fw, fh, 3.0f );
	const int midY = fh / 2;
	CHECK( falloff1[static_cast<size_t>( ( midY * fw + 0 ) * 4 )] == 0, "Falloff x=0 border must be 0 (no behind-wall bleed)" );
	CHECK( falloff1[static_cast<size_t>( ( midY * fw + ( fw - 1 ) ) * 4 )] == 0, "Falloff x=max border must be 0" );
	CHECK( falloff1[static_cast<size_t>( ( 0 * fw + 16 ) * 4 )] == 0, "Falloff y=0 border must be 0" );
	CHECK( falloff1[static_cast<size_t>( ( ( fh - 1 ) * fw + 16 ) * 4 )] == 0, "Falloff y=max border must be 0" );
	const unsigned char nearPeak = falloff1[static_cast<size_t>( ( midY * fw + 8 ) * 4 )];
	const unsigned char midExp1 = falloff1[static_cast<size_t>( ( midY * fw + fw / 2 ) * 4 )];
	const unsigned char midExp3 = falloff3[static_cast<size_t>( ( midY * fw + fw / 2 ) * 4 )];
	CHECK( nearPeak >= 230, "Falloff near emitter plane should be bright" );
	CHECK( midExp3 < midExp1 && midExp1 < nearPeak, "Higher falloff exponent must decay strictly faster" );
}

static void TestTriangleClusteringOppositeWalls() {
	// Simulate a .proc area mesh containing two opposing wall light panels:
	// Panel A on x = -100 facing +X (e2 x e1 = +X)
	// Panel B on x = +100 facing -X (e2 x e1 = -X)
	openq4::EmissiveTriangleSample_t tris[4];
	// Panel A: 2 tris forming a 32x32 quad on x=-100 facing +X
	// v0=(-100,0,0), v1=(-100,0,32), v2=(-100,32,32) -> e1=(0,0,32), e2=(0,32,32), e2xe1=(+1024,0,0)
	tris[0] = { { -100, 0, 0 }, { -100, 0, 32 }, { -100, 32, 32 } };
	tris[1] = { { -100, 0, 0 }, { -100, 32, 32 }, { -100, 32, 0 } };
	// Panel B: 2 tris forming a 32x32 quad on x=+100 facing -X
	// v0=(+100,0,0), v1=(+100,32,32), v2=(+100,0,32) -> e1=(0,32,32), e2=(0,0,32), e2xe1=(-1024,0,0)
	tris[2] = { { 100, 0, 0 }, { 100, 32, 32 }, { 100, 0, 32 } };
	tris[3] = { { 100, 0, 0 }, { 100, 32, 0 }, { 100, 32, 32 } };

	openq4::EmissiveSurfaceCluster_t clusters[8];
	const int n = openq4::EmissiveFill_ClusterTriangles( tris, 4, 48.0f, 0.707f, clusters, 8 );
	CHECK( n == 2, "Opposing wall panels must split into 2 distinct clusters" );
	if ( n == 2 ) {
		CHECK( std::fabs( clusters[0].center[0] + 100.0f ) < 0.1f && clusters[0].normal[0] > 0.99f,
			"Panel A cluster should sit at x=-100 facing +X" );
		CHECK( std::fabs( clusters[1].center[0] - 100.0f ) < 0.1f && clusters[1].normal[0] < -0.99f,
			"Panel B cluster should sit at x=+100 facing -X" );
		CHECK( std::fabs( clusters[0].surfaceArea - 1024.0f ) < 1.0f, "Panel A area should equal 32x32=1024" );
	}
}

static void TestMergeRankAndProjectedBounds() {
	// 1. Overlapping GUI + console bezel merge into one GUI candidate; weapon stays separate
	openq4::EmissiveFillCandidate_t cands[3];
	std::memset( cands, 0, sizeof( cands ) );
	cands[0].center[0] = 100.0f; cands[0].normal[0] = 1.0f; cands[0].up[2] = 1.0f; cands[0].right[1] = 1.0f;
	cands[0].halfWidth = 16.0f; cands[0].halfHeight = 12.0f; cands[0].surfaceArea = 768.0f;
	cands[0].rawRgb[0] = 0.2f; cands[0].rawRgb[1] = 0.8f; cands[0].rawRgb[2] = 1.0f;
	cands[0].areaNum = 2; cands[0].category = openq4::EMISSIVE_FILL_CAT_GUI; cands[0].distanceToCamera = 90.0f; cands[0].fadeFactor = 1.0f;

	cands[1] = cands[0];
	cands[1].center[0] = 104.0f; cands[1].center[1] = 8.0f;
	cands[1].category = openq4::EMISSIVE_FILL_CAT_SURFACE;

	cands[2] = cands[0];
	cands[2].center[0] = 102.0f;
	cands[2].category = openq4::EMISSIVE_FILL_CAT_WEAPON;

	const int merged = openq4::EmissiveFill_MergeCandidates( cands, 3, 32.0f, 0.70f );
	CHECK( merged == 2, "GUI + adjacent bezel must merge while weapon stays distinct" );
	CHECK( cands[0].category == openq4::EMISSIVE_FILL_CAT_GUI, "Merged console keeps GUI category" );
	CHECK( cands[1].category == openq4::EMISSIVE_FILL_CAT_WEAPON, "Weapon emitter remains separate" );

	// 2. Distance fade & existing light dampening
	CHECK( openq4::EmissiveFill_DistanceFade( 200.0f, 768.0f ) == 1.0f, "Near emitter has full fade" );
	const float midFade = openq4::EmissiveFill_DistanceFade( 650.0f, 768.0f );
	CHECK( midFade > 0.0f && midFade < 1.0f, "Outer-30% emitter fades smoothly" );
	CHECK( openq4::EmissiveFill_DistanceFade( 800.0f, 768.0f ) == 0.0f, "Beyond maxDist fades to 0" );
	CHECK( openq4::EmissiveFill_ExistingLightDampening( 8.0f, 1.0f ) < 0.5f, "Coincident bright map light dampens fill" );
	CHECK( openq4::EmissiveFill_ExistingLightDampening( 64.0f, 1.0f ) == 1.0f, "Distant map light leaves fill at 1.0" );

	// 3. Projected frustum parameters & facing-wall reach clamp
	openq4::EmissiveFillProjectedParams_t projOpen, projWalled, projWide;
	CHECK( openq4::EmissiveFill_BuildProjectedLightParams( cands[0], 128.0f, 90.0f, -1.0f, projOpen ),
		"Open projected light params should succeed" );
	CHECK( openq4::EmissiveFill_BuildProjectedLightParams( cands[0], 128.0f, 90.0f, 40.0f, projWalled ),
		"Wall-clamped projected light params should succeed" );
	CHECK( openq4::EmissiveFill_BuildProjectedLightParams( cands[0], 128.0f, 135.0f, -1.0f, projWide ),
		"Wide-cone projected light params should succeed" );

	CHECK( projOpen.apex[0] < cands[0].center[0], "Virtual apex must sit behind panel along -normal" );
	CHECK( projOpen.globalLightOrigin[0] > cands[0].center[0], "globalLightOrigin must sit in front of panel along +normal" );
	CHECK( projWalled.effectiveReach <= 44.0f && projWalled.effectiveReach < projOpen.effectiveReach,
		"Facing wall trace at 40 units must clamp reach tightly to prevent bleed through opposite wall" );
	CHECK( openq4::EmissiveFill_ExistingLightDampening( 32.0f, 1.0f, 48.0f ) < 0.95f,
		"Surface dampening at 48-unit radius must attenuate nearby fixture lights" );
	CHECK( std::fabs( openq4::EmissiveFill_ExistingLightDampening( 32.0f, 1.0f, 24.0f ) - 1.0f ) < 1e-4f,
		"GUI dampening at 24-unit radius must not suppress screens 32 units from room lights" );
	const float narrowSpan = std::sqrt( projOpen.right[0]*projOpen.right[0] + projOpen.right[1]*projOpen.right[1] + projOpen.right[2]*projOpen.right[2] );
	const float wideSpan = std::sqrt( projWide.right[0]*projWide.right[0] + projWide.right[1]*projWide.right[1] + projWide.right[2]*projWide.right[2] );
	CHECK( wideSpan > narrowSpan * 1.4f, "Wider cone spread must widen projected frustum extents" );

	// 4. Budget ranking cap + slot boundary attenuation
	openq4::EmissiveFillCandidate_t pool[12];
	for ( int i = 0; i < 12; ++i ) {
		pool[i] = cands[0];
		pool[i].center[0] = static_cast<float>( i * 40 );
		pool[i].distanceToCamera = 50.0f + static_cast<float>( i * 35 );
		pool[i].fadeFactor = 1.0f;
	}
	const int kept = openq4::EmissiveFill_RankAndSelect( pool, 12, 2, 4 );
	CHECK( kept == 4, "Budget cap must keep at most maxLights=4" );
	CHECK( pool[0].score >= pool[1].score && pool[1].score >= pool[2].score && pool[2].score >= pool[3].score,
		"Ranked lights must be sorted descending by score" );
	CHECK( pool[3].fadeFactor < 1.0f, "Tail slot near runner-up score should receive smooth boundary fade" );
}

int main() {
	TestImageSummaries();
	TestColorShaping();
	TestLookupTextures();
	TestTriangleClusteringOppositeWalls();
	TestMergeRankAndProjectedBounds();
	if ( g_failures != 0 ) {
		std::fprintf( stderr, "EmissiveFillLightCoreTest: %d failure(s)\n", g_failures );
		return 1;
	}
	std::printf( "EmissiveFillLightCoreTest: all checks passed\n" );
	return 0;
}
