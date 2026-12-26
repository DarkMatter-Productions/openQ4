#version 450

// Screen-space ambient occlusion. A port of
// content/baseoq4/pak0/glprogs/ssao.fs, which RB_STD_SSAO draws on the OpenGL
// backend; the body below is that file with the uniforms moved into a block
// and pipeline specialization constants so each pass/method compiles without
// dead-branch or uber-shader VGPR overhead.
//
// fragUV is OpenGL's texture coordinate (0,0 = bottom-left of the view): the
// pass draws into the scene with a negative-height viewport, and every
// sampled image is a VK_Exec_CopyRender capture, stored bottom-up like an
// OpenGL texture.

// Pipeline specialization constants (constant_id 15 is reserved for lowerOrigin
// in VK_Exec_CreatePipeline). Defaults preserve dynamic uniform dispatch.
layout(constant_id = 0) const int kSpecMode = -1;		// -1 dynamic, 0..6 fixed ssaoMode
layout(constant_id = 1) const int kSpecMethod = -1;		// -1 dynamic, 0..3 fixed r_ssaoMethod
layout(constant_id = 2) const int kSpecScale = 0;		// 0 dynamic, 1 full-res, 2 half-res
// bit 0: blur axis specialized (bit 1: 0 horizontal, 1 vertical)
// bit 2: multiply specialized (bit 3: multiply value)
// bit 4: debug view specialized off
// bit 5: deferred normal specialized on
// bit 6: single-pass packed quarter-res linear-depth pyramid enabled (Scene = qtr-pack)
// bit 7: sample count tier specialized (bit 8: 0 = <24 samples, 1 = >=24 samples)
layout(constant_id = 3) const int kSpecFlags = 0;

layout(set = 0, binding = 0) uniform sampler2D Scene;
layout(set = 1, binding = 0) uniform sampler2D DepthBuffer;
layout(set = 2, binding = 0) uniform sampler2D FinalDepthBuffer;
// Native PBR views (vk_PostProcess.cpp VK_PostProcess_PrepareSSAOField): the
// world depth without native PBR surfaces. AOField is the occlusion target
// mode 3 wrote (modes 1 and 4) or the field mode 1 wrote before lighting
// (mode 2).
layout(set = 3, binding = 0) uniform sampler2D ClassicDepthBuffer;
layout(set = 4, binding = 0) uniform sampler2D AOField;

layout(std140, set = 6, binding = 0) uniform SSAOBlock {
    vec4 texInfo;			// xy: invTexSize, z: projectionScale, w: debug view
    vec4 projection;		// 1/P[0], 1/P[5], P[8], P[9]
    vec4 depthInfo;			// x: P[10], y: P[14]
    vec4 params;			// x: radius, y: bias, z: intensity, w: power
    vec4 params2;			// x: max distance, y: sample count, zw: the filter pass's texel step (mode 5)
    vec4 modeInfo;			// x: mode, y: field rows flipped, z: multiply, w: deferred normal
    vec4 halfInfo;			// xy: occlusion target size, zw: view size in pixels
    vec4 methodInfo;		// x: r_ssaoMethod (0..3), y: temporal turn, z: classic multi-bounce albedo, w: 1 when worldDepth == finalDepth
} block;

#define invTexSize			block.texInfo.xy
#define projectionScale		block.texInfo.z
#define ssaoDebugView		block.texInfo.w
#define projectionInfo		block.projection
#define depthProjection		block.depthInfo.xy
#define ssaoRadius			block.params.x
#define ssaoBias			block.params.y
#define ssaoIntensity		block.params.z
#define ssaoPower			block.params.w
#define ssaoMaxDistance		block.params2.x
#define ssaoSampleCount		block.params2.y
#define blurAxis			block.params2.zw
#define aoInfo				block.methodInfo
// 0 unfiltered: darken the lit scene in one pass, the fallback when the
// occlusion target cannot be created. 1 field: before lighting, write the
// occlusion native PBR applies to its indirect light (r) and the factor for
// classic world pixels (g); b marks pixels with world depth. 2 apply: darken
// only the classic world pixels with the field's factor. 3 occlusion: the raw
// AO of one view pixel per texel of the occlusion target, at full or half
// 4 resolve: darken the lit scene with the filtered occlusion target.
// 5 filter: one axis of the separable tent that cancels the occlusion target's
// sample patterns. 6 qtr-pack: pack 2x2 stride-4 linear view depths directly
// from DepthBuffer into RGBA16F. In mode 3 with kSpecFlags bit 6, Scene holds
// the qtr-pack pyramid.
#define ssaoMode			block.modeInfo.x
#define ssaoFieldFlip		block.modeInfo.y
#define ssaoMultiply		block.modeInfo.z

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

const float kGoldenAngle = 2.39996323;
const float kCosGolden = -0.737368878;
const float kSinGolden =  0.675490294;
const float kTwoPi = 6.28318531;
const float kPi = 3.14159265;
const float kHalfPi = 1.57079633;
const float kInvSqrt2 = 0.707106781;
const float kMaxStoredDepth = 60000.0;
const float kMaxStoredSlope = 1024.0;
const float kPyramidMinDist = 16.0;
const int kMaxSamples = 32;

float SampleDepth( vec2 uv ) {
	return textureLod( DepthBuffer, uv, 0.0 ).x;
}

float SampleFinalDepth( vec2 uv ) {
	return textureLod( FinalDepthBuffer, uv, 0.0 ).x;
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

float SampleQtrPackDepth( ivec2 gridCoord ) {
	vec4 pack = texelFetch( Scene, gridCoord >> 1, 0 );
	vec2 row = ( ( gridCoord.y & 1 ) == 0 ) ? pack.rg : pack.ba;
	return ( ( gridCoord.x & 1 ) == 0 ) ? row.x : row.y;
}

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
// for samples within viewDepth +/- ssaoRadius.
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

// Horizon-based ambient occlusion (Bavoil, Sainz and Dimitrov 2008).
const float kHBAOAngleBias = 0.1;

float HorizonBasedOcclusion( vec2 uv, vec3 centerPos, vec3 normal, float radiusPixels, float patternIndex ) {
	bool eightDirs = ( ( kSpecFlags & 128 ) != 0 ) ? ( ( kSpecFlags & 256 ) != 0 ) : ( ssaoSampleCount >= 24.0 );
	float directionCount = eightDirs ? 8.0 : 4.0;
	int dirLimit = eightDirs ? 8 : 4;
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
	const bool usePyramid = ( kSpecFlags & 64 ) != 0;
	ivec2 viewSize = ivec2( block.halfInfo.zw );
	ivec2 centerPixel = ivec2( floor( uv * block.halfInfo.zw ) );
	ivec2 qLast = ( ( viewSize + 3 ) >> 2 ) - 1;
	float nearSteps = usePyramid
		? clamp( ceil( ( kPyramidMinDist - 1.0 ) / max( radiusPixels, 1.0 ) * stepCount - stepOffset ), 0.0, stepCount )
		: stepCount;

	float phi0 = ( ( patternIndex + 0.5 + aoInfo.y ) / 16.0 ) / directionCount * kTwoPi;
	vec2 direction = vec2( cos( phi0 ), sin( phi0 ) );
	float occlusion = 0.0;
	for ( int d = 0; d < dirLimit; ++d ) {
		float horizon = kHBAOAngleBias;
		float directional = 0.0;
		ivec2 prevPixelOffset = ivec2( 0 );
		bool oob = false;
		// Phase 1: near full-res depth taps (L1-hot, preserves 1px contact crevices).
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= nearSteps ) {
				break;
			}
			float t = ( float( i ) + stepOffset ) * invStepCount;
			ivec2 pixelOffset = ivec2( floor( direction * ( t * radiusPixels + 1.0 ) + 0.5 ) );
			if ( pixelOffset == prevPixelOffset ) {
				continue;
			}
			prevPixelOffset = pixelOffset;
			vec2 sampleUv = uv + vec2( pixelOffset ) * invTexSize;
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
		if ( usePyramid && !oob ) {
			// Phase 2: distant taps from the single packed quarter-res linear-Z buffer.
			float farSteps = stepCount - nearSteps;
			ivec2 prevQCoord = ivec2( -1 );
			for ( int j = 0; j < 8; ++j ) {
				if ( float( j ) >= farSteps ) {
					break;
				}
				float t = ( nearSteps + float( j ) + stepOffset ) * invStepCount;
				ivec2 rawPix = centerPixel + ivec2( floor( direction * ( t * radiusPixels + 1.0 ) + 0.5 ) );
				if ( rawPix.x < 0 || rawPix.y < 0 || rawPix.x >= viewSize.x || rawPix.y >= viewSize.y ) {
					break;
				}
				ivec2 qCoord = clamp( ( rawPix + 2 ) >> 2, ivec2( 0 ), qLast );
				if ( qCoord == prevQCoord ) {
					continue;
				}
				prevQCoord = qCoord;
				float sampleViewDepth = SampleQtrPackDepth( qCoord );
				if ( !( sampleViewDepth > 0.0 ) || abs( sampleViewDepth - viewDepth ) > ssaoRadius ) {
					continue;
				}
				vec2 sampleUv = ( vec2( qCoord << 2 ) + 0.5 ) * invTexSize;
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
		}
		occlusion += directional;
		if ( eightDirs ) {
			direction = vec2( direction.x - direction.y, direction.x + direction.y ) * kInvSqrt2;
		} else {
			direction = vec2( -direction.y, direction.x );
		}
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
	bool twoSlices = ( ( kSpecFlags & 128 ) != 0 ) ? ( ( kSpecFlags & 256 ) != 0 ) : ( ssaoSampleCount >= 24.0 );
	float sliceCount = twoSlices ? 2.0 : 1.0;
	int sliceLimit = twoSlices ? 2 : 1;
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
	const bool usePyramid = ( kSpecFlags & 64 ) != 0;
	ivec2 viewSize = ivec2( block.halfInfo.zw );
	ivec2 centerPixel = ivec2( floor( uv * block.halfInfo.zw ) );
	ivec2 qLast = ( ( viewSize + 3 ) >> 2 ) - 1;
	float nearSteps = usePyramid
		? clamp( ceil( sqrt( max( ( kPyramidMinDist - 1.0 ) / max( radiusPixels, 1.0 ), 0.0 ) ) * stepCount - stepOffset ), 0.0, stepCount )
		: stepCount;

	float phi0 = ( ( patternIndex + 0.5 + aoInfo.y ) / 16.0 ) / sliceCount * kPi;
	vec2 sliceCS = vec2( cos( phi0 ), sin( phi0 ) );
	float visibility = 0.0;
	for ( int slice = 0; slice < sliceLimit; ++slice ) {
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
		ivec2 prevPixelOffset = ivec2( 0 );
		// Phase 1: near full-res depth taps (L1-hot, dense contact shadows).
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= nearSteps ) {
				break;
			}
			float t = ( float( i ) + stepOffset ) * invStepCount;
			ivec2 pixelOffset = ivec2( floor( direction * ( t * t * radiusPixels + 1.0 ) + 0.5 ) );
			if ( pixelOffset == prevPixelOffset ) {
				continue;
			}
			prevPixelOffset = pixelOffset;
			vec2 offset = vec2( pixelOffset ) * invTexSize;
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
		if ( usePyramid ) {
			// Phase 2: distant taps from the single packed quarter-res linear-Z buffer.
			float farSteps = stepCount - nearSteps;
			for ( int j = 0; j < 8; ++j ) {
				if ( float( j ) >= farSteps ) {
					break;
				}
				float t = ( nearSteps + float( j ) + stepOffset ) * invStepCount;
				ivec2 pixelOffset = ivec2( floor( direction * ( t * t * radiusPixels + 1.0 ) + 0.5 ) );
				ivec2 posRaw = centerPixel + pixelOffset;
				if ( posRaw.x >= 0 && posRaw.y >= 0 && posRaw.x < viewSize.x && posRaw.y < viewSize.y ) {
					ivec2 posQ = clamp( ( posRaw + 2 ) >> 2, ivec2( 0 ), qLast );
					float posVd = SampleQtrPackDepth( posQ );
					if ( posVd > 0.0 && abs( posVd - viewDepth ) < ssaoRadius ) {
						vec2 posUv = ( vec2( posQ << 2 ) + 0.5 ) * invTexSize;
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
				ivec2 negRaw = centerPixel - pixelOffset;
				if ( negRaw.x >= 0 && negRaw.y >= 0 && negRaw.x < viewSize.x && negRaw.y < viewSize.y ) {
					ivec2 negQ = clamp( ( negRaw + 2 ) >> 2, ivec2( 0 ), qLast );
					float negVd = SampleQtrPackDepth( negQ );
					if ( negVd > 0.0 && abs( negVd - viewDepth ) < ssaoRadius ) {
						vec2 negUv = ( vec2( negQ << 2 ) + 0.5 ) * invTexSize;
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
		}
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
		if ( twoSlices ) {
			sliceCS = vec2( -sliceCS.y, sliceCS.x );
		}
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
	const bool usePyramid = ( kSpecFlags & 64 ) != 0;
	ivec2 viewSize = ivec2( block.halfInfo.zw );
	vec2 centerPixel = floor( uv * block.halfInfo.zw );
	ivec2 qLast = ( ( viewSize + 3 ) >> 2 ) - 1;
	float pyrRatio = kPyramidMinDist / max( radiusPixels, 1.0 );
	float nearSamples = usePyramid
		? clamp( ceil( ssaoSampleCount * pyrRatio * pyrRatio - radialOffset ), 0.0, ssaoSampleCount )
		: ssaoSampleCount;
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
	if ( usePyramid ) {
		// Phase 2: distant taps from the single packed quarter-res linear-Z buffer.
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
			if ( rawPix.x < 0.0 || rawPix.y < 0.0 || rawPix.x >= block.halfInfo.z || rawPix.y >= block.halfInfo.w ) {
				float rtOob = clamp( ( spiralRadius - 0.35 ) * ( 1.0 / 0.65 ), 0.0, 1.0 );
				accumulatedWeight += 1.0 - rtOob * rtOob * ( 3.0 - 2.0 * rtOob );
				continue;
			}
			ivec2 qCoord = clamp( ivec2( floor( rawPix * 0.25 + 0.5 ) ), ivec2( 0 ), qLast );
			float sampleViewDepth = SampleQtrPackDepth( qCoord );
			if ( !( sampleViewDepth > 0.0 ) ) {
				continue;
			}
			float absDz = abs( sampleViewDepth - viewDepth );
			if ( absDz > ssaoRadius ) {
				continue;
			}
			vec2 sampleUv = ( vec2( qCoord << 2 ) + 0.5 ) * invTexSize;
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
	}

	float obscurance = ( accumulatedWeight > 0.0 ) ? ( accumulatedOcclusion / accumulatedWeight ) : 0.0;
	float ao = 1.0 - obscurance * ssaoIntensity;
	return clamp( pow( clamp( ao, 0.0, 1.0 ), max( ssaoPower, 0.001 ) ), 0.0, 1.0 );
}

// r: AO, gb: the view depth's slope (zero where the distance fade leaves no
// AO). The normal is reconstructed only once the distance fade has kept the pixel.
vec3 ComputeAmbientOcclusion( vec2 uv, vec3 centerPos, float patternIndex ) {
	vec2 slope = vec2( 0.0 );
	vec3 centerNormal = vec3( 0.0 );
	bool deferredNormal = ( ( kSpecFlags & 32 ) != 0 ) ? true : ( block.modeInfo.w > 0.5 );
	// r_vkSSAODeferredNormal 0: the reference order, the normal before the fade.
	if ( !deferredNormal ) centerNormal = ReconstructNormal( uv, centerPos, slope );
	float viewDepth = -centerPos.z;
	float maxDist = max( ssaoMaxDistance, 1.0 );
	float fade = 1.0 - smoothstep( maxDist * 0.5, maxDist, viewDepth );
	if ( !( fade > 0.0 ) ) {
		return vec3( 1.0, 0.0, 0.0 );
	}
	if ( deferredNormal ) centerNormal = ReconstructNormal( uv, centerPos, slope );

	float radiusPixels = clamp( ssaoRadius * projectionScale / max( viewDepth, 1.0 ), 2.0, 96.0 );

	int method = ( kSpecMethod >= 0 ) ? kSpecMethod : int( floor( aoInfo.x + 0.5 ) );
	float visibility;
	if ( method == 3 ) {
		visibility = ReferenceOcclusion( centerPos, centerNormal, patternIndex );
	} else if ( method == 2 ) {
		visibility = GroundTruthOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	} else if ( method == 1 ) {
		visibility = HorizonBasedOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	} else {
		visibility = SpiralOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
	}
	return vec3( mix( 1.0, visibility, fade ), slope );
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
int OcclusionScale() {
	if ( kSpecScale > 0 ) {
		return kSpecScale;
	}
	return int( floor( block.halfInfo.z / block.halfInfo.x + 0.5 ) );
}

// The view pixel whose AO an occlusion texel holds.
ivec2 OcclusionPixel( ivec2 texel, int scale ) {
	return min( texel * scale, ivec2( block.halfInfo.zw ) - 1 );
}

// Mode 6: pack 2x2 stride-4 linear view depths directly from DepthBuffer into
// RGBA16F (pW = (W+7)/8, pH = (H+7)/8). halfInfo.xy = (pW, pH), halfInfo.zw = (W, H).
void DepthQtrPackMain( vec2 uv ) {
	ivec2 texel = min( ivec2( uv * block.halfInfo.xy ), ivec2( block.halfInfo.xy ) - 1 );
	ivec2 maxPix = ivec2( block.halfInfo.zw ) - 1;
	ivec2 basePix = texel << 3;
	ivec2 p0 = min( basePix, maxPix );
	ivec2 p1 = min( basePix + ivec2( 4, 0 ), maxPix );
	ivec2 p2 = min( basePix + ivec2( 0, 4 ), maxPix );
	ivec2 p3 = min( basePix + ivec2( 4, 4 ), maxPix );
	// Issue all four depth loads back-to-back before linearizing.
	float d0 = SampleDepth( ( vec2( p0 ) + 0.5 ) * invTexSize );
	float d1 = SampleDepth( ( vec2( p1 ) + 0.5 ) * invTexSize );
	float d2 = SampleDepth( ( vec2( p2 ) + 0.5 ) * invTexSize );
	float d3 = SampleDepth( ( vec2( p3 ) + 0.5 ) * invTexSize );
	float linScale = -0.5 * depthProjection.y;
	float linBias = 0.5 * ( depthProjection.x - 1.0 );
	outColor = vec4(
		LinearizeDepthForPack( d0, linScale, linBias ),
		LinearizeDepthForPack( d1, linScale, linBias ),
		LinearizeDepthForPack( d2, linScale, linBias ),
		LinearizeDepthForPack( d3, linScale, linBias ) );
}

// Mode 3, drawn over the occlusion target.
void OcclusionMain( vec2 uv ) {
	ivec2 texel = min( ivec2( uv * block.halfInfo.xy ), ivec2( block.halfInfo.xy ) - 1 );
	ivec2 fullPixel = OcclusionPixel( texel, OcclusionScale() );
	vec2 fullUv = ( vec2( fullPixel ) + 0.5 ) * invTexSize;
	float depth = SampleDepth( fullUv );
	if ( depth >= 0.99999 ) {
		outColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( !( viewDepth > 0.0 ) ) {
		outColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	float maxFilterDepth = max( ssaoMaxDistance, 1.0 ) * 1.04 + 2.0;
	if ( !( viewDepth < maxFilterDepth ) ) {
		outColor = vec4( 1.0, min( viewDepth, kMaxStoredDepth ), 0.0, 0.0 );
		return;
	}
	if ( PixelIsForegroundWithViewDepth( fullUv, depth, viewDepth ) ) {
		outColor = vec4( 1.0, -1.0, 0.0, 0.0 );
		return;
	}
	vec2 ndc = fullUv * 2.0 - 1.0;
	vec3 centerPos = vec3(
		viewDepth * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		viewDepth * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		-viewDepth );
	vec3 occlusion = ComputeAmbientOcclusion( fullUv, centerPos, PatternIndex( vec2( texel ) ) );
	float safeAo = ( occlusion.x >= 0.0 ) ? min( occlusion.x, 2.0 ) : 1.0;
	outColor = vec4( safeAo, min( viewDepth, kMaxStoredDepth ), occlusion.yz );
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
	ivec2 texel = min( ivec2( uv * block.halfInfo.xy ), ivec2( block.halfInfo.xy ) - 1 );
	vec4 centreTap = texelFetch( AOField, texel, 0 );
	// Pixels with no AO (g < 0) or strictly beyond the fade + 3% plane tolerance
	// pass through untouched: resolve ignores >= ssaoMaxDistance and no pixel
	// below ssaoMaxDistance gives non-zero bilateral weight past 1.04*max+2.
	float maxFilterDepth = max( ssaoMaxDistance, 1.0 ) * 1.04 + 2.0;
	if ( !( centreTap.g >= 0.0 ) || !( centreTap.g < maxFilterDepth ) ) {
		outColor = centreTap;
		return;
	}
	int scale = OcclusionScale();
	ivec2 pixel = OcclusionPixel( texel, scale );
	ivec2 last = ivec2( block.halfInfo.xy ) - 1;
	ivec2 maxPixel = ivec2( block.halfInfo.zw ) - 1;
	float invTolerance = 1.0 / max( centreTap.g * 0.03, 1.0 );
	float weighted = centreTap.r;
	float weight = 1.0;
	if ( ( kSpecFlags & 1 ) != 0 ) {
		if ( ( kSpecFlags & 2 ) == 0 ) {
			// Horizontal axis: slope is tap.b only.
			int xM2 = max( texel.x - 2, 0 );
			int xM1 = max( texel.x - 1, 0 );
			int xP1 = min( texel.x + 1, last.x );
			int xP2 = min( texel.x + 2, last.x );
			vec4 tM2 = texelFetch( AOField, ivec2( xM2, texel.y ), 0 );
			vec4 tM1 = texelFetch( AOField, ivec2( xM1, texel.y ), 0 );
			vec4 tP1 = texelFetch( AOField, ivec2( xP1, texel.y ), 0 );
			vec4 tP2 = texelFetch( AOField, ivec2( xP2, texel.y ), 0 );
			AccumulateFilterTap1D( tM2, tM2.b, centreTap.g, centreTap.b, float( pixel.x - min( xM2 * scale, maxPixel.x ) ), 0.5, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tM1, tM1.b, centreTap.g, centreTap.b, float( pixel.x - min( xM1 * scale, maxPixel.x ) ), 1.0, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tP1, tP1.b, centreTap.g, centreTap.b, float( pixel.x - min( xP1 * scale, maxPixel.x ) ), 1.0, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tP2, tP2.b, centreTap.g, centreTap.b, float( pixel.x - min( xP2 * scale, maxPixel.x ) ), 0.5, invTolerance, weighted, weight );
		} else {
			// Vertical axis: slope is tap.a only.
			int yM2 = max( texel.y - 2, 0 );
			int yM1 = max( texel.y - 1, 0 );
			int yP1 = min( texel.y + 1, last.y );
			int yP2 = min( texel.y + 2, last.y );
			vec4 tM2 = texelFetch( AOField, ivec2( texel.x, yM2 ), 0 );
			vec4 tM1 = texelFetch( AOField, ivec2( texel.x, yM1 ), 0 );
			vec4 tP1 = texelFetch( AOField, ivec2( texel.x, yP1 ), 0 );
			vec4 tP2 = texelFetch( AOField, ivec2( texel.x, yP2 ), 0 );
			AccumulateFilterTap1D( tM2, tM2.a, centreTap.g, centreTap.a, float( pixel.y - min( yM2 * scale, maxPixel.y ) ), 0.5, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tM1, tM1.a, centreTap.g, centreTap.a, float( pixel.y - min( yM1 * scale, maxPixel.y ) ), 1.0, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tP1, tP1.a, centreTap.g, centreTap.a, float( pixel.y - min( yP1 * scale, maxPixel.y ) ), 1.0, invTolerance, weighted, weight );
			AccumulateFilterTap1D( tP2, tP2.a, centreTap.g, centreTap.a, float( pixel.y - min( yP2 * scale, maxPixel.y ) ), 0.5, invTolerance, weighted, weight );
		}
	} else {
		ivec2 axis = ivec2( blurAxis );
		ivec2 pM2 = clamp( texel - axis * 2, ivec2( 0 ), last );
		ivec2 pM1 = clamp( texel - axis, ivec2( 0 ), last );
		ivec2 pP1 = clamp( texel + axis, ivec2( 0 ), last );
		ivec2 pP2 = clamp( texel + axis * 2, ivec2( 0 ), last );
		vec4 tM2 = texelFetch( AOField, pM2, 0 );
		vec4 tM1 = texelFetch( AOField, pM1, 0 );
		vec4 tP1 = texelFetch( AOField, pP1, 0 );
		vec4 tP2 = texelFetch( AOField, pP2, 0 );
		AccumulateFilterTap2D( tM2, centreTap, vec2( pixel - OcclusionPixel( pM2, scale ) ), 0.5, invTolerance, weighted, weight );
		AccumulateFilterTap2D( tM1, centreTap, vec2( pixel - OcclusionPixel( pM1, scale ) ), 1.0, invTolerance, weighted, weight );
		AccumulateFilterTap2D( tP1, centreTap, vec2( pixel - OcclusionPixel( pP1, scale ) ), 1.0, invTolerance, weighted, weight );
		AccumulateFilterTap2D( tP2, centreTap, vec2( pixel - OcclusionPixel( pP2, scale ) ), 0.5, invTolerance, weighted, weight );
	}
	outColor = vec4( weighted / weight, centreTap.gba );
}

// Helper for half-res bilinear plane-aware accumulation; tracks actual depth
// distance for fallback when no corner matches the plane tolerance.
void AccumulateUpsampleTap( vec4 tap, ivec2 texel, ivec2 pixel, int scale, float viewDepth,
		float bWeight, float invTolerance,
		inout float weighted, inout float weight, inout float closestAo, inout float closestDepthDelta ) {
	if ( !( tap.g >= 0.0 ) ) {
		return;
	}
	float predicted = tap.g + dot( tap.ba, vec2( pixel - OcclusionPixel( texel, scale ) ) );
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
	ivec2 pixel = ivec2( uv * block.halfInfo.zw );
	int scale = OcclusionScale();
	ivec2 last = ivec2( block.halfInfo.xy ) - 1;
	if ( scale <= 1 ) {
		vec4 tap = texelFetch( AOField, min( pixel, last ), 0 );
		return tap.g >= 0.0 ? tap.r : 1.0;
	}
	ivec2 base = pixel / scale;
	ivec2 rem = pixel - base * scale;
	if ( rem.x == 0 && rem.y == 0 ) {
		vec4 tap = texelFetch( AOField, min( base, last ), 0 );
		return tap.g >= 0.0 ? tap.r : 1.0;
	}
	vec2 fraction = vec2( rem ) / float( scale );
	float invTolerance = 1.0 / max( viewDepth * 0.03, 1.0 );
	float weighted = 0.0;
	float weight = 0.0;
	float closestAo = 1.0;
	float closestDepthDelta = 1.0e30;
	if ( rem.x == 0 ) {
		ivec2 c0 = min( base, last );
		ivec2 c1 = min( base + ivec2( 0, 1 ), last );
		vec4 t0 = texelFetch( AOField, c0, 0 );
		vec4 t1 = texelFetch( AOField, c1, 0 );
		AccumulateUpsampleTap( t0, c0, pixel, scale, viewDepth, 1.0 - fraction.y,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t1, c1, pixel, scale, viewDepth, fraction.y,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
	} else if ( rem.y == 0 ) {
		ivec2 c0 = min( base, last );
		ivec2 c1 = min( base + ivec2( 1, 0 ), last );
		vec4 t0 = texelFetch( AOField, c0, 0 );
		vec4 t1 = texelFetch( AOField, c1, 0 );
		AccumulateUpsampleTap( t0, c0, pixel, scale, viewDepth, 1.0 - fraction.x,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
		AccumulateUpsampleTap( t1, c1, pixel, scale, viewDepth, fraction.x,
			invTolerance, weighted, weight, closestAo, closestDepthDelta );
	} else {
		float wx0 = 1.0 - fraction.x;
		float wx1 = fraction.x;
		float wy0 = 1.0 - fraction.y;
		float wy1 = fraction.y;
		ivec2 c00 = min( base, last );
		ivec2 c10 = min( base + ivec2( 1, 0 ), last );
		ivec2 c01 = min( base + ivec2( 0, 1 ), last );
		ivec2 c11 = min( base + ivec2( 1, 1 ), last );
		vec4 t00 = texelFetch( AOField, c00, 0 );
		vec4 t10 = texelFetch( AOField, c10, 0 );
		vec4 t01 = texelFetch( AOField, c01, 0 );
		vec4 t11 = texelFetch( AOField, c11, 0 );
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
		outColor = vec4( 1.0, 1.0, 0.0, 1.0 );
		return;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( viewDepth <= 0.0 || PixelIsForegroundWithViewDepth( uv, depth, viewDepth ) ) {
		// A model in front of the world: untouched.
		outColor = vec4( 1.0 );
		return;
	}
	float ao = viewDepth >= ssaoMaxDistance ? 1.0 : min( ResolvedOcclusion( uv, viewDepth ), 1.0 );
	// A classic world surface is the visible one where the frame did not
	// settle in front of the classic-only snapshot.
	float classicDepth = texture( ClassicDepthBuffer, uv ).x;
	bool classic = classicDepth < 0.99999 && !PixelIsForeground( uv, classicDepth );
	outColor = vec4( ao, classic ? ClassicOcclusionFactor( ao ) : 1.0, 1.0, 1.0 );
}

// Mode 2. The debug view shows the field's AO, white where no AO applies, as
// the classic resolve's debug view does.
void ApplyMain( vec2 uv ) {
	ivec2 texel = ivec2( gl_FragCoord.xy );
	if ( ssaoFieldFlip > 0.5 ) {
		texel.y = textureSize( AOField, 0 ).y - 1 - texel.y;
	}
	vec3 field = texelFetch( AOField, texel, 0 ).rgb;
	bool isDebug = ( ( kSpecFlags & 16 ) != 0 ) ? false : ( ssaoDebugView > 0.5 );
	if ( isDebug ) {
		outColor = vec4( vec3( field.b > 0.5 ? field.r : 1.0 ), 1.0 );
		return;
	}
	bool isMultiply = ( ( kSpecFlags & 4 ) != 0 ) ? ( ( kSpecFlags & 8 ) != 0 ) : ( ssaoMultiply > 0.5 );
	if ( isMultiply ) {
		if ( field.g >= 1.0 ) {
			discard;
		}
		outColor = vec4( field.g, field.g, field.g, 1.0 );
		return;
	}
	vec4 scene = texture( Scene, uv );
	outColor = vec4( scene.rgb * field.g, scene.a );
}

// Mode 4. Multiplied into the scene, or with the debug view, the pass writes
// the factor (white where no AO applies); the validation reference darkens a
// copy of the scene instead.
void ResolveMain( vec2 uv ) {
	float ao = 1.0;
	if ( OcclusionScale() <= 1 ) {
		// At full resolution, OcclusionMain already evaluated the exact
		// DepthBuffer/FinalDepthBuffer foreground and sky mask into tap.g (< 0)
		// and stored viewDepth in tap.g, so skip redundant depth fetches here.
		ivec2 pixel = ivec2( uv * block.halfInfo.zw );
		ivec2 last = ivec2( block.halfInfo.xy ) - 1;
		vec4 tap = texelFetch( AOField, min( pixel, last ), 0 );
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
	bool isDebug = ( ( kSpecFlags & 16 ) != 0 ) ? false : ( ssaoDebugView > 0.5 );
	if ( isDebug ) {
		outColor = vec4( ao, ao, ao, 1.0 );
		return;
	}
	ao = ClassicOcclusionFactor( ao );
	bool isMultiply = ( ( kSpecFlags & 4 ) != 0 ) ? ( ( kSpecFlags & 8 ) != 0 ) : ( ssaoMultiply > 0.5 );
	if ( isMultiply ) {
		if ( ao >= 1.0 ) {
			discard;
		}
		outColor = vec4( ao, ao, ao, 1.0 );
		return;
	}
	vec4 scene = texture( Scene, uv );
	outColor = vec4( scene.rgb * ao, scene.a );
}

void main() {
	vec2 uv = fragUV;
	int mode = ( kSpecMode >= 0 ) ? kSpecMode : int( floor( ssaoMode + 0.5 ) );
	if ( mode == 6 ) {
		DepthQtrPackMain( uv );
		return;
	}
	if ( mode == 5 ) {
		FilterMain( uv );
		return;
	}
	if ( mode == 4 ) {
		ResolveMain( uv );
		return;
	}
	if ( mode == 3 ) {
		OcclusionMain( uv );
		return;
	}
	if ( mode == 2 ) {
		ApplyMain( uv );
		return;
	}
	if ( mode == 1 ) {
		FieldMain( uv );
		return;
	}
	float depth = SampleDepth( uv );
	float viewDepth = ( depth < 0.99999 ) ? -ViewSpaceZFromDepth( depth ) : -1.0;

	if ( depth >= 0.99999 || viewDepth <= 0.0 || PixelIsForegroundWithViewDepth( uv, depth, viewDepth ) ) {
		if ( ssaoDebugView > 0.5 ) {
			outColor = vec4( 1.0 );
			return;
		}
		if ( ssaoMultiply > 0.5 ) {
			discard;
		}
		outColor = texture( Scene, uv );
		return;
	}

	vec3 centerPos = ReconstructViewPosition( uv, depth );
	float ao = min( ComputeAmbientOcclusion( uv, centerPos, PatternIndex( floor( uv / invTexSize ) ) ).x, 1.0 );

	if ( ssaoDebugView > 0.5 ) {
		outColor = vec4( vec3( ao ), 1.0 );
		return;
	}
	ao = ClassicOcclusionFactor( ao );
	if ( ssaoMultiply > 0.5 ) {
		if ( ao >= 1.0 ) {
			discard;
		}
		outColor = vec4( ao, ao, ao, 1.0 );
		return;
	}

	vec4 scene = texture( Scene, uv );
	outColor = vec4( scene.rgb * ao, scene.a );
}
