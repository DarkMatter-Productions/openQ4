#include "src/renderer/FilmicToneMapCore.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int gFailures = 0;

void Check( bool cond, const char *label ) {
	if ( !cond ) {
		std::fprintf( stderr, "FAIL: %s\n", label );
		++gFailures;
	}
}

void TestToneMapCurvesMonotonicAndFinite() {
	for ( int linear = 0; linear < 2; ++linear ) {
		for ( int curve = 0; curve < FILMIC_TONEMAP_COUNT; ++curve ) {
			float prev = -1.0f;
			for ( int step = 0; step <= 256; ++step ) {
				const float v = ( step == 0 ) ? 0.0f : ( static_cast<float>( step ) * 0.05f );
				const float in[ 3 ] = { v, v, v };
				float out[ 3 ] = { -1.0f, -1.0f, -1.0f };
				FilmicToneMap_Evaluate( in, linear != 0, curve, 1.0f, 6.0f, 0.5f, 0.0f, 0.35f, 1.0f, out );
				for ( int c = 0; c < 3; ++c ) {
					Check( std::isfinite( out[ c ] ) && out[ c ] >= 0.0f && out[ c ] <= 1.0f,
						"tone-map output finite and in [0, 1]" );
				}
				Check( std::fabs( out[ 0 ] - out[ 1 ] ) < 2e-3f && std::fabs( out[ 1 ] - out[ 2 ] ) < 2e-3f,
					"neutral gray remains achromatic across all filmic curves" );
				Check( out[ 0 ] >= prev - 1e-4f, "tone-map curve monotonic on neutral ramp" );
				prev = out[ 0 ];
			}
			// Negative and extreme inputs must remain finite and clamped.
			const float hostile[ 3 ] = { -5.0f, 1000.0f, 0.0f };
			float out[ 3 ] = { -1.0f, -1.0f, -1.0f };
			FilmicToneMap_Evaluate( hostile, linear != 0, curve, 2.0f, 6.0f, 0.5f, 0.5f, 0.35f, 1.0f, out );
			for ( int c = 0; c < 3; ++c ) {
				Check( std::isfinite( out[ c ] ) && out[ c ] >= 0.0f && out[ c ] <= 1.0f,
					"hostile HDR inputs stay finite and clamped" );
			}
		}
	}
}

void TestAgXAndPBRNeutralHuePreservation() {
	// Saturated HDR primaries (plasma red, bio green, energy blue, fire orange)
	// must retain their dominant channel ordering and desaturate gracefully at
	// very high radiance under both AgX and Khronos PBR Neutral.
	const float stress[][ 3 ] = {
		{ 8.0f, 0.4f, 0.1f },
		{ 0.2f, 8.0f, 0.4f },
		{ 0.2f, 0.6f, 10.0f },
		{ 6.0f, 2.2f, 0.2f }
	};
	for ( int s = 0; s < 4; ++s ) {
		for ( int curve : { static_cast<int>( FILMIC_TONEMAP_AGX ), static_cast<int>( FILMIC_TONEMAP_PBR_NEUTRAL ) } ) {
			float mid[ 3 ], hi[ 3 ];
			const float midIn[ 3 ] = { stress[ s ][ 0 ] * 0.15f, stress[ s ][ 1 ] * 0.15f, stress[ s ][ 2 ] * 0.15f };
			FilmicToneMap_Evaluate( midIn, true, curve, 1.0f, 6.0f, 0.5f, 0.0f, 0.0f, 0.0f, mid );
			FilmicToneMap_Evaluate( stress[ s ], true, curve, 1.0f, 6.0f, 0.5f, 0.0f, 0.0f, 0.0f, hi );
			int domIn = 0;
			if ( stress[ s ][ 1 ] > stress[ s ][ domIn ] ) domIn = 1;
			if ( stress[ s ][ 2 ] > stress[ s ][ domIn ] ) domIn = 2;
			int domHi = 0;
			if ( hi[ 1 ] > hi[ domHi ] ) domHi = 1;
			if ( hi[ 2 ] > hi[ domHi ] ) domHi = 2;
			Check( domHi == domIn, "AgX and PBR Neutral preserve dominant hue channel at HDR peaks" );

			// At extreme HDR peaks, both AgX and PBR Neutral desaturate smoothly
			// (non-dominant channels lift toward white rather than staying pinned at 0).
			const float minHi = std::min( hi[ 0 ], std::min( hi[ 1 ], hi[ 2 ] ) );
			Check( minHi > 0.10f, "AgX and PBR Neutral smoothly desaturate extreme HDR peaks" );
		}
	}

	// Overbright headroom must leave <= 1.0 untouched and lift > 1.0 peaks.
	const float subOne[ 3 ] = { 0.4f, 0.3f, 0.2f };
	float a[ 3 ], b[ 3 ];
	FilmicToneMap_Evaluate( subOne, false, FILMIC_TONEMAP_AGX, 1.0f, 6.0f, 0.5f, 0.0f, 0.0f, 0.0f, a );
	FilmicToneMap_Evaluate( subOne, false, FILMIC_TONEMAP_AGX, 1.0f, 6.0f, 0.5f, 0.8f, 0.0f, 0.0f, b );
	Check( std::fabs( a[ 0 ] - b[ 0 ] ) < 1e-6f && std::fabs( a[ 1 ] - b[ 1 ] ) < 1e-6f && std::fabs( a[ 2 ] - b[ 2 ] ) < 1e-6f,
		"overbright headroom leaves <= 1.0 colors unchanged" );

	const float overOne[ 3 ] = { 2.0f, 1.0f, 0.5f };
	FilmicToneMap_Evaluate( overOne, false, FILMIC_TONEMAP_STOCK, 1.0f, 6.0f, 0.5f, 0.0f, 0.0f, 0.0f, a );
	FilmicToneMap_Evaluate( overOne, false, FILMIC_TONEMAP_STOCK, 1.0f, 6.0f, 0.5f, 0.8f, 0.0f, 0.0f, b );
	Check( b[ 0 ] > a[ 0 ] + 0.01f, "overbright headroom lifts peaks above 1.0" );
}

void TestHDRExpansionKnee() {
	Check( std::fabs( FilmicToneMap_HDRExpansionKnee( FILMIC_TONEMAP_STOCK, 0.5f ) - 0.5f ) < 1e-6f,
		"VK-08 expansion knee stays exactly 0.5 for Stock default" );
	for ( int curve = 0; curve < FILMIC_TONEMAP_COUNT; ++curve ) {
		const float k = FilmicToneMap_HDRExpansionKnee( curve, 0.5f );
		Check( k >= 0.45f && k <= 0.90f, "VK-08 expansion knee bounded for every curve" );
	}
}

void TestScotopicAdaptation() {
	Check( HDRExposure_ScotopicFactor( 0.5f, 0.12f ) == 0.0f, "bright photopic scene has zero scotopic factor" );
	Check( HDRExposure_ScotopicFactor( 0.005f, 0.12f ) == 1.0f, "deep dark interior reaches full scotopic factor" );
	float prev = 1.0f;
	for ( int i = 0; i <= 40; ++i ) {
		const float lum = static_cast<float>( i ) * 0.005f;
		const float f = HDRExposure_ScotopicFactor( lum, 0.12f );
		Check( f >= 0.0f && f <= 1.0f && f <= prev + 1e-6f, "scotopic factor decreases monotonically with luminance" );
		prev = f;
	}

	// Dark saturated warm color should cool/desaturate under scotopic mode,
	// whereas a bright sunlit pixel must remain completely unchanged.
	float darkWarm[ 3 ] = { 0.10f, 0.04f, 0.02f };
	const float zeroNoise[ 3 ] = { 0.0f, 0.0f, 0.0f };
	FilmicToneMap_ApplyScotopic( darkWarm, 0.6f, 0.0f, zeroNoise );
	Check( darkWarm[ 2 ] > 0.02f && darkWarm[ 0 ] < 0.10f, "scotopic mode applies cool Purkinje desaturation in dark tones" );

	float brightColor[ 3 ] = { 0.85f, 0.45f, 0.20f };
	FilmicToneMap_ApplyScotopic( brightColor, 1.0f, 0.05f, zeroNoise );
	Check( std::fabs( brightColor[ 0 ] - 0.85f ) < 1e-6f
			&& std::fabs( brightColor[ 1 ] - 0.45f ) < 1e-6f
			&& std::fabs( brightColor[ 2 ] - 0.20f ) < 1e-6f,
		"scotopic cues leave bright photopic pixels untouched" );
}

void TestColorGradeLutBakeAndSample() {
	// Identity custom LUT must reproduce the entire RGB cube within <= 1/255.
	filmicColorGradeParams_t identity = {};
	identity.preset = FILMIC_LUT_CUSTOM;
	identity.blendMode = FILMIC_LUT_BLEND_NORMAL;
	identity.blackLevel = 0.0f;
	identity.shadows[ 0 ] = identity.shadows[ 1 ] = identity.shadows[ 2 ] = 1.0f;
	identity.midtones[ 0 ] = identity.midtones[ 1 ] = identity.midtones[ 2 ] = 1.0f;
	identity.highlights[ 0 ] = identity.highlights[ 1 ] = identity.highlights[ 2 ] = 1.0f;

	std::vector<uint8_t> lutBytes;
	FilmicToneMap_BakeColorGradeLutRGBA8( identity, lutBytes );
	Check( lutBytes.size() == static_cast<size_t>( OPENQ4_COLOR_GRADE_LUT_BYTES ), "LUT byte size is 256x16x4" );

	float maxErr = 0.0f;
	for ( int b = 0; b <= 10; ++b ) {
		for ( int g = 0; g <= 10; ++g ) {
			for ( int r = 0; r <= 10; ++r ) {
				const float in[ 3 ] = { r * 0.1f, g * 0.1f, b * 0.1f };
				float out[ 3 ];
				FilmicToneMap_SampleLutRGBA8( lutBytes, in, out );
				for ( int c = 0; c < 3; ++c ) {
					const float err = std::fabs( out[ c ] - in[ c ] );
					if ( err > maxErr ) maxErr = err;
				}
			}
		}
	}
	Check( maxErr <= ( 1.0f / 255.0f ) + 1e-5f, "identity 3D LUT reproduces RGB cube within 1 LSB" );

	// Every built-in preset must bake deterministically and produce distinct,
	// valid color transforms, and blackLevel lift must lift (0,0,0).
	std::vector<std::vector<uint8_t>> presetTables( FILMIC_LUT_PRESET_COUNT );
	for ( int p = FILMIC_LUT_CUSTOM; p < FILMIC_LUT_PRESET_COUNT; ++p ) {
		filmicColorGradeParams_t params = identity;
		params.preset = p;
		FilmicToneMap_BakeColorGradeLutRGBA8( params, presetTables[ p ] );
		std::vector<uint8_t> repeat;
		FilmicToneMap_BakeColorGradeLutRGBA8( params, repeat );
		Check( presetTables[ p ] == repeat, "LUT baking is deterministic" );
		if ( p > FILMIC_LUT_CUSTOM ) {
			Check( presetTables[ p ] != presetTables[ FILMIC_LUT_CUSTOM ], "preset LUT differs from identity" );
		}
	}

	// Custom 3-band tint + black lift + Soft Light / Overlay blend modes.
	filmicColorGradeParams_t custom = identity;
	custom.blackLevel = 0.05f;
	custom.shadows[ 2 ] = 1.25f;
	custom.highlights[ 0 ] = 1.15f;
	custom.blendMode = FILMIC_LUT_BLEND_SOFT_LIGHT;
	std::vector<uint8_t> customBytes;
	FilmicToneMap_BakeColorGradeLutRGBA8( custom, customBytes );
	const float black[ 3 ] = { 0.0f, 0.0f, 0.0f };
	float blackOut[ 3 ];
	FilmicToneMap_SampleLutRGBA8( customBytes, black, blackOut );
	// Soft light on base=0 yields 0, while Normal blend lifts black to ~0.05.
	Check( blackOut[ 0 ] <= 0.01f, "Soft Light preserves zero black" );
	custom.blendMode = FILMIC_LUT_BLEND_NORMAL;
	FilmicToneMap_BakeColorGradeLutRGBA8( custom, customBytes );
	FilmicToneMap_SampleLutRGBA8( customBytes, black, blackOut );
	Check( std::fabs( blackOut[ 0 ] - 0.05f ) < 0.01f, "Normal blend blackLevel lifts black floor cleanly" );

	// RGB triplet parser handles valid and malformed input safely.
	float rgb[ 3 ];
	FilmicToneMap_ParseRGBTriplet( "0.85 1.0 1.2", rgb );
	Check( std::fabs( rgb[ 0 ] - 0.85f ) < 1e-5f && std::fabs( rgb[ 1 ] - 1.0f ) < 1e-5f
			&& std::fabs( rgb[ 2 ] - 1.2f ) < 1e-5f, "RGB triplet parser decodes valid triplet" );
	FilmicToneMap_ParseRGBTriplet( "not_a_number", rgb );
	Check( rgb[ 0 ] == 1.0f && rgb[ 1 ] == 1.0f && rgb[ 2 ] == 1.0f, "RGB triplet parser falls back to 1,1,1 on invalid input" );
}

} // namespace

int main() {
	TestToneMapCurvesMonotonicAndFinite();
	TestAgXAndPBRNeutralHuePreservation();
	TestHDRExpansionKnee();
	TestScotopicAdaptation();
	TestColorGradeLutBakeAndSample();
	if ( gFailures != 0 ) {
		std::fprintf( stderr, "FilmicToneMapCoreTest: %d failure(s)\n", gFailures );
		return 1;
	}
	std::printf( "FilmicToneMapCoreTest: all checks passed\n" );
	return 0;
}
