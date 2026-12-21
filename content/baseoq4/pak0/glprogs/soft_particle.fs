uniform sampler2D ParticleTexture;
uniform sampler2D SceneDepth;
uniform sampler2D SceneColor;
uniform vec4 stageColor;
uniform float vertexColorMode;
uniform vec2 depthProjection;
uniform vec2 viewportOrigin;
uniform vec2 invDepthTexSize;
uniform float fadeDistance;
uniform float additiveBlend;
uniform vec2 invSceneColorTexSize;
uniform vec4 smokeParams;		// x: mode (0=off,1=scatter,2=soot), y: darknessFade, z: lightStrength, w: absorbDensity
uniform vec4 smokeExtra;		// x: darknessFloor, y: linearTarget, z: forwardScatterG, w: sceneColorReady
uniform vec4 smokeCubePosX;
uniform vec4 smokeCubeNegX;
uniform vec4 smokeCubePosY;
uniform vec4 smokeCubeNegY;
uniform vec4 smokeCubePosZ;
uniform vec4 smokeCubeNegZ;
uniform vec4 smokePrimeDir;		// xyz: billboard-space dir toward prime light, w: primeWeight
uniform vec4 smokePrimeColor;	// rgb: prime light radiance, a: ambientFloorLuma

varying vec2 var_TexCoord;
varying vec4 var_Color;

const float COVERAGE_EPSILON = 0.00001;

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec4 VertexColorFactor() {
	if ( vertexColorMode < 0.5 ) {
		return vec4( 1.0 );
	}
	if ( vertexColorMode < 1.5 ) {
		return var_Color;
	}
	return vec4( vec3( 1.0 ) - var_Color.rgb, var_Color.a );
}

vec3 SmokeSrgbToLinear( vec3 rgb ) {
	vec3 x = max( rgb, vec3( 0.0 ) );
	return x * x;
}

vec3 SmokeLinearToSrgb( vec3 rgb ) {
	return sqrt( clamp( rgb, vec3( 0.0 ), vec3( 4.0 ) ) );
}

void main() {
	vec4 particle = texture2D( ParticleTexture, var_TexCoord ) * stageColor * VertexColorFactor();
	float particleCoverage = max( particle.a, max( max( particle.r, particle.g ), particle.b ) );
	if ( particleCoverage <= COVERAGE_EPSILON ) {
		discard;
	}

	vec2 depthUv = ( gl_FragCoord.xy - viewportOrigin ) * invDepthTexSize;
	float fade = 1.0;

	if ( fadeDistance > 0.0 && depthUv.x >= 0.0 && depthUv.y >= 0.0 && depthUv.x <= 1.0 && depthUv.y <= 1.0 ) {
		float sceneDepth = texture2D( SceneDepth, depthUv ).r;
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
	if ( smokeParams.x > 0.5 ) {
		bool isSoot = ( smokeParams.x > 1.5 );
		float darkFade = smokeParams.y;
		float lightStrength = smokeParams.z;
		float absorbDensity = smokeParams.w;
		float darkFloor = smokeExtra.x;
		bool linearTarget = ( smokeExtra.y > 0.5 );
		float gAniso = smokeExtra.z;
		bool hasBg = ( smokeExtra.w > 0.5 );

		// Spherical billboard dome normal in camera space (+X right, +Y up, +Z toward viewer).
		vec2 pu = clamp( fract( var_TexCoord ) * 2.0 - vec2( 1.0 ), vec2( -1.0 ), vec2( 1.0 ) );
		float r2 = min( dot( pu, pu ), 1.0 );
		vec3 n = normalize( vec3( pu * 0.72, sqrt( max( 0.08, 1.0 - r2 * 0.52 ) ) ) );

		// 1. Evaluate 6-axis directional ambient cube.
		vec3 n2 = n * n;
		vec3 cx = ( n.x >= 0.0 ) ? smokeCubePosX.rgb : smokeCubeNegX.rgb;
		vec3 cy = ( n.y >= 0.0 ) ? smokeCubePosY.rgb : smokeCubeNegY.rgb;
		vec3 cz = ( n.z >= 0.0 ) ? smokeCubePosZ.rgb : smokeCubeNegZ.rgb;
		vec3 sceneIrrad = n2.x * cx + n2.y * cy + n2.z * cz;

		// 2. Add dominant prime light with wrapped diffuse + Henyey-Greenstein forward scatter.
		if ( smokePrimeDir.w > 0.001 ) {
			float nDotL = dot( n, smokePrimeDir.xyz );
			float wrapDiff = clamp( 0.42 * nDotL + 0.58, 0.28, 1.0 );
			float g = clamp( gAniso, -0.85, 0.85 );
			float g2 = g * g;
			float denom = max( 1.0 + g2 - 2.0 * g * ( -smokePrimeDir.z ), 0.08 );
			float phase = clamp( ( 1.0 - g2 ) / ( denom * sqrt( denom ) ), 0.55, 2.35 );
			float primeGain = ( 0.48 * wrapDiff + 0.52 * phase ) * smokePrimeDir.w;
			sceneIrrad += smokePrimeColor.rgb * primeGain;
		}

		float sceneLuma = dot( sceneIrrad, vec3( 0.2126, 0.7152, 0.0722 ) );

		// 3. Background luminance darkness fade + ambient room bounce so self-lit smoke
		// fades naturally in dark corridors while staying grounded in sunlit/bright rooms.
		vec3 bgRgbLin = sceneIrrad;
		float bgLuma = sceneLuma;
		bool sampledBg = false;
		if ( hasBg ) {
			vec2 sceneUv = ( gl_FragCoord.xy - viewportOrigin ) * invSceneColorTexSize;
			if ( sceneUv.x >= 0.0 && sceneUv.y >= 0.0 && sceneUv.x <= 1.0 && sceneUv.y <= 1.0 ) {
				vec3 bgRgb = max( texture2D( SceneColor, sceneUv ).rgb, vec3( 0.0 ) );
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

	gl_FragColor = particle;
}
