uniform sampler2D Scene;
uniform sampler2D BloomTex0;
uniform sampler2D BloomTex1;
uniform sampler2D BloomTex2;
uniform sampler2D BloomTex3;
uniform sampler2D BloomTex4;
uniform sampler2D BlueNoiseMap;
uniform sampler2D ColorGradeLutMap;
uniform float bloomIntensity;
uniform float bloomEnabled;
uniform float toneMapEnabled;
uniform float hdrLinearScene;
uniform float hdrExposure;
uniform float hdrWhitePoint;
uniform float hdrLift;
uniform float hdrPostGamma;
uniform float hdrGain;
uniform float hdrVibrance;
uniform float hdrSaturation;
uniform float hdrContrast;
uniform float hdrHighlightDesaturation;
uniform float hdrGamutCompression;
uniform float hdrDebugView;
uniform float bloomWeight0;
uniform float bloomWeight1;
uniform float bloomWeight2;
uniform float bloomWeight3;
uniform float bloomWeight4;
uniform vec4 hdrFilmicParams;    // x: curve (0..4), y: highlightKnee, z: overbrightHeadroom, w: ditherScale
uniform vec4 hdrScotopicParams;  // x: scotopicWeight, y: scotopicGrain, z: blueNoiseTemporalPhase, w: lutStrength

float ACESFilmScalar( float x ) {
	const float a = 2.51;
	const float b = 0.03;
	const float c = 2.43;
	const float d = 0.59;
	const float e = 0.14;
	return ( x * ( a * x + b ) ) / ( x * ( c * x + d ) + e );
}

vec3 ACESFilm( vec3 x ) {
	const float a = 2.51;
	const float b = 0.03;
	const float c = 2.43;
	const float d = 0.59;
	const float e = 0.14;
	return ( x * ( a * x + b ) ) / ( x * ( c * x + d ) + e );
}

vec3 LinearToSRGB( vec3 color ) {
	vec3 c = clamp( color, 0.0, 1.0 );
	return mix( c * 12.92, 1.055 * pow( c, vec3( 1.0 / 2.4 ) ) - 0.055,
		step( vec3( 0.0031308 ), c ) );
}

vec3 SampleBloom( vec2 uv ) {
	vec3 bloom = vec3( 0.0 );
	bloom += max( texture2D( BloomTex0, uv ).rgb, vec3( 0.0 ) ) * bloomWeight0;
	bloom += max( texture2D( BloomTex1, uv ).rgb, vec3( 0.0 ) ) * bloomWeight1;
	bloom += max( texture2D( BloomTex2, uv ).rgb, vec3( 0.0 ) ) * bloomWeight2;
	bloom += max( texture2D( BloomTex3, uv ).rgb, vec3( 0.0 ) ) * bloomWeight3;
	bloom += max( texture2D( BloomTex4, uv ).rgb, vec3( 0.0 ) ) * bloomWeight4;
	return max( bloom, vec3( 0.0 ) );
}

vec3 SceneReferredHDRColor( vec3 color ) {
	return max( color, vec3( 0.0 ) );
}

vec3 HighlightCompress( vec3 color, float safeKnee ) {
	float desatStart = ( abs( safeKnee - 0.5 ) < 1.0e-4 ) ? 0.98 : clamp( 0.5 + safeKnee * 0.96, 0.55, 0.98 );
	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float peak = max( max( color.r, color.g ), color.b );
	float highlight = smoothstep( desatStart, 1.0, peak );

	color = mix( color, vec3( luma ), clamp( highlight * hdrHighlightDesaturation, 0.0, 1.0 ) );

	peak = max( max( color.r, color.g ), color.b );
	if ( peak > 1.0 && hdrGamutCompression > 0.0 ) {
		float compressedPeak = 1.0 + ( peak - 1.0 ) / ( 1.0 + hdrGamutCompression * ( peak - 1.0 ) );
		color *= compressedPeak / peak;
	}

	return color;
}

vec3 EvalAgXDisplay( vec3 linearRgb ) {
	vec3 c = max( linearRgb, vec3( 0.0 ) );
	mat3 agxMat = mat3(
		0.842479062253094,  0.0423282422610123, 0.0423756549057051,
		0.0784335999999992, 0.878468636469772,  0.0784336,
		0.0792237451477643, 0.0791661274605434, 0.879142973793104
	);
	mat3 agxMatInv = mat3(
		1.19687900512017,   -0.0528968517574562, -0.0529716355144438,
		-0.0980208811401368, 1.15190312990417,   -0.0980434501171241,
		-0.0990297440797205, -0.0989611768448433, 1.15107367264116
	);
	vec3 val = agxMat * c;
	const float minEv = -12.47393;
	const float maxEv = 4.026069;
	val = clamp( log2( max( val, vec3( 1.0e-10 ) ) ), vec3( minEv ), vec3( maxEv ) );
	vec3 x = ( val - vec3( minEv ) ) / ( maxEv - minEv );
	vec3 x2 = x * x;
	vec3 x4 = x2 * x2;
	vec3 poly = 15.5 * x4 * x2
		- 40.14 * x4 * x
		+ 31.96 * x4
		- 6.868 * x2 * x
		+ 0.4298 * x2
		+ 0.1191 * x
		- 0.00232;
	return clamp( agxMatInv * poly, 0.0, 1.0 );
}

vec3 EvalPBRNeutralLinear( vec3 linearRgb, float safeKnee ) {
	float startCompression = ( abs( safeKnee - 0.5 ) < 1.0e-4 )
		? ( 0.8 - 0.04 )
		: clamp( 0.76 + ( safeKnee - 0.5 ) * 0.45, 0.25, 0.92 );
	const float desaturation = 0.15;
	vec3 color = max( linearRgb, vec3( 0.0 ) );
	float x = min( color.r, min( color.g, color.b ) );
	float offset = x < 0.08 ? ( x - 6.25 * x * x ) : 0.04;
	color = max( color - vec3( offset ), vec3( 0.0 ) );
	float peak = max( color.r, max( color.g, color.b ) );
	if ( peak < startCompression ) {
		return color;
	}
	float d = 1.0 - startCompression;
	float newPeak = 1.0 - d * d / ( peak + d - startCompression );
	color *= newPeak / max( peak, 1.0e-6 );
	float g = 1.0 - 1.0 / ( desaturation * ( peak - newPeak ) + 1.0 );
	return clamp( mix( color, vec3( newPeak ), g ), 0.0, 1.0 );
}

vec3 EvalReinhardLinear( vec3 linearRgb, float safeWhitePoint ) {
	float invWhite2 = 1.0 / ( safeWhitePoint * safeWhitePoint );
	vec3 lin = max( linearRgb, vec3( 0.0 ) );
	float luma = max( dot( lin, vec3( 0.2126, 0.7152, 0.0722 ) ), 1.0e-5 );
	float mappedLuma = ( luma * ( 1.0 + luma * invWhite2 ) ) / ( 1.0 + luma );
	vec3 byLuma = lin * ( mappedLuma / luma );
	vec3 byChannel = ( lin * ( vec3( 1.0 ) + lin * invWhite2 ) ) / ( vec3( 1.0 ) + lin );
	float peak = max( lin.r, max( lin.g, lin.b ) );
	float highlightMix = smoothstep( 0.5, 2.0, peak ) * 0.65;
	return clamp( mix( byLuma, byChannel, highlightMix ), 0.0, 1.0 );
}

vec3 ToneMapHDR( vec3 color ) {
	color = SceneReferredHDRColor( color );
	float safeExposure = max( hdrExposure, 0.001 );
	vec3 exposedColor = color * safeExposure;
	float safeWhitePoint = max( hdrWhitePoint, 1.0 );
	float curve = hdrFilmicParams.x;
	float safeKnee = clamp( hdrFilmicParams.y > 0.01 ? hdrFilmicParams.y : 0.5, 0.1, 0.95 );
	float overbrightHeadroom = clamp( hdrFilmicParams.z, 0.0, 1.0 );

	if ( overbrightHeadroom > 0.0001 ) {
		float peak = max( exposedColor.r, max( exposedColor.g, exposedColor.b ) );
		if ( peak > 1.0 ) {
			float over = peak - 1.0;
			exposedColor *= 1.0 + overbrightHeadroom * ( over / ( 1.0 + over ) );
		}
	}

	if ( curve < 0.5 ) {
		if ( hdrLinearScene > 0.5 ) {
			// The opt-in PBR scene is linear and may greatly exceed display white.
			// Keep the reference white independent of exposure; scaling both would
			// cancel exposure precisely where highlight control is needed most.
			vec3 mapped = ACESFilm( exposedColor ) / max( ACESFilmScalar( safeWhitePoint ), 0.0001 );
			mapped = clamp( HighlightCompress( mapped, safeKnee ), 0.0, 1.0 );
			// Encode exactly once here. Framebuffer sRGB is disabled, and authored
			// post effects / SMAA / the HUD consume display-referred color afterwards.
			return LinearToSRGB( mapped );
		}
		// Stock scene values are perceptual. Preserve their midrange and reserve
		// the upper half of the display range for a smooth highlight shoulder;
		// the former .98 knee lost texture detail under automatic exposure.
		float shoulderStart = safeKnee;
		float exposedWhitePoint = max( safeWhitePoint * safeExposure, 1.0 );
		float shoulderRange = max( exposedWhitePoint - shoulderStart, 0.001 );
		float curvature = 1.0 / max( 1.0 - shoulderStart, 0.001 ) - 1.0 / shoulderRange;
		vec3 shoulderT = max( exposedColor - vec3( shoulderStart ), vec3( 0.0 ) );
		vec3 shoulderColor = vec3( shoulderStart ) + shoulderT / ( vec3( 1.0 ) + curvature * shoulderT );
		vec3 mappedColor = mix( exposedColor, shoulderColor, step( vec3( shoulderStart ), exposedColor ) );
		return clamp( HighlightCompress( mappedColor, safeKnee ), 0.0, 1.0 );
	}

	vec3 lin = hdrLinearScene > 0.5 ? exposedColor : pow( max( exposedColor, vec3( 0.0 ) ), vec3( 2.2 ) );
	if ( curve > 1.5 && curve < 2.5 ) {
		vec3 mapped = EvalAgXDisplay( lin );
		return clamp( HighlightCompress( mapped, safeKnee ), 0.0, 1.0 );
	}

	vec3 mappedLinear;
	if ( curve < 1.5 ) {
		mappedLinear = ACESFilm( lin ) / max( ACESFilmScalar( safeWhitePoint ), 0.0001 );
	} else if ( curve < 3.5 ) {
		mappedLinear = EvalPBRNeutralLinear( lin, safeKnee );
	} else {
		mappedLinear = EvalReinhardLinear( lin, safeWhitePoint );
	}
	mappedLinear = clamp( HighlightCompress( mappedLinear, safeKnee ), 0.0, 1.0 );
	if ( hdrLinearScene > 0.5 ) {
		return LinearToSRGB( mappedLinear );
	}
	return pow( mappedLinear, vec3( 1.0 / 2.2 ) );
}

vec3 ApplyLiftGammaGain( vec3 color ) {
	color = max( color + vec3( hdrLift ), vec3( 0.0 ) );
	if ( abs( hdrPostGamma - 1.0 ) > 1.0e-4 ) {
		color = pow( color, vec3( 1.0 / max( hdrPostGamma, 0.001 ) ) );
	}
	color *= hdrGain;
	return color;
}

vec3 ApplyVibrance( vec3 color ) {
	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float maxChannel = max( max( color.r, color.g ), color.b );
	float minChannel = min( min( color.r, color.g ), color.b );
	float saturation = maxChannel - minChannel;
	float vibranceMix = clamp( 1.0 + hdrVibrance * ( 1.0 - saturation ), 0.0, 2.0 );
	return mix( vec3( luma ), color, vibranceMix );
}

vec3 ApplyColorAdjustments( vec3 color ) {
	color = ApplyLiftGammaGain( color );
	color = ApplyVibrance( color );

	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	color = mix( vec3( luma ), color, hdrSaturation );
	color = ( color - 0.5 ) * hdrContrast + 0.5;
	return clamp( color, 0.0, 1.0 );
}

vec3 SampleBlueNoiseTriangular( float temporalPhase ) {
	vec3 bn = texture2D( BlueNoiseMap, gl_FragCoord.xy * ( 1.0 / 64.0 ) ).rgb;
	bn = fract( bn + vec3( temporalPhase ) );
	vec3 orig = bn * 2.0 - 1.0;
	vec3 mag = vec3( 1.0 ) - sqrt( max( vec3( 0.0 ), vec3( 1.0 ) - abs( orig ) ) );
	return mix( mag, -mag, step( orig, vec3( 0.0 ) ) );
}

vec3 ApplyScotopicCues( vec3 color, float scotopicWeight, float scotopicGrain, float temporalPhase ) {
	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float darkMask = 1.0 - smoothstep( 0.02, 0.35, luma );
	if ( scotopicWeight > 0.0001 ) {
		float rodLuma = dot( color, vec3( 0.06, 0.62, 0.32 ) );
		vec3 rodTint = vec3( rodLuma * 0.86, rodLuma * 0.93, rodLuma * 1.05 );
		color = clamp( mix( color, rodTint, clamp( scotopicWeight * darkMask, 0.0, 1.0 ) ), 0.0, 1.0 );
	}
	if ( scotopicGrain > 0.0001 ) {
		float nonzeroMask = smoothstep( 0.0, 0.015, luma );
		vec3 tri = SampleBlueNoiseTriangular( temporalPhase );
		color = clamp( color + tri * ( scotopicGrain * darkMask * nonzeroMask ), 0.0, 1.0 );
	}
	return color;
}

vec3 SampleColorGradeLUT( vec3 color ) {
	const float N = 16.0;
	const float invN = 1.0 / 16.0;
	vec3 c = clamp( color, 0.0, 1.0 );
	float bScaled = c.b * ( N - 1.0 );
	float slice0 = floor( bScaled );
	float slice1 = min( slice0 + 1.0, N - 1.0 );
	float bFrac = bScaled - slice0;
	float uBase = ( c.r * ( N - 1.0 ) + 0.5 ) * ( invN * invN );
	float v = ( c.g * ( N - 1.0 ) + 0.5 ) * invN;
	vec3 s0 = texture2D( ColorGradeLutMap, vec2( slice0 * invN + uBase, v ) ).rgb;
	vec3 s1 = texture2D( ColorGradeLutMap, vec2( slice1 * invN + uBase, v ) ).rgb;
	return mix( s0, s1, bFrac );
}

vec3 ApplyBlueNoiseDither( vec3 color, float ditherScale, float temporalPhase ) {
	vec3 tri = SampleBlueNoiseTriangular( temporalPhase );
	vec3 interior = step( vec3( 1.0e-6 ), color ) * step( color, vec3( 1.0 - 1.0e-6 ) );
	return clamp( color + tri * ditherScale * interior, 0.0, 1.0 );
}

vec3 DebugHeatmap( float scenePeak ) {
	float mapped = clamp( ( log2( max( scenePeak, 0.0001 ) ) + 8.0 ) / 8.0, 0.0, 1.0 );

	vec3 c0 = vec3( 0.02, 0.05, 0.16 );
	vec3 c1 = vec3( 0.00, 0.55, 0.95 );
	vec3 c2 = vec3( 0.18, 0.84, 0.18 );
	vec3 c3 = vec3( 0.98, 0.78, 0.08 );
	vec3 c4 = vec3( 0.95, 0.14, 0.05 );

	if ( mapped < 0.25 ) {
		return mix( c0, c1, mapped / 0.25 );
	}
	if ( mapped < 0.5 ) {
		return mix( c1, c2, ( mapped - 0.25 ) / 0.25 );
	}
	if ( mapped < 0.75 ) {
		return mix( c2, c3, ( mapped - 0.5 ) / 0.25 );
	}
	return mix( c3, c4, ( mapped - 0.75 ) / 0.25 );
}

void main() {
	vec2 uv = gl_TexCoord[0].st;
	vec4 sceneSample = texture2D( Scene, uv );
	vec3 sceneColor = SceneReferredHDRColor( sceneSample.rgb );
	vec3 color = sceneColor;

	if ( bloomEnabled > 0.5 && bloomIntensity > 0.0001 ) {
		color += SampleBloom( uv ) * bloomIntensity;
	}

	if ( hdrDebugView > 0.5 ) {
		float scenePeak = max( max( sceneColor.r, sceneColor.g ), sceneColor.b );
		if ( hdrDebugView > 1.5 ) {
			float grayscale = clamp( ( log2( max( scenePeak, 0.0001 ) ) + 10.0 ) / 10.0, 0.0, 1.0 );
			gl_FragColor = vec4( vec3( grayscale ), sceneSample.a );
		} else {
			gl_FragColor = vec4( DebugHeatmap( scenePeak ), sceneSample.a );
		}
		return;
	}

	if ( toneMapEnabled > 0.5 ) {
		color = ToneMapHDR( color );
		color = ApplyColorAdjustments( color );
	}

	if ( hdrScotopicParams.x > 0.0001 || hdrScotopicParams.y > 0.0001 ) {
		color = ApplyScotopicCues( color, hdrScotopicParams.x, hdrScotopicParams.y, hdrScotopicParams.z );
	}

	if ( hdrScotopicParams.w > 0.0001 ) {
		vec3 graded = SampleColorGradeLUT( color );
		color = mix( clamp( color, 0.0, 1.0 ), graded, clamp( hdrScotopicParams.w, 0.0, 1.0 ) );
	}

	if ( hdrFilmicParams.w > 0.0 ) {
		color = ApplyBlueNoiseDither( color, hdrFilmicParams.w, hdrScotopicParams.z );
	}

	gl_FragColor = vec4( color, sceneSample.a );
}
