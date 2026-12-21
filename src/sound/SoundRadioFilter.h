// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime retail Quake 4 helmet/radio voice filter.
//
// Applies the transfer curve, soft drive, post-drive correction, key-up/key-down
// clicks with gated hiss, and lookahead radio loudness measured from retail
// Quake 4's helmeted marine voice pairs (docs/dev/voice-generation-breakdown.md,
// tools/assets/elevenlabs_voice.py). Nothing of retail's audio is copied: the
// filters and key clicks are synthesized mathematically from the measured curves.
#ifndef OPENQ4_SOUND_RADIO_FILTER_H
#define OPENQ4_SOUND_RADIO_FILTER_H

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

inline constexpr std::string_view SOUND_RADIO_SAMPLE_SUFFIX = "|radio";

inline bool SoundRadioFilter_IsRadioSampleName( std::string_view name ) {
	return name.size() > SOUND_RADIO_SAMPLE_SUFFIX.size() &&
		name.substr( name.size() - SOUND_RADIO_SAMPLE_SUFFIX.size() ) == SOUND_RADIO_SAMPLE_SUFFIX;
}

inline std::string SoundRadioFilter_MakeSampleName( std::string_view baseName ) {
	if ( SoundRadioFilter_IsRadioSampleName( baseName ) ) {
		return std::string( baseName );
	}
	std::string out;
	out.reserve( baseName.size() + SOUND_RADIO_SAMPLE_SUFFIX.size() );
	out.append( baseName );
	out.append( SOUND_RADIO_SAMPLE_SUFFIX );
	return out;
}

inline std::string_view SoundRadioFilter_StripSampleName( std::string_view name ) {
	if ( SoundRadioFilter_IsRadioSampleName( name ) ) {
		return name.substr( 0, name.size() - SOUND_RADIO_SAMPLE_SUFFIX.size() );
	}
	return name;
}

namespace sound_radio_detail {

constexpr double PI = 3.14159265358979323846;
constexpr int DESIGN_FFT_SIZE = 2048;
constexpr int FIR_TAPS = 1024;
constexpr int CONV_FFT_SIZE = 4096;
constexpr double RADIO_DRIVE = 1.8;

template<typename T>
inline T MinVal( T a, T b ) { return a < b ? a : b; }
template<typename T>
inline T MaxVal( T a, T b ) { return a > b ? a : b; }
template<typename T>
inline T ClampVal( T v, T lo, T hi ) { return v < lo ? lo : ( v > hi ? hi : v ); }

struct CurvePoint {
	double freqHz;
	double gainDb;
};

// Retail Quake 4's measured radio/helmet transfer curve (1/6 octave, relative to peak).
inline constexpr std::array<CurvePoint, 45> RADIO_CURVE = {{
	{ 62.0, -37.0 }, { 70.0, -37.3 }, { 79.0, -38.7 }, { 88.0, -39.7 }, { 99.0, -40.9 },
	{ 111.0, -41.8 }, { 125.0, -42.6 }, { 140.0, -42.4 }, { 158.0, -42.1 }, { 177.0, -41.5 },
	{ 198.0, -40.6 }, { 223.0, -39.3 }, { 250.0, -37.7 }, { 281.0, -35.3 }, { 315.0, -32.9 },
	{ 354.0, -30.8 }, { 397.0, -29.1 }, { 445.0, -28.5 }, { 500.0, -29.1 }, { 561.0, -30.7 },
	{ 630.0, -30.3 }, { 707.0, -24.2 }, { 794.0, -15.4 }, { 891.0, -9.2 }, { 1000.0, -4.4 },
	{ 1122.0, -2.5 }, { 1260.0, -3.3 }, { 1414.0, -7.1 }, { 1587.0, -9.1 }, { 1782.0, -9.2 },
	{ 2000.0, -8.4 }, { 2245.0, -10.8 }, { 2520.0, -17.8 }, { 2828.0, -23.9 }, { 3175.0, -27.4 },
	{ 3564.0, -28.2 }, { 4000.0, -26.1 }, { 4490.0, -24.2 }, { 5040.0, -22.8 }, { 5657.0, -25.7 },
	{ 6350.0, -27.3 }, { 7127.0, -32.1 }, { 8000.0, -36.4 }, { 8980.0, -42.9 }, { 10079.0, -46.1 },
}};

// Post-drive correction fitted band by band (1/3 octave) to retail's helmet copies.
inline constexpr std::array<CurvePoint, 23> RADIO_POST = {{
	{ 62.0, -16.8 }, { 79.0, -12.7 }, { 99.0, -17.0 }, { 125.0, -12.3 }, { 157.0, -12.3 },
	{ 198.0, -3.2 }, { 250.0, -6.3 }, { 315.0, -6.5 }, { 397.0, -3.1 }, { 500.0, -4.2 },
	{ 630.0, -9.1 }, { 794.0, -1.4 }, { 1000.0, -2.0 }, { 1260.0, -1.9 }, { 1587.0, -3.2 },
	{ 2000.0, 0.0 }, { 2520.0, -0.5 }, { 3175.0, -8.1 }, { 4000.0, -12.3 }, { 5040.0, -7.0 },
	{ 6350.0, -2.2 }, { 8000.0, 0.0 }, { 10079.0, -2.1 },
}};

struct HissSegment {
	double startSec;
	double endSec;
	double startDb;
	double endDb;
};

struct DeterministicRng {
	uint64_t state;
	bool hasSpare = false;
	double spare = 0.0;

	explicit DeterministicRng( uint64_t seed ) : state( seed ? seed : 0x9e3779b97f4a7c15ULL ) {
		// Warm up splitmix64 mixing.
		NextU64();
		NextU64();
	}

	uint64_t NextU64() {
		uint64_t z = ( state += 0x9e3779b97f4a7c15ULL );
		z = ( z ^ ( z >> 30 ) ) * 0xbf58476d1ce4e5b9ULL;
		z = ( z ^ ( z >> 27 ) ) * 0x94d049bb133111ebULL;
		return z ^ ( z >> 31 );
	}

	double NextUnit() {
		return static_cast<double>( NextU64() >> 11 ) * ( 1.0 / 9007199254740992.0 );
	}

	double NextNormal() {
		if ( hasSpare ) {
			hasSpare = false;
			return spare;
		}
		double u1 = NextUnit();
		if ( u1 < 1e-12 ) {
			u1 = 1e-12;
		}
		const double u2 = NextUnit();
		const double r = std::sqrt( -2.0 * std::log( u1 ) );
		const double theta = 2.0 * PI * u2;
		spare = r * std::sin( theta );
		hasSpare = true;
		return r * std::cos( theta );
	}
};

inline void FftInPlace( std::vector<std::complex<double>>& a, bool inverse ) {
	const size_t n = a.size();
	for ( size_t i = 1, j = 0; i < n; ++i ) {
		size_t bit = n >> 1;
		for ( ; j & bit; bit >>= 1 ) {
			j ^= bit;
		}
		j ^= bit;
		if ( i < j ) {
			std::swap( a[i], a[j] );
		}
	}
	for ( size_t len = 2; len <= n; len <<= 1 ) {
		const double angle = ( inverse ? 2.0 : -2.0 ) * PI / static_cast<double>( len );
		const std::complex<double> wlen( std::cos( angle ), std::sin( angle ) );
		for ( size_t i = 0; i < n; i += len ) {
			std::complex<double> w( 1.0, 0.0 );
			const size_t half = len >> 1;
			for ( size_t j = 0; j < half; ++j ) {
				const std::complex<double> u = a[i + j];
				const std::complex<double> v = a[i + j + half] * w;
				a[i + j] = u + v;
				a[i + j + half] = u - v;
				w *= wlen;
			}
		}
	}
	if ( inverse ) {
		const double invN = 1.0 / static_cast<double>( n );
		for ( auto& x : a ) {
			x *= invN;
		}
	}
}

inline double InterpolateCurveDb( const CurvePoint* points, size_t count, double edgeDb, double freqHz, double nyquistHz ) {
	std::vector<CurvePoint> knots;
	knots.reserve( count + 3 );
	knots.push_back( { 0.0, points[0].gainDb + edgeDb } );
	for ( size_t i = 0; i < count; ++i ) {
		if ( points[i].freqHz < nyquistHz ) {
			knots.push_back( points[i] );
		}
	}
	if ( 12000.0 < nyquistHz ) {
		knots.push_back( { 12000.0, points[count - 1].gainDb + 2.0 * edgeDb } );
		knots.push_back( { nyquistHz, points[count - 1].gainDb + 4.0 * edgeDb } );
	} else {
		// Sample rates at or below 24 kHz: clamp the upper end smoothly at Nyquist.
		double nyquistDb = points[count - 1].gainDb + 2.0 * edgeDb;
		for ( size_t i = 1; i < count; ++i ) {
			if ( points[i].freqHz >= nyquistHz ) {
				const double t = ( nyquistHz - points[i - 1].freqHz ) /
					MaxVal( 1.0, points[i].freqHz - points[i - 1].freqHz );
				nyquistDb = points[i - 1].gainDb + t * ( points[i].gainDb - points[i - 1].gainDb );
				break;
			}
		}
		knots.push_back( { nyquistHz, nyquistDb } );
	}

	if ( freqHz <= knots.front().freqHz ) {
		return knots.front().gainDb;
	}
	if ( freqHz >= knots.back().freqHz ) {
		return knots.back().gainDb;
	}
	for ( size_t i = 1; i < knots.size(); ++i ) {
		if ( freqHz <= knots[i].freqHz ) {
			const double span = MaxVal( 1e-9, knots[i].freqHz - knots[i - 1].freqHz );
			const double t = ( freqHz - knots[i - 1].freqHz ) / span;
			return knots[i - 1].gainDb + t * ( knots[i].gainDb - knots[i - 1].gainDb );
		}
	}
	return knots.back().gainDb;
}

// Homomorphic minimum-phase FIR design: exact target magnitude response with
// causal minimum-phase ringing (clicks ring after impact, never before).
inline std::vector<double> DesignMinimumPhaseFir( const CurvePoint* points, size_t count, double edgeDb, int sampleRate ) {
	const int n = DESIGN_FFT_SIZE;
	const double nyquist = 0.5 * static_cast<double>( sampleRate );
	std::vector<std::complex<double>> logMag( n );
	for ( int k = 0; k <= n / 2; ++k ) {
		const double f = static_cast<double>( k ) * static_cast<double>( sampleRate ) / static_cast<double>( n );
		const double db = InterpolateCurveDb( points, count, edgeDb, f, nyquist );
		const double lin = MaxVal( 1e-6, std::pow( 10.0, db / 20.0 ) );
		const double lm = std::log( lin );
		logMag[k] = std::complex<double>( lm, 0.0 );
		if ( k > 0 && k < n / 2 ) {
			logMag[n - k] = logMag[k];
		}
	}

	// Real cepstrum -> minimum-phase lifter -> complex log-spectrum -> impulse response.
	FftInPlace( logMag, true );
	for ( int i = 1; i < n / 2; ++i ) {
		logMag[i] *= 2.0;
	}
	for ( int i = n / 2 + 1; i < n; ++i ) {
		logMag[i] = std::complex<double>( 0.0, 0.0 );
	}
	FftInPlace( logMag, false );
	for ( int k = 0; k < n; ++k ) {
		logMag[k] = std::exp( logMag[k] );
	}
	FftInPlace( logMag, true );

	std::vector<double> fir( FIR_TAPS );
	for ( int i = 0; i < FIR_TAPS; ++i ) {
		fir[i] = logMag[i].real();
	}
	// Smooth half-Hann taper on the tail avoids any truncation discontinuity.
	constexpr int taper = 32;
	for ( int i = 0; i < taper; ++i ) {
		const double w = 0.5 * ( 1.0 + std::cos( PI * static_cast<double>( i + 1 ) / static_cast<double>( taper ) ) );
		fir[FIR_TAPS - taper + i] *= w;
	}
	return fir;
}

inline std::vector<std::complex<double>> PrepareFilterSpectrum( const std::vector<double>& fir ) {
	std::vector<std::complex<double>> spec( CONV_FFT_SIZE, std::complex<double>( 0.0, 0.0 ) );
	for ( size_t i = 0; i < fir.size() && i < CONV_FFT_SIZE; ++i ) {
		spec[i] = std::complex<double>( fir[i], 0.0 );
	}
	FftInPlace( spec, false );
	return spec;
}

// Overlap-add linear convolution truncated to input length (matching fftconvolve(x, h)[:len(x)]).
inline std::vector<double> ConvolveOverlapAdd( const std::vector<double>& x, const std::vector<std::complex<double>>& filterSpec, int firLen ) {
	if ( x.empty() ) {
		return {};
	}
	const size_t blockLen = static_cast<size_t>( CONV_FFT_SIZE - firLen + 1 );
	std::vector<double> out( x.size(), 0.0 );
	std::vector<std::complex<double>> buf( CONV_FFT_SIZE );

	for ( size_t pos = 0; pos < x.size(); pos += blockLen ) {
		const size_t chunk = MinVal( blockLen, x.size() - pos );
		for ( size_t i = 0; i < chunk; ++i ) {
			buf[i] = std::complex<double>( x[pos + i], 0.0 );
		}
		for ( size_t i = chunk; i < CONV_FFT_SIZE; ++i ) {
			buf[i] = std::complex<double>( 0.0, 0.0 );
		}
		FftInPlace( buf, false );
		for ( size_t i = 0; i < CONV_FFT_SIZE; ++i ) {
			buf[i] *= filterSpec[i];
		}
		FftInPlace( buf, true );
		const size_t writeLen = MinVal( static_cast<size_t>( CONV_FFT_SIZE ), x.size() - pos );
		for ( size_t i = 0; i < writeLen; ++i ) {
			out[pos + i] += buf[i].real();
		}
	}
	return out;
}

// 2nd-order Butterworth high-pass biquad (70 Hz rumble removal).
inline std::vector<double> Highpass70Hz( const std::vector<double>& x, int sampleRate ) {
	const double w0 = 2.0 * PI * 70.0 / static_cast<double>( sampleRate );
	const double cosW0 = std::cos( w0 );
	const double alpha = std::sin( w0 ) / std::sqrt( 2.0 );
	const double a0 = 1.0 + alpha;
	const double b0 = ( ( 1.0 + cosW0 ) * 0.5 ) / a0;
	const double b1 = ( -( 1.0 + cosW0 ) ) / a0;
	const double b2 = ( ( 1.0 + cosW0 ) * 0.5 ) / a0;
	const double a1 = ( -2.0 * cosW0 ) / a0;
	const double a2 = ( 1.0 - alpha ) / a0;

	std::vector<double> y( x.size(), 0.0 );
	double z1 = 0.0;
	double z2 = 0.0;
	for ( size_t i = 0; i < x.size(); ++i ) {
		const double in = x[i];
		const double out = b0 * in + z1;
		z1 = b1 * in - a1 * out + z2;
		z2 = b2 * in - a2 * out;
		y[i] = out;
	}
	return y;
}

struct CachedRateData {
	int sampleRate = 0;
	std::vector<double> mainFir;
	std::vector<std::complex<double>> mainSpec;
	std::vector<std::complex<double>> postSpec;
	std::vector<double> keyUp;
	std::vector<double> keyDown;
};

inline std::vector<double> SynthesizeKey( bool down, int sampleRate,
	const std::vector<std::complex<double>>& mainSpec,
	const std::vector<std::complex<double>>& postSpec ) {
	const double seconds = down ? 0.115 : 0.085;
	const int n = MaxVal( 1, static_cast<int>( seconds * static_cast<double>( sampleRate ) ) );
	DeterministicRng rng( down ? 29ULL : 11ULL );

	// Band-limited hiss, discarding filter warm-up like fftconvolve(noise, taps)[len(taps):].
	std::vector<double> noise( static_cast<size_t>( n + FIR_TAPS ) );
	for ( double& v : noise ) {
		v = rng.NextNormal();
	}
	std::vector<double> hissFull = ConvolveOverlapAdd( noise, mainSpec, FIR_TAPS );
	std::vector<double> hiss( static_cast<size_t>( n ), 0.0 );
	double hissSq = 0.0;
	for ( int i = 0; i < n; ++i ) {
		hiss[i] = hissFull[static_cast<size_t>( i + FIR_TAPS )];
		hissSq += hiss[i] * hiss[i];
	}
	const double hissNorm = std::sqrt( hissSq / static_cast<double>( n ) ) + 1e-12;
	for ( double& v : hiss ) {
		v /= hissNorm;
	}

	std::vector<double> envelope( static_cast<size_t>( n ), 0.0 );
	static constexpr std::array<HissSegment, 2> upHiss = {{
		{ 0.004, 0.041, -22.0, -20.0 },
		{ 0.041, 0.080, -31.0, -34.0 },
	}};
	static constexpr std::array<HissSegment, 4> downHiss = {{
		{ 0.000, 0.040, -52.0, -50.0 },
		{ 0.040, 0.052, -46.0, -44.0 },
		{ 0.052, 0.102, -19.0, -38.0 },
		{ 0.102, 0.115, -22.0, -26.0 },
	}};
	const HissSegment* segs = down ? downHiss.data() : upHiss.data();
	const size_t segCount = down ? downHiss.size() : upHiss.size();
	for ( size_t s = 0; s < segCount; ++s ) {
		const int a = ClampVal( static_cast<int>( segs[s].startSec * sampleRate ), 0, n );
		const int b = ClampVal( static_cast<int>( segs[s].endSec * sampleRate ), 0, n );
		const int span = b - a;
		if ( span <= 0 ) {
			continue;
		}
		for ( int i = 0; i < span; ++i ) {
			const double t = span > 1 ? static_cast<double>( i ) / static_cast<double>( span - 1 ) : 0.0;
			const double db = segs[s].startDb + t * ( segs[s].endDb - segs[s].startDb );
			envelope[static_cast<size_t>( a + i )] = std::pow( 10.0, db / 20.0 ) * 1.413;
		}
	}

	// Two short Hann-windowed impulse bursts ringing through the radio curve.
	std::vector<double> clicks( static_cast<size_t>( n ), 0.0 );
	const int width = MaxVal( 2, static_cast<int>( 0.0015 * sampleRate ) );
	const double clickTimes[2] = { down ? 0.052 : 0.010, down ? 0.102 : 0.041 };
	for ( double at : clickTimes ) {
		const int k = static_cast<int>( at * sampleRate );
		for ( int i = 0; i < width && k + i < n; ++i ) {
			const double win = 0.5 * ( 1.0 - std::cos( 2.0 * PI * static_cast<double>( i ) / static_cast<double>( width - 1 ) ) );
			clicks[static_cast<size_t>( k + i )] += rng.NextNormal() * win;
		}
	}
	clicks = ConvolveOverlapAdd( clicks, mainSpec, FIR_TAPS );
	double clickPeak = 0.0;
	for ( double v : clicks ) {
		clickPeak = MaxVal( clickPeak, std::abs( v ) );
	}
	clickPeak += 1e-12;
	const double driveDenom = std::tanh( RADIO_DRIVE );
	std::vector<double> mixed( static_cast<size_t>( n ) );
	for ( int i = 0; i < n; ++i ) {
		const double c = clicks[static_cast<size_t>( i )] / clickPeak;
		mixed[static_cast<size_t>( i )] = std::tanh( RADIO_DRIVE * ( 2.0 * c + hiss[static_cast<size_t>( i )] * envelope[static_cast<size_t>( i )] ) ) / driveDenom;
	}
	std::vector<double> y = ConvolveOverlapAdd( mixed, postSpec, FIR_TAPS );
	const int fade = MinVal( n, MaxVal( 1, static_cast<int>( 0.001 * sampleRate ) ) );
	for ( int i = 0; i < fade; ++i ) {
		const double g = fade > 1 ? 1.0 - static_cast<double>( i ) / static_cast<double>( fade - 1 ) : 0.0;
		y[static_cast<size_t>( n - fade + i )] *= g;
	}
	if ( !down ) {
		const int gap = MaxVal( 0, static_cast<int>( 0.005 * sampleRate ) );
		y.resize( y.size() + static_cast<size_t>( gap ), 0.0 );
	}
	return y;
}

inline const CachedRateData& GetRateData( int sampleRate ) {
	static std::mutex cacheMutex;
	static std::unordered_map<int, CachedRateData> cache;
	std::lock_guard<std::mutex> lock( cacheMutex );
	auto it = cache.find( sampleRate );
	if ( it != cache.end() ) {
		return it->second;
	}
	CachedRateData data;
	data.sampleRate = sampleRate;
	data.mainFir = DesignMinimumPhaseFir( RADIO_CURVE.data(), RADIO_CURVE.size(), -12.0, sampleRate );
	data.mainSpec = PrepareFilterSpectrum( data.mainFir );
	std::vector<double> postFir = DesignMinimumPhaseFir( RADIO_POST.data(), RADIO_POST.size(), 0.0, sampleRate );
	data.postSpec = PrepareFilterSpectrum( postFir );
	data.keyUp = SynthesizeKey( false, sampleRate, data.mainSpec, data.postSpec );
	data.keyDown = SynthesizeKey( true, sampleRate, data.mainSpec, data.postSpec );
	auto inserted = cache.emplace( sampleRate, std::move( data ) );
	return inserted.first->second;
}

// Lookahead peak limiter matching retail Quake 4's radio loudness (-9.3 dBFS active, -0.5 dBFS ceiling).
inline void ApplyRadioLevel( std::vector<double>& y, int sampleRate, double activeDb = -9.3, double ceilingDb = -0.5 ) {
	if ( y.empty() ) {
		return;
	}
	const size_t frameSize = 1024;
	const size_t numFrames = y.size() / frameSize;
	std::vector<double> frameRms;
	frameRms.reserve( MaxVal<size_t>( 1, numFrames ) );
	double maxRms = 0.0;
	for ( size_t f = 0; f < numFrames; ++f ) {
		double sumSq = 0.0;
		const size_t base = f * frameSize;
		for ( size_t i = 0; i < frameSize; ++i ) {
			sumSq += y[base + i] * y[base + i];
		}
		const double r = std::sqrt( sumSq / static_cast<double>( frameSize ) );
		frameRms.push_back( r );
		maxRms = MaxVal( maxRms, r );
	}
	double activeSqSum = 0.0;
	size_t activeCount = 0;
	const double thresh = maxRms * 0.1;
	for ( double r : frameRms ) {
		if ( r > thresh ) {
			activeSqSum += r * r;
			++activeCount;
		}
	}
	double activeRms = 1e-3;
	if ( activeCount > 0 ) {
		activeRms = std::sqrt( activeSqSum / static_cast<double>( activeCount ) );
	} else {
		double sumSq = 0.0;
		for ( double v : y ) {
			sumSq += v * v;
		}
		activeRms = std::sqrt( sumSq / static_cast<double>( y.size() ) );
	}
	const double scale = std::pow( 10.0, activeDb / 20.0 ) / ( activeRms + 1e-12 );
	const double ceiling = std::pow( 10.0, ceilingDb / 20.0 );

	std::vector<double> need( y.size() );
	for ( size_t i = 0; i < y.size(); ++i ) {
		y[i] *= scale;
		need[i] = MinVal( 1.0, ceiling / ( std::abs( y[i] ) + 1e-12 ) );
	}

	// Symmetric 3 ms sliding-window minimum (O(N) monotonic deque), matching minimum_filter1d.
	const int halfWin = MaxVal( 1, static_cast<int>( 0.003 * sampleRate ) );
	const int n = static_cast<int>( y.size() );
	std::vector<double> held( y.size(), 1.0 );
	std::deque<int> dq;
	int right = -1;
	for ( int i = 0; i < n; ++i ) {
		const int winEnd = MinVal( n - 1, i + halfWin );
		while ( right < winEnd ) {
			++right;
			while ( !dq.empty() && need[static_cast<size_t>( dq.back() )] >= need[static_cast<size_t>( right )] ) {
				dq.pop_back();
			}
			dq.push_back( right );
		}
		const int winStart = MaxVal( 0, i - halfWin );
		while ( !dq.empty() && dq.front() < winStart ) {
			dq.pop_front();
		}
		held[static_cast<size_t>( i )] = need[static_cast<size_t>( dq.front() )];
	}

	const double release = std::exp( -1.0 / ( 0.050 * static_cast<double>( sampleRate ) ) );
	double g = 1.0;
	for ( size_t i = 0; i < y.size(); ++i ) {
		const double h = held[i];
		g = ( h < g ) ? h : ( release * g + ( 1.0 - release ) * h );
		y[i] = ClampVal( y[i] * g, -ceiling, ceiling );
	}
}

} // namespace sound_radio_detail

// Processes a 16-bit PCM voice sample (mono or stereo) into mono 16-bit PCM
// shaped like retail Quake 4's helmeted marine / radio voice channel.
inline bool SoundRadioFilter_Process( const int16_t* pcm, int frames, int channels, int sampleRate, std::vector<int16_t>& outPcm ) {
	using namespace sound_radio_detail;
	outPcm.clear();
	if ( pcm == nullptr || frames <= 0 || channels < 1 || channels > 2 || sampleRate < 8000 || sampleRate > 192000 ) {
		return false;
	}

	std::vector<double> mono( static_cast<size_t>( frames ) );
	double peak = 0.0;
	if ( channels == 1 ) {
		for ( int i = 0; i < frames; ++i ) {
			const double v = static_cast<double>( pcm[i] ) / 32768.0;
			mono[static_cast<size_t>( i )] = v;
			peak = MaxVal( peak, std::abs( v ) );
		}
	} else {
		for ( int i = 0; i < frames; ++i ) {
			const double v = 0.5 * ( static_cast<double>( pcm[2 * i] ) + static_cast<double>( pcm[2 * i + 1] ) ) / 32768.0;
			mono[static_cast<size_t>( i )] = v;
			peak = MaxVal( peak, std::abs( v ) );
		}
	}

	// Trim dead leading/trailing silence (50 ms pad) so key clicks hug the speech.
	if ( peak > 1e-6 ) {
		const double invPeak = 1.0 / peak;
		for ( double& v : mono ) {
			v *= invPeak;
		}
		int firstLoud = -1;
		int lastLoud = -1;
		for ( int i = 0; i < frames; ++i ) {
			if ( std::abs( mono[static_cast<size_t>( i )] ) > 0.003 ) {
				if ( firstLoud < 0 ) {
					firstLoud = i;
				}
				lastLoud = i;
			}
		}
		if ( firstLoud >= 0 ) {
			const int pad = static_cast<int>( 0.05 * sampleRate );
			const int start = MaxVal( 0, firstLoud - pad );
			const int end = MinVal( frames, lastLoud + pad + 1 );
			if ( end > start ) {
				mono.assign( mono.begin() + start, mono.begin() + end );
			}
		}
	}

	const CachedRateData& rateData = GetRateData( sampleRate );
	std::vector<double> speech = Highpass70Hz( mono, sampleRate );
	speech = ConvolveOverlapAdd( speech, rateData.mainSpec, FIR_TAPS );
	double filteredPeak = 0.0;
	for ( double v : speech ) {
		filteredPeak = MaxVal( filteredPeak, std::abs( v ) );
	}
	const double invFilteredPeak = 1.0 / ( filteredPeak + 1e-12 );
	const double driveDenom = std::tanh( RADIO_DRIVE );
	for ( double& v : speech ) {
		v = std::tanh( RADIO_DRIVE * ( v * invFilteredPeak ) ) / driveDenom;
	}
	speech = ConvolveOverlapAdd( speech, rateData.postSpec, FIR_TAPS );

	std::vector<double> full;
	full.reserve( rateData.keyUp.size() + speech.size() + rateData.keyDown.size() );
	full.insert( full.end(), rateData.keyUp.begin(), rateData.keyUp.end() );
	full.insert( full.end(), speech.begin(), speech.end() );
	full.insert( full.end(), rateData.keyDown.begin(), rateData.keyDown.end() );

	ApplyRadioLevel( full, sampleRate );

	outPcm.resize( full.size() );
	for ( size_t i = 0; i < full.size(); ++i ) {
		const double scaled = ClampVal( full[i], -1.0, 1.0 ) * 32767.0;
		outPcm[i] = static_cast<int16_t>( std::lrint( scaled ) );
	}
	return !outPcm.empty();
}

#endif // OPENQ4_SOUND_RADIO_FILTER_H
