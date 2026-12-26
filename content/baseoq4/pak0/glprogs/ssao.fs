// Optional compile-time specialization defines injected by draw_common.cpp so
// each OpenGL pass/method compiles without dead branches or unused-kernel VGPR
// pressure. Defaults (-1 / 0) preserve full dynamic standalone compatibility.
#ifndef SSAO_SPEC_MODE
#define SSAO_SPEC_MODE -1
#endif
#ifndef SSAO_SPEC_METHOD
#define SSAO_SPEC_METHOD -1
#endif
#ifndef SSAO_SPEC_AXIS
#define SSAO_SPEC_AXIS -1
#endif
#ifndef SSAO_SPEC_SCALE
#define SSAO_SPEC_SCALE 0
#endif
#ifndef SSAO_SPEC_MULTIPLY
#define SSAO_SPEC_MULTIPLY -1
#endif
#ifndef SSAO_SPEC_DEBUG
#define SSAO_SPEC_DEBUG -1
#endif
#ifndef SSAO_SPEC_PYRAMID
#define SSAO_SPEC_PYRAMID 0
#endif
#ifndef SSAO_SPEC_HIGH_SAMPLES
#define SSAO_SPEC_HIGH_SAMPLES -1
#endif

uniform sampler2D Scene;
uniform sampler2D DepthBuffer;
uniform sampler2D FinalDepthBuffer;
// Native PBR views (draw_common.cpp RB_PrepareSSAOIndirectField): the world
// depth without native PBR surfaces. AOField is the occlusion target mode 3
// wrote (modes 1 and 4) or the field mode 1 wrote before lighting (mode 2).
uniform sampler2D ClassicDepthBuffer;
uniform sampler2D AOField;
// 0 unfiltered: darken the lit scene in one pass, the fallback when the
// occlusion target cannot be created. 1 field: before lighting, write the
// occlusion native PBR applies to its indirect light (r) and the factor for
// classic world pixels (g); b marks pixels with world depth. 2 apply: darken
// only the classic world pixels with the field's factor. 3 occlusion: the raw
// AO of one view pixel per texel of the occlusion target, at full or half
// 4 resolve: darken the lit scene with the filtered occlusion target.
// 5 filter: one axis of the separable tent that cancels the occlusion target's
// sample patterns. 6 qtr-pack: pack 2x2 stride-4 linear view depths from
// DepthBuffer into RGBA16F (pW = (W+7)/8, pH = (H+7)/8). In mode 3 with
// SSAO_SPEC_PYRAMID=1, Scene holds the qtr-pack pyramid.
uniform float ssaoMode;
// 1: the pass is blended as a multiply into the scene target, so it writes the
// factor itself and never reads a copy of the scene (draw_common.cpp RB_STD_SSAO).
uniform float ssaoMultiply;
uniform vec2 fieldInvSize;
// xy: occlusion target size, zw: view size in pixels (modes 1, 3, 4 and 5)
uniform vec4 halfInfo;
// The texel step of the filter pass (mode 5): (1, 0) or (0, 1).
uniform vec2 blurAxis;
uniform vec2 invTexSize;
uniform vec4 projectionInfo;
uniform vec2 depthProjection;
uniform float projectionScale;
uniform float ssaoRadius;
uniform float ssaoBias;
uniform float ssaoIntensity;
uniform float ssaoPower;
uniform float ssaoMaxDistance;
uniform float ssaoSampleCount;
uniform float ssaoDebugView;
// x: r_ssaoMethod (0 SSAO, 1 HBAO, 2 GTAO, 3 reference), y: the temporal pattern
// turn, z: the classic multi-bounce albedo (GTAO only; 0 off), w: 1 when
// DepthBuffer and FinalDepthBuffer are the same image (no separate world snapshot)
uniform vec4 aoInfo;

const float kGoldenAngle = 2.39996323;
const float kCosGolden = -0.73736888;
const float kSinGolden =  0.67549029;
const float kTwoPi = 6.28318531;
const float kPi = 3.14159265;
const float kHalfPi = 1.57079633;
const float kInvSqrt2 = 0.70710678;
const float kMaxStoredDepth = 60000.0;
const float kMaxStoredSlope = 1024.0;
const float kPyramidMinDist = 16.0;
const int kMaxSamples = 32;

float SampleDepth( vec2 uv ) {
	return texture2D( DepthBuffer, uv ).x;
}

float SampleFinalDepth( vec2 uv ) {
	return texture2D( FinalDepthBuffer, uv ).x;
}

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec3 ReconstructViewPosition( vec2 uv, float depth ) {
	float viewZ = ViewSpaceZFromDepth( depth );
	vec2 ndc = uv * 2.0 - 1.0;

	return vec3(
		-viewZ * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		-viewZ * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		viewZ );
}

// Algebraically identical to ViewSpaceZFromDepth (scaled by 0.5/0.5) using
// precomputed linScale = -0.5 * depthProjection.y, linBias = 0.5 * (depthProjection.x - 1.0).
float FastViewSpaceZ( float depth, float linScale, float linBias ) {
	float denom = depth + linBias;
	if ( abs( denom ) < 0.000005 ) {
		denom = ( denom < 0.0 ) ? -0.000005 : 0.000005;
	}
	return linScale / denom;
}

float LinearizeDepthForPack( float rawDepth, float linScale, float linBias ) {
	if ( rawDepth >= 0.99999 ) {
		return -1.0;
	}
	float viewDepth = -FastViewSpaceZ( rawDepth, linScale, linBias );
	return ( viewDepth > 0.0 ) ? min( viewDepth, kMaxStoredDepth ) : -1.0;
}

#if SSAO_SPEC_PYRAMID != 0
float SampleQtrPackDepth( vec2 gridCoord, vec2 invPackSize ) {
	vec2 packTexel = floor( gridCoord * 0.5 );
	vec2 sub = gridCoord - packTexel * 2.0;
	vec4 pack = texture2D( Scene, ( packTexel + 0.5 ) * invPackSize );
	vec2 row = ( sub.y < 0.5 ) ? pack.rg : pack.ba;
	return ( sub.x < 0.5 ) ? row.x : row.y;
}
#endif

// The surface normal, and in slope the change of view depth across one view
// pixel to the right and one up. Issues all four neighbor depth fetches upfront
// before linearizing, picks the closer valid in-bounds/non-sky neighbour in 1D
// linear Z first, and clamps slopes well inside RGBA16F's finite range.
vec3 ReconstructNormal( vec2 uv, vec3 centerPos, out vec2 slope ) {
	vec2 offsetX = vec2( invTexSize.x, 0.0 );
	vec2 offsetY = vec2( 0.0, invTexSize.y );
	vec2 leftUv = uv - offsetX;
	vec2 rightUv = uv + offsetX;
	vec2 downUv = uv - offsetY;
	vec2 upUv = uv + offsetY;
	float leftD = ( leftUv.x >= 0.0 ) ? SampleDepth( leftUv ) : 1.0;
	float rightD = ( rightUv.x <= 1.0 ) ? SampleDepth( rightUv ) : 1.0;
	float downD = ( downUv.y >= 0.0 ) ? SampleDepth( downUv ) : 1.0;
	float upD = ( upUv.y <= 1.0 ) ? SampleDepth( upUv ) : 1.0;

	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	vec2 ndc = uv * 2.0 - 1.0;
	vec2 centerRay = ( ndc + projectionInfo.zw ) * projectionInfo.xy;
	vec2 stepRay = 2.0 * invTexSize * projectionInfo.xy;
	float centerZ = centerPos.z;

	bool leftValid = leftD < 0.99999;
	bool rightValid = rightD < 0.99999;
	float leftZ = leftValid ? FastViewSpaceZ( leftD, linScale, linBias ) : centerZ;
	float rightZ = rightValid ? FastViewSpaceZ( rightD, linScale, linBias ) : centerZ;
	float leftAbsDz = leftValid ? abs( centerZ - leftZ ) : 1.0e30;
	float rightAbsDz = rightValid ? abs( rightZ - centerZ ) : 1.0e30;

	vec3 tangent;
	if ( !leftValid && !rightValid ) {
		tangent = vec3( -centerZ * stepRay.x, 0.0, 0.0 );
	} else if ( leftAbsDz < rightAbsDz ) {
		vec3 leftPos = vec3( -leftZ * ( centerRay.x - stepRay.x ), -leftZ * centerRay.y, leftZ );
		tangent = centerPos - leftPos;
	} else {
		vec3 rightPos = vec3( -rightZ * ( centerRay.x + stepRay.x ), -rightZ * centerRay.y, rightZ );
		tangent = rightPos - centerPos;
	}

	bool downValid = downD < 0.99999;
	bool upValid = upD < 0.99999;
	float downZ = downValid ? FastViewSpaceZ( downD, linScale, linBias ) : centerZ;
	float upZ = upValid ? FastViewSpaceZ( upD, linScale, linBias ) : centerZ;
	float downAbsDz = downValid ? abs( centerZ - downZ ) : 1.0e30;
	float upAbsDz = upValid ? abs( upZ - centerZ ) : 1.0e30;

	vec3 bitangent;
	if ( !downValid && !upValid ) {
		bitangent = vec3( 0.0, -centerZ * stepRay.y, 0.0 );
	} else if ( downAbsDz < upAbsDz ) {
		vec3 downPos = vec3( -downZ * centerRay.x, -downZ * ( centerRay.y - stepRay.y ), downZ );
		bitangent = centerPos - downPos;
	} else {
		vec3 upPos = vec3( -upZ * centerRay.x, -upZ * ( centerRay.y + stepRay.y ), upZ );
		bitangent = upPos - centerPos;
	}

	// normalize() of a zero vector is undefined; a degenerate cross product
	// (float cancellation, zero uniforms) faces the viewer, as in post_ssao.frag.
	vec3 rawNormal = cross( tangent, bitangent );
	float rawNormalLenSq = dot( rawNormal, rawNormal );
	vec3 normal = rawNormalLenSq > 1.0e-12 ? ( rawNormal * inversesqrt( rawNormalLenSq ) ) : vec3( 0.0, 0.0, 1.0 );
	slope = clamp( vec2( -tangent.z, -bitangent.z ), vec2( -kMaxStoredSlope ), vec2( kMaxStoredSlope ) );

	if ( dot( normal, centerPos ) > 0.0 ) {
		normal = -normal;
	}

	return normal;
}

// The ordered-dither index (0..15) of a texel. Neighbours differ as much as
// possible and every 4x4 window holds each index once, so the separable tent
// of the filter (FilterMain) weighs all sixteen sample patterns equally and
// the pattern cancels instead of showing as dither.
float Bayer2( vec2 cell ) {
	return 2.0 * abs( cell.x - cell.y ) + cell.y;
}

float PatternIndex( vec2 texel ) {
	return 4.0 * Bayer2( mod( texel, 2.0 ) ) + Bayer2( mod( floor( texel * 0.5 ), 2.0 ) );
}

// ---- r_ssaoMethod 1 to 3 (REN-10): 1 HBAO, 2 GTAO, 3 the brute-force
// reference. aoInfo.x selects the kernel, aoInfo.y turns the sample patterns
// by a fraction of one pattern per frame under temporal AA (HBAO and GTAO),
// aoInfo.z is the grey albedo classic surfaces bounce light with (GTAO; 0 off).

// Abramowitz & Stegun 4.4.45 minimax acos (max error ~6.7e-5 rad).
float FastAcos( float x ) {
	float ax = min( abs( x ), 1.0 );
	float r = ( ( ( -0.0187293 * ax + 0.0742610 ) * ax - 0.2121144 ) * ax + 1.5707288 ) * sqrt( 1.0 - ax );
	return x >= 0.0 ? r : kPi - r;
}

// The cosine-weighted visible arc of one side of a slice, from the view
// direction out to horizon angle h, with the normal at angle n in the slice
// (Jimenez et al. 2016, "Practical Real-Time Strategies for Accurate Indirect
// Occlusion").
float IntegrateArc( float h, float n, float cosN, float sinN ) {
	return 0.25 * ( -cos( 2.0 * h - n ) + cosN + 2.0 * h * sinN );
}

vec2 ProjectViewPosition( vec3 position ) {
	vec2 ndc = vec2( position.x / ( -position.z * projectionInfo.x ) - projectionInfo.z,
		position.y / ( -position.z * projectionInfo.y ) - projectionInfo.w );
	return ndc * 0.5 + 0.5;
}

// Compute the monotonic raw hardware-depth acceptance band [minRawDepth, maxRawDepth]
// for samples within viewDepth +/- ssaoRadius. Samples outside this band cannot
// lie within ssaoRadius in 3D, letting every AO kernel reject sky and distant
// occluders before linearizing depth or reconstructing view positions.
void ComputeRawDepthBand( float viewDepth, float linScale, float linBias, out bool useRawBand, out float minRawDepth, out float maxRawDepth ) {
	useRawBand = depthProjection.y < -0.00001;
	minRawDepth = -1.0;
	maxRawDepth = 0.99999;
	if ( useRawBand ) {
		float rSafe = ssaoRadius * 1.002 + 0.02;
		float zMin = max( viewDepth - rSafe, 0.01 );
		float zMax = viewDepth + rSafe;
		minRawDepth = -linBias - linScale / zMin;
		maxRawDepth = min( -linBias - linScale / zMax, 0.99999 );
	}
}

// Horizon-based ambient occlusion (Bavoil, Sainz and Dimitrov 2008,
// "Image-Space Horizon-Based Ambient Occlusion"): per screen direction, march
// outward and, each time a sample rises above the highest horizon so far
// (its elevation measured above the pixel's tangent plane), add the rise in
// the horizon's sine, attenuated by 1 - (distance / radius)^2.
const float kHBAOAngleBias = 0.1;

float HorizonBasedOcclusion( vec2 uv, vec3 centerPos, vec3 normal, float radiusPixels, float patternIndex ) {
#if SSAO_SPEC_HIGH_SAMPLES == 1
	float directionCount = 8.0;
#elif SSAO_SPEC_HIGH_SAMPLES == 0
	float directionCount = 4.0;
#else
	bool eightDirs = ssaoSampleCount >= 24.0;
	float directionCount = eightDirs ? 8.0 : 4.0;
#endif
	float stepCount = clamp( floor( ssaoSampleCount / directionCount ), 2.0, 8.0 );
	float invStepCount = 1.0 / stepCount;
	float stepOffset = fract( ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0 + aoInfo.y * 0.618034 );
	float radiusSq = ssaoRadius * ssaoRadius;
	float invRadiusSq = 1.0 / max( radiusSq, 1.0e-6 );
	float viewDepth = -centerPos.z;
	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	bool useRawBand;
	float minRawDepth;
	float maxRawDepth;
	ComputeRawDepthBand( viewDepth, linScale, linBias, useRawBand, minRawDepth, maxRawDepth );
	vec2 projScale = 2.0 * projectionInfo.xy;
	vec2 projBias = ( projectionInfo.zw - vec2( 1.0 ) ) * projectionInfo.xy;
#if SSAO_SPEC_PYRAMID != 0
	vec2 viewSize = halfInfo.zw;
	vec2 centerPixel = floor( uv * viewSize );
	vec2 qLast = floor( ( viewSize + 3.0 ) * 0.25 ) - 1.0;
	vec2 invPackSize = 1.0 / floor( ( viewSize + 7.0 ) * 0.125 );
	float nearSteps = clamp( ceil( ( kPyramidMinDist - 1.0 ) / max( radiusPixels, 1.0 ) * stepCount - stepOffset ), 0.0, stepCount );
#else
	float nearSteps = stepCount;
#endif

	float phi0 = ( ( patternIndex + 0.5 + aoInfo.y ) / 16.0 ) / directionCount * kTwoPi;
	vec2 direction = vec2( cos( phi0 ), sin( phi0 ) );
	float occlusion = 0.0;
#if SSAO_SPEC_HIGH_SAMPLES == 0
	for ( int d = 0; d < 4; ++d ) {
#else
	for ( int d = 0; d < 8; ++d ) {
#if SSAO_SPEC_HIGH_SAMPLES != 1
		if ( float( d ) >= directionCount ) {
			break;
		}
#endif
#endif
		float horizon = kHBAOAngleBias;
		float directional = 0.0;
		vec2 prevPixelOffset = vec2( 0.0 );
		bool oob = false;
		// Phase 1: near full-res depth taps (L1-hot, preserves 1px contact crevices).
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= nearSteps ) {
				break;
			}
			float t = ( float( i ) + stepOffset ) * invStepCount;
			vec2 pixelOffset = floor( direction * ( t * radiusPixels + 1.0 ) + 0.5 );
			if ( pixelOffset.x == prevPixelOffset.x && pixelOffset.y == prevPixelOffset.y ) {
				continue;
			}
			prevPixelOffset = pixelOffset;
			vec2 sampleUv = uv + pixelOffset * invTexSize;
			if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
				oob = true;
				break;
			}
			float sampleDepth = SampleDepth( sampleUv );
			if ( sampleDepth < minRawDepth || sampleDepth >= maxRawDepth ) {
				continue;
			}
			float sampleZ = useRawBand
				? ( linScale / min( sampleDepth + linBias, -0.000005 ) )
				: FastViewSpaceZ( sampleDepth, linScale, linBias );
			if ( abs( sampleZ - centerPos.z ) > ssaoRadius ) {
				continue;
			}
			vec3 samplePos = vec3( -sampleZ * ( sampleUv * projScale + projBias ), sampleZ );
			vec3 delta = samplePos - centerPos;
			float distanceSq = dot( delta, delta );
			if ( distanceSq > radiusSq || distanceSq < 0.0001 ) {
				continue;
			}
			float elevation = dot( normal, delta ) * inversesqrt( distanceSq );
			if ( elevation > horizon ) {
				directional += ( elevation - horizon ) * ( 1.0 - distanceSq * invRadiusSq );
				horizon = elevation;
			}
		}
#if SSAO_SPEC_PYRAMID != 0
		// Phase 2: distant taps from the single packed quarter-res linear-Z buffer.
		float farSteps = oob ? 0.0 : ( stepCount - nearSteps );
		vec2 prevQCoord = vec2( -1.0 );
		for ( int j = 0; j < 8; ++j ) {
			if ( float( j ) >= farSteps ) {
				break;
			}
			float t = ( nearSteps + float( j ) + stepOffset ) * invStepCount;
			vec2 rawPix = centerPixel + floor( direction * ( t * radiusPixels + 1.0 ) + 0.5 );
			if ( rawPix.x < 0.0 || rawPix.y < 0.0 || rawPix.x >= viewSize.x || rawPix.y >= viewSize.y ) {
				break;
			}
			vec2 qCoord = clamp( floor( rawPix * 0.25 + 0.5 ), vec2( 0.0 ), qLast );
			if ( qCoord.x == prevQCoord.x && qCoord.y == prevQCoord.y ) {
				continue;
			}
			prevQCoord = qCoord;
			float sampleViewDepth = SampleQtrPackDepth( qCoord, invPackSize );
			if ( !( sampleViewDepth > 0.0 ) || abs( sampleViewDepth - viewDepth ) > ssaoRadius ) {
				continue;
			}
			vec2 sampleUv = ( qCoord * 4.0 + 0.5 ) * invTexSize;
			float sampleZ = -sampleViewDepth;
			vec3 samplePos = vec3( -sampleZ * ( sampleUv * projScale + projBias ), sampleZ );
			vec3 delta = samplePos - centerPos;
			float distanceSq = dot( delta, delta );
			if ( distanceSq > radiusSq || distanceSq < 0.0001 ) {
				continue;
			}
			float elevation = dot( normal, delta ) * inversesqrt( distanceSq );
			if ( elevation > horizon ) {
				directional += ( elevation - horizon ) * ( 1.0 - distanceSq * invRadiusSq );
				horizon = elevation;
			}
		}
#endif
		occlusion += directional;
#if SSAO_SPEC_HIGH_SAMPLES == 1
		direction = vec2( direction.x - direction.y, direction.x + direction.y ) * kInvSqrt2;
#elif SSAO_SPEC_HIGH_SAMPLES == 0
		direction = vec2( -direction.y, direction.x );
#else
		if ( eightDirs ) {
			direction = vec2( direction.x - direction.y, direction.x + direction.y ) * kInvSqrt2;
		} else {
			direction = vec2( -direction.y, direction.x );
		}
#endif
	}
	// Like SSAO, and unlike GTAO, HBAO is an estimate rather than a
	// visibility: r_ssaoIntensity and r_ssaoPower set its strength.
	float ao = clamp( 1.0 - occlusion / directionCount * ssaoIntensity, 0.0, 1.0 );
	return pow( ao, max( ssaoPower, 0.001 ) );
}

// Ground-truth ambient occlusion: per slice through the view direction, the
// highest horizon on each side out to the radius, then the cosine-weighted
// visibility between the two horizons, integrated analytically.
float GroundTruthOcclusion( vec2 uv, vec3 centerPos, vec3 normal, float radiusPixels, float patternIndex ) {
	float centerLenSq = dot( centerPos, centerPos );
	vec3 viewDir = centerLenSq > 1.0e-12 ? ( -centerPos * inversesqrt( centerLenSq ) ) : vec3( 0.0, 0.0, 1.0 );
	vec2 sliceXRaw = vec2( viewDir.z, -viewDir.x );
	float sliceXLenSq = dot( sliceXRaw, sliceXRaw );
	vec3 sliceX = sliceXLenSq > 1.0e-12
		? vec3( sliceXRaw.x, 0.0, sliceXRaw.y ) * inversesqrt( sliceXLenSq )
		: vec3( 1.0, 0.0, 0.0 );
	vec3 sliceY = cross( viewDir, sliceX );
#if SSAO_SPEC_HIGH_SAMPLES == 1
	float sliceCount = 2.0;
#elif SSAO_SPEC_HIGH_SAMPLES == 0
	float sliceCount = 1.0;
#else
	float sliceCount = ssaoSampleCount >= 24.0 ? 2.0 : 1.0;
#endif
	float stepCount = clamp( floor( ssaoSampleCount / ( 2.0 * sliceCount ) ), 2.0, 8.0 );
	float invStepCount = 1.0 / stepCount;
	float stepOffset = fract( ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0 + aoInfo.y * 0.618034 );
	float radiusSq = ssaoRadius * ssaoRadius;
	float falloff = 1.0 / max( ssaoRadius * 0.2, 1.0e-5 );
	float viewDepth = -centerPos.z;
	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	bool useRawBand;
	float minRawDepth;
	float maxRawDepth;
	ComputeRawDepthBand( viewDepth, linScale, linBias, useRawBand, minRawDepth, maxRawDepth );
	vec2 projScale = 2.0 * projectionInfo.xy;
	vec2 projBias = ( projectionInfo.zw - vec2( 1.0 ) ) * projectionInfo.xy;
	vec2 invProjPixel = 1.0 / ( projectionInfo.xy * invTexSize );
#if SSAO_SPEC_PYRAMID != 0
	vec2 viewSize = halfInfo.zw;
	vec2 centerPixel = floor( uv * viewSize );
	vec2 qLast = floor( ( viewSize + 3.0 ) * 0.25 ) - 1.0;
	vec2 invPackSize = 1.0 / floor( ( viewSize + 7.0 ) * 0.125 );
	float nearSteps = clamp( ceil( sqrt( max( ( kPyramidMinDist - 1.0 ) / max( radiusPixels, 1.0 ), 0.0 ) ) * stepCount - stepOffset ), 0.0, stepCount );
#else
	float nearSteps = stepCount;
#endif

	float phi0 = ( ( patternIndex + 0.5 + aoInfo.y ) / 16.0 ) / sliceCount * kPi;
	vec2 sliceCS = vec2( cos( phi0 ), sin( phi0 ) );
	float visibility = 0.0;
#if SSAO_SPEC_HIGH_SAMPLES == 0
	{
#else
	for ( int slice = 0; slice < 2; ++slice ) {
#if SSAO_SPEC_HIGH_SAMPLES != 1
		if ( float( slice ) >= sliceCount ) {
			break;
		}
#endif
#endif
		vec3 ortho = sliceCS.x * sliceX + sliceCS.y * sliceY;
		// Exact analytical screen-space projection tangent of centerPos + t * ortho.
		vec2 rawDir = vec2(
			ortho.x * viewDepth + centerPos.x * ortho.z,
			ortho.y * viewDepth + centerPos.y * ortho.z ) * invProjPixel;
		float rawDirLenSq = dot( rawDir, rawDir );
		vec2 direction = rawDirLenSq > 1.0e-12 ? ( rawDir * inversesqrt( rawDirLenSq ) ) : vec2( 1.0, 0.0 );
		vec3 axis = cross( ortho, viewDir );
		vec3 projected = normal - axis * dot( normal, axis );
		float projectedLength = length( projected );
		float cosN = clamp( dot( projected, viewDir ) / max( projectedLength, 0.00001 ), -1.0, 1.0 );
		float n = ( dot( projected, ortho ) >= 0.0 ? 1.0 : -1.0 ) * FastAcos( cosN );
		float cn = cos( n );
		float sn = sin( n );
		float lowPositive = -sn;
		float lowNegative = sn;
		float horizonPositive = lowPositive;
		float horizonNegative = lowNegative;
		vec2 prevPixelOffset = vec2( 0.0 );
		// Phase 1: near full-res depth taps (L1-hot, dense contact shadows).
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= nearSteps ) {
				break;
			}
			float t = ( float( i ) + stepOffset ) * invStepCount;
			vec2 pixelOffset = floor( direction * ( t * t * radiusPixels + 1.0 ) + 0.5 );
			if ( pixelOffset.x == prevPixelOffset.x && pixelOffset.y == prevPixelOffset.y ) {
				continue;
			}
			prevPixelOffset = pixelOffset;
			vec2 offset = pixelOffset * invTexSize;
			vec2 posUv = uv + offset;
			if ( posUv.x >= 0.0 && posUv.y >= 0.0 && posUv.x <= 1.0 && posUv.y <= 1.0 ) {
				float sampleDepth = SampleDepth( posUv );
				if ( sampleDepth >= minRawDepth && sampleDepth < maxRawDepth ) {
					float sampleZ = useRawBand
						? ( linScale / min( sampleDepth + linBias, -0.000005 ) )
						: FastViewSpaceZ( sampleDepth, linScale, linBias );
					if ( abs( sampleZ - centerPos.z ) < ssaoRadius ) {
						vec3 delta = vec3( -sampleZ * ( posUv * projScale + projBias ), sampleZ ) - centerPos;
						float distSq = dot( delta, delta );
						if ( distSq < radiusSq && distSq > 1.0e-8 ) {
							float invDist = inversesqrt( distSq );
							float distanceToSample = distSq * invDist;
							float cosH = dot( delta, viewDir ) * invDist;
							float weight = clamp( ( ssaoRadius - distanceToSample ) * falloff, 0.0, 1.0 );
							horizonPositive = max( horizonPositive, mix( lowPositive, cosH, weight ) );
						}
					}
				}
			}
			vec2 negUv = uv - offset;
			if ( negUv.x >= 0.0 && negUv.y >= 0.0 && negUv.x <= 1.0 && negUv.y <= 1.0 ) {
				float sampleDepth = SampleDepth( negUv );
				if ( sampleDepth >= minRawDepth && sampleDepth < maxRawDepth ) {
					float sampleZ = useRawBand
						? ( linScale / min( sampleDepth + linBias, -0.000005 ) )
						: FastViewSpaceZ( sampleDepth, linScale, linBias );
					if ( abs( sampleZ - centerPos.z ) < ssaoRadius ) {
						vec3 delta = vec3( -sampleZ * ( negUv * projScale + projBias ), sampleZ ) - centerPos;
						float distSq = dot( delta, delta );
						if ( distSq < radiusSq && distSq > 1.0e-8 ) {
							float invDist = inversesqrt( distSq );
							float distanceToSample = distSq * invDist;
							float cosH = dot( delta, viewDir ) * invDist;
							float weight = clamp( ( ssaoRadius - distanceToSample ) * falloff, 0.0, 1.0 );
							horizonNegative = max( horizonNegative, mix( lowNegative, cosH, weight ) );
						}
					}
				}
			}
		}
#if SSAO_SPEC_PYRAMID != 0
		// Phase 2: distant taps from the single packed quarter-res linear-Z buffer.
		float farSteps = stepCount - nearSteps;
		for ( int j = 0; j < 8; ++j ) {
			if ( float( j ) >= farSteps ) {
				break;
			}
			float t = ( nearSteps + float( j ) + stepOffset ) * invStepCount;
			vec2 pixelOffset = floor( direction * ( t * t * radiusPixels + 1.0 ) + 0.5 );
			vec2 posRaw = centerPixel + pixelOffset;
			if ( posRaw.x >= 0.0 && posRaw.y >= 0.0 && posRaw.x < viewSize.x && posRaw.y < viewSize.y ) {
				vec2 posQ = clamp( floor( posRaw * 0.25 + 0.5 ), vec2( 0.0 ), qLast );
				float posVd = SampleQtrPackDepth( posQ, invPackSize );
				if ( posVd > 0.0 && abs( posVd - viewDepth ) < ssaoRadius ) {
					vec2 posUv = ( posQ * 4.0 + 0.5 ) * invTexSize;
					float sampleZ = -posVd;
					vec3 delta = vec3( -sampleZ * ( posUv * projScale + projBias ), sampleZ ) - centerPos;
					float distSq = dot( delta, delta );
					if ( distSq < radiusSq && distSq > 1.0e-8 ) {
						float invDist = inversesqrt( distSq );
						float distanceToSample = distSq * invDist;
						float cosH = dot( delta, viewDir ) * invDist;
						float weight = clamp( ( ssaoRadius - distanceToSample ) * falloff, 0.0, 1.0 );
						horizonPositive = max( horizonPositive, mix( lowPositive, cosH, weight ) );
					}
				}
			}
			vec2 negRaw = centerPixel - pixelOffset;
			if ( negRaw.x >= 0.0 && negRaw.y >= 0.0 && negRaw.x < viewSize.x && negRaw.y < viewSize.y ) {
				vec2 negQ = clamp( floor( negRaw * 0.25 + 0.5 ), vec2( 0.0 ), qLast );
				float negVd = SampleQtrPackDepth( negQ, invPackSize );
				if ( negVd > 0.0 && abs( negVd - viewDepth ) < ssaoRadius ) {
					vec2 negUv = ( negQ * 4.0 + 0.5 ) * invTexSize;
					float sampleZ = -negVd;
					vec3 delta = vec3( -sampleZ * ( negUv * projScale + projBias ), sampleZ ) - centerPos;
					float distSq = dot( delta, delta );
					if ( distSq < radiusSq && distSq > 1.0e-8 ) {
						float invDist = inversesqrt( distSq );
						float distanceToSample = distSq * invDist;
						float cosH = dot( delta, viewDir ) * invDist;
						float weight = clamp( ( ssaoRadius - distanceToSample ) * falloff, 0.0, 1.0 );
						horizonNegative = max( horizonNegative, mix( lowNegative, cosH, weight ) );
					}
				}
			}
		}
#endif
		if ( horizonPositive <= lowPositive && horizonNegative <= lowNegative ) {
			visibility += projectedLength * ( cn + n * sn );
		} else {
			float h1 = ( horizonPositive > lowPositive )
				? ( n + clamp( FastAcos( horizonPositive ) - n, -kHalfPi, kHalfPi ) )
				: ( n + kHalfPi );
			float h0 = ( horizonNegative > lowNegative )
				? ( n + clamp( -FastAcos( horizonNegative ) - n, -kHalfPi, kHalfPi ) )
				: ( n - kHalfPi );
			visibility += projectedLength * ( IntegrateArc( h0, n, cn, sn ) + IntegrateArc( h1, n, cn, sn ) );
		}
#if SSAO_SPEC_HIGH_SAMPLES != 0
		// Second slice is orthogonal (phi0 + pi/2).
		sliceCS = vec2( -sliceCS.y, sliceCS.x );
#endif
	}
	// One slice of an open surface the view meets at an angle can exceed 1;
	// only the average over slice directions is 1. Keep it for the filter to
	// average and clamp the resolved value (PixelOcclusion), or the clamp would
	// darken every tilted surface.
	return clamp( visibility / sliceCount, 0.0, 2.0 );
}

// The brute-force reference (developer comparison only, many times GTAO's
// cost): 256 cosine-weighted rays per pixel marched in 24 steps out to the
// radius through the depth buffer.
float ReferenceOcclusion( vec3 centerPos, vec3 normal, float patternIndex ) {
	vec3 helper = abs( normal.z ) < 0.999 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 );
	vec3 tangent = normalize( cross( normal, helper ) );
	vec3 bitangent = cross( normal, tangent );
	float rotation = ( patternIndex + 0.5 ) / 16.0;
	float visible = 0.0;
	for ( int ray = 0; ray < 256; ++ray ) {
		float u = ( float( ray ) + 0.5 ) / 256.0;
		float phi = fract( float( ray ) * 0.618033989 + rotation ) * 2.0 * kPi;
		float r = sqrt( u );
		vec3 direction = tangent * ( r * cos( phi ) ) + bitangent * ( r * sin( phi ) ) + normal * sqrt( max( 0.0, 1.0 - u ) );
		float hit = 0.0;
		for ( int i = 0; i < 24; ++i ) {
			vec3 position = centerPos + direction * ( ssaoRadius * ( float( i ) + 0.5 ) / 24.0 );
			vec2 sampleUv = ProjectViewPosition( position );
			if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
				break;
			}
			float sampleDepth = SampleDepth( sampleUv );
			if ( sampleDepth >= 0.99999 ) {
				continue;
			}
			float surfaceDepth = -ViewSpaceZFromDepth( sampleDepth );
			if ( -position.z > surfaceDepth * 1.002 + 0.05
					&& length( ReconstructViewPosition( sampleUv, sampleDepth ) - centerPos ) < ssaoRadius ) {
				hit = 1.0;
				break;
			}
		}
		visible += 1.0 - hit;
	}
	return visible / 256.0;
}

// Classic surfaces bounce the light their occluders trap: GTAO's multi-bounce
// fit (PBRMath.h PBRMultiBounceAO) with one grey albedo. Native PBR applies it
// per channel with its own albedo, and specular occlusion, to the field.
float ClassicOcclusionFactor( float ao ) {
	if ( aoInfo.z <= 0.0 || ao >= 1.0 ) {
		return ao;
	}
	float v = clamp( ao, 0.0, 1.0 );
	float x = aoInfo.z;
	float bounced = ( ( v * ( 2.0404 * x - 0.3324 ) + ( 0.6417 - 4.7951 * x ) ) * v + ( 2.7552 * x + 0.6903 ) ) * v;
	return clamp( bounced, v, 1.0 );
}

// Method 0: golden-angle spiral obscurance.
float SpiralOcclusion( vec2 uv, vec3 centerPos, vec3 centerNormal, float radiusPixels, float patternIndex ) {
	float rotation = ( patternIndex + 0.5 ) * ( kTwoPi / 16.0 );
	vec2 dir = vec2( cos( rotation ), sin( rotation ) );
	float radialOffset = ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0;
	float invSampleCount = 1.0 / max( ssaoSampleCount, 1.0 );
	float radiusSq = ssaoRadius * ssaoRadius;
	float invRadius = 1.0 / max( ssaoRadius, 1.0e-5 );
	float invRangeSpan = 1.0 / max( ssaoRadius * 0.65, 1.0e-5 );
	float rangeStart = ssaoRadius * 0.35;
	float viewDepth = -centerPos.z;
	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	bool useRawBand;
	float minRawDepth;
	float maxRawDepth;
	ComputeRawDepthBand( viewDepth, linScale, linBias, useRawBand, minRawDepth, maxRawDepth );
	vec2 projScale = 2.0 * projectionInfo.xy;
	vec2 projBias = ( projectionInfo.zw - vec2( 1.0 ) ) * projectionInfo.xy;
	vec2 uvScale = radiusPixels * invTexSize;
#if SSAO_SPEC_PYRAMID != 0
	vec2 viewSize = halfInfo.zw;
	vec2 centerPixel = floor( uv * viewSize );
	vec2 qLast = floor( ( viewSize + 3.0 ) * 0.25 ) - 1.0;
	vec2 invPackSize = 1.0 / floor( ( viewSize + 7.0 ) * 0.125 );
	float pyrRatio = kPyramidMinDist / max( radiusPixels, 1.0 );
	float nearSamples = clamp( ceil( ssaoSampleCount * pyrRatio * pyrRatio - radialOffset ), 0.0, ssaoSampleCount );
#else
	float nearSamples = ssaoSampleCount;
#endif
	float accumulatedOcclusion = 0.0;
	float accumulatedWeight = 0.0;

	// Phase 1: near full-res depth taps.
	for ( int i = 0; i < kMaxSamples; ++i ) {
		if ( float( i ) >= nearSamples ) {
			break;
		}
		float spiralRadius = sqrt( ( float( i ) + radialOffset ) * invSampleCount );
		vec2 sampleDir = dir;
		dir = vec2( dir.x * kCosGolden - dir.y * kSinGolden,
			dir.x * kSinGolden + dir.y * kCosGolden );
		vec2 sampleUv = uv + sampleDir * ( spiralRadius * uvScale );
		if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
			float rtOob = clamp( ( spiralRadius - 0.35 ) * ( 1.0 / 0.65 ), 0.0, 1.0 );
			accumulatedWeight += 1.0 - rtOob * rtOob * ( 3.0 - 2.0 * rtOob );
			continue;
		}
		float sampleDepth = SampleDepth( sampleUv );
		if ( sampleDepth < minRawDepth || sampleDepth >= maxRawDepth ) {
			continue;
		}
		float sampleZ = useRawBand
			? ( linScale / min( sampleDepth + linBias, -0.000005 ) )
			: FastViewSpaceZ( sampleDepth, linScale, linBias );
		float absDz = abs( sampleZ - centerPos.z );
		if ( absDz > ssaoRadius ) {
			continue;
		}
		vec3 samplePos = vec3( -sampleZ * ( sampleUv * projScale + projBias ), sampleZ );
		vec3 toSample = samplePos - centerPos;
		float distanceSq = dot( toSample, toSample );
		if ( distanceSq <= 0.0001 || distanceSq > radiusSq ) {
			continue;
		}
		float invDist = inversesqrt( distanceSq );
		float distanceToSample = distanceSq * invDist;
		float horizon = dot( centerNormal, toSample ) - ssaoBias;
		float angularWeight = clamp( horizon * invDist, 0.0, 1.0 );
		float rt = clamp( ( distanceToSample - rangeStart ) * invRangeSpan, 0.0, 1.0 );
		float rangeWeight = 1.0 - rt * rt * ( 3.0 - 2.0 * rt );
		float dt = clamp( absDz * invRadius - 0.5, 0.0, 1.0 );
		float depthWeight = 1.0 - dt * dt * ( 3.0 - 2.0 * dt );
		float sampleWeight = rangeWeight * depthWeight;
		accumulatedOcclusion += angularWeight * sampleWeight;
		accumulatedWeight += sampleWeight;
	}
#if SSAO_SPEC_PYRAMID != 0
	// Phase 2: distant taps from the single packed quarter-res linear-Z buffer
	// (no depth-linearization division, no full-res cache thrashing).
	float farSamples = ssaoSampleCount - nearSamples;
	for ( int j = 0; j < kMaxSamples; ++j ) {
		if ( float( j ) >= farSamples ) {
			break;
		}
		float spiralRadius = sqrt( ( nearSamples + float( j ) + radialOffset ) * invSampleCount );
		vec2 sampleDir = dir;
		dir = vec2( dir.x * kCosGolden - dir.y * kSinGolden,
			dir.x * kSinGolden + dir.y * kCosGolden );
		vec2 rawPix = centerPixel + sampleDir * ( spiralRadius * radiusPixels );
		if ( rawPix.x < 0.0 || rawPix.y < 0.0 || rawPix.x >= viewSize.x || rawPix.y >= viewSize.y ) {
			float rtOob = clamp( ( spiralRadius - 0.35 ) * ( 1.0 / 0.65 ), 0.0, 1.0 );
			accumulatedWeight += 1.0 - rtOob * rtOob * ( 3.0 - 2.0 * rtOob );
			continue;
		}
		vec2 qCoord = clamp( floor( rawPix * 0.25 + 0.5 ), vec2( 0.0 ), qLast );
		float sampleViewDepth = SampleQtrPackDepth( qCoord, invPackSize );
		if ( !( sampleViewDepth > 0.0 ) ) {
			continue;
		}
		float absDz = abs( sampleViewDepth - viewDepth );
		if ( absDz > ssaoRadius ) {
			continue;
		}
		vec2 sampleUv = ( qCoord * 4.0 + 0.5 ) * invTexSize;
		float sampleZ = -sampleViewDepth;
		vec3 samplePos = vec3( -sampleZ * ( sampleUv * projScale + projBias ), sampleZ );
		vec3 toSample = samplePos - centerPos;
		float distanceSq = dot( toSample, toSample );
		if ( distanceSq <= 0.0001 || distanceSq > radiusSq ) {
			continue;
		}
		float invDist = inversesqrt( distanceSq );
		float distanceToSample = distanceSq * invDist;
		float horizon = dot( centerNormal, toSample ) - ssaoBias;
		float angularWeight = clamp( horizon * invDist, 0.0, 1.0 );
		float rt = clamp( ( distanceToSample - rangeStart ) * invRangeSpan, 0.0, 1.0 );
		float rangeWeight = 1.0 - rt * rt * ( 3.0 - 2.0 * rt );
		float dt = clamp( absDz * invRadius - 0.5, 0.0, 1.0 );
		float depthWeight = 1.0 - dt * dt * ( 3.0 - 2.0 * dt );
		float sampleWeight = rangeWeight * depthWeight;
		accumulatedOcclusion += angularWeight * sampleWeight;
		accumulatedWeight += sampleWeight;
	}
#endif

	float obscurance = ( accumulatedWeight > 0.0 ) ? ( accumulatedOcclusion / accumulatedWeight ) : 0.0;
	float ao = 1.0 - obscurance * ssaoIntensity;
	return clamp( pow( clamp( ao, 0.0, 1.0 ), max( ssaoPower, 0.001 ) ), 0.0, 1.0 );
}

// r: AO, gb: the view depth's slope (zero where the distance fade leaves no
// AO). The normal is reconstructed only once the distance fade has kept the pixel.
vec3 ComputeAmbientOcclusion( vec2 uv, vec3 centerPos, float patternIndex ) {
	float viewDepth = -centerPos.z;
	float maxDist = max( ssaoMaxDistance, 1.0 );
	float fade = 1.0 - smoothstep( maxDist * 0.5, maxDist, viewDepth );
	if ( !( fade > 0.0 ) ) {
		return vec3( 1.0, 0.0, 0.0 );
	}
	vec2 slope;
	vec3 centerNormal = ReconstructNormal( uv, centerPos, slope );
	float radiusPixels = clamp( ssaoRadius * projectionScale / max( viewDepth, 1.0 ), 2.0, 96.0 );

#if SSAO_SPEC_METHOD == 3
	float visibility = ReferenceOcclusion( centerPos, centerNormal, patternIndex );
	return vec3( mix( 1.0, visibility, fade ), slope );
#elif SSAO_SPEC_METHOD == 2
	float visibility = GroundTruthOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	return vec3( mix( 1.0, visibility, fade ), slope );
#elif SSAO_SPEC_METHOD == 1
	float visibility = HorizonBasedOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	return vec3( mix( 1.0, visibility, fade ), slope );
#elif SSAO_SPEC_METHOD == 0
	float ao = SpiralOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	return vec3( mix( 1.0, ao, fade ), slope );
#else
	if ( aoInfo.x > 0.5 ) {
		float visibility = aoInfo.x > 2.5 ? ReferenceOcclusion( centerPos, centerNormal, patternIndex )
			: aoInfo.x > 1.5 ? GroundTruthOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex )
			: HorizonBasedOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
		return vec3( mix( 1.0, visibility, fade ), slope );
	}
	float ao = SpiralOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	return vec3( mix( 1.0, ao, fade ), slope );
#endif
}

bool PixelIsForeground( vec2 uv, float sourceDepth ) {
	if ( aoInfo.w > 0.5 ) {
		return false;
	}
	float finalDepth = SampleFinalDepth( uv );
	if ( finalDepth >= 0.99999 || sourceDepth >= 0.99999 || finalDepth >= sourceDepth ) {
		return false;
	}

	float sourceViewDepth = -ViewSpaceZFromDepth( sourceDepth );
	float finalViewDepth = -ViewSpaceZFromDepth( finalDepth );
	return finalViewDepth + 1.0 < sourceViewDepth;
}

bool PixelIsForegroundWithViewDepth( vec2 uv, float sourceDepth, float sourceViewDepth ) {
	if ( aoInfo.w > 0.5 ) {
		return false;
	}
	float finalDepth = SampleFinalDepth( uv );
	if ( finalDepth >= 0.99999 || sourceDepth >= 0.99999 || finalDepth >= sourceDepth ) {
		return false;
	}
	float finalViewDepth = -ViewSpaceZFromDepth( finalDepth );
	return finalViewDepth + 1.0 < sourceViewDepth;
}

// View pixels per occlusion texel: 1 at full resolution, 2 at half, where the
// target is the view's size rounded up to even and halved.
float OcclusionScale() {
#if SSAO_SPEC_SCALE > 0
	return float( SSAO_SPEC_SCALE );
#else
	return floor( halfInfo.z / halfInfo.x + 0.5 );
#endif
}

// The view pixel whose AO an occlusion texel holds.
vec2 OcclusionPixel( vec2 texel, float scale ) {
	return min( texel * scale, halfInfo.zw - 1.0 );
}

// Mode 6: pack 2x2 stride-4 linear view depths directly from DepthBuffer into
// RGBA16F (pW = (W+7)/8, pH = (H+7)/8). halfInfo.xy = (pW, pH), halfInfo.zw = (W, H).
void DepthQtrPackMain( vec2 uv ) {
	vec2 texel = min( floor( uv * halfInfo.xy ), halfInfo.xy - 1.0 );
	vec2 maxPix = halfInfo.zw - 1.0;
	vec2 basePix = texel * 8.0;
	vec2 p0 = min( basePix, maxPix );
	vec2 p1 = min( basePix + vec2( 4.0, 0.0 ), maxPix );
	vec2 p2 = min( basePix + vec2( 0.0, 4.0 ), maxPix );
	vec2 p3 = min( basePix + vec2( 4.0, 4.0 ), maxPix );
	// Issue all four depth loads back-to-back before linearizing.
	float d0 = SampleDepth( ( p0 + 0.5 ) * invTexSize );
	float d1 = SampleDepth( ( p1 + 0.5 ) * invTexSize );
	float d2 = SampleDepth( ( p2 + 0.5 ) * invTexSize );
	float d3 = SampleDepth( ( p3 + 0.5 ) * invTexSize );
	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	gl_FragColor = vec4(
		LinearizeDepthForPack( d0, linScale, linBias ),
		LinearizeDepthForPack( d1, linScale, linBias ),
		LinearizeDepthForPack( d2, linScale, linBias ),
		LinearizeDepthForPack( d3, linScale, linBias ) );
}

// Mode 3, drawn over the occlusion target with unit texture coordinates.
void OcclusionMain( vec2 uv ) {
	vec2 texel = min( floor( uv * halfInfo.xy ), halfInfo.xy - 1.0 );
	vec2 fullPixel = OcclusionPixel( texel, OcclusionScale() );
	vec2 fullUv = ( fullPixel + 0.5 ) * invTexSize;
	float depth = SampleDepth( fullUv );
	if ( depth >= 0.99999 ) {
		gl_FragColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( !( viewDepth > 0.0 ) ) {
		gl_FragColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	float maxFilterDepth = max( ssaoMaxDistance, 1.0 ) * 1.04 + 2.0;
	if ( !( viewDepth < maxFilterDepth ) ) {
		gl_FragColor = vec4( 1.0, min( viewDepth, kMaxStoredDepth ), 0.0, 0.0 );
		return;
	}
	if ( PixelIsForegroundWithViewDepth( fullUv, depth, viewDepth ) ) {
		gl_FragColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	vec2 ndc = fullUv * 2.0 - 1.0;
	vec3 centerPos = vec3(
		viewDepth * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		viewDepth * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		-viewDepth );
	vec3 occlusion = ComputeAmbientOcclusion( fullUv, centerPos, PatternIndex( texel ) );
	float safeAo = ( occlusion.x >= 0.0 ) ? min( occlusion.x, 2.0 ) : 1.0;
	gl_FragColor = vec4( safeAo, min( viewDepth, kMaxStoredDepth ), occlusion.yz );
}

void AccumulateFilterTap1D( vec4 tap, float tapSlope, float centreDepth, float centreSlope,
		float dPix, float spatialWeight, float invTolerance, inout float weighted, inout float weight ) {
	if ( tap.g >= 0.0 ) {
		float errCenter = abs( ( tap.g + tapSlope * dPix ) - centreDepth );
		float errTap = abs( ( centreDepth - centreSlope * dPix ) - tap.g );
		float w = spatialWeight * max( 0.0, 1.0 - max( errCenter, errTap ) * invTolerance );
		weighted += tap.r * w;
		weight += w;
	}
}

void AccumulateFilterTap2D( vec4 tap, vec4 centreTap, vec2 dPixel, float spatialWeight,
		float invTolerance, inout float weighted, inout float weight ) {
	if ( tap.g >= 0.0 ) {
		float errCenter = abs( ( tap.g + dot( tap.ba, dPixel ) ) - centreTap.g );
		float errTap = abs( ( centreTap.g - dot( centreTap.ba, dPixel ) ) - tap.g );
		float w = spatialWeight * max( 0.0, 1.0 - max( errCenter, errTap ) * invTolerance );
		weighted += tap.r * w;
		weight += w;
	}
}

// Mode 5, drawn over a second target of the occlusion target's size: one axis
// (blurAxis) of a tent over five occlusion texels, weights 1/2, 1, 1, 1, 1/2.
// Uses a symmetric plane test so neither a grazing silhouette nor a sharp crease
// bleeds across depth discontinuities. All four neighbor fetches are issued
// upfront so memory latency overlaps before bilateral plane evaluation.
void FilterMain( vec2 uv ) {
	vec2 texel = min( floor( uv * halfInfo.xy ), halfInfo.xy - 1.0 );
	vec2 invHalf = 1.0 / halfInfo.xy;
	vec4 centreTap = texture2D( AOField, ( texel + 0.5 ) * invHalf );
	float maxFilterDepth = max( ssaoMaxDistance, 1.0 ) * 1.04 + 2.0;
	if ( !( centreTap.g >= 0.0 ) || !( centreTap.g < maxFilterDepth ) ) {
		gl_FragColor = centreTap;
		return;
	}
	float scale = OcclusionScale();
	vec2 pixel = OcclusionPixel( texel, scale );
	vec2 last = halfInfo.xy - 1.0;
	float invTolerance = 1.0 / max( centreTap.g * 0.03, 1.0 );
	float weighted = centreTap.r;
	float weight = 1.0;
#if SSAO_SPEC_AXIS == 0
	float yCoord = ( texel.y + 0.5 ) * invHalf.y;
	float xM2 = max( texel.x - 2.0, 0.0 );
	float xM1 = max( texel.x - 1.0, 0.0 );
	float xP1 = min( texel.x + 1.0, last.x );
	float xP2 = min( texel.x + 2.0, last.x );
	vec4 tM2 = texture2D( AOField, vec2( ( xM2 + 0.5 ) * invHalf.x, yCoord ) );
	vec4 tM1 = texture2D( AOField, vec2( ( xM1 + 0.5 ) * invHalf.x, yCoord ) );
	vec4 tP1 = texture2D( AOField, vec2( ( xP1 + 0.5 ) * invHalf.x, yCoord ) );
	vec4 tP2 = texture2D( AOField, vec2( ( xP2 + 0.5 ) * invHalf.x, yCoord ) );
	float maxPixX = halfInfo.z - 1.0;
	AccumulateFilterTap1D( tM2, tM2.b, centreTap.g, centreTap.b, pixel.x - min( xM2 * scale, maxPixX ), 0.5, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tM1, tM1.b, centreTap.g, centreTap.b, pixel.x - min( xM1 * scale, maxPixX ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tP1, tP1.b, centreTap.g, centreTap.b, pixel.x - min( xP1 * scale, maxPixX ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tP2, tP2.b, centreTap.g, centreTap.b, pixel.x - min( xP2 * scale, maxPixX ), 0.5, invTolerance, weighted, weight );
#elif SSAO_SPEC_AXIS == 1
	float xCoord = ( texel.x + 0.5 ) * invHalf.x;
	float yM2 = max( texel.y - 2.0, 0.0 );
	float yM1 = max( texel.y - 1.0, 0.0 );
	float yP1 = min( texel.y + 1.0, last.y );
	float yP2 = min( texel.y + 2.0, last.y );
	vec4 tM2 = texture2D( AOField, vec2( xCoord, ( yM2 + 0.5 ) * invHalf.y ) );
	vec4 tM1 = texture2D( AOField, vec2( xCoord, ( yM1 + 0.5 ) * invHalf.y ) );
	vec4 tP1 = texture2D( AOField, vec2( xCoord, ( yP1 + 0.5 ) * invHalf.y ) );
	vec4 tP2 = texture2D( AOField, vec2( xCoord, ( yP2 + 0.5 ) * invHalf.y ) );
	float maxPixY = halfInfo.w - 1.0;
	AccumulateFilterTap1D( tM2, tM2.a, centreTap.g, centreTap.a, pixel.y - min( yM2 * scale, maxPixY ), 0.5, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tM1, tM1.a, centreTap.g, centreTap.a, pixel.y - min( yM1 * scale, maxPixY ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tP1, tP1.a, centreTap.g, centreTap.a, pixel.y - min( yP1 * scale, maxPixY ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap1D( tP2, tP2.a, centreTap.g, centreTap.a, pixel.y - min( yP2 * scale, maxPixY ), 0.5, invTolerance, weighted, weight );
#else
	vec2 pM2 = clamp( texel - blurAxis * 2.0, vec2( 0.0 ), last );
	vec2 pM1 = clamp( texel - blurAxis, vec2( 0.0 ), last );
	vec2 pP1 = clamp( texel + blurAxis, vec2( 0.0 ), last );
	vec2 pP2 = clamp( texel + blurAxis * 2.0, vec2( 0.0 ), last );
	vec4 tM2 = texture2D( AOField, ( pM2 + 0.5 ) * invHalf );
	vec4 tM1 = texture2D( AOField, ( pM1 + 0.5 ) * invHalf );
	vec4 tP1 = texture2D( AOField, ( pP1 + 0.5 ) * invHalf );
	vec4 tP2 = texture2D( AOField, ( pP2 + 0.5 ) * invHalf );
	AccumulateFilterTap2D( tM2, centreTap, pixel - OcclusionPixel( pM2, scale ), 0.5, invTolerance, weighted, weight );
	AccumulateFilterTap2D( tM1, centreTap, pixel - OcclusionPixel( pM1, scale ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap2D( tP1, centreTap, pixel - OcclusionPixel( pP1, scale ), 1.0, invTolerance, weighted, weight );
	AccumulateFilterTap2D( tP2, centreTap, pixel - OcclusionPixel( pP2, scale ), 0.5, invTolerance, weighted, weight );
#endif
	gl_FragColor = vec4( weighted / weight, centreTap.gba );
}

// Helper for half-res bilinear plane-aware accumulation; tracks actual depth
// distance for fallback when no corner matches the plane tolerance.
void AccumulateUpsampleTap( vec4 tap, vec2 texel, vec2 pixel, float scale, float viewDepth,
		float bWeight, float invTolerance,
		inout float weighted, inout float weight, inout float closestAo, inout float closestDepthDelta ) {
	if ( !( tap.g >= 0.0 ) ) {
		return;
	}
	float predicted = tap.g + dot( tap.ba, pixel - OcclusionPixel( texel, scale ) );
	float delta = abs( predicted - viewDepth );
	float w = bWeight * max( 0.0, 1.0 - delta * invTolerance );
	weighted += tap.r * w;
	weight += w;
	float rawDelta = abs( tap.g - viewDepth );
	if ( rawDelta < closestDepthDelta ) {
		closestDepthDelta = rawDelta;
		closestAo = tap.r;
	}
}

// The AO of a view pixel from the filtered occlusion target: at full
// resolution its own texel; at half resolution the texels of the even pixels
// around it, bilinearly (one, two or four depending on pixel parity), so the
// occlusion slides with every view pixel without wasting fetches on zero-weight
// corners.
float ResolvedOcclusion( vec2 uv, float viewDepth ) {
	vec2 pixel = floor( uv * halfInfo.zw );
	float scale = OcclusionScale();
	vec2 last = halfInfo.xy - 1.0;
	vec2 invHalf = 1.0 / halfInfo.xy;
	if ( scale < 1.5 ) {
		vec4 tap = texture2D( AOField, ( min( pixel, last ) + 0.5 ) * invHalf );
		return tap.g >= 0.0 ? tap.r : 1.0;
	}
	vec2 base = floor( pixel / scale );
	vec2 fraction = ( pixel - base * scale ) / scale;
	if ( fraction.x < 0.001 && fraction.y < 0.001 ) {
		vec4 tap = texture2D( AOField, ( min( base, last ) + 0.5 ) * invHalf );
		return tap.g >= 0.0 ? tap.r : 1.0;
	}
	float invTolerance = 1.0 / max( viewDepth * 0.03, 1.0 );
	float weighted = 0.0;
	float weight = 0.0;
	float closestAo = 1.0;
	float closestDepthDelta = 1.0e30;
	if ( fraction.x < 0.001 ) {
		vec2 c0 = min( base, last );
		vec2 c1 = min( base + vec2( 0.0, 1.0 ), last );
		vec4 t0 = texture2D( AOField, ( c0 + 0.5 ) * invHalf );
		vec4 t1 = texture2D( AOField, ( c1 + 0.5 ) * invHalf );
		AccumulateUpsampleTap( t0, c0, pixel, scale, viewDepth, 1.0 - fraction.y,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t1, c1, pixel, scale, viewDepth, fraction.y,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
	} else if ( fraction.y < 0.001 ) {
		vec2 c0 = min( base, last );
		vec2 c1 = min( base + vec2( 1.0, 0.0 ), last );
		vec4 t0 = texture2D( AOField, ( c0 + 0.5 ) * invHalf );
		vec4 t1 = texture2D( AOField, ( c1 + 0.5 ) * invHalf );
		AccumulateUpsampleTap( t0, c0, pixel, scale, viewDepth, 1.0 - fraction.x,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t1, c1, pixel, scale, viewDepth, fraction.x,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
	} else {
		float wx0 = 1.0 - fraction.x;
		float wx1 = fraction.x;
		float wy0 = 1.0 - fraction.y;
		float wy1 = fraction.y;
		vec2 c00 = min( base, last );
		vec2 c10 = min( base + vec2( 1.0, 0.0 ), last );
		vec2 c01 = min( base + vec2( 0.0, 1.0 ), last );
		vec2 c11 = min( base + vec2( 1.0, 1.0 ), last );
		vec4 t00 = texture2D( AOField, ( c00 + 0.5 ) * invHalf );
		vec4 t10 = texture2D( AOField, ( c10 + 0.5 ) * invHalf );
		vec4 t01 = texture2D( AOField, ( c01 + 0.5 ) * invHalf );
		vec4 t11 = texture2D( AOField, ( c11 + 0.5 ) * invHalf );
		AccumulateUpsampleTap( t00, c00, pixel, scale, viewDepth, wx0 * wy0,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t10, c10, pixel, scale, viewDepth, wx1 * wy0,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t01, c01, pixel, scale, viewDepth, wx0 * wy1,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t11, c11, pixel, scale, viewDepth, wx1 * wy1,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
	}
	return weight > 0.0 ? weighted / weight : closestAo;
}

// The resolved AO of a world pixel at view depth viewDepth; none past the
// fade distance.
float PixelOcclusion( vec2 uv, float depth ) {
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( viewDepth <= 0.0 || viewDepth >= ssaoMaxDistance ) {
		return 1.0;
	}
	return min( ResolvedOcclusion( uv, viewDepth ), 1.0 );
}

// Mode 1. The field reads the occlusion target exactly as the classic resolve
// does, so a classic pixel darkens the same with and without native PBR.
void FieldMain( vec2 uv ) {
	float depth = SampleDepth( uv );
	if ( depth >= 0.99999 ) {
		// No world depth (sky): untouched, as the classic pass leaves it.
		gl_FragColor = vec4( 1.0, 1.0, 0.0, 1.0 );
		return;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( viewDepth <= 0.0 || PixelIsForegroundWithViewDepth( uv, depth, viewDepth ) ) {
		// A model in front of the world: untouched.
		gl_FragColor = vec4( 1.0 );
		return;
	}
	float ao = viewDepth >= ssaoMaxDistance ? 1.0 : min( ResolvedOcclusion( uv, viewDepth ), 1.0 );
	// A classic world surface is the visible one where the frame did not
	// settle in front of the classic-only snapshot.
	float classicDepth = texture2D( ClassicDepthBuffer, uv ).x;
	bool classic = classicDepth < 0.99999 && !PixelIsForeground( uv, classicDepth );
	gl_FragColor = vec4( ao, classic ? ClassicOcclusionFactor( ao ) : 1.0, 1.0, 1.0 );
}

// Mode 2. The debug view shows the field's AO, white where no AO applies, as
// the classic resolve's debug view does. When blended as a multiply into the
// scene target, write the classic factor directly so MSAA samples stay intact.
void ApplyMain( vec2 uv ) {
	vec3 field = texture2D( AOField, gl_FragCoord.xy * fieldInvSize ).rgb;
#if SSAO_SPEC_DEBUG != 0
	if ( ssaoDebugView > 0.5 ) {
		gl_FragColor = vec4( vec3( field.b > 0.5 ? field.r : 1.0 ), 1.0 );
		return;
	}
#endif
#if SSAO_SPEC_MULTIPLY == 1
	if ( field.g >= 1.0 ) {
		discard;
	}
	gl_FragColor = vec4( field.g, field.g, field.g, 1.0 );
	return;
#elif SSAO_SPEC_MULTIPLY == 0
	vec4 scene = texture2D( Scene, uv );
	gl_FragColor = vec4( scene.rgb * field.g, scene.a );
#else
	if ( ssaoMultiply > 0.5 ) {
		if ( field.g >= 1.0 ) {
			discard;
		}
		gl_FragColor = vec4( field.g, field.g, field.g, 1.0 );
		return;
	}
	vec4 scene = texture2D( Scene, uv );
	gl_FragColor = vec4( scene.rgb * field.g, scene.a );
#endif
}

// Mode 4. Multiplied into the scene, or with the debug view, the pass writes
// the factor (white where no AO applies); the validation reference darkens a
// copy of the scene instead.
void ResolveMain( vec2 uv ) {
	float ao = 1.0;
	if ( OcclusionScale() < 1.5 ) {
		vec2 pixel = floor( uv * halfInfo.zw );
		vec2 last = halfInfo.xy - 1.0;
		vec4 tap = texture2D( AOField, ( min( pixel, last ) + 0.5 ) / halfInfo.xy );
		if ( tap.g >= 0.0 && tap.g < ssaoMaxDistance ) {
			ao = min( tap.r, 1.0 );
		}
	} else {
		float depth = SampleDepth( uv );
		if ( depth < 0.99999 ) {
			float viewDepth = -ViewSpaceZFromDepth( depth );
			if ( viewDepth > 0.0 && viewDepth < ssaoMaxDistance
					&& !PixelIsForegroundWithViewDepth( uv, depth, viewDepth ) ) {
				ao = min( ResolvedOcclusion( uv, viewDepth ), 1.0 );
			}
		}
	}
#if SSAO_SPEC_DEBUG != 0
	if ( ssaoDebugView > 0.5 ) {
		gl_FragColor = vec4( ao, ao, ao, 1.0 );
		return;
	}
#endif
	ao = ClassicOcclusionFactor( ao );
#if SSAO_SPEC_MULTIPLY == 1
	if ( ao >= 1.0 ) {
		discard;
	}
	gl_FragColor = vec4( ao, ao, ao, 1.0 );
	return;
#elif SSAO_SPEC_MULTIPLY == 0
	vec4 scene = texture2D( Scene, uv );
	gl_FragColor = vec4( scene.rgb * ao, scene.a );
#else
	if ( ssaoMultiply > 0.5 ) {
		if ( ao >= 1.0 ) {
			discard;
		}
		gl_FragColor = vec4( ao, ao, ao, 1.0 );
		return;
	}
	vec4 scene = texture2D( Scene, uv );
	gl_FragColor = vec4( scene.rgb * ao, scene.a );
#endif
}

void main() {
	vec2 uv = gl_TexCoord[0].st;
#if SSAO_SPEC_MODE == 6
	DepthQtrPackMain( uv );
	return;
#elif SSAO_SPEC_MODE == 5
	FilterMain( uv );
	return;
#elif SSAO_SPEC_MODE == 4
	ResolveMain( uv );
	return;
#elif SSAO_SPEC_MODE == 3
	OcclusionMain( uv );
	return;
#elif SSAO_SPEC_MODE == 2
	ApplyMain( uv );
	return;
#elif SSAO_SPEC_MODE == 1
	FieldMain( uv );
	return;
#else
	if ( ssaoMode > 5.5 ) {
		DepthQtrPackMain( uv );
		return;
	}
	if ( ssaoMode > 4.5 ) {
		FilterMain( uv );
		return;
	}
	if ( ssaoMode > 3.5 ) {
		ResolveMain( uv );
		return;
	}
	if ( ssaoMode > 2.5 ) {
		OcclusionMain( uv );
		return;
	}
	if ( ssaoMode > 1.5 ) {
		ApplyMain( uv );
		return;
	}
	if ( ssaoMode > 0.5 ) {
		FieldMain( uv );
		return;
	}
	float depth = SampleDepth( uv );
	float viewDepth = ( depth < 0.99999 ) ? -ViewSpaceZFromDepth( depth ) : -1.0;

	if ( depth >= 0.99999 || viewDepth <= 0.0 || PixelIsForegroundWithViewDepth( uv, depth, viewDepth ) ) {
		if ( ssaoDebugView > 0.5 ) {
			gl_FragColor = vec4( 1.0 );
			return;
		}
		if ( ssaoMultiply > 0.5 ) {
			discard;
		}
		gl_FragColor = texture2D( Scene, uv );
		return;
	}

	vec3 centerPos = ReconstructViewPosition( uv, depth );
	float ao = min( ComputeAmbientOcclusion( uv, centerPos, PatternIndex( floor( uv / invTexSize ) ) ).x, 1.0 );

	if ( ssaoDebugView > 0.5 ) {
		gl_FragColor = vec4( vec3( ao ), 1.0 );
		return;
	}
	ao = ClassicOcclusionFactor( ao );
	if ( ssaoMultiply > 0.5 ) {
		if ( ao >= 1.0 ) {
			discard;
		}
		gl_FragColor = vec4( ao, ao, ao, 1.0 );
		return;
	}

	vec4 scene = texture2D( Scene, uv );
	gl_FragColor = vec4( scene.rgb * ao, scene.a );
#endif
}
