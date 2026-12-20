#ifndef OPENQ4_EMISSIVE_FILL_LIGHT_CORE_H
#define OPENQ4_EMISSIVE_FILL_LIGHT_CORE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace openq4 {

static const int EMISSIVE_FILL_PROJ_TEX_SIZE = 64;
static const int EMISSIVE_FILL_FALLOFF_TEX_WIDTH = 256;
static const int EMISSIVE_FILL_FALLOFF_TEX_HEIGHT = 16;
static const int EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE = 16;
static const int EMISSIVE_FILL_MAX_LIGHTS_CAP = 32;

enum EmissiveFillCategory {
	EMISSIVE_FILL_CAT_GUI = 0,
	EMISSIVE_FILL_CAT_SURFACE = 1,
	EMISSIVE_FILL_CAT_WEAPON = 2
};

// Lightweight cached color/flux summary computed once per 2D idImage from a
// coarse mip (<= 16x16) at load time so emissive fill synthesis knows the true
// hue and bright-pixel coverage of additive glow and GUI textures without GPU
// readbacks or per-frame pixel walks.
struct EmissiveImageSummary_t {
	float	avgRgb[3];		// Mean RGB across all texels [0..1]
	float	brightRgb[3];	// Luminance-weighted mean RGB of bright texels [0..1]
	float	avgAlpha;		// Mean alpha [0..1]
	float	coverage;		// Fraction of texels above emissive luma threshold [0..1]
	float	maxLuma;		// Peak texel luminance [0..1]
	bool	valid;
};

struct EmissiveTriangleSample_t {
	float	v0[3];
	float	v1[3];
	float	v2[3];
};

struct EmissiveSurfaceCluster_t {
	float	center[3];
	float	normal[3];
	float	right[3];
	float	up[3];
	float	halfWidth;
	float	halfHeight;
	float	surfaceArea;
	int		triCount;
};

struct EmissiveFillCandidate_t {
	float	center[3];
	float	normal[3];
	float	right[3];
	float	up[3];
	float	halfWidth;
	float	halfHeight;
	float	surfaceArea;
	float	rawRgb[3];
	int		areaNum;
	int		category;		// EmissiveFillCategory
	float	distanceToCamera;
	float	score;
	float	fadeFactor;
};

struct EmissiveFillProjectedParams_t {
	float	apex[3];
	float	target[3];
	float	right[3];
	float	up[3];
	float	start[3];
	float	end[3];
	float	lightCenter[3];
	float	globalLightOrigin[3];
	float	effectiveReach;
	float	setback;
	float	corners[8][3];
};

namespace detail {

template<typename T>
static inline T EmissiveMin( T a, T b ) {
	return ( a < b ) ? a : b;
}

template<typename T>
static inline T EmissiveMax( T a, T b ) {
	return ( a > b ) ? a : b;
}

static inline float EmissiveClamp( float v, float lo, float hi ) {
	if ( !( v == v ) ) {
		return lo;
	}
	return ( v < lo ) ? lo : ( ( v > hi ) ? hi : v );
}

static inline float EmissiveRec709Luma( float r, float g, float b ) {
	return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static inline float EmissiveSmoothstep( float edge0, float edge1, float x ) {
	if ( std::fabs( edge1 - edge0 ) <= 1e-6f ) {
		return ( x >= edge1 ) ? 1.0f : 0.0f;
	}
	const float t = EmissiveClamp( ( x - edge0 ) / ( edge1 - edge0 ), 0.0f, 1.0f );
	return t * t * ( 3.0f - 2.0f * t );
}

static inline float EmissiveDot3( const float a[3], const float b[3] ) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline void EmissiveCross3( const float a[3], const float b[3], float out[3] ) {
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static inline float EmissiveNormalize3( float v[3] ) {
	const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	if ( lenSq <= 1e-12f || !( lenSq == lenSq ) ) {
		v[0] = 0.0f;
		v[1] = 0.0f;
		v[2] = 0.0f;
		return 0.0f;
	}
	const float len = std::sqrt( lenSq );
	const float inv = 1.0f / len;
	v[0] *= inv;
	v[1] *= inv;
	v[2] *= inv;
	return len;
}

static inline void EmissiveBuildOrthonormalBasis( const float normal[3], float right[3], float up[3] ) {
	float ref[3];
	if ( std::fabs( normal[2] ) < 0.9f ) {
		ref[0] = 0.0f;
		ref[1] = 0.0f;
		ref[2] = 1.0f;
	} else {
		ref[0] = 1.0f;
		ref[1] = 0.0f;
		ref[2] = 0.0f;
	}
	EmissiveCross3( ref, normal, right );
	if ( EmissiveNormalize3( right ) <= 1e-5f ) {
		right[0] = 1.0f;
		right[1] = 0.0f;
		right[2] = 0.0f;
	}
	EmissiveCross3( normal, right, up );
	EmissiveNormalize3( up );
}

static inline void EmissiveUnpackRgb565( uint16_t c, float rgb[3] ) {
	rgb[0] = static_cast<float>( ( c >> 11 ) & 0x1Fu ) * ( 1.0f / 31.0f );
	rgb[1] = static_cast<float>( ( c >> 5 ) & 0x3Fu ) * ( 1.0f / 63.0f );
	rgb[2] = static_cast<float>( c & 0x1Fu ) * ( 1.0f / 31.0f );
}

struct ImageSummaryAccum_t {
	double	sumR = 0.0;
	double	sumG = 0.0;
	double	sumB = 0.0;
	double	sumA = 0.0;
	double	brightSumR = 0.0;
	double	brightSumG = 0.0;
	double	brightSumB = 0.0;
	double	brightWeight = 0.0;
	int		totalCount = 0;
	int		brightCount = 0;
	float	maxLuma = 0.0f;

	void AddSample( float r, float g, float b, float a ) {
		r = EmissiveClamp( r, 0.0f, 1.0f );
		g = EmissiveClamp( g, 0.0f, 1.0f );
		b = EmissiveClamp( b, 0.0f, 1.0f );
		a = EmissiveClamp( a, 0.0f, 1.0f );
		sumR += r;
		sumG += g;
		sumB += b;
		sumA += a;
		totalCount++;
		const float luma = EmissiveRec709Luma( r, g, b );
		if ( luma > maxLuma ) {
			maxLuma = luma;
		}
		if ( luma > 0.08f ) {
			const double w = static_cast<double>( luma );
			brightSumR += r * w;
			brightSumG += g * w;
			brightSumB += b * w;
			brightWeight += w;
			brightCount++;
		}
	}

	void Finalize( EmissiveImageSummary_t &out ) const {
		std::memset( &out, 0, sizeof( out ) );
		if ( totalCount <= 0 ) {
			return;
		}
		const double invTotal = 1.0 / static_cast<double>( totalCount );
		out.avgRgb[0] = static_cast<float>( sumR * invTotal );
		out.avgRgb[1] = static_cast<float>( sumG * invTotal );
		out.avgRgb[2] = static_cast<float>( sumB * invTotal );
		out.avgAlpha = static_cast<float>( sumA * invTotal );
		out.coverage = static_cast<float>( static_cast<double>( brightCount ) * invTotal );
		out.maxLuma = maxLuma;
		if ( brightWeight > 1e-6 ) {
			const double invW = 1.0 / brightWeight;
			out.brightRgb[0] = static_cast<float>( brightSumR * invW );
			out.brightRgb[1] = static_cast<float>( brightSumG * invW );
			out.brightRgb[2] = static_cast<float>( brightSumB * invW );
		} else {
			out.brightRgb[0] = out.avgRgb[0];
			out.brightRgb[1] = out.avgRgb[1];
			out.brightRgb[2] = out.avgRgb[2];
		}
		out.valid = true;
	}
};

static inline void EmissiveAccumDxtColorBlock( const unsigned char *block, bool allowTransparentPunchthrough,
		float alphaValue, ImageSummaryAccum_t &accum ) {
	const uint16_t c0 = static_cast<uint16_t>( block[0] ) | ( static_cast<uint16_t>( block[1] ) << 8 );
	const uint16_t c1 = static_cast<uint16_t>( block[2] ) | ( static_cast<uint16_t>( block[3] ) << 8 );
	const uint32_t bits = static_cast<uint32_t>( block[4] )
		| ( static_cast<uint32_t>( block[5] ) << 8 )
		| ( static_cast<uint32_t>( block[6] ) << 16 )
		| ( static_cast<uint32_t>( block[7] ) << 24 );

	float pal[4][3];
	float palA[4] = { alphaValue, alphaValue, alphaValue, alphaValue };
	EmissiveUnpackRgb565( c0, pal[0] );
	EmissiveUnpackRgb565( c1, pal[1] );
	if ( !allowTransparentPunchthrough || c0 > c1 ) {
		for ( int c = 0; c < 3; ++c ) {
			pal[2][c] = ( 2.0f * pal[0][c] + pal[1][c] ) * ( 1.0f / 3.0f );
			pal[3][c] = ( pal[0][c] + 2.0f * pal[1][c] ) * ( 1.0f / 3.0f );
		}
	} else {
		for ( int c = 0; c < 3; ++c ) {
			pal[2][c] = 0.5f * ( pal[0][c] + pal[1][c] );
			pal[3][c] = 0.0f;
		}
		palA[3] = 0.0f;
	}

	for ( int i = 0; i < 16; ++i ) {
		const unsigned int idx = ( bits >> ( i * 2 ) ) & 0x3u;
		accum.AddSample( pal[idx][0], pal[idx][1], pal[idx][2], palA[idx] );
	}
}

static inline float EmissiveDxt5BlockMeanAlpha( const unsigned char *alphaBlock ) {
	const float a0 = static_cast<float>( alphaBlock[0] ) * ( 1.0f / 255.0f );
	const float a1 = static_cast<float>( alphaBlock[1] ) * ( 1.0f / 255.0f );
	float pal[8];
	pal[0] = a0;
	pal[1] = a1;
	if ( alphaBlock[0] > alphaBlock[1] ) {
		for ( int i = 1; i <= 6; ++i ) {
			pal[i + 1] = ( ( 7 - i ) * a0 + i * a1 ) * ( 1.0f / 7.0f );
		}
	} else {
		for ( int i = 1; i <= 4; ++i ) {
			pal[i + 1] = ( ( 5 - i ) * a0 + i * a1 ) * ( 1.0f / 5.0f );
		}
		pal[6] = 0.0f;
		pal[7] = 1.0f;
	}
	uint64_t packed = 0;
	for ( int b = 0; b < 6; ++b ) {
		packed |= static_cast<uint64_t>( alphaBlock[2 + b] ) << ( b * 8 );
	}
	float sum = 0.0f;
	for ( int i = 0; i < 16; ++i ) {
		const unsigned int idx = static_cast<unsigned int>( ( packed >> ( i * 3 ) ) & 0x7u );
		sum += pal[idx];
	}
	return sum * ( 1.0f / 16.0f );
}

} // namespace detail

static inline void EmissiveFill_ClearImageSummary( EmissiveImageSummary_t &out ) {
	std::memset( &out, 0, sizeof( out ) );
}

static inline void EmissiveFill_ComputeRgba8Summary( const unsigned char *rgba, int width, int height,
		EmissiveImageSummary_t &out ) {
	EmissiveFill_ClearImageSummary( out );
	if ( rgba == nullptr || width <= 0 || height <= 0 ) {
		return;
	}
	const int stepX = ( width > 16 ) ? ( width / 16 ) : 1;
	const int stepY = ( height > 16 ) ? ( height / 16 ) : 1;
	detail::ImageSummaryAccum_t accum;
	for ( int y = 0; y < height; y += stepY ) {
		const unsigned char *row = rgba + static_cast<size_t>( y ) * static_cast<size_t>( width ) * 4u;
		for ( int x = 0; x < width; x += stepX ) {
			const unsigned char *px = row + static_cast<size_t>( x ) * 4u;
			accum.AddSample(
				static_cast<float>( px[0] ) * ( 1.0f / 255.0f ),
				static_cast<float>( px[1] ) * ( 1.0f / 255.0f ),
				static_cast<float>( px[2] ) * ( 1.0f / 255.0f ),
				static_cast<float>( px[3] ) * ( 1.0f / 255.0f ) );
		}
	}
	accum.Finalize( out );
}

static inline void EmissiveFill_ComputeDxt1Summary( const unsigned char *blocks, int width, int height,
		int dataBytes, EmissiveImageSummary_t &out ) {
	EmissiveFill_ClearImageSummary( out );
	if ( blocks == nullptr || width <= 0 || height <= 0 ) {
		return;
	}
	const int bw = ( width + 3 ) / 4;
	const int bh = ( height + 3 ) / 4;
	const int needed = bw * bh * 8;
	if ( dataBytes < needed ) {
		return;
	}
	const int stepX = ( bw > 4 ) ? ( bw / 4 ) : 1;
	const int stepY = ( bh > 4 ) ? ( bh / 4 ) : 1;
	detail::ImageSummaryAccum_t accum;
	for ( int by = 0; by < bh; by += stepY ) {
		for ( int bx = 0; bx < bw; bx += stepX ) {
			const unsigned char *blk = blocks + static_cast<size_t>( by * bw + bx ) * 8u;
			detail::EmissiveAccumDxtColorBlock( blk, true, 1.0f, accum );
		}
	}
	accum.Finalize( out );
}

static inline void EmissiveFill_ComputeDxt5Summary( const unsigned char *blocks, int width, int height,
		int dataBytes, EmissiveImageSummary_t &out ) {
	EmissiveFill_ClearImageSummary( out );
	if ( blocks == nullptr || width <= 0 || height <= 0 ) {
		return;
	}
	const int bw = ( width + 3 ) / 4;
	const int bh = ( height + 3 ) / 4;
	const int needed = bw * bh * 16;
	if ( dataBytes < needed ) {
		return;
	}
	const int stepX = ( bw > 4 ) ? ( bw / 4 ) : 1;
	const int stepY = ( bh > 4 ) ? ( bh / 4 ) : 1;
	detail::ImageSummaryAccum_t accum;
	for ( int by = 0; by < bh; by += stepY ) {
		for ( int bx = 0; bx < bw; bx += stepX ) {
			const unsigned char *blk = blocks + static_cast<size_t>( by * bw + bx ) * 16u;
			const float meanA = detail::EmissiveDxt5BlockMeanAlpha( blk );
			detail::EmissiveAccumDxtColorBlock( blk + 8, false, meanA, accum );
		}
	}
	accum.Finalize( out );
}

static inline void EmissiveFill_ComputeLumaSummary( const unsigned char *data, int width, int height,
		bool hasAlpha, int dataBytes, EmissiveImageSummary_t &out ) {
	EmissiveFill_ClearImageSummary( out );
	if ( data == nullptr || width <= 0 || height <= 0 ) {
		return;
	}
	const int bpp = hasAlpha ? 2 : 1;
	if ( dataBytes < width * height * bpp ) {
		return;
	}
	const int stepX = ( width > 16 ) ? ( width / 16 ) : 1;
	const int stepY = ( height > 16 ) ? ( height / 16 ) : 1;
	detail::ImageSummaryAccum_t accum;
	for ( int y = 0; y < height; y += stepY ) {
		const unsigned char *row = data + static_cast<size_t>( y ) * static_cast<size_t>( width ) * static_cast<size_t>( bpp );
		for ( int x = 0; x < width; x += stepX ) {
			const unsigned char *px = row + static_cast<size_t>( x ) * static_cast<size_t>( bpp );
			const float lum = static_cast<float>( px[0] ) * ( 1.0f / 255.0f );
			const float a = hasAlpha ? static_cast<float>( px[1] ) * ( 1.0f / 255.0f ) : 1.0f;
			accum.AddSample( lum, lum, lum, a );
		}
	}
	accum.Finalize( out );
}

// Compute effective emitted RGB for a material stage from its evaluated stage
// RGB color and the bound texture's summary. Uses the bright-texel hue weighted
// by a gently compressed coverage curve so thin glowing console/neon strips
// retain vivid color without acting like full-area floodlights.
static inline void EmissiveFill_CombineStageWithSummary( const float stageRgb[3],
		const EmissiveImageSummary_t &summary, bool alphaWeighted, float stageAlpha,
		float outFluxRgb[3] ) {
	const float sr = ( stageRgb[0] > 0.0f && stageRgb[0] == stageRgb[0] ) ? stageRgb[0] : 0.0f;
	const float sg = ( stageRgb[1] > 0.0f && stageRgb[1] == stageRgb[1] ) ? stageRgb[1] : 0.0f;
	const float sb = ( stageRgb[2] > 0.0f && stageRgb[2] == stageRgb[2] ) ? stageRgb[2] : 0.0f;
	const float aWeight = alphaWeighted ? detail::EmissiveClamp( stageAlpha, 0.0f, 1.0f ) : 1.0f;

	if ( !summary.valid ) {
		outFluxRgb[0] = sr * aWeight;
		outFluxRgb[1] = sg * aWeight;
		outFluxRgb[2] = sb * aWeight;
		return;
	}

	const float texAlpha = alphaWeighted ? summary.avgAlpha : 1.0f;
	// Blend between total average flux and bright-texel chromaticity so sparse
	// glowing strips on black textures emit their true hue with proportional power.
	const float covGain = std::sqrt( detail::EmissiveClamp( summary.coverage, 0.0f, 1.0f ) );
	const float gain = aWeight * texAlpha;
	for ( int c = 0; c < 3; ++c ) {
		const float texC = 0.45f * summary.avgRgb[c] + 0.55f * summary.brightRgb[c] * covGain;
		outFluxRgb[c] = stageRgb[c] > 0.0f ? ( ( ( c == 0 ) ? sr : ( c == 1 ? sg : sb ) ) * texC * gain ) : 0.0f;
	}
}

// Shape raw accumulated emitter flux into final bounded fill light RGB.
// Applies hue-preserving soft-knee compression for overbright materials (e.g.
// stock consoles with `rgb 5` or `rgb 9`), saturation shaping, and intensity
// scaling. Returns the shaped Rec.709 luminance (0 when below cutoff).
static inline float EmissiveFill_ShapeColor( const float rawRgb[3], float intensityScale,
		float saturation, float maxChannelCap, float outRgb[3] ) {
	outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;
	if ( intensityScale <= 0.0f || maxChannelCap <= 0.0f ) {
		return 0.0f;
	}
	float c[3] = {
		( rawRgb[0] > 0.0f && rawRgb[0] == rawRgb[0] ) ? rawRgb[0] : 0.0f,
		( rawRgb[1] > 0.0f && rawRgb[1] == rawRgb[1] ) ? rawRgb[1] : 0.0f,
		( rawRgb[2] > 0.0f && rawRgb[2] == rawRgb[2] ) ? rawRgb[2] : 0.0f
	};
	const float maxC = detail::EmissiveMax( c[0], detail::EmissiveMax( c[1], c[2] ) );
	if ( maxC <= 1e-4f ) {
		return 0.0f;
	}

	// Hue-preserving soft shoulder so stock `rgb 5..9` pulse stages compress cleanly.
	const float compressedMax = maxC / ( 1.0f + maxC * 0.45f );
	const float kneeScale = compressedMax / maxC;
	c[0] *= kneeScale;
	c[1] *= kneeScale;
	c[2] *= kneeScale;

	const float sat = detail::EmissiveClamp( saturation, 0.0f, 2.0f );
	const float lumaBefore = detail::EmissiveRec709Luma( c[0], c[1], c[2] );
	if ( lumaBefore <= 1e-5f ) {
		return 0.0f;
	}
	for ( int i = 0; i < 3; ++i ) {
		c[i] = detail::EmissiveMax( 0.0f, lumaBefore + ( c[i] - lumaBefore ) * sat );
	}
	const float lumaAfter = detail::EmissiveRec709Luma( c[0], c[1], c[2] );
	if ( lumaAfter > 1e-5f ) {
		const float norm = lumaBefore / lumaAfter;
		c[0] *= norm;
		c[1] *= norm;
		c[2] *= norm;
	}

	for ( int i = 0; i < 3; ++i ) {
		c[i] *= intensityScale;
	}
	const float scaledMax = detail::EmissiveMax( c[0], detail::EmissiveMax( c[1], c[2] ) );
	if ( scaledMax > maxChannelCap ) {
		const float clampScale = maxChannelCap / scaledMax;
		c[0] *= clampScale;
		c[1] *= clampScale;
		c[2] *= clampScale;
	}

	const float finalLuma = detail::EmissiveRec709Luma( c[0], c[1], c[2] );
	if ( finalLuma < 0.015f ) {
		outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;
		return 0.0f;
	}
	outRgb[0] = c[0];
	outRgb[1] = c[1];
	outRgb[2] = c[2];
	return finalLuma;
}

// Smooth radial spotlight projection texture with exact zero 1-texel border
// for TR_CLAMP_TO_ZERO so projected fill cones never exhibit rectangular edges.
static inline void EmissiveFill_GenerateProjectionTexture( unsigned char *rgba, int size ) {
	if ( rgba == nullptr || size < 4 ) {
		return;
	}
	const float invSize = 1.0f / static_cast<float>( size );
	const float rMax = static_cast<float>( size - 2 ) * invSize;
	for ( int y = 0; y < size; ++y ) {
		for ( int x = 0; x < size; ++x ) {
			unsigned char *px = rgba + ( static_cast<size_t>( y ) * static_cast<size_t>( size ) + static_cast<size_t>( x ) ) * 4u;
			if ( x == 0 || x == size - 1 || y == 0 || y == size - 1 ) {
				px[0] = px[1] = px[2] = 0;
				px[3] = 255;
				continue;
			}
			const float nx = ( ( static_cast<float>( x ) + 0.5f ) * invSize ) * 2.0f - 1.0f;
			const float ny = ( ( static_cast<float>( y ) + 0.5f ) * invSize ) * 2.0f - 1.0f;
			const float r = std::sqrt( nx * nx + ny * ny );
			const float t = detail::EmissiveClamp( 1.0f - r / detail::EmissiveMax( rMax, 1e-4f ), 0.0f, 1.0f );
			// Smooth raised-cubic radial profile: bright soft center, C1-smooth zero rim.
			const float v = t * t * ( 3.0f - 2.0f * t );
			const unsigned char b = static_cast<unsigned char>( detail::EmissiveClamp( std::floor( v * 255.0f + 0.5f ), 0.0f, 255.0f ) );
			px[0] = b;
			px[1] = b;
			px[2] = b;
			px[3] = 255;
		}
	}
}

// 1D projected forward falloff LUT (width x height, sampled at V=0.5) with exact
// zero borders for TR_CLAMP_TO_ZERO so surfaces behind the emitter plane (u <= 0)
// and past reach (u >= 1) receive strictly zero light.
static inline void EmissiveFill_GenerateFalloffTexture( unsigned char *rgba, int width, int height, float exponent ) {
	if ( rgba == nullptr || width < 8 || height < 4 ) {
		return;
	}
	const float expClamped = detail::EmissiveClamp( exponent, 0.5f, 4.0f );
	const float invSpan = 1.0f / static_cast<float>( width - 2 );
	for ( int y = 0; y < height; ++y ) {
		const bool borderY = ( y == 0 || y == height - 1 );
		for ( int x = 0; x < width; ++x ) {
			unsigned char *px = rgba + ( static_cast<size_t>( y ) * static_cast<size_t>( width ) + static_cast<size_t>( x ) ) * 4u;
			if ( borderY || x == 0 || x == width - 1 ) {
				px[0] = px[1] = px[2] = 0;
				px[3] = 255;
				continue;
			}
			const float u = static_cast<float>( x - 1 ) * invSpan;
			// Rapid ease-in over the first 2% (just across the emitter plane) avoids a
			// hard step at u=0 while keeping the plane itself near full radiance.
			const float frontEase = detail::EmissiveSmoothstep( 0.0f, 0.025f, u );
			const float farEase = 1.0f - detail::EmissiveSmoothstep( 0.80f, 1.0f, u );
			const float decay = std::pow( detail::EmissiveClamp( 1.0f - u, 0.0f, 1.0f ), expClamped );
			const float v = detail::EmissiveClamp( frontEase * decay * farEase, 0.0f, 1.0f );
			const unsigned char b = static_cast<unsigned char>( detail::EmissiveClamp( std::floor( v * 255.0f + 0.5f ), 0.0f, 255.0f ) );
			px[0] = b;
			px[1] = b;
			px[2] = b;
			px[3] = 255;
		}
	}
}

// Greedy deterministic spatial+normal clustering for multi-panel batched
// surfaces (such as .proc area meshes where opposite walls share one material).
static inline int EmissiveFill_ClusterTriangles( const EmissiveTriangleSample_t *tris, int numTris,
		float mergeRadius, float minNormalDot,
		EmissiveSurfaceCluster_t *outClusters, int maxClusters ) {
	if ( tris == nullptr || numTris <= 0 || outClusters == nullptr || maxClusters <= 0 ) {
		return 0;
	}
	const int cap = detail::EmissiveMin( maxClusters, EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE );
	const float mergeRadiusSq = mergeRadius * mergeRadius;

	struct AccumCluster_t {
		double	posSum[3];
		double	normSum[3];
		double	areaSum;
		float	minB[3];
		float	maxB[3];
		int		triCount;
	};
	AccumCluster_t acc[EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE];
	int count = 0;

	for ( int i = 0; i < numTris; ++i ) {
		const EmissiveTriangleSample_t &t = tris[i];
		float e1[3] = { t.v1[0] - t.v0[0], t.v1[1] - t.v0[1], t.v1[2] - t.v0[2] };
		float e2[3] = { t.v2[0] - t.v0[0], t.v2[1] - t.v0[1], t.v2[2] - t.v0[2] };
		float n[3];
		// Quake 4 front faces use clockwise winding in world space when viewed
		// from outside (plane.FromPoints(a, b, c) uses (c-a) x (b-a), matching
		// R_DeriveFacePlanes / tr_guisurf.cpp).
		detail::EmissiveCross3( e2, e1, n );
		const float crossLen = detail::EmissiveNormalize3( n );
		const float area = 0.5f * crossLen;
		if ( area <= 0.25f ) {
			continue;
		}
		const float c[3] = {
			( t.v0[0] + t.v1[0] + t.v2[0] ) * ( 1.0f / 3.0f ),
			( t.v0[1] + t.v1[1] + t.v2[1] ) * ( 1.0f / 3.0f ),
			( t.v0[2] + t.v1[2] + t.v2[2] ) * ( 1.0f / 3.0f )
		};

		int bestIdx = -1;
		float bestDistSq = mergeRadiusSq;
		for ( int ci = 0; ci < count; ++ci ) {
			const double invA = 1.0 / acc[ci].areaSum;
			float cn[3] = {
				static_cast<float>( acc[ci].normSum[0] ),
				static_cast<float>( acc[ci].normSum[1] ),
				static_cast<float>( acc[ci].normSum[2] )
			};
			detail::EmissiveNormalize3( cn );
			if ( detail::EmissiveDot3( cn, n ) < minNormalDot ) {
				continue;
			}
			const float cc[3] = {
				static_cast<float>( acc[ci].posSum[0] * invA ),
				static_cast<float>( acc[ci].posSum[1] * invA ),
				static_cast<float>( acc[ci].posSum[2] * invA )
			};
			// Distance to either cluster centroid or expanded cluster AABB so long
			// continuous light strips stay merged into one coherent cluster.
			float dx = 0.0f, dy = 0.0f, dz = 0.0f;
			if ( c[0] < acc[ci].minB[0] ) dx = acc[ci].minB[0] - c[0];
			else if ( c[0] > acc[ci].maxB[0] ) dx = c[0] - acc[ci].maxB[0];
			if ( c[1] < acc[ci].minB[1] ) dy = acc[ci].minB[1] - c[1];
			else if ( c[1] > acc[ci].maxB[1] ) dy = c[1] - acc[ci].maxB[1];
			if ( c[2] < acc[ci].minB[2] ) dz = acc[ci].minB[2] - c[2];
			else if ( c[2] > acc[ci].maxB[2] ) dz = c[2] - acc[ci].maxB[2];
			const float boxDistSq = dx * dx + dy * dy + dz * dz;
			const float cenDx = c[0] - cc[0], cenDy = c[1] - cc[1], cenDz = c[2] - cc[2];
			const float cenDistSq = cenDx * cenDx + cenDy * cenDy + cenDz * cenDz;
			const float dSq = detail::EmissiveMin( boxDistSq, cenDistSq );
			// Cap cluster span so a massive room-spanning strip breaks into local lights.
			const float spanX = detail::EmissiveMax( acc[ci].maxB[0], detail::EmissiveMax( t.v0[0], detail::EmissiveMax( t.v1[0], t.v2[0] ) ) )
				- detail::EmissiveMin( acc[ci].minB[0], detail::EmissiveMin( t.v0[0], detail::EmissiveMin( t.v1[0], t.v2[0] ) ) );
			const float spanY = detail::EmissiveMax( acc[ci].maxB[1], detail::EmissiveMax( t.v0[1], detail::EmissiveMax( t.v1[1], t.v2[1] ) ) )
				- detail::EmissiveMin( acc[ci].minB[1], detail::EmissiveMin( t.v0[1], detail::EmissiveMin( t.v1[1], t.v2[1] ) ) );
			const float spanZ = detail::EmissiveMax( acc[ci].maxB[2], detail::EmissiveMax( t.v0[2], detail::EmissiveMax( t.v1[2], t.v2[2] ) ) )
				- detail::EmissiveMin( acc[ci].minB[2], detail::EmissiveMin( t.v0[2], detail::EmissiveMin( t.v1[2], t.v2[2] ) ) );
			const float maxSpan = detail::EmissiveMax( spanX, detail::EmissiveMax( spanY, spanZ ) );
			if ( dSq <= bestDistSq && maxSpan <= mergeRadius * 3.0f ) {
				bestDistSq = dSq;
				bestIdx = ci;
			}
		}

		if ( bestIdx < 0 ) {
			if ( count >= cap ) {
				continue;
			}
			bestIdx = count++;
			std::memset( &acc[bestIdx], 0, sizeof( acc[bestIdx] ) );
			for ( int k = 0; k < 3; ++k ) {
				acc[bestIdx].minB[k] = detail::EmissiveMin( t.v0[k], detail::EmissiveMin( t.v1[k], t.v2[k] ) );
				acc[bestIdx].maxB[k] = detail::EmissiveMax( t.v0[k], detail::EmissiveMax( t.v1[k], t.v2[k] ) );
			}
		} else {
			for ( int k = 0; k < 3; ++k ) {
				acc[bestIdx].minB[k] = detail::EmissiveMin( acc[bestIdx].minB[k], detail::EmissiveMin( t.v0[k], detail::EmissiveMin( t.v1[k], t.v2[k] ) ) );
				acc[bestIdx].maxB[k] = detail::EmissiveMax( acc[bestIdx].maxB[k], detail::EmissiveMax( t.v0[k], detail::EmissiveMax( t.v1[k], t.v2[k] ) ) );
			}
		}

		const double w = static_cast<double>( area );
		acc[bestIdx].posSum[0] += c[0] * w;
		acc[bestIdx].posSum[1] += c[1] * w;
		acc[bestIdx].posSum[2] += c[2] * w;
		acc[bestIdx].normSum[0] += n[0] * w;
		acc[bestIdx].normSum[1] += n[1] * w;
		acc[bestIdx].normSum[2] += n[2] * w;
		acc[bestIdx].areaSum += w;
		acc[bestIdx].triCount++;
	}

	int outCount = 0;
	for ( int ci = 0; ci < count; ++ci ) {
		if ( acc[ci].areaSum <= 0.25 ) {
			continue;
		}
		EmissiveSurfaceCluster_t &dst = outClusters[outCount];
		const double invA = 1.0 / acc[ci].areaSum;
		dst.center[0] = static_cast<float>( acc[ci].posSum[0] * invA );
		dst.center[1] = static_cast<float>( acc[ci].posSum[1] * invA );
		dst.center[2] = static_cast<float>( acc[ci].posSum[2] * invA );
		dst.normal[0] = static_cast<float>( acc[ci].normSum[0] );
		dst.normal[1] = static_cast<float>( acc[ci].normSum[1] );
		dst.normal[2] = static_cast<float>( acc[ci].normSum[2] );
		if ( detail::EmissiveNormalize3( dst.normal ) <= 1e-5f ) {
			continue;
		}
		detail::EmissiveBuildOrthonormalBasis( dst.normal, dst.right, dst.up );
		const float halfBox[3] = {
			0.5f * ( acc[ci].maxB[0] - acc[ci].minB[0] ),
			0.5f * ( acc[ci].maxB[1] - acc[ci].minB[1] ),
			0.5f * ( acc[ci].maxB[2] - acc[ci].minB[2] )
		};
		dst.halfWidth = detail::EmissiveMax( 2.0f,
			std::fabs( dst.right[0] ) * halfBox[0] + std::fabs( dst.right[1] ) * halfBox[1] + std::fabs( dst.right[2] ) * halfBox[2] );
		dst.halfHeight = detail::EmissiveMax( 2.0f,
			std::fabs( dst.up[0] ) * halfBox[0] + std::fabs( dst.up[1] ) * halfBox[1] + std::fabs( dst.up[2] ) * halfBox[2] );
		dst.surfaceArea = static_cast<float>( acc[ci].areaSum );
		dst.triCount = acc[ci].triCount;
		outCount++;
	}
	return outCount;
}

static inline float EmissiveFill_DistanceFade( float distanceToCamera, float maxDistance ) {
	if ( maxDistance <= 1e-3f ) {
		return 0.0f;
	}
	if ( distanceToCamera <= maxDistance * 0.70f ) {
		return 1.0f;
	}
	if ( distanceToCamera >= maxDistance ) {
		return 0.0f;
	}
	return 1.0f - detail::EmissiveSmoothstep( maxDistance * 0.70f, maxDistance, distanceToCamera );
}

// Gently attenuate an emissive fill candidate when an authored direct map light
// already sits right on top of the fixture, preventing over-exposed ceiling
// fixtures while leaving unlit consoles, screens, and wall strips at 1.0.
static inline float EmissiveFill_ExistingLightDampening( float distToNearestDirectLight, float nearestLightLuma,
		float dampenRadius = 36.0f ) {
	const float radius = detail::EmissiveMax( 12.0f, dampenRadius );
	if ( distToNearestDirectLight < 0.0f || nearestLightLuma <= 0.15f ) {
		return 1.0f;
	}
	if ( distToNearestDirectLight >= radius ) {
		return 1.0f;
	}
	const float proximity = 1.0f - detail::EmissiveSmoothstep( radius * 0.28f, radius, distToNearestDirectLight );
	const float strength = detail::EmissiveClamp( ( nearestLightLuma - 0.15f ) * 1.25f, 0.0f, 1.0f );
	return detail::EmissiveClamp( 1.0f - 0.65f * proximity * strength, 0.35f, 1.0f );
}

// Merge spatially adjacent coplanar candidates (e.g. a console's in-world GUI
// screen plus its glowing button bezel) into one unified fill light.
static inline int EmissiveFill_MergeCandidates( EmissiveFillCandidate_t *candidates, int count,
		float mergeRadius, float minNormalDot ) {
	if ( candidates == nullptr || count <= 1 ) {
		return ( count > 0 ) ? count : 0;
	}
	const float mergeRadiusSq = mergeRadius * mergeRadius;
	int outCount = 0;

	for ( int i = 0; i < count; ++i ) {
		EmissiveFillCandidate_t &src = candidates[i];
		const float srcLuma = detail::EmissiveRec709Luma( src.rawRgb[0], src.rawRgb[1], src.rawRgb[2] );
		if ( srcLuma <= 1e-5f ) {
			continue;
		}
		int match = -1;
		for ( int j = 0; j < outCount; ++j ) {
			EmissiveFillCandidate_t &dst = candidates[j];
			// Never merge view-weapon emitters with world/GUI emitters.
			if ( ( src.category == EMISSIVE_FILL_CAT_WEAPON ) != ( dst.category == EMISSIVE_FILL_CAT_WEAPON ) ) {
				continue;
			}
			// Keep separate portal areas unmerged unless one area is unknown.
			if ( src.areaNum >= 0 && dst.areaNum >= 0 && src.areaNum != dst.areaNum ) {
				continue;
			}
			if ( detail::EmissiveDot3( src.normal, dst.normal ) < minNormalDot ) {
				continue;
			}
			const float dx = src.center[0] - dst.center[0];
			const float dy = src.center[1] - dst.center[1];
			const float dz = src.center[2] - dst.center[2];
			if ( dx * dx + dy * dy + dz * dz <= mergeRadiusSq ) {
				match = j;
				break;
			}
		}

		if ( match < 0 ) {
			if ( outCount != i ) {
				candidates[outCount] = src;
			}
			outCount++;
			continue;
		}

		EmissiveFillCandidate_t &dst = candidates[match];
		const float dstLuma = detail::EmissiveRec709Luma( dst.rawRgb[0], dst.rawRgb[1], dst.rawRgb[2] );
		const float wDst = detail::EmissiveMax( dstLuma * std::sqrt( detail::EmissiveMax( dst.surfaceArea, 4.0f ) ), 1e-4f );
		const float wSrc = detail::EmissiveMax( srcLuma * std::sqrt( detail::EmissiveMax( src.surfaceArea, 4.0f ) ), 1e-4f );
		const float invW = 1.0f / ( wDst + wSrc );

		for ( int k = 0; k < 3; ++k ) {
			dst.center[k] = ( dst.center[k] * wDst + src.center[k] * wSrc ) * invW;
			dst.normal[k] = dst.normal[k] * wDst + src.normal[k] * wSrc;
			// Combine overlapping emitters sub-linearly so GUI + bezel boosts smoothly.
			const float hi = detail::EmissiveMax( dst.rawRgb[k], src.rawRgb[k] );
			const float lo = detail::EmissiveMin( dst.rawRgb[k], src.rawRgb[k] );
			dst.rawRgb[k] = hi + 0.35f * lo;
		}
		if ( detail::EmissiveNormalize3( dst.normal ) <= 1e-5f ) {
			dst.normal[0] = src.normal[0];
			dst.normal[1] = src.normal[1];
			dst.normal[2] = src.normal[2];
		}
		detail::EmissiveBuildOrthonormalBasis( dst.normal, dst.right, dst.up );
		dst.halfWidth = detail::EmissiveMax( dst.halfWidth, src.halfWidth );
		dst.halfHeight = detail::EmissiveMax( dst.halfHeight, src.halfHeight );
		dst.surfaceArea += src.surfaceArea;
		dst.distanceToCamera = detail::EmissiveMin( dst.distanceToCamera, src.distanceToCamera );
		dst.fadeFactor = detail::EmissiveMax( dst.fadeFactor, src.fadeFactor );
		if ( src.category == EMISSIVE_FILL_CAT_GUI ) {
			dst.category = EMISSIVE_FILL_CAT_GUI;
		}
		if ( dst.areaNum < 0 ) {
			dst.areaNum = src.areaNum;
		}
	}
	return outCount;
}

static inline float EmissiveFill_ScoreCandidate( const EmissiveFillCandidate_t &cand, int cameraAreaNum ) {
	const float luma = detail::EmissiveRec709Luma( cand.rawRgb[0], cand.rawRgb[1], cand.rawRgb[2] );
	if ( luma <= 1e-5f || cand.fadeFactor <= 1e-4f ) {
		return 0.0f;
	}
	const float areaWeight = std::sqrt( detail::EmissiveClamp( cand.surfaceArea, 16.0f, 16384.0f ) );
	const float catBoost = ( cand.category == EMISSIVE_FILL_CAT_WEAPON ) ? 2.25f
		: ( ( cand.category == EMISSIVE_FILL_CAT_GUI ) ? 1.45f : 1.0f );
	const float sameAreaBoost = ( cameraAreaNum >= 0 && cand.areaNum == cameraAreaNum ) ? 1.20f : 1.0f;
	const float distAtten = 1.0f / ( 1.0f + cand.distanceToCamera * cand.distanceToCamera * 0.00004f );
	return luma * areaWeight * catBoost * sameAreaBoost * distAtten * cand.fadeFactor;
}

// Rank candidates by view proximity, area visibility, and flux; cap to
// maxLights; and smoothly ramp boundary scores relative to the runner-up so
// lights entering or leaving the top-K budget fade instead of popping.
static inline int EmissiveFill_RankAndSelect( EmissiveFillCandidate_t *candidates, int count,
		int cameraAreaNum, int maxLights ) {
	if ( candidates == nullptr || count <= 0 || maxLights <= 0 ) {
		return 0;
	}
	const int cap = detail::EmissiveMin( maxLights, EMISSIVE_FILL_MAX_LIGHTS_CAP );
	for ( int i = 0; i < count; ++i ) {
		candidates[i].score = EmissiveFill_ScoreCandidate( candidates[i], cameraAreaNum );
	}

	auto betterThan = []( const EmissiveFillCandidate_t &a, const EmissiveFillCandidate_t &b ) -> bool {
		if ( std::fabs( a.score - b.score ) > 1e-6f ) {
			return a.score > b.score;
		}
		// Deterministic spatial tie-break so rank order never flickers across frames.
		const int ax = static_cast<int>( std::floor( a.center[0] * 0.5f ) );
		const int bx = static_cast<int>( std::floor( b.center[0] * 0.5f ) );
		if ( ax != bx ) return ax < bx;
		const int ay = static_cast<int>( std::floor( a.center[1] * 0.5f ) );
		const int by = static_cast<int>( std::floor( b.center[1] * 0.5f ) );
		if ( ay != by ) return ay < by;
		const int az = static_cast<int>( std::floor( a.center[2] * 0.5f ) );
		const int bz = static_cast<int>( std::floor( b.center[2] * 0.5f ) );
		return az < bz;
	};

	std::sort( candidates, candidates + count, betterThan );

	int kept = 0;
	while ( kept < count && kept < cap && candidates[kept].score > 1e-6f ) {
		kept++;
	}

	// Smooth slot-boundary ramp when the candidate pool exceeds maxLights.
	// Always keep the #1 highest-priority emitter at full strength so low
	// caps (such as r_emissiveFillMaxLights 1) stay deterministic across frames.
	if ( count > kept && kept >= 2 && candidates[kept].score > 1e-6f ) {
		const float cutoff = candidates[kept].score;
		const float fullThreshold = cutoff * 1.35f;
		for ( int i = 1; i < kept; ++i ) {
			if ( candidates[i].score < fullThreshold ) {
				const float slotFade = detail::EmissiveSmoothstep( cutoff, fullThreshold, candidates[i].score );
				candidates[i].fadeFactor *= detail::EmissiveMax( 0.25f, slotFade );
			}
		}
	}
	return kept;
}

// Compute bounded projected frustum parameters for a synthesized fill light.
// Places the virtual apex slightly behind the panel along -normal so the
// frustum spans the full panel width at the wall plane, starts falloff (u=0)
// strictly at the panel plane (no wall bleed behind the panel), clamps far
// reach against any facing wall distance, and puts globalLightOrigin just in
// front of the panel so coplanar bezels and facing walls get positive N*L.
static inline bool EmissiveFill_BuildProjectedLightParams( const EmissiveFillCandidate_t &cand,
		float reachCap, float coneDegrees, float tracedWallDist,
		EmissiveFillProjectedParams_t &out ) {
	std::memset( &out, 0, sizeof( out ) );
	float n[3] = { cand.normal[0], cand.normal[1], cand.normal[2] };
	if ( detail::EmissiveNormalize3( n ) <= 1e-5f ) {
		return false;
	}
	float rAxis[3] = { cand.right[0], cand.right[1], cand.right[2] };
	float uAxis[3] = { cand.up[0], cand.up[1], cand.up[2] };
	// Re-orthogonalize tangent axes against normal.
	const float rDotN = detail::EmissiveDot3( rAxis, n );
	rAxis[0] -= rDotN * n[0];
	rAxis[1] -= rDotN * n[1];
	rAxis[2] -= rDotN * n[2];
	if ( detail::EmissiveNormalize3( rAxis ) <= 1e-5f ) {
		detail::EmissiveBuildOrthonormalBasis( n, rAxis, uAxis );
	} else {
		detail::EmissiveCross3( n, rAxis, uAxis );
		detail::EmissiveNormalize3( uAxis );
	}

	const float clampedReachCap = detail::EmissiveClamp( reachCap, 16.0f, 384.0f );
	const float luma = detail::EmissiveRec709Luma( cand.rawRgb[0], cand.rawRgb[1], cand.rawRgb[2] );
	const float sqrtArea = std::sqrt( detail::EmissiveClamp( cand.surfaceArea, 4.0f, 16384.0f ) );
	float baseReach = clampedReachCap;
	if ( cand.category == EMISSIVE_FILL_CAT_WEAPON ) {
		baseReach = clampedReachCap;
	} else {
		baseReach = detail::EmissiveClamp( 36.0f + sqrtArea * 2.4f + detail::EmissiveMin( luma, 2.0f ) * 22.0f,
			32.0f, clampedReachCap );
	}

	// Clamp forward reach against any solid facing wall so light illuminates the
	// facing wall face (+3.5 units) without leaking through thin partitions.
	float effectiveReach = baseReach;
	if ( tracedWallDist > 0.0f ) {
		effectiveReach = detail::EmissiveClamp( detail::EmissiveMin( baseReach, tracedWallDist + 3.5f ), 14.0f, clampedReachCap );
	}

	const float coneClamped = detail::EmissiveClamp( coneDegrees, 45.0f, 155.0f );
	const float halfRad = coneClamped * 0.5f * ( 3.14159265358979323846f / 180.0f );
	const float tanHalf = std::tan( halfRad );

	const float panelSpan = detail::EmissiveMax( detail::EmissiveMax( cand.halfWidth, cand.halfHeight ), 6.0f );
	const float setback = detail::EmissiveClamp( panelSpan / detail::EmissiveMax( tanHalf, 0.35f ), 8.0f, effectiveReach * 0.45f );
	const float startPad = ( cand.category == EMISSIVE_FILL_CAT_WEAPON ) ? 6.0f : 0.75f;
	const float dStart = detail::EmissiveMax( 1.0f, setback - startPad );
	const float dStop = setback + effectiveReach;
	const float halfConeAtFar = dStop * tanHalf;
	const float lightOriginFrontOffset = ( cand.category == EMISSIVE_FILL_CAT_WEAPON )
		? 2.0f
		: detail::EmissiveClamp( effectiveReach * 0.08f, 3.0f, 8.0f );

	for ( int k = 0; k < 3; ++k ) {
		out.apex[k] = cand.center[k] - n[k] * setback;
		out.target[k] = n[k] * dStop;
		out.right[k] = rAxis[k] * halfConeAtFar;
		out.up[k] = uAxis[k] * halfConeAtFar;
		out.start[k] = n[k] * dStart;
		out.end[k] = n[k] * dStop;
		out.lightCenter[k] = n[k] * ( setback + lightOriginFrontOffset );
		out.globalLightOrigin[k] = out.apex[k] + out.lightCenter[k];
	}
	out.effectiveReach = effectiveReach;
	out.setback = setback;

	const float nearScale = dStart / detail::EmissiveMax( dStop, 1e-4f );
	const float nearHalf = halfConeAtFar * nearScale;
	const float farHalf = halfConeAtFar;
	const float signs[4][2] = {
		{ -1.0f, -1.0f },
		{  1.0f, -1.0f },
		{  1.0f,  1.0f },
		{ -1.0f,  1.0f }
	};
	for ( int i = 0; i < 4; ++i ) {
		for ( int k = 0; k < 3; ++k ) {
			out.corners[i][k] = out.apex[k] + n[k] * dStart
				+ rAxis[k] * ( signs[i][0] * nearHalf )
				+ uAxis[k] * ( signs[i][1] * nearHalf );
			out.corners[4 + i][k] = out.apex[k] + n[k] * dStop
				+ rAxis[k] * ( signs[i][0] * farHalf )
				+ uAxis[k] * ( signs[i][1] * farHalf );
		}
	}
	return true;
}

} // namespace openq4

#endif // OPENQ4_EMISSIVE_FILL_LIGHT_CORE_H
