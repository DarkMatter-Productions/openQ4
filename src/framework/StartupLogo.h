// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef OPENQ4_STARTUP_LOGO_H
#define OPENQ4_STARTUP_LOGO_H

#include "StartupMovie.h"
#include <algorithm>
#include <cmath>

namespace openq4 {

// Reconstruct the widescreen shots from the player's retail RoQs. Only the
// camera track ships in the client. Work at source resolution until the last
// two separable cubic passes, and keep the scratch space for the next frame.
class StartupLogo {
public:
	enum Clip { Id, Raven, Bethesda };
	static constexpr int WideFrame = 288;
	static constexpr int Size = 512;

	void KeepWideFrame( const unsigned char *rgba ) {
		wide.assign( rgba, rgba + Size * Size * 4 );
	}

	static float Ease( int frame, int start, int end ) {
		return Smooth( float( frame - start ) / ( end - start ) );
	}

	bool Render( Clip clip, int frame, const unsigned char *rgba, int width, int height,
			std::vector<unsigned char> &pixels ) {
		if ( !rgba || width != Size || height != ( clip == Bethesda ? 288 : Size ) ) return false;
		const bool extend = clip == Id && frame >= 293;
		if ( extend && wide.empty() ) return false;
		const int pad = extend ? 88 : 0;
		const int stride = ( Size + 2 * pad ) * 4;
		source.resize( stride * height );
		for ( int y = 0; y < height; ++y ) {
			auto *row = source.data() + y * stride + pad * 4;
			const int sy = clip == Bethesda && y == 0 ? 1 : y;
			std::memcpy( row, rgba + sy * Size * 4, Size * 4 );
			if ( clip == Bethesda ) std::memcpy( row, row + 4, 4 );
			if ( extend ) ExtendRow( row, y, frame, pad );
		}

		// The square RoQs were displayed at 4:3. Follow the stamp and the
		// raven's pupil, widening on the flare and white-out respectively.
		float lines = 384, center = 256;
		if ( clip == Id ) {
			const float reveal = Ease( frame, 292, 306 );
			lines += 128 * reveal;
			center += 51 * Ease( frame, 225, 279 ) * ( 1 - reveal );
		} else if ( clip == Raven ) {
			lines = frame >= 410 ? 452 : 384 + 124 * ( Ease( frame, 244, 264 ) - Ease( frame, 321, 358 ) );
			center += 64 * ( Ease( frame, 48, 76 ) - Ease( frame, 76, 94 ) );
		} else {
			lines = 288;
			center = 144;
		}
		const float columns = clip == Bethesda ? 512.f : lines * ( 4.f / 3 );
		Resize( stride, height, columns, lines, center, pixels );
		return true;
	}

private:
	using Pixel = unsigned char;
	std::vector<Pixel> wide, source, horizontal;

	static float Smooth( float t ) {
		t = std::clamp( t, 0.f, 1.f );
		return t * t * ( 3 - 2 * t );
	}

	// Project the metal outside the close-up back onto the earlier wide
	// shot. Blend inside the source boundary, narrowing the overlap on the
	// bright stamp as it crosses that boundary. Follow the original fade.
	void ExtendRow( Pixel *row, int y, int frame, int pad ) const {
		static constexpr double track[][8] = {
#include "StartupLogoTrack.inc"
		};
		static_assert( sizeof( track ) / sizeof( track[0] ) == 30 );
		const auto &m = track[std::clamp( frame, 293, 322 ) - 293];
		const float fade = std::clamp( ( 341 - frame ) / 24.f, 0.f, 1.f );
		for ( int side = 0; side < 2; ++side ) {
			for ( int distance = -pad; distance < 55; ++distance ) {
				const int x = side ? Size - 1 - distance : distance;
				Pixel *out = row + x * 4;
				const float hot = distance > 0 ? std::clamp( ( out[0] - out[2] - 50 ) / 95.f, 0.f, 1.f ) : 0.f;
				const float keep = Smooth( distance / ( 55 - 45 * hot ) );
				const double z = m[6] * x + m[7] * y + 1;
				const double u = std::clamp( ( m[0] * x + m[1] * y + m[2] ) / z, 0., 510.999 );
				const double v = std::clamp( ( m[3] * x + m[4] * y + m[5] ) / z, 0., 510.999 );
				const Pixel *a = wide.data() + 4 * ( int( v ) * Size + int( u ) );
				const Pixel *b = a + Size * 4;
				const float tx = float( u - int( u ) ), ty = float( v - int( v ) );
				for ( int c = 0; c < 3; ++c ) {
					const float top = a[c] + tx * ( a[c+4] - a[c] );
					const float bottom = b[c] + tx * ( b[c+4] - b[c] );
					const float metal = ( top + ty * ( bottom - top ) ) * fade;
					out[c] = Pixel( metal + keep * ( out[c] - metal ) + .5f );
				}
			}
		}
	}

	// Four cubic taps in fixed point. The weights sum to exactly one so
	// uniform title cards and black do not shimmer as the viewport moves.
	struct Taps {
		int offset[4], a, b, c, d;
		void Set( float position, int count, int stride ) {
			const int base = int( std::floor( position ) );
			for ( int i = 0; i < 4; ++i ) offset[i] = std::clamp( base + i - 1, 0, count - 1 ) * stride;
			const float t = position - base, s = 1 - t;
			a = int( -192 * t * s * s );
			b = int( 256 + 64 * t * t * ( 5 * t - 9 ) );
			d = int( -192 * s * t * t );
			c = 256 - a - b - d;
		}
		Pixel Sample( const Pixel *p ) const {
			const int sum = a * p[offset[0]] + b * p[offset[1]] + c * p[offset[2]] + d * p[offset[3]];
			return Pixel( std::clamp( ( sum + 128 ) >> 8, 0, 255 ) );
		}
	};

	void Resize( int stride, int height, float columns, float lines, float center, std::vector<Pixel> &pixels ) {
		constexpr int w = StartupMovie::Width, h = StartupMovie::Height;
		constexpr int pitch = w * 4;
		horizontal.resize( height * pitch );
		pixels.resize( h * pitch );
		taps.resize( w );
		for ( int x = 0; x < w; ++x ) {
			taps[x].Set( ( x + .5f - w / 2 ) * ( columns / w ) + stride / 8 - .5f, stride / 4, 4 );
		}
		for ( int y = 0; y < height; ++y ) {
			const Pixel *in = source.data() + y * stride;
			Pixel *out = horizontal.data() + y * pitch;
			for ( int x = 0; x < w; ++x ) {
				for ( int c = 0; c < 3; ++c ) out[x*4+c] = taps[x].Sample( in + c );
				out[x*4+3] = 255;
			}
		}
		for ( int y = 0; y < h; ++y ) {
			Taps t;
			t.Set( ( y + .5f - h / 2 ) * ( lines / h ) + center - .5f, height, pitch );
			Pixel *out = pixels.data() + y * pitch;
			for ( int i = 0; i < pitch; ++i ) out[i] = t.Sample( horizontal.data() + i );
		}
	}
	std::vector<Taps> taps;
};

} // namespace openq4
#endif
