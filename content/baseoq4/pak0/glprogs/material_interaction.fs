#version 110

uniform sampler2D uBumpMap;
uniform sampler2D uLightFalloffMap;
uniform sampler2D uLightProjectionMap;
uniform sampler2D uDiffuseMap;
uniform sampler2D uSpecularMap;

uniform vec4 uDiffuseColor;
uniform vec4 uSpecularColor;
uniform float uMaterialNormalScale;
uniform float uMaterialSpecularBoost;
uniform float uMaterialFresnel;
uniform float uStockInteraction;
uniform float uAmbientLight;
uniform samplerCube uAmbientNormalMap;
uniform vec4 uCelParams;
uniform vec4 uFlatDiffuseParams;
uniform sampler2D uContactShadowDepthMap;
uniform vec4 uContactShadowLightView;
uniform vec4 uContactShadowProj;
uniform vec4 uContactShadowDepth;
uniform vec4 uContactShadowViewport;
uniform vec4 uContactShadowDepthRect;
uniform vec4 uContactShadowParams0;
uniform vec4 uContactShadowParams1;
uniform vec4 uSkinSubsurfaceParams;
uniform sampler2D uDecalSurfaceMap;
uniform vec4 uDecalSurfaceViewport;
uniform vec4 uDecalSurfaceParams;

varying vec2 vBumpTexCoord;
varying vec2 vDiffuseTexCoord;
varying vec2 vSpecularTexCoord;
varying vec4 vLightFalloffTexCoord;
varying vec4 vLightProjectionTexCoord;
varying vec3 vLightVector;
varying vec3 vHalfAngleVector;
varying vec3 vViewVector;
varying vec3 vVertexColor;

vec3 SafeNormalize( vec3 value ) {
	return value * inversesqrt( max( dot( value, value ), 1.0e-8 ) );
}

// uFlatDiffuseParams = ( strength, local min Z, inverse height, upward phase ).
// A wrapped, feathered band avoids a visible reset when it reaches the top.
vec3 ApplyFlatDiffuseSweep( vec3 diffuse, float localZ ) {
	if ( uFlatDiffuseParams.x <= 0.0 ) {
		return diffuse;
	}
	float height = clamp( ( localZ - uFlatDiffuseParams.y ) * uFlatDiffuseParams.z, 0.0, 1.0 );
	float distanceToBand = abs( height - fract( uFlatDiffuseParams.w ) );
	distanceToBand = min( distanceToBand, 1.0 - distanceToBand );
	float band = 1.0 - smoothstep( 0.045, 0.16, distanceToBand );
	return mix( diffuse, vec3( 1.0 ), uFlatDiffuseParams.x * band );
}

// ---------------------------------------------------------------------------
// Cel banding. uCelParams is ( bandsEnabled, bandCount, hardSpecular, softness ).
// The same ladder is shared with R_CelQuantizeUnitValue on the CPU side.
// ---------------------------------------------------------------------------

float CelSteps() {
	return max( uCelParams.y - 1.0, 1.0 );
}

// Places a 0..1 value on the band ladder. uCelParams.w widens every boundary
// into a smoothstep centred exactly where the hard step would have landed, so
// the plateaus survive but the transition stops being one texel wide - which
// is what kept a terminator crawling across a curved surface as the camera
// moved. At 0 this is floor( value * steps + 0.5 ) / steps again, to the bit.
float CelLadder( float value ) {
	float steps = CelSteps();
	float scaled = value * steps;

	float softness = clamp( uCelParams.w, 0.0, 1.0 );
	if ( softness <= 0.0 ) {
		return floor( scaled + 0.5 ) / steps;
	}

	// floor( scaled ) names the band below this value and the boundary above it
	// sits half a band away, so the blend window is centred on 0.5.
	float lower = floor( scaled );
	float halfWidth = softness * 0.5;
	float blend = smoothstep( 0.5 - halfWidth, 0.5 + halfWidth, scaled - lower );

	return ( lower + blend ) / steps;
}

// Quantizes a light contribution without shifting its hue: the brightest
// channel picks the band and the others follow it. Black and overbright pass
// through untouched so unlit surfaces stay unlit and headroom is preserved.
vec3 CelQuantizeLight( vec3 light ) {
	if ( uCelParams.x <= 0.5 ) {
		return light;
	}

	float peak = max( max( light.r, light.g ), light.b );
	if ( peak <= 0.0 || peak >= 1.0 ) {
		return light;
	}

	return light * ( CelLadder( peak ) / peak );
}

// Collapses the specular falloff into flat plateaus on the same ladder, which
// is what gives cel highlights their hard edge.
float CelSpecularTerm( float term ) {
	if ( uCelParams.x <= 0.5 || uCelParams.z <= 0.5 ) {
		return term;
	}

	return CelLadder( clamp( term, 0.0, 1.0 ) );
}

vec3 DecodeLocalNormal( vec4 bumpSample ) {
	vec2 localNormalXY = vec2( bumpSample.a, bumpSample.g ) * 2.0 - 1.0;
	localNormalXY *= max( uMaterialNormalScale, 0.0 );

	float xyLengthSq = dot( localNormalXY, localNormalXY );
	if ( xyLengthSq > 1.0 ) {
		localNormalXY *= inversesqrt( xyLengthSq );
		xyLengthSq = 1.0;
	}

	float encodedZ = max( bumpSample.b * 2.0 - 1.0, 0.0 );
	float reconstructedZ = sqrt( max( 1.0 - xyLengthSq, 0.0 ) );
	return SafeNormalize( vec3( localNormalXY, mix( encodedZ, reconstructedZ, 0.75 ) ) );
}

vec3 DecodeStockLocalNormal( vec4 bumpSample ) {
	return vec3( bumpSample.a, bumpSample.g, bumpSample.b ) * 2.0 - 1.0;
}

float EnhancedSpecularTerm( vec3 halfAngle, vec3 viewDir, vec3 localNormal, vec3 specularSample ) {
	float ndoth = max( dot( halfAngle, localNormal ), 0.0 );
	float ndotv = max( dot( viewDir, localNormal ), 0.0 );
	float gloss = clamp( max( max( specularSample.r, specularSample.g ), specularSample.b ), 0.0, 1.0 );
	float specularPower = mix( 10.0, 40.0, gloss );
	float fresnel = 1.0 + ( pow( 1.0 - ndotv, 5.0 ) * 2.0 * clamp( uMaterialFresnel, 0.0, 1.0 ) );
	return pow( ndoth, specularPower ) * max( uMaterialSpecularBoost, 0.0 ) * fresnel;
}

float StockSpecularTerm( vec3 halfAngle, vec3 localNormal ) {
	float specular = clamp( dot( halfAngle, localNormal ) * 4.0 - 3.0, 0.0, 1.0 );
	return specular * specular * 2.0;
}

float ContactShadowViewZ( float depth01 ) {
	float ndcZ = depth01 * 2.0 - 1.0;
	float denom = ndcZ + uContactShadowDepth.x;
	if ( abs( denom ) < 1.0e-5 ) {
		denom = ( denom < 0.0 ) ? -1.0e-5 : 1.0e-5;
	}
	return ( -uContactShadowDepth.y ) / denom;
}

float EvaluateContactShadow() {
	if ( uContactShadowParams0.x <= 0.001 ) {
		return 1.0;
	}

	vec2 vpUV = ( gl_FragCoord.xy - uContactShadowViewport.xy ) * uContactShadowViewport.zw;
	float weaponScale = uContactShadowDepth.z;
	bool weaponMode = weaponScale > 1.5;
	float fragDepth = clamp( gl_FragCoord.z * weaponScale, 0.0, 0.999999 );
	float viewZ = ContactShadowViewZ( fragDepth );
	float viewDist = -viewZ;
	float distFade = 1.0 - smoothstep( 0.65, 1.0, viewDist * uContactShadowParams1.z );

	float occlusion = 0.0;
	if ( distFade > 0.001 && vpUV.x >= 0.0 && vpUV.y >= 0.0 && vpUV.x <= 1.0 && vpUV.y <= 1.0 ) {
		vec2 ndc = vpUV * 2.0 - 1.0;
		vec3 viewPos = vec3(
			-viewZ * ( ndc.x + uContactShadowProj.z ) / uContactShadowProj.x,
			-viewZ * ( ndc.y + uContactShadowProj.w ) / uContactShadowProj.y,
			viewZ );

		vec3 toLight = ( uContactShadowLightView.w > 0.5 )
			? ( uContactShadowLightView.xyz - viewPos )
			: uContactShadowLightView.xyz;
		float lightDist = length( toLight );
		if ( lightDist > 1.0e-4 ) {
			vec3 rayDir = toLight / lightDist;
			float spaceScale = weaponMode ? 0.35 : 1.0;
			float rayLen = uContactShadowParams0.y * spaceScale;
			if ( uContactShadowLightView.w > 0.5 ) {
				rayLen = min( rayLen, lightDist * 0.85 );
			}
			float thickness = max( uContactShadowParams0.z * spaceScale, 0.25 );
			float bias = uContactShadowParams1.y * spaceScale + viewDist * ( weaponMode ? 0.0015 : 0.0025 );
			float softness = clamp( uContactShadowParams1.x, 0.0, 1.0 );
			int stepCount = int( clamp( uContactShadowParams0.w + 0.5, 4.0, 16.0 ) );
			float invSteps = 1.0 / float( stepCount );

			vec2 q = mod( floor( gl_FragCoord.xy ), 2.0 );
			float jitter = ( q.x * 2.0 + abs( q.x - q.y ) ) * 0.25 + 0.125;

			float edgeSoft = max( thickness * ( 0.15 + 0.55 * softness ), 0.15 );
			for ( int i = 0; i < 16; ++i ) {
				if ( i >= stepCount ) {
					break;
				}
				float t = ( float( i ) + jitter ) * invSteps;
				vec3 samplePos = viewPos + rayDir * ( bias + rayLen * t );
				if ( samplePos.z >= -0.25 ) {
					break;
				}
				vec2 sampleNdc = vec2(
					samplePos.x * uContactShadowProj.x / ( -samplePos.z ) - uContactShadowProj.z,
					samplePos.y * uContactShadowProj.y / ( -samplePos.z ) - uContactShadowProj.w );
				vec2 sampleVpUV = sampleNdc * 0.5 + 0.5;
				if ( sampleVpUV.x < 0.0 || sampleVpUV.y < 0.0 || sampleVpUV.x > 1.0 || sampleVpUV.y > 1.0 ) {
					break;
				}
				vec2 depthUV = clamp( sampleVpUV * uContactShadowDepthRect.xy, vec2( 0.0 ), uContactShadowDepthRect.zw );
				float rawDepth = texture2D( uContactShadowDepthMap, depthUV ).r;
				if ( weaponMode && rawDepth >= 0.4995 ) {
					continue;
				}
				float sampleDepthZ = ContactShadowViewZ( clamp( rawDepth * weaponScale, 0.0, 0.999999 ) );
				float delta = sampleDepthZ - samplePos.z;
				if ( delta > bias * 0.35 && delta < thickness + edgeSoft ) {
					float nearHit = smoothstep( bias * 0.35, bias + edgeSoft * 0.5, delta );
					float farHit = 1.0 - smoothstep( thickness * 0.55, thickness + edgeSoft, delta );
					float rayEndFade = 1.0 - smoothstep( 0.70, 1.0, t );
					vec2 border = min( sampleVpUV, vec2( 1.0 ) - sampleVpUV );
					float screenFade = smoothstep( 0.0, 0.04, min( border.x, border.y ) );
					occlusion = max( occlusion, nearHit * farHit * rayEndFade * screenFade );
				}
			}
		}
	}

	vec2 quadSign = vec2( 1.0 ) - 2.0 * mod( floor( gl_FragCoord.xy ), 2.0 );
	float depthTol = max( abs( viewZ ) * 0.025, 0.5 );
	float occX = occlusion + dFdx( occlusion ) * quadSign.x;
	float zX = viewZ + dFdx( viewZ ) * quadSign.x;
	float wX = exp( -abs( zX - viewZ ) / depthTol );
	float occH = ( occlusion + occX * wX ) / ( 1.0 + wX );

	float occY = occH + dFdy( occH ) * quadSign.y;
	float zY = viewZ + dFdy( viewZ ) * quadSign.y;
	float wY = exp( -abs( zY - viewZ ) / depthTol );
	occlusion = ( occH + occY * wY ) / ( 1.0 + wY );

	return 1.0 - clamp( occlusion, 0.0, 1.0 ) * uContactShadowParams0.x * distFade;
}

vec3 EvaluateSkinSubsurfaceDiffuse( float rawNdotL ) {
	float base = max( rawNdotL, 0.0 );
	float s = clamp( uSkinSubsurfaceParams.x, 0.0, 1.0 );
	if ( s <= 0.001 ) {
		return vec3( base );
	}
	float wrap = clamp( uSkinSubsurfaceParams.y, 0.0, 1.0 );
	float scatter = clamp( uSkinSubsurfaceParams.z, 0.0, 1.0 );
	vec3 w = wrap * vec3( 1.0, 0.52, 0.24 );
	vec3 wrapped = max( vec3( rawNdotL ) + w, vec3( 0.0 ) ) / ( vec3( 1.0 ) + w );
	float termBand = clamp( 1.0 - abs( rawNdotL ), 0.0, 1.0 );
	float terminator = termBand * termBand * smoothstep( -wrap - 0.15, 0.25, rawNdotL );
	vec3 sssDiffuse = wrapped + vec3( 1.0, 0.30, 0.12 ) * ( scatter * 0.45 * terminator );
	return mix( vec3( base ), sssDiffuse, s );
}

vec3 EvaluateSkinSubsurfaceShadow( float shadowFactor ) {
	float sh = clamp( shadowFactor, 0.0, 1.0 );
	float t = clamp( uSkinSubsurfaceParams.x, 0.0, 1.0 ) * clamp( uSkinSubsurfaceParams.w, 0.0, 1.0 );
	if ( t <= 0.001 || sh <= 0.0001 || sh >= 0.9999 ) {
		return vec3( sh );
	}
	vec3 gammaRgb = mix( vec3( 1.0 ), vec3( 0.65, 0.90, 1.12 ), t );
	return pow( vec3( sh ), gammaRgb );
}

vec2 SampleDecalSurfaceClass() {
	if ( uDecalSurfaceParams.x <= 0.5 ) {
		return vec2( 0.0 );
	}
	vec2 uv = clamp( ( gl_FragCoord.xy - uDecalSurfaceViewport.xy ) * uDecalSurfaceViewport.zw, vec2( 0.0 ), vec2( 1.0 ) );
	vec4 m = texture2D( uDecalSurfaceMap, uv );
	if ( m.a <= 0.004 ) {
		return vec2( 0.0 );
	}
	float signedClass = ( m.r - ( 128.0 / 255.0 ) ) * ( 255.0 / 127.0 );
	return vec2( clamp( signedClass, 0.0, 1.0 ), clamp( -signedClass, 0.0, 1.0 ) );
}

void ApplyDecalSurfaceClassic( inout vec3 diffuse, inout vec3 specular ) {
	if ( uDecalSurfaceParams.x <= 0.5 ) {
		return;
	}
	vec2 wm = SampleDecalSurfaceClass();
	if ( wm.y > 0.001 ) {
		specular *= ( 1.0 - wm.y * clamp( uDecalSurfaceParams.z, 0.0, 1.0 ) );
	}
	if ( wm.x > 0.001 ) {
		specular *= ( 1.0 - wm.x * 0.70 );
		diffuse *= mix( 1.0, 0.92, wm.x );
	}
}

void main() {
	float contactShadow = ( uContactShadowParams0.x > 0.001 && uAmbientLight <= 0.5 )
		? EvaluateContactShadow() : 1.0;
	vec3 lightAtten = texture2DProj( uLightFalloffMap, vLightFalloffTexCoord ).rgb
		* texture2DProj( uLightProjectionMap, vLightProjectionTexCoord ).rgb;
	if ( max( lightAtten.r, max( lightAtten.g, lightAtten.b ) ) <= 0.0 ) {
		discard;
	}

	vec4 bumpSample = texture2D( uBumpMap, vBumpTexCoord );
	vec3 localNormal = ( uStockInteraction > 0.5 )
		? DecodeStockLocalNormal( bumpSample )
		: DecodeLocalNormal( bumpSample );

	// Stock ambient lights replace the normalization cube with the generated
	// ambient cube. Sampling the actual image preserves its historical channel
	// packing and quantization instead of reconstructing a subtly different
	// direction from the renderer-side float.
	vec3 lightDir = ( uAmbientLight > 0.5 )
		? ( textureCube( uAmbientNormalMap, vec3( 0.0, 0.0, 1.0 ) ).rgb * 2.0 - 1.0 )
		: SafeNormalize( vLightVector );
	float rawNdotL = dot( lightDir, localNormal );
	float ndotl = max( rawNdotL, 0.0 );
	bool sssOn = ( uAmbientLight <= 0.5 ) && ( uSkinSubsurfaceParams.x > 0.001 );
	vec3 diffuseNdotL = sssOn ? EvaluateSkinSubsurfaceDiffuse( rawNdotL ) : vec3( ndotl );

	vec3 light = lightAtten * diffuseNdotL;
	if ( max( light.r, max( light.g, light.b ) ) <= 0.0 ) {
		discard;
	}

	vec3 diffuse = texture2D( uDiffuseMap, vDiffuseTexCoord ).rgb * uDiffuseColor.rgb;
	diffuse = ApplyFlatDiffuseSweep( diffuse, vLightFalloffTexCoord.z );

	vec3 specularSample = texture2D( uSpecularMap, vSpecularTexCoord ).rgb;
	// The stock ARB2 interaction reads the half-angle back through the
	// normalization cube map before the specular term. The interpolated
	// varying is the sum of two unit vectors pushed through the tangent
	// frame, so its magnitude reaches 2; feeding that straight into
	// clamp( dot * 4 - 3 ) pins the term at 1 across most of the lit
	// hemisphere and blows specular out on every stock surface. Normalize
	// unconditionally, which is what the cube-map lookup did.
	vec3 halfAngle = SafeNormalize( vHalfAngleVector );
	vec3 viewDir = SafeNormalize( vViewVector );
	float specularTerm = ( uStockInteraction > 0.5 )
		? StockSpecularTerm( halfAngle, localNormal )
		: EnhancedSpecularTerm( halfAngle, viewDir, localNormal, specularSample );
	vec3 specular = specularSample * uSpecularColor.rgb * CelSpecularTerm( specularTerm );
	ApplyDecalSurfaceClassic( diffuse, specular );

	if ( sssOn ) {
		vec3 diffuseLight = CelQuantizeLight( lightAtten * diffuseNdotL * EvaluateSkinSubsurfaceShadow( contactShadow ) );
		vec3 specLight = CelQuantizeLight( lightAtten * ( ndotl * contactShadow ) );
		gl_FragColor = vec4( ( diffuse * diffuseLight + specular * specLight ) * vVertexColor, 0.0 );
	} else {
		vec3 color = ( diffuse + specular ) * CelQuantizeLight( light * contactShadow ) * vVertexColor;
		gl_FragColor = vec4( color, 0.0 );
	}
}
