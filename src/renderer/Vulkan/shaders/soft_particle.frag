#version 450
#extension GL_GOOGLE_include_directive : require
#include "framebuffer_coords.glsl"

// Soft particles + REN-24 opt-in environment-aware lit and absorbing raster smoke:
// A BSE sprite fades out where it meets the opaque scene behind it and, when
// r_smokeLighting is enabled on classified smoke/steam/dust/soot materials,
// attenuates against dark backgrounds, picks up nearby scene lights via a
// 6-axis directional ambient cube + dominant prime light, and darkens dense
// absorbing soot cores. A port of content/baseoq4/pak0/glprogs/soft_particle.fs.
//
// SceneDepth (_currentDepth) and SceneColor (_currentRender) are both stored
// bottom-up like OpenGL textures, and the Vulkan clip-z fixup keeps depth
// values identical to OpenGL's. Vulkan's gl_FragCoord has a top-left origin,
// so its y is flipped into OpenGL's window space before indexing either capture.

layout(set = 0, binding = 0) uniform sampler2D ParticleTexture;
layout(set = 1, binding = 0) uniform sampler2D SceneDepth;
layout(set = 2, binding = 0) uniform sampler2D SceneColor;

layout(std140, set = 6, binding = 0) uniform SoftParticleBlock {
    vec4 depthInfo;			// xy: depthProjection (P[10], P[14]), z: fade distance (<=0 off), w: additive blend
    vec4 viewInfo;			// xy: viewport origin (OpenGL window space), zw: 1 / depth texture size
    vec4 framebuffer;		// x: framebuffer height, yz: 1 / scene color texture size, w: unused
    vec4 smokeParams;		// x: mode (0=off,1=scatter,2=soot), y: darknessFade, z: lightStrength, w: absorbDensity
    vec4 smokeExtra;		// x: darknessFloor, y: linearTarget, z: forwardScatterG, w: sceneColorReady
    vec4 smokeCubePosX;
    vec4 smokeCubeNegX;
    vec4 smokeCubePosY;
    vec4 smokeCubeNegY;
    vec4 smokeCubePosZ;
    vec4 smokeCubeNegZ;
    vec4 smokePrimeDir;		// xyz: billboard-space dir toward prime light, w: primeWeight
    vec4 smokePrimeColor;	// rgb: prime light radiance, a: ambientFloorLuma
} block;

#define depthProjection			block.depthInfo.xy
#define fadeDistance			block.depthInfo.z
#define additiveBlend			block.depthInfo.w
#define viewportOrigin			block.viewInfo.xy
#define invDepthTexSize			block.viewInfo.zw
#define invSceneColorTexSize	block.framebuffer.yz

layout(location = 0) in vec2 fragTexCoord;
layout(location = 1) in vec4 fragColor;
layout(location = 0) out vec4 outColor;

const float COVERAGE_EPSILON = 0.00001;

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec3 SmokeSrgbToLinear( vec3 rgb ) {
	vec3 x = max( rgb, vec3( 0.0 ) );
	return x * x;
}

vec3 SmokeLinearToSrgb( vec3 rgb ) {
	return sqrt( clamp( rgb, vec3( 0.0 ), vec3( 4.0 ) ) );
}

void main() {
	vec4 particle = texture( ParticleTexture, fragTexCoord ) * fragColor;
	float particleCoverage = max( particle.a, max( max( particle.r, particle.g ), particle.b ) );
	if ( particleCoverage <= COVERAGE_EPSILON ) {
		discard;
	}

	vec2 fragCoordGL = vec2( gl_FragCoord.x, CanonicalWindowY(block.framebuffer.x) );
	vec2 depthUv = ( fragCoordGL - viewportOrigin ) * invDepthTexSize;
	float fade = 1.0;

	if ( fadeDistance > 0.0 && depthUv.x >= 0.0 && depthUv.y >= 0.0 && depthUv.x <= 1.0 && depthUv.y <= 1.0 ) {
		float sceneDepth = texture( SceneDepth, depthUv ).r;
		float rawDepthSeparation = sceneDepth - gl_FragCoord.z;
		// Only soften fragments in front of scene depth; sky/background depth should not erase smoke.
		if ( sceneDepth < 0.99999 && rawDepthSeparation > 0.0 ) {
			float sceneViewDepth = abs( ViewSpaceZFromDepth( sceneDepth ) );
			float particleViewDepth = abs( ViewSpaceZFromDepth( gl_FragCoord.z ) );
			float separation = max( sceneViewDepth - particleViewDepth, 0.0 );
			if ( separation <= 0.0001 && rawDepthSeparation > 0.0 ) {
				float depthToWorldScale = ( 2.0 * particleViewDepth * particleViewDepth ) / max( abs( depthProjection.y ), 0.0001 );
				separation = rawDepthSeparation * max( depthToWorldScale, 1.0 );
			}
			float softFade = smoothstep( 0.0, max( fadeDistance, 1.0 ), separation );
			fade = softFade;
		}
	}

	// REN-24: opt-in environment-aware lit and absorbing raster smoke.
	// Skipped completely when r_smokeLighting is 0 or for emissive FX so
	// master-off and non-smoke particles stay bit-identical.
	if ( block.smokeParams.x > 0.5 ) {
		bool isSoot = ( block.smokeParams.x > 1.5 );
		float darkFade = block.smokeParams.y;
		float lightStrength = block.smokeParams.z;
		float absorbDensity = block.smokeParams.w;
		float darkFloor = block.smokeExtra.x;
		bool linearTarget = ( block.smokeExtra.y > 0.5 );
		float gAniso = block.smokeExtra.z;
		bool hasBg = ( block.smokeExtra.w > 0.5 );

		// Spherical billboard dome normal in camera space (+X right, +Y up, +Z toward viewer).
		vec2 pu = clamp( fract( fragTexCoord ) * 2.0 - vec2( 1.0 ), vec2( -1.0 ), vec2( 1.0 ) );
		float r2 = min( dot( pu, pu ), 1.0 );
		vec3 n = normalize( vec3( pu * 0.72, sqrt( max( 0.08, 1.0 - r2 * 0.52 ) ) ) );

		// 1. Evaluate 6-axis directional ambient cube.
		vec3 n2 = n * n;
		vec3 cx = ( n.x >= 0.0 ) ? block.smokeCubePosX.rgb : block.smokeCubeNegX.rgb;
		vec3 cy = ( n.y >= 0.0 ) ? block.smokeCubePosY.rgb : block.smokeCubeNegY.rgb;
		vec3 cz = ( n.z >= 0.0 ) ? block.smokeCubePosZ.rgb : block.smokeCubeNegZ.rgb;
		vec3 sceneIrrad = n2.x * cx + n2.y * cy + n2.z * cz;

		// 2. Add dominant prime light with wrapped diffuse + Henyey-Greenstein forward scatter.
		if ( block.smokePrimeDir.w > 0.001 ) {
			float nDotL = dot( n, block.smokePrimeDir.xyz );
			float wrapDiff = clamp( 0.42 * nDotL + 0.58, 0.28, 1.0 );
			float g = clamp( gAniso, -0.85, 0.85 );
			float g2 = g * g;
			float denom = max( 1.0 + g2 - 2.0 * g * ( -block.smokePrimeDir.z ), 0.08 );
			float phase = clamp( ( 1.0 - g2 ) / ( denom * sqrt( denom ) ), 0.55, 2.35 );
			float primeGain = ( 0.48 * wrapDiff + 0.52 * phase ) * block.smokePrimeDir.w;
			sceneIrrad += block.smokePrimeColor.rgb * primeGain;
		}

		float sceneLuma = dot( sceneIrrad, vec3( 0.2126, 0.7152, 0.0722 ) );

		// 3. Background luminance darkness fade + ambient room bounce so self-lit smoke
		// fades naturally in dark corridors while staying grounded in sunlit/bright rooms.
		vec3 bgRgbLin = sceneIrrad;
		float bgLuma = sceneLuma;
		bool sampledBg = false;
		if ( hasBg ) {
			vec2 sceneUv = ( fragCoordGL - viewportOrigin ) * invSceneColorTexSize;
			if ( sceneUv.x >= 0.0 && sceneUv.y >= 0.0 && sceneUv.x <= 1.0 && sceneUv.y <= 1.0 ) {
				vec3 bgRgb = max( texture( SceneColor, sceneUv ).rgb, vec3( 0.0 ) );
				if ( !linearTarget ) {
					bgRgb = SmokeSrgbToLinear( bgRgb );
				}
				bgRgbLin = bgRgb;
				bgLuma = dot( bgRgb, vec3( 0.2126, 0.7152, 0.0722 ) );
				sampledBg = true;
			}
		}
		float envSignal = max( bgLuma * 1.15, sceneLuma * 0.55 );
		float darkRamp = darkFloor + ( 1.0 - darkFloor ) * smoothstep( 0.0, 0.28, envSignal );
		float envDarkFactor = 1.0 + ( clamp( darkRamp, darkFloor, 1.0 ) - 1.0 ) * darkFade;

		// 4. Scene-light color & intensity modulation in linear light space.
		vec3 bgBounce = sampledBg ? ( bgRgbLin * 0.55 ) : vec3( 0.0 );
		vec3 effIrrad = max( sceneIrrad, bgBounce );
		vec3 rawMod = clamp( vec3( darkFloor ) + effIrrad * 0.95, vec3( darkFloor ), vec3( 2.25 ) );
		vec3 mixedMod = vec3( 1.0 ) + ( rawMod - vec3( 1.0 ) ) * min( lightStrength, 1.0 );
		vec3 boostMod = ( lightStrength > 1.0 )
			? ( vec3( 1.0 ) + ( lightStrength - 1.0 ) * 0.45 * effIrrad )
			: vec3( 1.0 );
		vec3 lightMod = clamp( mixedMod * boostMod * envDarkFactor, vec3( darkFloor * 0.5 ), vec3( 2.5 ) );

		vec3 linRgb = linearTarget ? max( particle.rgb, vec3( 0.0 ) ) : SmokeSrgbToLinear( particle.rgb );
		linRgb *= lightMod;

		// 5. Absorbing soot / dense smoke core darkening and opacity boost (alpha-blended smoke).
		float alpha = particle.a;
		if ( additiveBlend <= 0.5 && absorbDensity > 0.001 ) {
			float coreWeight = clamp( alpha * ( 1.0 - r2 * 0.45 ), 0.0, 1.0 );
			float unlitFactor = 1.0 - clamp( sceneLuma * 0.85, 0.0, 1.0 );
			if ( isSoot ) {
				float sootDark = clamp( 1.0 - absorbDensity * ( 0.48 + 0.24 * unlitFactor ), 0.18, 1.0 );
				linRgb *= sootDark;
				alpha = clamp( alpha * ( 1.0 + absorbDensity * 0.38 * ( 0.5 + 0.5 * coreWeight ) ), 0.0, 1.0 );
			} else {
				float smokeAbsorbDark = clamp( 1.0 - absorbDensity * 0.24 * coreWeight * unlitFactor, 0.55, 1.0 );
				linRgb *= smokeAbsorbDark;
				alpha = clamp( alpha * ( 1.0 + absorbDensity * 0.16 * coreWeight ), 0.0, 1.0 );
			}
		}

		particle.rgb = linearTarget ? linRgb : SmokeLinearToSrgb( linRgb );
		particle.a = alpha;
	}

	if ( additiveBlend > 0.5 ) {
		particle.rgb *= fade;
		particle.a *= fade;
	} else {
		particle.a *= fade;
	}

	outColor = particle;
}
