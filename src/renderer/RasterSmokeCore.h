#ifndef OPENQ4_RASTER_SMOKE_CORE_H
#define OPENQ4_RASTER_SMOKE_CORE_H

#include <cmath>
#include <cstring>

namespace openq4 {

// Shared optical particle classification for REN-24 (environment-aware lit and
// absorbing raster smoke) and REN-29 (emissive vs. absorbing particle batching).
enum ParticleOpticalClass_t {
	PARTICLE_CLASS_EMISSIVE = 0,		// Self-emissive fire, sparks, plasma, energy, flashes: untouched
	PARTICLE_CLASS_SCATTER_SMOKE = 1,	// Light-scattering smoke, steam, dust, mist, haze
	PARTICLE_CLASS_ABSORBING_SOOT = 2	// Dense dark smoke, soot, charcoal/impact plumes
};

static const int RASTER_SMOKE_MAX_VIEW_LIGHTS = 256;

struct RasterSmokeLightInput_t {
	float	origin[3];
	float	direction[3];		// Normalized direction FROM surface TOWARD light (parallel sun)
	float	radius[3];			// Half-extents for point/ambient lights or reach for projected
	float	color[3];			// Linear-like light radiance RGB (post-register evaluation)
	float	boundsMin[3];		// World-space AABB min for fast rejection
	float	boundsMax[3];		// World-space AABB max for fast rejection
	float	frustum[6][4];		// Global frustum planes (positive outside)
	bool	hasBounds;
	bool	hasFrustum;
	bool	isParallel;
	bool	isPointLight;
	bool	isAmbient;
};

struct RasterSmokeLightingState_t {
	// 6-axis directional ambient cube in camera/billboard space:
	//   [0]=+Right, [1]=-Right, [2]=+Up, [3]=-Up, [4]=+TowardCam, [5]=-AwayFromCam
	float	cube[6][3];
	// Dominant prime light in camera/billboard space (normalized direction toward light).
	float	primeDir[3];
	float	primeWeight;
	float	primeColor[3];
	float	ambientFloorLuma;
	int		contributingLights;
};

// Matches the 10 trailing vec4 slots (160 bytes) packed into SoftParticleBlock
// (total 208 bytes <= 256-byte Vulkan dynamic UBO slice) and the matching
// OpenGL soft_particle.fs uniforms.
struct RasterSmokeUniformData_t {
	float	smokeParams[4];		// x: mode (0=off,1=scatter,2=soot), y: darknessFade, z: lightStrength, w: absorbDensity
	float	smokeExtra[4];		// x: darknessFloor, y: linearTarget, z: forwardScatterG, w: sceneColorReady
	float	cubePosX[4];
	float	cubeNegX[4];
	float	cubePosY[4];
	float	cubeNegY[4];
	float	cubePosZ[4];
	float	cubeNegZ[4];
	float	primeLightDir[4];	// xyz: billboard-space dir toward light, w: primeWeight
	float	primeLightColor[4];	// rgb: prime radiance, a: ambientFloorLuma
};

namespace smoke_detail {

static inline float MinF( float a, float b ) { return ( a < b ) ? a : b; }
static inline float MaxF( float a, float b ) { return ( a > b ) ? a : b; }
static inline float ClampF( float v, float lo, float hi ) {
	return ( v < lo ) ? lo : ( ( v > hi ) ? hi : v );
}
static inline float SmoothstepF( float edge0, float edge1, float x ) {
	if ( edge1 <= edge0 ) {
		return ( x >= edge1 ) ? 1.0f : 0.0f;
	}
	const float t = ClampF( ( x - edge0 ) / ( edge1 - edge0 ), 0.0f, 1.0f );
	return t * t * ( 3.0f - 2.0f * t );
}
static inline float LumaRec709( float r, float g, float b ) {
	return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}
static inline float Dot3( const float a[3], const float b[3] ) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static inline float Normalize3( float v[3] ) {
	const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	if ( lenSq <= 1e-12f ) {
		return 0.0f;
	}
	const float len = std::sqrt( lenSq );
	const float inv = 1.0f / len;
	v[0] *= inv;
	v[1] *= inv;
	v[2] *= inv;
	return len;
}
static inline char ToLowerAscii( char c ) {
	return ( c >= 'A' && c <= 'Z' ) ? static_cast<char>( c - 'A' + 'a' ) : c;
}
static inline bool ContainsCaseInsensitive( const char *haystack, const char *needle ) {
	if ( haystack == nullptr || needle == nullptr || needle[0] == '\0' ) {
		return false;
	}
	for ( const char *h = haystack; *h != '\0'; ++h ) {
		const char *p = h;
		const char *q = needle;
		while ( *p != '\0' && *q != '\0' && ToLowerAscii( *p ) == ToLowerAscii( *q ) ) {
			++p;
			++q;
		}
		if ( *q == '\0' ) {
			return true;
		}
	}
	return false;
}
static inline bool StartsWithCaseInsensitive( const char *text, const char *prefix ) {
	if ( text == nullptr || prefix == nullptr ) {
		return false;
	}
	while ( *prefix != '\0' ) {
		if ( *text == '\0' || ToLowerAscii( *text ) != ToLowerAscii( *prefix ) ) {
			return false;
		}
		++text;
		++prefix;
	}
	return true;
}

static inline bool NameHasEmissiveOrNonSmokeToken( const char *name ) {
	if ( name == nullptr || name[0] == '\0' ) {
		return false;
	}
	// Strictly exclude flames, sparks, plasma, electricity, flashes, flares,
	// splashes, blood/gore, weapon energy, heat haze, decals, and UI shaders.
	static const char *const kExcludeTokens[] = {
		"fire", "flame", "spark", "plasma", "electr", "lightning", "laser",
		"beam", "flash", "flare", "glow", "bloom", "blaze", "ember",
		"lava", "magma", "energy", "darkmatter", "bfg", "rail", "blaster",
		"hyper", "muzzle", "explos", "shockwave", "ripple", "hex", "splash",
		"blood", "gore", "slime", "acid", "water", "glass", "decal",
		"hud", "gui", "scope", "crosshair", "lightson", "heathaze", "testhaze",
		"warp", "shield", "tele", "bolt", "arc", "corona", "glare", "star",
		"ring", "strobe", "laser", "tracer", "shell", "brass", "drip"
	};
	for ( size_t i = 0; i < sizeof( kExcludeTokens ) / sizeof( kExcludeTokens[0] ); ++i ) {
		if ( ContainsCaseInsensitive( name, kExcludeTokens[i] ) ) {
			return true;
		}
	}
	return false;
}

static inline bool NameHasAbsorbingSootToken( const char *name ) {
	if ( name == nullptr || name[0] == '\0' ) {
		return false;
	}
	static const char *const kSootTokens[] = {
		"smoke_dark", "dark_smoke", "darksmoke", "blacksmoke", "black_smoke",
		"soot", "charcoal", "oilsmoke", "oil_smoke", "impact_smoke"
	};
	for ( size_t i = 0; i < sizeof( kSootTokens ) / sizeof( kSootTokens[0] ); ++i ) {
		if ( ContainsCaseInsensitive( name, kSootTokens[i] ) ) {
			return true;
		}
	}
	return false;
}

static inline bool NameHasAtmosphericSmokeToken( const char *name ) {
	if ( name == nullptr || name[0] == '\0' ) {
		return false;
	}
	if ( StartsWithCaseInsensitive( name, "gfx/effects/smoke/" ) ) {
		return true;
	}
	static const char *const kSmokeTokens[] = {
		"smoke", "steam", "dust", "mist", "vapor", "fume", "soot",
		"debris_cloud", "cloud_alpha", "cloud_add", "soft_alpha_trail",
		"underlit_alpha", "white_alpha", "fog_puff", "fogpuff", "smog"
	};
	for ( size_t i = 0; i < sizeof( kSmokeTokens ) / sizeof( kSmokeTokens[0] ); ++i ) {
		if ( ContainsCaseInsensitive( name, kSmokeTokens[i] ) ) {
			return true;
		}
	}
	return false;
}

static inline float PhaseHenyeyGreenstein( float cosTheta, float g ) {
	const float gc = ClampF( g, -0.85f, 0.85f );
	const float g2 = gc * gc;
	const float denom = MaxF( 1.0f + g2 - 2.0f * gc * cosTheta, 0.08f );
	return ( 1.0f - g2 ) / ( denom * std::sqrt( denom ) );
}

static inline float SrgbToLinearChannel( float c ) {
	const float x = MaxF( c, 0.0f );
	return x * x;
}

static inline float LinearToSrgbChannel( float c ) {
	return std::sqrt( ClampF( c, 0.0f, 4.0f ) );
}

} // namespace smoke_detail

// Conservative parse-time classifier shared between REN-24 and REN-29.
// Returns PARTICLE_CLASS_EMISSIVE for flames, sparks, plasma, flashes, and
// non-smoke FX so they remain completely untouched.
static inline ParticleOpticalClass_t RasterSmoke_ClassifyMaterial(
		const char *materialName,
		const char *primaryImageName,
		bool receivesLighting,
		bool isPostProcessOrDecal ) {
	if ( materialName == nullptr || materialName[0] == '\0' || receivesLighting || isPostProcessOrDecal ) {
		return PARTICLE_CLASS_EMISSIVE;
	}
	if ( smoke_detail::NameHasEmissiveOrNonSmokeToken( materialName )
		|| smoke_detail::NameHasEmissiveOrNonSmokeToken( primaryImageName ) ) {
		return PARTICLE_CLASS_EMISSIVE;
	}
	const bool isSmoke = smoke_detail::NameHasAtmosphericSmokeToken( materialName )
		|| smoke_detail::NameHasAtmosphericSmokeToken( primaryImageName );
	if ( !isSmoke ) {
		return PARTICLE_CLASS_EMISSIVE;
	}
	if ( smoke_detail::NameHasAbsorbingSootToken( materialName )
		|| smoke_detail::NameHasAbsorbingSootToken( primaryImageName ) ) {
		return PARTICLE_CLASS_ABSORBING_SOOT;
	}
	return PARTICLE_CLASS_SCATTER_SMOKE;
}

// Collapse nearby scene lights at a smoke emitter/puff sample point into a
// compact 6-axis directional ambient cube (in camera/billboard space) plus the
// dominant prime light, keeping energy bounded and smooth across light edges.
static inline void RasterSmoke_EvaluateSceneLights(
		const float samplePos[3],
		float sampleRadius,
		const float camRight[3],
		const float camUp[3],
		const float camTowardViewer[3],
		const float baseAmbientRgb[3],
		const RasterSmokeLightInput_t *lights,
		int numLights,
		RasterSmokeLightingState_t &out ) {
	std::memset( &out, 0, sizeof( out ) );
	const float rPad = smoke_detail::ClampF( sampleRadius, 4.0f, 160.0f );

	float ambRgb[3] = {
		smoke_detail::MaxF( 0.0f, baseAmbientRgb != nullptr ? baseAmbientRgb[0] : 0.0f ),
		smoke_detail::MaxF( 0.0f, baseAmbientRgb != nullptr ? baseAmbientRgb[1] : 0.0f ),
		smoke_detail::MaxF( 0.0f, baseAmbientRgb != nullptr ? baseAmbientRgb[2] : 0.0f )
	};

	struct LightContribution_t {
		float dirCam[3];
		float rgb[3];
		float luma;
	};
	LightContribution_t contribs[RASTER_SMOKE_MAX_VIEW_LIGHTS];
	int numContribs = 0;
	int bestPrimeIdx = -1;
	float bestPrimeLuma = 0.0f;

	const int count = ( lights != nullptr && numLights > 0 )
		? ( numLights < RASTER_SMOKE_MAX_VIEW_LIGHTS ? numLights : RASTER_SMOKE_MAX_VIEW_LIGHTS )
		: 0;

	for ( int i = 0; i < count; ++i ) {
		const RasterSmokeLightInput_t &L = lights[i];
		// Fast AABB early-reject skips distant map lights before frustum/sqrt math.
		if ( !L.isParallel && L.hasBounds ) {
			const float pad = rPad * 0.70f;
			if ( samplePos[0] + pad < L.boundsMin[0] || samplePos[0] - pad > L.boundsMax[0]
				|| samplePos[1] + pad < L.boundsMin[1] || samplePos[1] - pad > L.boundsMax[1]
				|| samplePos[2] + pad < L.boundsMin[2] || samplePos[2] - pad > L.boundsMax[2] ) {
				continue;
			}
		}
		const float lr = smoke_detail::MaxF( 0.0f, L.color[0] );
		const float lg = smoke_detail::MaxF( 0.0f, L.color[1] );
		const float lb = smoke_detail::MaxF( 0.0f, L.color[2] );
		if ( smoke_detail::LumaRec709( lr, lg, lb ) <= 1e-4f ) {
			continue;
		}

		// Frustum containment check (positive side is outside in id Tech 4).
		if ( !L.isParallel && L.hasFrustum ) {
			bool culled = false;
			for ( int p = 0; p < 6; ++p ) {
				const float d = L.frustum[p][0] * samplePos[0]
					+ L.frustum[p][1] * samplePos[1]
					+ L.frustum[p][2] * samplePos[2]
					+ L.frustum[p][3];
				if ( d > rPad * 0.55f ) {
					culled = true;
					break;
				}
			}
			if ( culled ) {
				continue;
			}
		}

		if ( L.isAmbient ) {
			// Overlapping map ambient light (e.g. MP maps or global room fill).
			float att = 1.0f;
			if ( !L.isParallel ) {
				const float rx = smoke_detail::MaxF( L.radius[0], 1.0f ) + rPad * 0.5f;
				const float ry = smoke_detail::MaxF( L.radius[1], 1.0f ) + rPad * 0.5f;
				const float rz = smoke_detail::MaxF( L.radius[2], 1.0f ) + rPad * 0.5f;
				const float dx = ( samplePos[0] - L.origin[0] ) / rx;
				const float dy = ( samplePos[1] - L.origin[1] ) / ry;
				const float dz = ( samplePos[2] - L.origin[2] ) / rz;
				const float normD = std::sqrt( dx * dx + dy * dy + dz * dz );
				if ( normD >= 1.0f ) {
					continue;
				}
				att = 1.0f - smoke_detail::SmoothstepF( 0.75f, 1.0f, normD );
			}
			ambRgb[0] += lr * att * 0.45f;
			ambRgb[1] += lg * att * 0.45f;
			ambRgb[2] += lb * att * 0.45f;
			out.contributingLights++;
			continue;
		}

		float worldDir[3] = { 0.0f, 0.0f, 1.0f };
		float att = 1.0f;
		if ( L.isParallel ) {
			worldDir[0] = L.direction[0];
			worldDir[1] = L.direction[1];
			worldDir[2] = L.direction[2];
			if ( smoke_detail::Normalize3( worldDir ) <= 1e-5f ) {
				worldDir[0] = 0.0f; worldDir[1] = 0.0f; worldDir[2] = 1.0f;
			}
		} else {
			const float toLight[3] = {
				L.origin[0] - samplePos[0],
				L.origin[1] - samplePos[1],
				L.origin[2] - samplePos[2]
			};
			const float rx = smoke_detail::MaxF( L.radius[0], 16.0f ) + rPad * 0.65f;
			const float ry = smoke_detail::MaxF( L.radius[1], 16.0f ) + rPad * 0.65f;
			const float rz = smoke_detail::MaxF( L.radius[2], 16.0f ) + rPad * 0.65f;
			const float nx = toLight[0] / rx;
			const float ny = toLight[1] / ry;
			const float nz = toLight[2] / rz;
			const float ellipDist = std::sqrt( nx * nx + ny * ny + nz * nz );
			if ( ellipDist >= 1.0f ) {
				continue;
			}
			const float rem = 1.0f - ellipDist;
			// Smooth volumetric falloff (C^1 at radius edge) matching id Tech 4's light envelope.
			att = rem * std::sqrt( rem );
			worldDir[0] = toLight[0];
			worldDir[1] = toLight[1];
			worldDir[2] = toLight[2];
			if ( smoke_detail::Normalize3( worldDir ) <= 1e-5f ) {
				worldDir[0] = camTowardViewer[0];
				worldDir[1] = camTowardViewer[1];
				worldDir[2] = camTowardViewer[2];
			}
		}

		const float effR = lr * att;
		const float effG = lg * att;
		const float effB = lb * att;
		const float effLuma = smoke_detail::LumaRec709( effR, effG, effB );
		if ( effLuma <= 0.004f ) {
			continue;
		}

		// Transform incoming direction into camera/billboard space.
		float dirCam[3] = {
			smoke_detail::Dot3( worldDir, camRight ),
			smoke_detail::Dot3( worldDir, camUp ),
			smoke_detail::Dot3( worldDir, camTowardViewer )
		};
		if ( smoke_detail::Normalize3( dirCam ) <= 1e-5f ) {
			dirCam[0] = 0.0f; dirCam[1] = 0.0f; dirCam[2] = 1.0f;
		}

		LightContribution_t &c = contribs[numContribs];
		c.dirCam[0] = dirCam[0];
		c.dirCam[1] = dirCam[1];
		c.dirCam[2] = dirCam[2];
		c.rgb[0] = effR;
		c.rgb[1] = effG;
		c.rgb[2] = effB;
		c.luma = effLuma;
		if ( effLuma > bestPrimeLuma ) {
			bestPrimeLuma = effLuma;
			bestPrimeIdx = numContribs;
		}
		numContribs++;
		out.contributingLights++;
	}

	// Seed all 6 faces with room/map ambient radiance.
	for ( int f = 0; f < 6; ++f ) {
		out.cube[f][0] = ambRgb[0];
		out.cube[f][1] = ambRgb[1];
		out.cube[f][2] = ambRgb[2];
	}

	// Collapse direct lights into the 6-axis directional ambient cube and pull
	// out the dominant prime light for directional wrap + Henyey-Greenstein glow.
	for ( int i = 0; i < numContribs; ++i ) {
		const LightContribution_t &c = contribs[i];
		// For the dominant prime light, keep 40% as wrapped indirect scatter inside
		// the 6-axis cube and route 60% into the explicit prime-light lobe so total
		// energy stays strictly conserved.
		const float cubeScale = ( i == bestPrimeIdx ) ? 0.40f : 1.0f;
		const float wx = c.dirCam[0] * c.dirCam[0];
		const float wy = c.dirCam[1] * c.dirCam[1];
		const float wz = c.dirCam[2] * c.dirCam[2];
		const int ix = ( c.dirCam[0] >= 0.0f ) ? 0 : 1;
		const int iy = ( c.dirCam[1] >= 0.0f ) ? 2 : 3;
		const int iz = ( c.dirCam[2] >= 0.0f ) ? 4 : 5;

		// 78% directional energy onto matching signed cube faces + 22% isotropic
		// internal multi-scatter across all 6 faces.
		const float iso = 0.22f * cubeScale;
		const float dirGain = 0.78f * cubeScale;
		for ( int f = 0; f < 6; ++f ) {
			out.cube[f][0] += c.rgb[0] * iso;
			out.cube[f][1] += c.rgb[1] * iso;
			out.cube[f][2] += c.rgb[2] * iso;
		}
		for ( int ch = 0; ch < 3; ++ch ) {
			out.cube[ix][ch] += c.rgb[ch] * ( dirGain * wx );
			out.cube[iy][ch] += c.rgb[ch] * ( dirGain * wy );
			out.cube[iz][ch] += c.rgb[ch] * ( dirGain * wz );
		}
	}

	if ( bestPrimeIdx >= 0 ) {
		const LightContribution_t &p = contribs[bestPrimeIdx];
		out.primeDir[0] = p.dirCam[0];
		out.primeDir[1] = p.dirCam[1];
		out.primeDir[2] = p.dirCam[2];
		out.primeColor[0] = p.rgb[0] * 0.60f;
		out.primeColor[1] = p.rgb[1] * 0.60f;
		out.primeColor[2] = p.rgb[2] * 0.60f;
		out.primeWeight = 1.0f;
	} else {
		out.primeDir[0] = 0.0f;
		out.primeDir[1] = 0.0f;
		out.primeDir[2] = 1.0f;
		out.primeWeight = 0.0f;
	}

	// Soft-shoulder cap on cube + prime radiance so stacked battle lights never
	// blow out smoke into clipped neon blocks while preserving true hue.
	for ( int f = 0; f < 6; ++f ) {
		const float mx = smoke_detail::MaxF( out.cube[f][0], smoke_detail::MaxF( out.cube[f][1], out.cube[f][2] ) );
		if ( mx > 1.0f ) {
			const float comp = ( 1.0f + ( mx - 1.0f ) / ( 1.0f + ( mx - 1.0f ) * 0.65f ) ) / mx;
			out.cube[f][0] *= comp;
			out.cube[f][1] *= comp;
			out.cube[f][2] *= comp;
		}
	}
	const float pmx = smoke_detail::MaxF( out.primeColor[0], smoke_detail::MaxF( out.primeColor[1], out.primeColor[2] ) );
	if ( pmx > 1.0f ) {
		const float comp = ( 1.0f + ( pmx - 1.0f ) / ( 1.0f + ( pmx - 1.0f ) * 0.65f ) ) / pmx;
		out.primeColor[0] *= comp;
		out.primeColor[1] *= comp;
		out.primeColor[2] *= comp;
	}

	out.ambientFloorLuma = smoke_detail::LumaRec709( ambRgb[0], ambRgb[1], ambRgb[2] );
}

static inline void RasterSmoke_PackUniforms(
		ParticleOpticalClass_t opticalClass,
		const RasterSmokeLightingState_t &state,
		float darknessFade,
		float darknessFloor,
		float lightStrength,
		float absorbDensity,
		float forwardScatterG,
		bool linearTarget,
		bool sceneColorReady,
		RasterSmokeUniformData_t &out ) {
	std::memset( &out, 0, sizeof( out ) );
	out.smokeParams[0] = static_cast<float>( opticalClass );
	out.smokeParams[1] = smoke_detail::ClampF( darknessFade, 0.0f, 1.0f );
	out.smokeParams[2] = smoke_detail::ClampF( lightStrength, 0.0f, 2.0f );
	out.smokeParams[3] = smoke_detail::ClampF( absorbDensity, 0.0f, 1.5f );

	out.smokeExtra[0] = smoke_detail::ClampF( darknessFloor, 0.0f, 1.0f );
	out.smokeExtra[1] = linearTarget ? 1.0f : 0.0f;
	out.smokeExtra[2] = smoke_detail::ClampF( forwardScatterG, 0.0f, 0.85f );
	out.smokeExtra[3] = sceneColorReady ? 1.0f : 0.0f;

	for ( int c = 0; c < 3; ++c ) {
		out.cubePosX[c] = state.cube[0][c];
		out.cubeNegX[c] = state.cube[1][c];
		out.cubePosY[c] = state.cube[2][c];
		out.cubeNegY[c] = state.cube[3][c];
		out.cubePosZ[c] = state.cube[4][c];
		out.cubeNegZ[c] = state.cube[5][c];
		out.primeLightDir[c] = state.primeDir[c];
		out.primeLightColor[c] = state.primeColor[c];
	}
	out.primeLightDir[3] = state.primeWeight;
	out.primeLightColor[3] = state.ambientFloorLuma;
}

// CPU reference matching the GLSL shading math in soft_particle.fs and
// soft_particle.frag for native unit testing and parity verification.
static inline void RasterSmoke_ShadeReference(
		const float inParticleRgba[4],
		const float uv[2],
		bool additiveBlend,
		const float bgSceneRgb[3],
		const RasterSmokeUniformData_t &u,
		float outRgba[4] ) {
	for ( int i = 0; i < 4; ++i ) {
		outRgba[i] = inParticleRgba[i];
	}
	if ( u.smokeParams[0] < 0.5f ) {
		return;
	}

	const bool isSoot = ( u.smokeParams[0] > 1.5f );
	const float darkFade = u.smokeParams[1];
	const float lightStrength = u.smokeParams[2];
	const float absorbDensity = u.smokeParams[3];
	const float darkFloor = u.smokeExtra[0];
	const bool linearTarget = ( u.smokeExtra[1] > 0.5f );
	const float gAniso = u.smokeExtra[2];
	const bool hasBg = ( u.smokeExtra[3] > 0.5f );

	// Spherical billboard dome normal in camera space (right, up, toward-viewer).
	const float pu = smoke_detail::ClampF( ( uv[0] - std::floor( uv[0] ) ) * 2.0f - 1.0f, -1.0f, 1.0f );
	const float pv = smoke_detail::ClampF( ( uv[1] - std::floor( uv[1] ) ) * 2.0f - 1.0f, -1.0f, 1.0f );
	const float r2 = smoke_detail::MinF( pu * pu + pv * pv, 1.0f );
	float n[3] = { pu * 0.72f, pv * 0.72f, std::sqrt( smoke_detail::MaxF( 0.08f, 1.0f - r2 * 0.52f ) ) };
	smoke_detail::Normalize3( n );

	// 1. Evaluate 6-axis directional ambient cube.
	const float nx2 = n[0] * n[0];
	const float ny2 = n[1] * n[1];
	const float nz2 = n[2] * n[2];
	const float *cx = ( n[0] >= 0.0f ) ? u.cubePosX : u.cubeNegX;
	const float *cy = ( n[1] >= 0.0f ) ? u.cubePosY : u.cubeNegY;
	const float *cz = ( n[2] >= 0.0f ) ? u.cubePosZ : u.cubeNegZ;
	float sceneIrrad[3] = {
		nx2 * cx[0] + ny2 * cy[0] + nz2 * cz[0],
		nx2 * cx[1] + ny2 * cy[1] + nz2 * cz[1],
		nx2 * cx[2] + ny2 * cy[2] + nz2 * cz[2]
	};

	// 2. Add dominant prime light with wrapped diffuse + Henyey-Greenstein forward scatter.
	if ( u.primeLightDir[3] > 0.001f ) {
		const float nDotL = smoke_detail::Dot3( n, u.primeLightDir );
		const float wrapDiff = smoke_detail::ClampF( 0.42f * nDotL + 0.58f, 0.28f, 1.0f );
		// cosTheta = dot(incomingFromLight, toViewer) = dot(-primeDir, (0,0,1)) = -primeDir.z
		const float phase = smoke_detail::ClampF(
			smoke_detail::PhaseHenyeyGreenstein( -u.primeLightDir[2], gAniso ), 0.55f, 2.35f );
		const float primeGain = ( 0.48f * wrapDiff + 0.52f * phase ) * u.primeLightDir[3];
		sceneIrrad[0] += u.primeLightColor[0] * primeGain;
		sceneIrrad[1] += u.primeLightColor[1] * primeGain;
		sceneIrrad[2] += u.primeLightColor[2] * primeGain;
	}

	const float sceneLuma = smoke_detail::LumaRec709( sceneIrrad[0], sceneIrrad[1], sceneIrrad[2] );

	// 3. Background luminance darkness fade + ambient room bounce so self-lit smoke
	// fades naturally in dark corridors while staying grounded in sunlit/bright rooms.
	float bgRgbLin[3] = { sceneIrrad[0], sceneIrrad[1], sceneIrrad[2] };
	float bgLuma = sceneLuma;
	if ( hasBg && bgSceneRgb != nullptr ) {
		bgRgbLin[0] = smoke_detail::MaxF( 0.0f, bgSceneRgb[0] );
		bgRgbLin[1] = smoke_detail::MaxF( 0.0f, bgSceneRgb[1] );
		bgRgbLin[2] = smoke_detail::MaxF( 0.0f, bgSceneRgb[2] );
		if ( !linearTarget ) {
			bgRgbLin[0] = smoke_detail::SrgbToLinearChannel( bgRgbLin[0] );
			bgRgbLin[1] = smoke_detail::SrgbToLinearChannel( bgRgbLin[1] );
			bgRgbLin[2] = smoke_detail::SrgbToLinearChannel( bgRgbLin[2] );
		}
		bgLuma = smoke_detail::LumaRec709( bgRgbLin[0], bgRgbLin[1], bgRgbLin[2] );
	}
	const float envSignal = smoke_detail::MaxF( bgLuma * 1.15f, sceneLuma * 0.55f );
	const float darkRamp = darkFloor + ( 1.0f - darkFloor ) * smoke_detail::SmoothstepF( 0.0f, 0.28f, envSignal );
	const float envDarkFactor = 1.0f + ( smoke_detail::ClampF( darkRamp, darkFloor, 1.0f ) - 1.0f ) * darkFade;

	// 4. Scene-light color & intensity modulation (in linear light space).
	float lightMod[3];
	for ( int c = 0; c < 3; ++c ) {
		const float bgBounce = hasBg ? ( bgRgbLin[c] * 0.55f ) : 0.0f;
		const float effIrrad = smoke_detail::MaxF( sceneIrrad[c], bgBounce );
		const float rawMod = smoke_detail::ClampF( darkFloor + effIrrad * 0.95f, darkFloor, 2.25f );
		const float mixed = 1.0f + ( rawMod - 1.0f ) * smoke_detail::MinF( lightStrength, 1.0f );
		const float boost = ( lightStrength > 1.0f ) ? ( 1.0f + ( lightStrength - 1.0f ) * 0.45f * effIrrad ) : 1.0f;
		lightMod[c] = smoke_detail::ClampF( mixed * boost * envDarkFactor, darkFloor * 0.5f, 2.5f );
	}

	float linRgb[3] = {
		linearTarget ? smoke_detail::MaxF( 0.0f, inParticleRgba[0] ) : smoke_detail::SrgbToLinearChannel( inParticleRgba[0] ),
		linearTarget ? smoke_detail::MaxF( 0.0f, inParticleRgba[1] ) : smoke_detail::SrgbToLinearChannel( inParticleRgba[1] ),
		linearTarget ? smoke_detail::MaxF( 0.0f, inParticleRgba[2] ) : smoke_detail::SrgbToLinearChannel( inParticleRgba[2] )
	};
	for ( int c = 0; c < 3; ++c ) {
		linRgb[c] *= lightMod[c];
	}

	// 5. Absorbing soot / dense smoke core density modulation (alpha-blended smoke).
	float alpha = inParticleRgba[3];
	if ( !additiveBlend && absorbDensity > 0.001f ) {
		const float coreWeight = smoke_detail::ClampF( alpha * ( 1.0f - r2 * 0.45f ), 0.0f, 1.0f );
		const float unlitFactor = 1.0f - smoke_detail::ClampF( sceneLuma * 0.85f, 0.0f, 1.0f );
		if ( isSoot ) {
			const float sootDark = smoke_detail::ClampF( 1.0f - absorbDensity * ( 0.48f + 0.24f * unlitFactor ), 0.18f, 1.0f );
			linRgb[0] *= sootDark;
			linRgb[1] *= sootDark;
			linRgb[2] *= sootDark;
			alpha = smoke_detail::ClampF( alpha * ( 1.0f + absorbDensity * 0.38f * ( 0.5f + 0.5f * coreWeight ) ), 0.0f, 1.0f );
		} else {
			const float smokeAbsorbDark = smoke_detail::ClampF( 1.0f - absorbDensity * 0.24f * coreWeight * unlitFactor, 0.55f, 1.0f );
			linRgb[0] *= smokeAbsorbDark;
			linRgb[1] *= smokeAbsorbDark;
			linRgb[2] *= smokeAbsorbDark;
			alpha = smoke_detail::ClampF( alpha * ( 1.0f + absorbDensity * 0.16f * coreWeight ), 0.0f, 1.0f );
		}
	}

	outRgba[0] = linearTarget ? linRgb[0] : smoke_detail::LinearToSrgbChannel( linRgb[0] );
	outRgba[1] = linearTarget ? linRgb[1] : smoke_detail::LinearToSrgbChannel( linRgb[1] );
	outRgba[2] = linearTarget ? linRgb[2] : smoke_detail::LinearToSrgbChannel( linRgb[2] );
	outRgba[3] = alpha;
}

} // namespace openq4

#endif // OPENQ4_RASTER_SMOKE_CORE_H
