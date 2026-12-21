/*
===========================================================================

openQ4 Material Lighting & Contact Shadow Helpers
Copyright (C) 2026 DarkMatter Productions

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

===========================================================================
*/

#ifndef __MATERIAL_LIGHTING_HELPERS_H__
#define __MATERIAL_LIGHTING_HELPERS_H__

#include <cmath>
#include <cstddef>

namespace openq4 {
namespace material_lighting {

inline char ASCIILower( char c ) noexcept {
	return ( c >= 'A' && c <= 'Z' ) ? static_cast<char>( c + ( 'a' - 'A' ) ) : c;
}

inline bool EqualsIgnoreCase( const char *a, const char *b ) noexcept {
	if ( a == nullptr || b == nullptr ) {
		return false;
	}
	while ( *a != '\0' && *b != '\0' ) {
		if ( ASCIILower( *a ) != ASCIILower( *b ) ) {
			return false;
		}
		++a;
		++b;
	}
	return *a == '\0' && *b == '\0';
}

inline bool StartsWithLower( const char *lowerStr, const char *prefix ) noexcept {
	if ( lowerStr == nullptr || prefix == nullptr ) {
		return false;
	}
	while ( *prefix != '\0' ) {
		if ( *lowerStr != *prefix ) {
			return false;
		}
		++lowerStr;
		++prefix;
	}
	return true;
}

inline bool ContainsLower( const char *lowerStr, const char *needle ) noexcept {
	if ( lowerStr == nullptr || needle == nullptr || needle[0] == '\0' ) {
		return false;
	}
	for ( const char *p = lowerStr; *p != '\0'; ++p ) {
		const char *a = p;
		const char *b = needle;
		while ( *a != '\0' && *b != '\0' && *a == *b ) {
			++a;
			++b;
		}
		if ( *b == '\0' ) {
			return true;
		}
	}
	return false;
}

inline size_t NormalizeLowerPath( const char *src, char *dst, size_t dstCap ) noexcept {
	if ( dst == nullptr || dstCap == 0 ) {
		return 0;
	}
	if ( src == nullptr ) {
		dst[0] = '\0';
		return 0;
	}
	size_t out = 0;
	for ( const char *p = src; *p != '\0' && out + 1 < dstCap; ++p ) {
		char c = ASCIILower( *p );
		if ( c == '\\' ) {
			c = '/';
		}
		dst[out++] = c;
	}
	dst[out] = '\0';
	return out;
}

inline size_t ExtractLowerBasenameNoExt( const char *path, char *dst, size_t dstCap ) noexcept {
	if ( dst == nullptr || dstCap == 0 ) {
		return 0;
	}
	if ( path == nullptr || path[0] == '\0' ) {
		dst[0] = '\0';
		return 0;
	}
	const char *base = path;
	for ( const char *p = path; *p != '\0'; ++p ) {
		if ( *p == '/' || *p == '\\' ) {
			base = p + 1;
		}
	}
	const char *lastDot = nullptr;
	for ( const char *p = base; *p != '\0'; ++p ) {
		if ( *p == '.' ) {
			lastDot = p;
		}
	}
	size_t out = 0;
	for ( const char *p = base; *p != '\0' && p != lastDot && out + 1 < dstCap; ++p ) {
		dst[out++] = ASCIILower( *p );
	}
	dst[out] = '\0';
	return out;
}

inline bool ContainsGlowOrEmissiveToken( const char *lowerStr ) noexcept {
	static constexpr const char *kEmissiveTokens[] = {
		"ember", "emb", "glow", "fire", "flame", "burn", "lava",
		"plasma", "spark", "laser", "neon", "light", "holo",
		"screen", "monitor", "arrow", "flare"
	};
	for ( const char *tok : kEmissiveTokens ) {
		if ( ContainsLower( lowerStr, tok ) ) {
			return true;
		}
	}
	// Match trailing "_g" or "_g_" (Quake 4 glow-map naming convention).
	for ( const char *p = lowerStr; *p != '\0'; ++p ) {
		if ( p[0] == '_' && p[1] == 'g' && ( p[2] == '\0' || p[2] == '_' || p[2] == '/' ) ) {
			return true;
		}
	}
	return false;
}

// =========================================================================
// r_decalLitHighlights:
// Identifies non-glowing additive highlight rim stages on decals (such as
// retail Quake 4's wallbullets1..4 _add and textures/glass/cracked _add)
// whose unlit `blend add` (`ONE, ONE`) makes them glow in complete darkness.
// Switching them to `DST_COLOR, ONE` evaluates `dst * (1 + src)`, preserving
// highlight lift in lit areas while fading naturally to black in shadow.
// =========================================================================
inline bool DecalStageUsesLitHighlightBlendSpec(
	bool isDecalSort,
	bool isAmbientStage,
	bool isExplicitTexgen,
	int stageBlendBits,
	int blendAddBits,
	const char *imageName,
	const char *materialName ) noexcept {
	if ( !isDecalSort || !isAmbientStage || !isExplicitTexgen || stageBlendBits != blendAddBits ) {
		return false;
	}
	if ( imageName == nullptr || imageName[0] == '\0' ) {
		return false;
	}

	char base[160];
	size_t len = ExtractLowerBasenameNoExt( imageName, base, sizeof( base ) );
	if ( len <= 4 ) {
		return false;
	}

	// Allow "_add" or "_add<digits>" (e.g. wallbullets1_add, cracked_add).
	size_t stemEnd = len;
	while ( stemEnd > 0 && base[stemEnd - 1] >= '0' && base[stemEnd - 1] <= '9' ) {
		--stemEnd;
	}
	if ( stemEnd <= 4 ) {
		return false;
	}
	if ( base[stemEnd - 4] != '_' || base[stemEnd - 3] != 'a'
		|| base[stemEnd - 2] != 'd' || base[stemEnd - 1] != 'd' ) {
		return false;
	}

	if ( ContainsGlowOrEmissiveToken( base ) ) {
		return false;
	}
	if ( materialName != nullptr && materialName[0] != '\0' ) {
		char lowerMat[256];
		NormalizeLowerPath( materialName, lowerMat, sizeof( lowerMat ) );
		if ( ContainsGlowOrEmissiveToken( lowerMat ) ) {
			return false;
		}
	}
	return true;
}

// =========================================================================
// REN-22: Analytical skin/flesh subsurface scattering classifier.
// Cached once per material at parse time (MF_SKIN_SUBSURFACE) so runtime
// draws incur zero string work. Targets bare organic skin/flesh while
// excluding eyes, teeth, hair, helmets, armored marine torsos/uniforms,
// weapons, vehicles, and decals.
// =========================================================================
inline bool MaterialEligibleForSkinSubsurfaceSpec(
	const char *materialName,
	const char *materialTypeName,
	bool isFleshSurfaceType,
	bool receivesLighting,
	bool isTranslucent,
	bool isDecalOrSubview ) noexcept {
	if ( !receivesLighting || isTranslucent || isDecalOrSubview
		|| materialName == nullptr || materialName[0] == '\0' ) {
		return false;
	}

	char lower[256];
	NormalizeLowerPath( materialName, lower, sizeof( lower ) );

	static constexpr const char *kHardExclusions[] = {
		"eye", "teeth", "tooth", "hair", "helmet", "armor", "armour",
		"visor", "glass", "metal", "weapon", "boot", "glove", "pack",
		"badge", "decal", "collision", "clip", "nodraw", "corpseburn",
		"burnout", "railgun", "machinegun", "shotgun", "hyperblaster",
		"gundoors", "blaster", "chrome", "steel", "iron", "plate",
		"pauldron", "buckle", "strap", "holster", "pouch", "wire",
		"cable", "pipe", "glow", "screen", "gui", "hud", "shadow",
		"shield", "tank", "turret", "hover", "vehicle", "mech",
		"walker", "harvester", "cannon", "smolder", "pod", "dropper",
		"water", "slime", "lava", "blood",
		// Clothed/armored marine bodies tagged `materialType flesh` in retail Q4
		// for impact sounds rather than bare skin appearance.
		"fatigues", "inview_arms", "marine_officer/", "doctor_npc",
		"bodymarine", "/marine/body", "/marine/medic", "/marine/tech",
		"/marine/hurtbody"
	};
	for ( const char *excl : kHardExclusions ) {
		if ( ContainsLower( lower, excl ) ) {
			return false;
		}
	}

	const bool explicitFlesh = isFleshSurfaceType
		|| EqualsIgnoreCase( materialTypeName, "flesh" );
	if ( explicitFlesh ) {
		return true;
	}

	const bool isCharacterOrMonster =
		StartsWithLower( lower, "models/characters/" )
		|| StartsWithLower( lower, "models/monsters/" )
		|| StartsWithLower( lower, "models/tube_marine/" )
		|| StartsWithLower( lower, "models/gibs/" );
	if ( !isCharacterOrMonster ) {
		return false;
	}

	static constexpr const char *kSkinKeywords[] = {
		"_head", "head_", "marine_heads/", "bodies_parts/", "failed_transfer/",
		"/skin", "_skin", "skin_", "flesh", "face", "bbhead", "organ", "meat",
		"corpse", "zombie"
	};
	for ( const char *kw : kSkinKeywords ) {
		if ( ContainsLower( lower, kw ) ) {
			return true;
		}
	}
	return false;
}

// =========================================================================
// REN-19: Screen-space contact shadows projection and light-packing helpers.
// =========================================================================
inline bool ContactShadowsProjectionSupported(
	const float projectionMatrix[16],
	bool obliqueNearPlane,
	bool isSubview,
	bool isMirror,
	bool isPortalSky ) noexcept {
	if ( projectionMatrix == nullptr || obliqueNearPlane || isSubview || isMirror || isPortalSky ) {
		return false;
	}
	// Require standard perspective projection (handles off-axis VR stereo P[8], P[9] cleanly,
	// rejects orthographic and oblique near-plane matrices).
	if ( std::fabs( projectionMatrix[15] ) > 0.5f || std::fabs( projectionMatrix[11] + 1.0f ) > 0.05f ) {
		return false;
	}
	if ( std::fabs( projectionMatrix[2] ) > 1e-4f || std::fabs( projectionMatrix[6] ) > 1e-4f ) {
		return false;
	}
	if ( std::fabs( projectionMatrix[0] ) < 1e-5f
		|| std::fabs( projectionMatrix[5] ) < 1e-5f
		|| std::fabs( projectionMatrix[14] ) < 1e-5f ) {
		return false;
	}
	return true;
}

// Transform light origin (or parallel light direction toward emitter) into eye/view space.
// outViewLight.xyz = view-space position (w = 1) or unit direction toward light (w = 0).
inline void ContactShadowsPackViewLight(
	const float worldModelViewMatrix[16],
	const float globalLightOrigin[3],
	bool parallelLight,
	float outViewLight[4] ) noexcept {
	if ( worldModelViewMatrix == nullptr || globalLightOrigin == nullptr || outViewLight == nullptr ) {
		if ( outViewLight != nullptr ) {
			outViewLight[0] = 0.0f;
			outViewLight[1] = 0.0f;
			outViewLight[2] = 1.0f;
			outViewLight[3] = 0.0f;
		}
		return;
	}

	if ( parallelLight ) {
		// globalLightOrigin is the light direction vector in world space pointing toward the sun.
		const float vx = worldModelViewMatrix[0] * globalLightOrigin[0]
			+ worldModelViewMatrix[4] * globalLightOrigin[1]
			+ worldModelViewMatrix[8] * globalLightOrigin[2];
		const float vy = worldModelViewMatrix[1] * globalLightOrigin[0]
			+ worldModelViewMatrix[5] * globalLightOrigin[1]
			+ worldModelViewMatrix[9] * globalLightOrigin[2];
		const float vz = worldModelViewMatrix[2] * globalLightOrigin[0]
			+ worldModelViewMatrix[6] * globalLightOrigin[1]
			+ worldModelViewMatrix[10] * globalLightOrigin[2];
		const float len = std::sqrt( vx * vx + vy * vy + vz * vz );
		if ( len > 1e-6f ) {
			outViewLight[0] = vx / len;
			outViewLight[1] = vy / len;
			outViewLight[2] = vz / len;
		} else {
			outViewLight[0] = 0.0f;
			outViewLight[1] = 0.0f;
			outViewLight[2] = 1.0f;
		}
		outViewLight[3] = 0.0f;
	} else {
		outViewLight[0] = worldModelViewMatrix[0] * globalLightOrigin[0]
			+ worldModelViewMatrix[4] * globalLightOrigin[1]
			+ worldModelViewMatrix[8] * globalLightOrigin[2]
			+ worldModelViewMatrix[12];
		outViewLight[1] = worldModelViewMatrix[1] * globalLightOrigin[0]
			+ worldModelViewMatrix[5] * globalLightOrigin[1]
			+ worldModelViewMatrix[9] * globalLightOrigin[2]
			+ worldModelViewMatrix[13];
		outViewLight[2] = worldModelViewMatrix[2] * globalLightOrigin[0]
			+ worldModelViewMatrix[6] * globalLightOrigin[1]
			+ worldModelViewMatrix[10] * globalLightOrigin[2]
			+ worldModelViewMatrix[14];
		outViewLight[3] = 1.0f;
	}
}

// =========================================================================
// REN-22: Perforated shadow-caster density dithering packing.
// Keeps Vulkan CasterPushConstants at 128 bytes with bit-identical output
// when density >= 0.999 (default 1.0).
// =========================================================================
inline float ShadowMapPackAlphaDensityMode( int alphaMode, float density ) noexcept {
	const float clamped = density < 0.0f ? 0.0f : ( density > 1.0f ? 1.0f : density );
	if ( alphaMode == 1 && clamped < 0.999f ) {
		return 10.0f + clamped;
	}
	return static_cast<float>( alphaMode );
}

inline void ShadowMapUnpackAlphaDensityMode( float packedMode, int &outMode, float &outDensity ) noexcept {
	if ( packedMode >= 9.5f ) {
		outMode = 1;
		const float d = packedMode - 10.0f;
		outDensity = d < 0.0f ? 0.0f : ( d > 1.0f ? 1.0f : d );
	} else {
		outMode = static_cast<int>( packedMode + 0.5f );
		outDensity = 1.0f;
	}
}

// =========================================================================
// REN-22: CPU reference matching GLSL analytical skin SSS evaluation.
// =========================================================================
inline float Clamp01( float v ) noexcept {
	return v < 0.0f ? 0.0f : ( v > 1.0f ? 1.0f : v );
}

inline float SmoothStep( float edge0, float edge1, float x ) noexcept {
	if ( edge1 <= edge0 ) {
		return x < edge0 ? 0.0f : 1.0f;
	}
	const float t = Clamp01( ( x - edge0 ) / ( edge1 - edge0 ) );
	return t * t * ( 3.0f - 2.0f * t );
}

inline void SkinSubsurfaceEvaluateDiffuse(
	float nDotL,
	float strength,
	float wrap,
	float scatter,
	float outRGB[3] ) noexcept {
	const float base = nDotL > 0.0f ? nDotL : 0.0f;
	const float s = Clamp01( strength );
	if ( s <= 0.001f ) {
		outRGB[0] = base;
		outRGB[1] = base;
		outRGB[2] = base;
		return;
	}
	const float w = Clamp01( wrap );
	const float sc = Clamp01( scatter );
	const float wr = w * 1.0f;
	const float wg = w * 0.52f;
	const float wb = w * 0.24f;
	const float dr = ( nDotL + wr > 0.0f ? ( nDotL + wr ) : 0.0f ) / ( 1.0f + wr );
	const float dg = ( nDotL + wg > 0.0f ? ( nDotL + wg ) : 0.0f ) / ( 1.0f + wg );
	const float db = ( nDotL + wb > 0.0f ? ( nDotL + wb ) : 0.0f ) / ( 1.0f + wb );

	const float termBand = Clamp01( 1.0f - std::fabs( nDotL ) );
	const float terminator = termBand * termBand * SmoothStep( -w - 0.15f, 0.25f, nDotL );
	const float bleed = sc * 0.45f * terminator;
	const float sr = dr + 1.00f * bleed;
	const float sg = dg + 0.30f * bleed;
	const float sb = db + 0.12f * bleed;

	outRGB[0] = base + ( sr - base ) * s;
	outRGB[1] = base + ( sg - base ) * s;
	outRGB[2] = base + ( sb - base ) * s;
}

inline void SkinSubsurfaceEvaluateShadow(
	float shadow,
	float strength,
	float shadowTint,
	float outRGB[3] ) noexcept {
	const float sh = Clamp01( shadow );
	const float t = Clamp01( strength ) * Clamp01( shadowTint );
	if ( t <= 0.001f || sh <= 0.0001f || sh >= 0.9999f ) {
		outRGB[0] = sh;
		outRGB[1] = sh;
		outRGB[2] = sh;
		return;
	}
	const float gr = 1.0f + ( 0.65f - 1.0f ) * t;
	const float gg = 1.0f + ( 0.90f - 1.0f ) * t;
	const float gb = 1.0f + ( 1.12f - 1.0f ) * t;
	outRGB[0] = std::pow( sh, gr );
	outRGB[1] = std::pow( sh, gg );
	outRGB[2] = std::pow( sh, gb );
}

// =========================================================================
// REN-26: Physically reactive surface-modifying decals.
// Cached once per material at parse time (MF_DECAL_WET / MF_DECAL_MATTE) so
// per-frame decal mask and clearcoat passes never run string heuristics.
// =========================================================================
enum class DecalSurfaceClass : int {
	None = 0,
	WetBlood = 1,
	MatteGrime = 2
};

inline DecalSurfaceClass ClassifyDecalSurfaceResponseSpec(
	const char *materialName,
	bool isDecalCandidate,
	bool hasBloodContents,
	bool hasAmbientStages,
	bool isOverlayOrSubview ) noexcept {
	if ( !isDecalCandidate || !hasAmbientStages || isOverlayOrSubview
		|| materialName == nullptr || materialName[0] == '\0' ) {
		return DecalSurfaceClass::None;
	}

	char lower[256];
	NormalizeLowerPath( materialName, lower, sizeof( lower ) );

	// Preserve HUD overlays, painted signs/arrows/logos, cracked glass,
	// fake blob shadows, and purely emissive/glowing decals untouched.
	static constexpr const char *kExclusions[] = {
		"bloodspray", "toxindamage", "hurt02", "genericdamage",
		"guis/", "gfx/guis/", "hud", "overlay", "crosshair", "screen",
		"_marine/", "_strogg/", "painted_", "caution", "arrow", "sign",
		"logo", "number", "alphabet", "letter", "warning", "hazard",
		"stripe", "stencil", "poster", "graffiti", "label", "decal_text",
		"glasscrack", "cracked", "blobshadow", "shadow", "tunnel",
		"glow", "flare", "beam", "laser", "holo", "light_", "decal_light"
	};
	for ( const char *excl : kExclusions ) {
		if ( ContainsLower( lower, excl ) ) {
			return DecalSurfaceClass::None;
		}
	}

	// Wet blood, slime, ooze, and wet stains -> low dielectric roughness,
	// Fresnel sheen, meniscus edge normal relief, and boosted SSR response.
	if ( hasBloodContents ) {
		return DecalSurfaceClass::WetBlood;
	}
	static constexpr const char *kWetTokens[] = {
		"blood", "splat", "slime", "ooze", "ichor", "gore",
		"wet", "puddle", "oilspill", "mucus"
	};
	for ( const char *tok : kWetTokens ) {
		if ( ContainsLower( lower, tok ) ) {
			return DecalSurfaceClass::WetBlood;
		}
	}

	// Matte soot, scorch, bullet craters, grunge, dirt, dust, dry stains,
	// skids, and surface wear -> roughen glossy surfaces, suppress specular
	// glare, mask underlying PBR metalness, and break up SSR reflections.
	static constexpr const char *kMatteTokens[] = {
		"scorch", "burn", "soot", "char", "bullet", "impact", "damage",
		"blast", "grunge", "dirt", "sdirt", "dust", "stain", "skid",
		"mud", "rust", "ash", "grime", "smudge", "smear", "scratch",
		"chip", "crack", "debris", "crater", "mark", "hole", "singe"
	};
	for ( const char *tok : kMatteTokens ) {
		if ( ContainsLower( lower, tok ) ) {
			return DecalSurfaceClass::MatteGrime;
		}
	}

	return DecalSurfaceClass::None;
}

// Extracts how a single ambient decal stage encodes pixel coverage for the
// REN-26 surface mask and wet-blood clearcoat pass.
//   0 = Alpha        (SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
//   1 = InverseColor (ZERO, ONE_MINUS_SRC_COLOR)
//   2 = Filter       (DST_COLOR, ZERO)
//   3 = Mod2x        (DST_COLOR, SRC_COLOR)
//  -1 = Skip stage   (additive embers/highlights, maskcolor, non-ambient, etc.)
inline int DecalStageSurfaceCoverageModeSpec(
	bool isAmbientStage,
	bool isExplicitTexgen,
	int srcBlendBits,
	int dstBlendBits,
	int srcAlphaBit,
	int dstOneMinusSrcAlphaBit,
	int srcZeroBit,
	int dstOneMinusSrcColorBit,
	int srcDstColorBit,
	int dstZeroBit,
	int dstSrcColorBit,
	int srcOneBit,
	int dstOneBit,
	const char *imageName ) noexcept {
	if ( !isAmbientStage || !isExplicitTexgen ) {
		return -1;
	}
	// Never rasterize additive glow/ember/rim stages into the surface mask.
	if ( ( srcBlendBits == srcOneBit && dstBlendBits == dstOneBit )
		|| ( srcBlendBits == srcAlphaBit && dstBlendBits == dstOneBit ) ) {
		return -1;
	}
	if ( imageName != nullptr && imageName[0] != '\0' ) {
		char base[160];
		ExtractLowerBasenameNoExt( imageName, base, sizeof( base ) );
		if ( ContainsGlowOrEmissiveToken( base ) ) {
			return -1;
		}
	}
	if ( srcBlendBits == srcAlphaBit && dstBlendBits == dstOneMinusSrcAlphaBit ) {
		return 0;
	}
	if ( srcBlendBits == srcZeroBit && dstBlendBits == dstOneMinusSrcColorBit ) {
		return 1;
	}
	if ( srcBlendBits == srcDstColorBit && dstBlendBits == dstZeroBit ) {
		return 2;
	}
	if ( srcBlendBits == srcDstColorBit && dstBlendBits == dstSrcColorBit ) {
		return 3;
	}
	return -1;
}

// Exact RGBA8 neutral-centered signed class encoding (128/255 = exact 0.0).
inline float EncodeDecalSurfaceClassR( DecalSurfaceClass cls, float coverage ) noexcept {
	const float cov = Clamp01( coverage );
	const float neutral = 128.0f / 255.0f;
	if ( cls == DecalSurfaceClass::WetBlood ) {
		return neutral + cov * ( 127.0f / 255.0f );
	}
	if ( cls == DecalSurfaceClass::MatteGrime ) {
		return neutral - cov * ( 127.0f / 255.0f );
	}
	return neutral;
}

inline void DecodeDecalSurfaceClassR( float r, float &outWet, float &outMatte ) noexcept {
	const float signedClass = ( r - ( 128.0f / 255.0f ) ) * ( 255.0f / 127.0f );
	outWet = Clamp01( signedClass );
	outMatte = Clamp01( -signedClass );
}

} // namespace material_lighting
} // namespace openq4

#endif // __MATERIAL_LIGHTING_HELPERS_H__
