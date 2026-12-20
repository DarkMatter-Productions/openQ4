/*
===========================================================================

openQ4 GPL Source Code
Copyright (C) 2026 DarkMatter Productions

This file is part of the openQ4 GPL Source Code.

openQ4 is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

===========================================================================
*/

#ifndef __RENDERER_FILMIC_TONEMAP_CORE_H__
#define __RENDERER_FILMIC_TONEMAP_CORE_H__

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "BlueNoiseCore.h"
#include "HDRExposureCore.h"

// Shared clean-room filmic tone-mapping curves (REN-27), scotopic low-light
// eye-adaptation cues, CPU-baked 3D-in-2D color-grading strip LUTs, and
// triangular-PDF blue-noise output dithering (REN-15) for OpenGL and Vulkan.
//
// Zero external dependencies so native unit tests verify every curve, LUT
// baker, and dither invariant directly against the GLSL shaders.

enum filmicToneMapCurve_t {
	FILMIC_TONEMAP_STOCK = 0,       // Unchanged stock rational shoulder / linear ACES
	FILMIC_TONEMAP_ACES = 1,        // Narkowicz ACES filmic fit in linear light
	FILMIC_TONEMAP_AGX = 2,         // AgX inset + log2 + 6th-order sigmoid + outset
	FILMIC_TONEMAP_PBR_NEUTRAL = 3, // Khronos PBR Neutral hue-preserving shoulder
	FILMIC_TONEMAP_REINHARD = 4,    // Extended Reinhard with white point
	FILMIC_TONEMAP_COUNT = 5
};

enum filmicColorGradePreset_t {
	FILMIC_LUT_OFF = 0,
	FILMIC_LUT_CUSTOM = 1,
	FILMIC_LUT_STROGG_STEEL = 2,    // Cool cyan-steel shadows, crisp amber highlights
	FILMIC_LUT_MARINE_AMBER = 3,    // Deep charcoal shadows, warm tungsten midtones
	FILMIC_LUT_CINEMA_FILMIC = 4,   // Lifted cinema blacks with gentle S-curve contrast
	FILMIC_LUT_BLEACH_BYPASS = 5,   // High-contrast desaturated industrial grit
	FILMIC_LUT_PRESET_COUNT = 6
};

enum filmicLutBlendMode_t {
	FILMIC_LUT_BLEND_NORMAL = 0,
	FILMIC_LUT_BLEND_SOFT_LIGHT = 1,
	FILMIC_LUT_BLEND_OVERLAY = 2,
	FILMIC_LUT_BLEND_COUNT = 3
};

static const int OPENQ4_COLOR_GRADE_LUT_SIZE = 16;
static const int OPENQ4_COLOR_GRADE_LUT_WIDTH = OPENQ4_COLOR_GRADE_LUT_SIZE * OPENQ4_COLOR_GRADE_LUT_SIZE; // 256
static const int OPENQ4_COLOR_GRADE_LUT_HEIGHT = OPENQ4_COLOR_GRADE_LUT_SIZE;                               // 16
static const int OPENQ4_COLOR_GRADE_LUT_BYTES = OPENQ4_COLOR_GRADE_LUT_WIDTH * OPENQ4_COLOR_GRADE_LUT_HEIGHT * 4;

struct filmicColorGradeParams_t {
	int   preset;           // filmicColorGradePreset_t
	int   blendMode;        // filmicLutBlendMode_t
	float blackLevel;       // [-0.1, 0.15]
	float shadows[ 3 ];     // RGB 3-band shadow tint (1,1,1 = neutral)
	float midtones[ 3 ];    // RGB 3-band midtone tint (1,1,1 = neutral)
	float highlights[ 3 ];  // RGB 3-band highlight tint (1,1,1 = neutral)
};

static inline float FilmicToneMap_Clamp( float v, float lo, float hi ) {
	return v < lo ? lo : ( v > hi ? hi : v );
}

static inline float FilmicToneMap_MinF( float a, float b ) {
	return a < b ? a : b;
}

static inline float FilmicToneMap_MaxF( float a, float b ) {
	return a > b ? a : b;
}

static inline int FilmicToneMap_MinI( int a, int b ) {
	return a < b ? a : b;
}

static inline int FilmicToneMap_ClampCurve( int curve ) {
	if ( curve < 0 ) {
		return FILMIC_TONEMAP_STOCK;
	}
	if ( curve >= FILMIC_TONEMAP_COUNT ) {
		return FILMIC_TONEMAP_COUNT - 1;
	}
	return curve;
}

static inline const char *FilmicToneMap_CurveName( int curve ) {
	switch ( FilmicToneMap_ClampCurve( curve ) ) {
	case FILMIC_TONEMAP_STOCK:       return "stock";
	case FILMIC_TONEMAP_ACES:        return "aces";
	case FILMIC_TONEMAP_AGX:         return "agx";
	case FILMIC_TONEMAP_PBR_NEUTRAL: return "pbr_neutral";
	case FILMIC_TONEMAP_REINHARD:    return "reinhard";
	default:                         return "stock";
	}
}

static inline const char *FilmicToneMap_LutPresetName( int preset ) {
	switch ( preset ) {
	case FILMIC_LUT_OFF:           return "off";
	case FILMIC_LUT_CUSTOM:        return "custom";
	case FILMIC_LUT_STROGG_STEEL:  return "strogg_steel";
	case FILMIC_LUT_MARINE_AMBER:  return "marine_amber";
	case FILMIC_LUT_CINEMA_FILMIC: return "cinema_filmic";
	case FILMIC_LUT_BLEACH_BYPASS: return "bleach_bypass";
	default:                       return "off";
	}
}

static inline float FilmicToneMap_Smoothstep( float edge0, float edge1, float x ) {
	if ( edge1 <= edge0 ) {
		return x >= edge1 ? 1.0f : 0.0f;
	}
	const float t = FilmicToneMap_Clamp( ( x - edge0 ) / ( edge1 - edge0 ), 0.0f, 1.0f );
	return t * t * ( 3.0f - 2.0f * t );
}

static inline float FilmicToneMap_Luma709( const float c[ 3 ] ) {
	return c[ 0 ] * 0.2126f + c[ 1 ] * 0.7152f + c[ 2 ] * 0.0722f;
}

static inline float FilmicToneMap_LinearToSRGBScalar( float c ) {
	const float clamped = FilmicToneMap_Clamp( c, 0.0f, 1.0f );
	if ( clamped < 0.0031308f ) {
		return clamped * 12.92f;
	}
	return 1.055f * std::pow( clamped, 1.0f / 2.4f ) - 0.055f;
}

static inline float FilmicToneMap_PerceptualToLinearScalar( float c ) {
	return c > 0.0f ? std::pow( c, 2.2f ) : 0.0f;
}

static inline float FilmicToneMap_LinearToPerceptualScalar( float c ) {
	const float clamped = FilmicToneMap_Clamp( c, 0.0f, 1.0f );
	return clamped > 0.0f ? std::pow( clamped, 1.0f / 2.2f ) : 0.0f;
}

// Encoded SDR knee passed to VK-08 hdr_output.frag so HDR10/scRGB highlight
// expansion starts at the active tone-mapping curve's shoulder. Returns exact
// 0.5f for Stock at default highlightKnee=0.5f so VK-08 stays bit-identical.
static inline float FilmicToneMap_HDRExpansionKnee( int curve, float highlightKnee ) {
	const float knee = FilmicToneMap_Clamp( highlightKnee, 0.1f, 0.95f );
	switch ( FilmicToneMap_ClampCurve( curve ) ) {
	case FILMIC_TONEMAP_STOCK:
		return knee;
	case FILMIC_TONEMAP_ACES:
		return 0.55f;
	case FILMIC_TONEMAP_AGX:
		return 0.56f;
	case FILMIC_TONEMAP_PBR_NEUTRAL: {
		const float linearStart = FilmicToneMap_Clamp( 0.76f + ( knee - 0.5f ) * 0.45f, 0.25f, 0.92f );
		return FilmicToneMap_Clamp( std::pow( linearStart, 1.0f / 2.2f ) * 0.90f, 0.45f, 0.88f );
	}
	case FILMIC_TONEMAP_REINHARD:
		return 0.50f;
	default:
		return 0.50f;
	}
}

static inline float FilmicToneMap_ACESScalar( float x ) {
	const float a = 2.51f;
	const float b = 0.03f;
	const float c = 2.43f;
	const float d = 0.59f;
	const float e = 0.14f;
	return ( x * ( a * x + b ) ) / ( x * ( c * x + d ) + e );
}

static inline void FilmicToneMap_HighlightCompress( float rgb[ 3 ], float highlightDesaturation,
		float gamutCompression, float knee ) {
	const float safeKnee = FilmicToneMap_Clamp( knee, 0.1f, 0.95f );
	const float desatStart = ( std::fabs( safeKnee - 0.5f ) < 1.0e-4f )
		? 0.98f
		: FilmicToneMap_Clamp( 0.5f + safeKnee * 0.96f, 0.55f, 0.98f );
	const float luma = FilmicToneMap_Luma709( rgb );
	float peak = FilmicToneMap_MaxF( rgb[ 0 ], FilmicToneMap_MaxF( rgb[ 1 ], rgb[ 2 ] ) );
	const float highlight = FilmicToneMap_Smoothstep( desatStart, 1.0f, peak );
	const float mixAmt = FilmicToneMap_Clamp( highlight * highlightDesaturation, 0.0f, 1.0f );
	for ( int c = 0; c < 3; ++c ) {
		rgb[ c ] = rgb[ c ] + ( luma - rgb[ c ] ) * mixAmt;
	}
	peak = FilmicToneMap_MaxF( rgb[ 0 ], FilmicToneMap_MaxF( rgb[ 1 ], rgb[ 2 ] ) );
	if ( peak > 1.0f && gamutCompression > 0.0f ) {
		const float compressedPeak = 1.0f + ( peak - 1.0f ) / ( 1.0f + gamutCompression * ( peak - 1.0f ) );
		const float scale = compressedPeak / peak;
		for ( int c = 0; c < 3; ++c ) {
			rgb[ c ] *= scale;
		}
	}
}

// Clean-room Troy Sobotka / AgX filmic transform: inset matrix -> log2 ->
// 6th-order sigmoid -> outset matrix. Output is already display-encoded [0, 1].
static inline void FilmicToneMap_EvalAgXDisplay( const float linearRgb[ 3 ], float outRgb[ 3 ] ) {
	const float r = FilmicToneMap_MaxF( linearRgb[ 0 ], 0.0f );
	const float g = FilmicToneMap_MaxF( linearRgb[ 1 ], 0.0f );
	const float b = FilmicToneMap_MaxF( linearRgb[ 2 ], 0.0f );

	// Inset matrix (Rec.709 linear -> AgX log working space)
	float v[ 3 ];
	v[ 0 ] = 0.842479062253094f  * r + 0.0784335999999992f * g + 0.0792237451477643f * b;
	v[ 1 ] = 0.0423282422610123f * r + 0.878468636469772f  * g + 0.0791661274605434f * b;
	v[ 2 ] = 0.0423756549057051f * r + 0.0784336f          * g + 0.879142973793104f  * b;

	const float minEv = -12.47393f;
	const float maxEv = 4.026069f;
	const float invRange = 1.0f / ( maxEv - minEv );

	for ( int c = 0; c < 3; ++c ) {
		const float lv = FilmicToneMap_Clamp( std::log2( FilmicToneMap_MaxF( v[ c ], 1.0e-10f ) ), minEv, maxEv );
		const float x = ( lv - minEv ) * invRange;
		const float x2 = x * x;
		const float x4 = x2 * x2;
		v[ c ] =  15.5f    * x4 * x2
				- 40.14f   * x4 * x
				+ 31.96f   * x4
				- 6.868f   * x2 * x
				+ 0.4298f  * x2
				+ 0.1191f  * x
				- 0.00232f;
	}

	// Outset matrix (AgX -> Rec.709 display-encoded)
	outRgb[ 0 ] = FilmicToneMap_Clamp(  1.19687900512017f   * v[ 0 ] - 0.0980208811401368f * v[ 1 ] - 0.0990297440797205f * v[ 2 ], 0.0f, 1.0f );
	outRgb[ 1 ] = FilmicToneMap_Clamp( -0.0528968517574562f * v[ 0 ] + 1.15190312990417f   * v[ 1 ] - 0.0989611768448433f * v[ 2 ], 0.0f, 1.0f );
	outRgb[ 2 ] = FilmicToneMap_Clamp( -0.0529716355144438f * v[ 0 ] - 0.0980434501171241f * v[ 1 ] + 1.15107367264116f   * v[ 2 ], 0.0f, 1.0f );
}

// Khronos PBR Neutral tone mapper (linear light -> linear [0, 1]).
static inline void FilmicToneMap_EvalPBRNeutralLinear( const float linearRgb[ 3 ], float highlightKnee, float outRgb[ 3 ] ) {
	const float safeKnee = FilmicToneMap_Clamp( highlightKnee, 0.1f, 0.95f );
	const float startCompression = ( std::fabs( safeKnee - 0.5f ) < 1.0e-4f )
		? ( 0.8f - 0.04f )
		: FilmicToneMap_Clamp( 0.76f + ( safeKnee - 0.5f ) * 0.45f, 0.25f, 0.92f );
	const float desaturation = 0.15f;

	float c[ 3 ] = {
		FilmicToneMap_MaxF( linearRgb[ 0 ], 0.0f ),
		FilmicToneMap_MaxF( linearRgb[ 1 ], 0.0f ),
		FilmicToneMap_MaxF( linearRgb[ 2 ], 0.0f )
	};
	const float x = FilmicToneMap_MinF( c[ 0 ], FilmicToneMap_MinF( c[ 1 ], c[ 2 ] ) );
	const float offset = x < 0.08f ? ( x - 6.25f * x * x ) : 0.04f;
	for ( int i = 0; i < 3; ++i ) {
		c[ i ] = FilmicToneMap_MaxF( c[ i ] - offset, 0.0f );
	}
	const float peak = FilmicToneMap_MaxF( c[ 0 ], FilmicToneMap_MaxF( c[ 1 ], c[ 2 ] ) );
	if ( peak < startCompression ) {
		outRgb[ 0 ] = c[ 0 ];
		outRgb[ 1 ] = c[ 1 ];
		outRgb[ 2 ] = c[ 2 ];
		return;
	}
	const float d = 1.0f - startCompression;
	const float newPeak = 1.0f - d * d / ( peak + d - startCompression );
	const float scale = newPeak / FilmicToneMap_MaxF( peak, 1.0e-6f );
	const float g = 1.0f - 1.0f / ( desaturation * ( peak - newPeak ) + 1.0f );
	for ( int i = 0; i < 3; ++i ) {
		const float scaled = c[ i ] * scale;
		outRgb[ i ] = FilmicToneMap_Clamp( scaled + ( newPeak - scaled ) * g, 0.0f, 1.0f );
	}
}

// Extended Reinhard tone mapper (linear light -> linear [0, 1]) blending
// luminance-preserving and channel-wise compression in extreme highlights so
// saturated emitters roll smoothly toward white without clipping abruptly.
static inline void FilmicToneMap_EvalReinhardLinear( const float linearRgb[ 3 ], float whitePoint, float outRgb[ 3 ] ) {
	const float safeWhite = FilmicToneMap_MaxF( whitePoint, 1.0f );
	const float invWhite2 = 1.0f / ( safeWhite * safeWhite );
	const float r = FilmicToneMap_MaxF( linearRgb[ 0 ], 0.0f );
	const float g = FilmicToneMap_MaxF( linearRgb[ 1 ], 0.0f );
	const float b = FilmicToneMap_MaxF( linearRgb[ 2 ], 0.0f );
	const float lin[ 3 ] = { r, g, b };
	const float luma = FilmicToneMap_MaxF( FilmicToneMap_Luma709( lin ), 1.0e-5f );
	const float mappedLuma = ( luma * ( 1.0f + luma * invWhite2 ) ) / ( 1.0f + luma );
	const float lumaScale = mappedLuma / luma;
	const float peak = FilmicToneMap_MaxF( r, FilmicToneMap_MaxF( g, b ) );
	const float highlightMix = FilmicToneMap_Smoothstep( 0.5f, 2.0f, peak ) * 0.65f;
	for ( int i = 0; i < 3; ++i ) {
		const float byLuma = lin[ i ] * lumaScale;
		const float byChan = ( lin[ i ] * ( 1.0f + lin[ i ] * invWhite2 ) ) / ( 1.0f + lin[ i ] );
		outRgb[ i ] = FilmicToneMap_Clamp( byLuma + ( byChan - byLuma ) * highlightMix, 0.0f, 1.0f );
	}
}

// Reference C++ evaluator matching bloom.fs and post_bloom_composite.frag.
static inline void FilmicToneMap_Evaluate( const float sceneRgb[ 3 ], bool linearScene, int curve,
		float exposure, float whitePoint, float highlightKnee, float overbrightHeadroom,
		float highlightDesaturation, float gamutCompression, float outRgb[ 3 ] ) {
	const float safeExposure = FilmicToneMap_MaxF( exposure, 0.001f );
	const float safeWhite = FilmicToneMap_MaxF( whitePoint, 1.0f );
	const float safeKnee = FilmicToneMap_Clamp( highlightKnee, 0.1f, 0.95f );
	const float safeHeadroom = FilmicToneMap_Clamp( overbrightHeadroom, 0.0f, 1.0f );
	const int mode = FilmicToneMap_ClampCurve( curve );

	float exposed[ 3 ] = {
		FilmicToneMap_MaxF( sceneRgb[ 0 ], 0.0f ) * safeExposure,
		FilmicToneMap_MaxF( sceneRgb[ 1 ], 0.0f ) * safeExposure,
		FilmicToneMap_MaxF( sceneRgb[ 2 ], 0.0f ) * safeExposure
	};

	if ( safeHeadroom > 0.0001f ) {
		const float peak = FilmicToneMap_MaxF( exposed[ 0 ], FilmicToneMap_MaxF( exposed[ 1 ], exposed[ 2 ] ) );
		if ( peak > 1.0f ) {
			const float over = peak - 1.0f;
			const float boost = 1.0f + safeHeadroom * ( over / ( 1.0f + over ) );
			for ( int c = 0; c < 3; ++c ) {
				exposed[ c ] *= boost;
			}
		}
	}

	if ( mode == FILMIC_TONEMAP_STOCK ) {
		if ( linearScene ) {
			const float invWhite = 1.0f / FilmicToneMap_MaxF( FilmicToneMap_ACESScalar( safeWhite ), 0.0001f );
			float mapped[ 3 ] = {
				FilmicToneMap_ACESScalar( exposed[ 0 ] ) * invWhite,
				FilmicToneMap_ACESScalar( exposed[ 1 ] ) * invWhite,
				FilmicToneMap_ACESScalar( exposed[ 2 ] ) * invWhite
			};
			FilmicToneMap_HighlightCompress( mapped, highlightDesaturation, gamutCompression, safeKnee );
			for ( int c = 0; c < 3; ++c ) {
				outRgb[ c ] = FilmicToneMap_LinearToSRGBScalar( FilmicToneMap_Clamp( mapped[ c ], 0.0f, 1.0f ) );
			}
			return;
		}
		const float shoulderStart = safeKnee;
		const float exposedWhitePoint = FilmicToneMap_MaxF( safeWhite * safeExposure, 1.0f );
		const float shoulderRange = FilmicToneMap_MaxF( exposedWhitePoint - shoulderStart, 0.001f );
		const float curvature = 1.0f / FilmicToneMap_MaxF( 1.0f - shoulderStart, 0.001f ) - 1.0f / shoulderRange;
		float mapped[ 3 ];
		for ( int c = 0; c < 3; ++c ) {
			if ( exposed[ c ] < shoulderStart ) {
				mapped[ c ] = exposed[ c ];
			} else {
				const float t = exposed[ c ] - shoulderStart;
				mapped[ c ] = shoulderStart + t / ( 1.0f + curvature * t );
			}
		}
		FilmicToneMap_HighlightCompress( mapped, highlightDesaturation, gamutCompression, safeKnee );
		for ( int c = 0; c < 3; ++c ) {
			outRgb[ c ] = FilmicToneMap_Clamp( mapped[ c ], 0.0f, 1.0f );
		}
		return;
	}

	// Filmic curves 1..4 operate in linear light.
	float lin[ 3 ];
	for ( int c = 0; c < 3; ++c ) {
		lin[ c ] = linearScene ? exposed[ c ] : FilmicToneMap_PerceptualToLinearScalar( exposed[ c ] );
	}

	if ( mode == FILMIC_TONEMAP_AGX ) {
		float mapped[ 3 ];
		FilmicToneMap_EvalAgXDisplay( lin, mapped );
		FilmicToneMap_HighlightCompress( mapped, highlightDesaturation, gamutCompression, safeKnee );
		for ( int c = 0; c < 3; ++c ) {
			outRgb[ c ] = FilmicToneMap_Clamp( mapped[ c ], 0.0f, 1.0f );
		}
		return;
	}

	float mappedLinear[ 3 ];
	if ( mode == FILMIC_TONEMAP_ACES ) {
		const float invWhite = 1.0f / FilmicToneMap_MaxF( FilmicToneMap_ACESScalar( safeWhite ), 0.0001f );
		for ( int c = 0; c < 3; ++c ) {
			mappedLinear[ c ] = FilmicToneMap_ACESScalar( lin[ c ] ) * invWhite;
		}
	} else if ( mode == FILMIC_TONEMAP_PBR_NEUTRAL ) {
		FilmicToneMap_EvalPBRNeutralLinear( lin, safeKnee, mappedLinear );
	} else {
		FilmicToneMap_EvalReinhardLinear( lin, safeWhite, mappedLinear );
	}

	FilmicToneMap_HighlightCompress( mappedLinear, highlightDesaturation, gamutCompression, safeKnee );
	for ( int c = 0; c < 3; ++c ) {
		const float clamped = FilmicToneMap_Clamp( mappedLinear[ c ], 0.0f, 1.0f );
		outRgb[ c ] = linearScene ? FilmicToneMap_LinearToSRGBScalar( clamped ) : FilmicToneMap_LinearToPerceptualScalar( clamped );
	}
}

// Scotopic low-light adaptation weight coupled to adapted eye exposure.
// When auto-exposure is active, uses the smoothly adapted luminance; when
// auto-exposure is off, returns strength directly and the shader masks per-pixel
// dark areas cleanly.
static inline float FilmicToneMap_ComputeScotopicWeight( bool enabled, float strength,
		bool autoExposureActive, bool adaptationInitialized, float adaptedLuminance, float threshold ) {
	if ( !enabled || strength <= 0.0001f ) {
		return 0.0f;
	}
	const float clampedStrength = FilmicToneMap_Clamp( strength, 0.0f, 1.0f );
	if ( !autoExposureActive || !adaptationInitialized ) {
		return clampedStrength;
	}
	return clampedStrength * HDRExposure_ScotopicFactor( adaptedLuminance, threshold );
}

// Applies subtle scotopic rod-vision desaturation (Purkinje cool-blue response)
// and optional low-light blue-noise grain to dark display pixels.
static inline void FilmicToneMap_ApplyScotopic( float rgb[ 3 ], float scotopicWeight,
		float scotopicGrain, const float blueNoiseTri[ 3 ] ) {
	if ( scotopicWeight <= 0.0001f && scotopicGrain <= 0.0001f ) {
		return;
	}
	const float luma = FilmicToneMap_Luma709( rgb );
	const float darkMask = 1.0f - FilmicToneMap_Smoothstep( 0.02f, 0.35f, luma );
	if ( scotopicWeight > 0.0001f ) {
		const float rodLuma = rgb[ 0 ] * 0.06f + rgb[ 1 ] * 0.62f + rgb[ 2 ] * 0.32f;
		const float rodTint[ 3 ] = { rodLuma * 0.86f, rodLuma * 0.93f, rodLuma * 1.05f };
		const float mixAmt = FilmicToneMap_Clamp( scotopicWeight * darkMask, 0.0f, 1.0f );
		for ( int c = 0; c < 3; ++c ) {
			rgb[ c ] = FilmicToneMap_Clamp( rgb[ c ] + ( rodTint[ c ] - rgb[ c ] ) * mixAmt, 0.0f, 1.0f );
		}
	}
	if ( scotopicGrain > 0.0001f ) {
		// Suppress grain on exact zero black so letterbox/void stays clean.
		const float nonzeroMask = FilmicToneMap_Smoothstep( 0.0f, 0.015f, luma );
		const float grainAmp = scotopicGrain * darkMask * nonzeroMask;
		for ( int c = 0; c < 3; ++c ) {
			rgb[ c ] = FilmicToneMap_Clamp( rgb[ c ] + blueNoiseTri[ c ] * grainAmp, 0.0f, 1.0f );
		}
	}
}

// Parses a "r g b" string safely into clamped [0.25, 2.0] grading multipliers.
static inline void FilmicToneMap_ParseRGBTriplet( const char *text, float outRgb[ 3 ] ) {
	outRgb[ 0 ] = outRgb[ 1 ] = outRgb[ 2 ] = 1.0f;
	if ( text == NULL || text[ 0 ] == '\0' ) {
		return;
	}
	float r = 1.0f, g = 1.0f, b = 1.0f;
	const int parsed = std::sscanf( text, "%f %f %f", &r, &g, &b );
	if ( parsed == 3 && std::isfinite( r ) && std::isfinite( g ) && std::isfinite( b ) ) {
		outRgb[ 0 ] = FilmicToneMap_Clamp( r, 0.25f, 2.0f );
		outRgb[ 1 ] = FilmicToneMap_Clamp( g, 0.25f, 2.0f );
		outRgb[ 2 ] = FilmicToneMap_Clamp( b, 0.25f, 2.0f );
	} else if ( parsed == 1 && std::isfinite( r ) ) {
		const float v = FilmicToneMap_Clamp( r, 0.25f, 2.0f );
		outRgb[ 0 ] = outRgb[ 1 ] = outRgb[ 2 ] = v;
	}
}

static inline bool FilmicToneMap_ColorGradeParamsEqual( const filmicColorGradeParams_t &a,
		const filmicColorGradeParams_t &b ) {
	if ( a.preset != b.preset || a.blendMode != b.blendMode ) {
		return false;
	}
	if ( std::fabs( a.blackLevel - b.blackLevel ) > 1.0e-5f ) {
		return false;
	}
	for ( int c = 0; c < 3; ++c ) {
		if ( std::fabs( a.shadows[ c ] - b.shadows[ c ] ) > 1.0e-5f
				|| std::fabs( a.midtones[ c ] - b.midtones[ c ] ) > 1.0e-5f
				|| std::fabs( a.highlights[ c ] - b.highlights[ c ] ) > 1.0e-5f ) {
			return false;
		}
	}
	return true;
}

static inline float FilmicToneMap_BlendChannel( float base, float grade, int blendMode ) {
	const float b = FilmicToneMap_Clamp( base, 0.0f, 1.0f );
	const float g = FilmicToneMap_Clamp( grade, 0.0f, 1.0f );
	if ( blendMode == FILMIC_LUT_BLEND_SOFT_LIGHT ) {
		// Pegtop continuous soft-light operator
		return FilmicToneMap_Clamp( ( 1.0f - 2.0f * g ) * b * b + 2.0f * g * b, 0.0f, 1.0f );
	}
	if ( blendMode == FILMIC_LUT_BLEND_OVERLAY ) {
		return FilmicToneMap_Clamp( b < 0.5f ? ( 2.0f * b * g ) : ( 1.0f - 2.0f * ( 1.0f - b ) * ( 1.0f - g ) ), 0.0f, 1.0f );
	}
	return g;
}

// Evaluates a single RGB entry in [0, 1]^3 for the CPU-baked 3D color-grading LUT.
static inline void FilmicToneMap_EvaluateLutEntry( const float inRgb[ 3 ],
		const filmicColorGradeParams_t &params, float outRgb[ 3 ] ) {
	float presetShadows[ 3 ]    = { 1.0f, 1.0f, 1.0f };
	float presetMidtones[ 3 ]   = { 1.0f, 1.0f, 1.0f };
	float presetHighlights[ 3 ] = { 1.0f, 1.0f, 1.0f };
	float presetBlackLevel = 0.0f;
	float presetContrast = 1.0f;
	float presetSaturation = 1.0f;

	switch ( params.preset ) {
	case FILMIC_LUT_STROGG_STEEL:
		presetShadows[ 0 ] = 0.86f; presetShadows[ 1 ] = 0.98f; presetShadows[ 2 ] = 1.12f;
		presetMidtones[ 0 ] = 0.96f; presetMidtones[ 1 ] = 1.00f; presetMidtones[ 2 ] = 1.03f;
		presetHighlights[ 0 ] = 1.06f; presetHighlights[ 1 ] = 1.01f; presetHighlights[ 2 ] = 0.93f;
		presetBlackLevel = 0.008f;
		presetContrast = 1.08f;
		presetSaturation = 0.94f;
		break;
	case FILMIC_LUT_MARINE_AMBER:
		presetShadows[ 0 ] = 0.94f; presetShadows[ 1 ] = 0.96f; presetShadows[ 2 ] = 1.02f;
		presetMidtones[ 0 ] = 1.07f; presetMidtones[ 1 ] = 1.00f; presetMidtones[ 2 ] = 0.91f;
		presetHighlights[ 0 ] = 1.08f; presetHighlights[ 1 ] = 1.02f; presetHighlights[ 2 ] = 0.90f;
		presetBlackLevel = 0.005f;
		presetContrast = 1.05f;
		presetSaturation = 1.06f;
		break;
	case FILMIC_LUT_CINEMA_FILMIC:
		presetShadows[ 0 ] = 0.94f; presetShadows[ 1 ] = 0.97f; presetShadows[ 2 ] = 1.04f;
		presetMidtones[ 0 ] = 1.02f; presetMidtones[ 1 ] = 1.01f; presetMidtones[ 2 ] = 0.98f;
		presetHighlights[ 0 ] = 1.03f; presetHighlights[ 1 ] = 1.01f; presetHighlights[ 2 ] = 0.96f;
		presetBlackLevel = 0.022f;
		presetContrast = 1.14f;
		presetSaturation = 0.96f;
		break;
	case FILMIC_LUT_BLEACH_BYPASS:
		presetShadows[ 0 ] = 0.88f; presetShadows[ 1 ] = 0.92f; presetShadows[ 2 ] = 0.96f;
		presetMidtones[ 0 ] = 0.98f; presetMidtones[ 1 ] = 1.00f; presetMidtones[ 2 ] = 0.97f;
		presetHighlights[ 0 ] = 1.05f; presetHighlights[ 1 ] = 1.04f; presetHighlights[ 2 ] = 1.00f;
		presetBlackLevel = 0.010f;
		presetContrast = 1.28f;
		presetSaturation = 0.52f;
		break;
	default:
		break;
	}

	float graded[ 3 ] = {
		FilmicToneMap_Clamp( inRgb[ 0 ], 0.0f, 1.0f ),
		FilmicToneMap_Clamp( inRgb[ 1 ], 0.0f, 1.0f ),
		FilmicToneMap_Clamp( inRgb[ 2 ], 0.0f, 1.0f )
	};

	// Combine preset 3-band tints with user 3-band controls multiplicatively.
	const float luma = FilmicToneMap_Luma709( graded );
	const float wShadow = 1.0f - FilmicToneMap_Smoothstep( 0.0f, 0.5f, luma );
	const float wHighlight = FilmicToneMap_Smoothstep( 0.5f, 1.0f, luma );
	const float wMidtone = FilmicToneMap_MaxF( 0.0f, 1.0f - wShadow - wHighlight );

	for ( int c = 0; c < 3; ++c ) {
		const float sTint = presetShadows[ c ] * params.shadows[ c ];
		const float mTint = presetMidtones[ c ] * params.midtones[ c ];
		const float hTint = presetHighlights[ c ] * params.highlights[ c ];
		const float bandScale = wShadow * sTint + wMidtone * mTint + wHighlight * hTint;
		graded[ c ] = FilmicToneMap_Clamp( graded[ c ] * bandScale, 0.0f, 1.0f );
	}

	// Preset saturation and gentle filmic S-curve contrast.
	if ( std::fabs( presetSaturation - 1.0f ) > 1.0e-4f ) {
		const float gluma = FilmicToneMap_Luma709( graded );
		for ( int c = 0; c < 3; ++c ) {
			graded[ c ] = FilmicToneMap_Clamp( gluma + ( graded[ c ] - gluma ) * presetSaturation, 0.0f, 1.0f );
		}
	}
	if ( std::fabs( presetContrast - 1.0f ) > 1.0e-4f ) {
		for ( int c = 0; c < 3; ++c ) {
			const float s = graded[ c ] * graded[ c ] * ( 3.0f - 2.0f * graded[ c ] );
			const float k = FilmicToneMap_Clamp( presetContrast - 1.0f, -0.5f, 0.75f );
			graded[ c ] = FilmicToneMap_Clamp( graded[ c ] + ( s - graded[ c ] ) * k, 0.0f, 1.0f );
		}
	}

	// Black-point floor / cinema black lift (remaps [0, 1] -> [blackLevel, 1] or crushes < 0).
	const float totalBlack = FilmicToneMap_Clamp( presetBlackLevel + params.blackLevel, -0.1f, 0.2f );
	if ( std::fabs( totalBlack ) > 1.0e-5f ) {
		if ( totalBlack > 0.0f ) {
			for ( int c = 0; c < 3; ++c ) {
				graded[ c ] = FilmicToneMap_Clamp( totalBlack + graded[ c ] * ( 1.0f - totalBlack ), 0.0f, 1.0f );
			}
		} else {
			const float crush = -totalBlack;
			const float invSpan = 1.0f / FilmicToneMap_MaxF( 1.0f - crush, 0.001f );
			for ( int c = 0; c < 3; ++c ) {
				graded[ c ] = FilmicToneMap_Clamp( ( graded[ c ] - crush ) * invSpan, 0.0f, 1.0f );
			}
		}
	}

	// Blend operator (Normal / Soft Light / Overlay).
	for ( int c = 0; c < 3; ++c ) {
		outRgb[ c ] = FilmicToneMap_BlendChannel( inRgb[ c ], graded[ c ], params.blendMode );
	}
}

// Bakes a 16x16x16 3D color-grading LUT into a 256x16 RGBA8 2D strip texture
// (row-major: x = blueSlice * 16 + red, y = green). Matches SampleColorGradeLUT
// in bloom.fs and post_bloom_composite.frag identically.
static inline void FilmicToneMap_BakeColorGradeLutRGBA8( const filmicColorGradeParams_t &params,
		std::vector<uint8_t> &outRgba ) {
	const int N = OPENQ4_COLOR_GRADE_LUT_SIZE;
	const int W = OPENQ4_COLOR_GRADE_LUT_WIDTH;
	const int H = OPENQ4_COLOR_GRADE_LUT_HEIGHT;
	const float invMax = 1.0f / static_cast<float>( N - 1 );
	outRgba.assign( static_cast<size_t>( W * H * 4 ), 255u );

	for ( int g = 0; g < N; ++g ) {
		for ( int b = 0; b < N; ++b ) {
			for ( int r = 0; r < N; ++r ) {
				const float inRgb[ 3 ] = { r * invMax, g * invMax, b * invMax };
				float outRgb[ 3 ];
				FilmicToneMap_EvaluateLutEntry( inRgb, params, outRgb );
				const int x = b * N + r;
				const size_t idx = static_cast<size_t>( ( g * W + x ) * 4 );
				outRgba[ idx + 0 ] = static_cast<uint8_t>( BlueNoiseCore_ClampInt( static_cast<int>( outRgb[ 0 ] * 255.0f + 0.5f ), 0, 255 ) );
				outRgba[ idx + 1 ] = static_cast<uint8_t>( BlueNoiseCore_ClampInt( static_cast<int>( outRgb[ 1 ] * 255.0f + 0.5f ), 0, 255 ) );
				outRgba[ idx + 2 ] = static_cast<uint8_t>( BlueNoiseCore_ClampInt( static_cast<int>( outRgb[ 2 ] * 255.0f + 0.5f ), 0, 255 ) );
				outRgba[ idx + 3 ] = 255u;
			}
		}
	}
}

// Reference trilinear sampler for the 256x16 RGBA8 strip LUT (for unit testing).
static inline void FilmicToneMap_SampleLutRGBA8( const std::vector<uint8_t> &rgba,
		const float inRgb[ 3 ], float outRgb[ 3 ] ) {
	const int N = OPENQ4_COLOR_GRADE_LUT_SIZE;
	const int W = OPENQ4_COLOR_GRADE_LUT_WIDTH;
	const float r = FilmicToneMap_Clamp( inRgb[ 0 ], 0.0f, 1.0f ) * static_cast<float>( N - 1 );
	const float g = FilmicToneMap_Clamp( inRgb[ 1 ], 0.0f, 1.0f ) * static_cast<float>( N - 1 );
	const float b = FilmicToneMap_Clamp( inRgb[ 2 ], 0.0f, 1.0f ) * static_cast<float>( N - 1 );

	const int r0 = BlueNoiseCore_ClampInt( static_cast<int>( std::floor( r ) ), 0, N - 1 );
	const int g0 = BlueNoiseCore_ClampInt( static_cast<int>( std::floor( g ) ), 0, N - 1 );
	const int b0 = BlueNoiseCore_ClampInt( static_cast<int>( std::floor( b ) ), 0, N - 1 );
	const int r1 = FilmicToneMap_MinI( r0 + 1, N - 1 );
	const int g1 = FilmicToneMap_MinI( g0 + 1, N - 1 );
	const int b1 = FilmicToneMap_MinI( b0 + 1, N - 1 );
	const float fr = r - static_cast<float>( r0 );
	const float fg = g - static_cast<float>( g0 );
	const float fb = b - static_cast<float>( b0 );

	auto fetch = [&]( int rr, int gg, int bb, int ch ) -> float {
		const size_t idx = static_cast<size_t>( ( gg * W + ( bb * N + rr ) ) * 4 + ch );
		return static_cast<float>( rgba[ idx ] ) * ( 1.0f / 255.0f );
	};

	for ( int c = 0; c < 3; ++c ) {
		const float c000 = fetch( r0, g0, b0, c );
		const float c100 = fetch( r1, g0, b0, c );
		const float c010 = fetch( r0, g1, b0, c );
		const float c110 = fetch( r1, g1, b0, c );
		const float c001 = fetch( r0, g0, b1, c );
		const float c101 = fetch( r1, g0, b1, c );
		const float c011 = fetch( r0, g1, b1, c );
		const float c111 = fetch( r1, g1, b1, c );

		const float c00 = c000 + ( c100 - c000 ) * fr;
		const float c10 = c010 + ( c110 - c010 ) * fr;
		const float c01 = c001 + ( c101 - c001 ) * fr;
		const float c11 = c011 + ( c111 - c011 ) * fr;

		const float c0 = c00 + ( c10 - c00 ) * fg;
		const float c1 = c01 + ( c11 - c01 ) * fg;
		outRgb[ c ] = c0 + ( c1 - c0 ) * fb;
	}
}

#endif // __RENDERER_FILMIC_TONEMAP_CORE_H__
