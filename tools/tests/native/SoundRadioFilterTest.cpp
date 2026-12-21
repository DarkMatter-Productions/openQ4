// Copyright (C) 2026 DarkMatter Productions
// Runtime retail Quake 4 helmet/radio voice filter (SoundRadioFilter.h):
// virtual sample naming, minimum-phase band shaping, key-up/key-down clicks,
// radio loudness limiting, multi-rate support and determinism.
#include "../../../src/sound/SoundRadioFilter.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static int checks = 0;

static void Check( bool condition, const char* message, int line ) {
	++checks;
	if ( !condition ) {
		std::fprintf( stderr, "SoundRadioFilterTest line %d: %s\n", line, message );
		std::exit( 1 );
	}
}
#define CHECK( x ) Check( ( x ), #x, __LINE__ )

static double BandPowerDb( const std::vector<int16_t>& pcm, int sampleRate, int startIdx, int count, double loHz, double hiHz ) {
	size_t n = 1;
	while ( n < static_cast<size_t>( count ) ) {
		n <<= 1;
	}
	std::vector<std::complex<double>> spec( n, std::complex<double>( 0.0, 0.0 ) );
	for ( int i = 0; i < count; ++i ) {
		const double win = 0.5 * ( 1.0 - std::cos( 2.0 * sound_radio_detail::PI * static_cast<double>( i ) / static_cast<double>( count - 1 ) ) );
		spec[static_cast<size_t>( i )] = std::complex<double>( ( static_cast<double>( pcm[static_cast<size_t>( startIdx + i )] ) / 32768.0 ) * win, 0.0 );
	}
	sound_radio_detail::FftInPlace( spec, false );
	double power = 0.0;
	for ( size_t k = 1; k <= n / 2; ++k ) {
		const double freq = static_cast<double>( k ) * static_cast<double>( sampleRate ) / static_cast<double>( n );
		if ( freq >= loHz && freq < hiHz ) {
			power += std::norm( spec[k] );
		}
	}
	return 10.0 * std::log10( power + 1e-20 );
}

static double RmsDb( const std::vector<int16_t>& pcm, size_t start, size_t count ) {
	double sumSq = 0.0;
	for ( size_t i = 0; i < count; ++i ) {
		const double v = static_cast<double>( pcm[start + i] ) / 32768.0;
		sumSq += v * v;
	}
	return 20.0 * std::log10( std::sqrt( sumSq / static_cast<double>( count ) ) + 1e-12 );
}

static void TestSampleNames() {
	CHECK( !SoundRadioFilter_IsRadioSampleName( "sound/vo/m05_bio/viper1_johnvip" ) );
	CHECK( !SoundRadioFilter_IsRadioSampleName( "|radio" ) );
	const std::string tagged = SoundRadioFilter_MakeSampleName( "sound/vo/m05_bio/viper1_johnvip" );
	CHECK( tagged == "sound/vo/m05_bio/viper1_johnvip|radio" );
	CHECK( SoundRadioFilter_IsRadioSampleName( tagged ) );
	CHECK( SoundRadioFilter_MakeSampleName( tagged ) == tagged );
	CHECK( SoundRadioFilter_StripSampleName( tagged ) == "sound/vo/m05_bio/viper1_johnvip" );
	CHECK( SoundRadioFilter_StripSampleName( "sound/vo/m05_bio/fox5_incom" ) == "sound/vo/m05_bio/fox5_incom" );
}

static void TestMinimumPhaseCausality() {
	const auto& rateData = sound_radio_detail::GetRateData( 44100 );
	CHECK( rateData.mainFir.size() == sound_radio_detail::FIR_TAPS );
	double totalEnergy = 0.0;
	double frontEnergy = 0.0;
	for ( size_t i = 0; i < rateData.mainFir.size(); ++i ) {
		const double e = rateData.mainFir[i] * rateData.mainFir[i];
		totalEnergy += e;
		if ( i < rateData.mainFir.size() / 4 ) {
			frontEnergy += e;
		}
	}
	CHECK( totalEnergy > 0.0 );
	CHECK( frontEnergy / totalEnergy > 0.95 );
}

static void TestRadioShapingAndClicks( int sampleRate ) {
	// Synthesize 1.0 second of broadband speech-like signal (multi-tone across 100 Hz - 8 kHz).
	const int frames = sampleRate;
	std::vector<int16_t> dry( static_cast<size_t>( frames ) );
	const double freqs[] = { 120.0, 220.0, 350.0, 750.0, 1122.0, 1600.0, 2100.0, 3500.0, 5000.0, 7500.0 };
	for ( int i = 0; i < frames; ++i ) {
		const double t = static_cast<double>( i ) / static_cast<double>( sampleRate );
		double v = 0.0;
		for ( double f : freqs ) {
			v += std::sin( 2.0 * sound_radio_detail::PI * f * t );
		}
		// Gentle amplitude modulation like syllables.
		const double env = 0.5 + 0.5 * std::sin( 2.0 * sound_radio_detail::PI * 3.0 * t );
		dry[static_cast<size_t>( i )] = static_cast<int16_t>( std::lrint( ( v / 10.0 ) * env * 22000.0 ) );
	}

	std::vector<int16_t> out;
	CHECK( SoundRadioFilter_Process( dry.data(), frames, 1, sampleRate, out ) );

	// Expect key-up (~90 ms) + speech (~1000 ms) + key-down (~115 ms).
	const int expectedExtra = static_cast<int>( 0.085 * sampleRate ) + static_cast<int>( 0.005 * sampleRate ) + static_cast<int>( 0.115 * sampleRate );
	CHECK( std::abs( static_cast<int>( out.size() ) - ( frames + expectedExtra ) ) <= 4 );

	// Key-up and key-down regions must carry audible clicks/hiss (not silence).
	const size_t keyUpLen = static_cast<size_t>( 0.085 * sampleRate );
	const size_t keyDownLen = static_cast<size_t>( 0.115 * sampleRate );
	const double keyUpDb = RmsDb( out, 0, keyUpLen );
	const double keyDownDb = RmsDb( out, out.size() - keyDownLen, keyDownLen );
	CHECK( keyUpDb > -28.0 && keyUpDb < -8.0 );
	CHECK( keyDownDb > -30.0 && keyDownDb < -8.0 );

	// Speech interior must have retail Quake 4's strong low-cut and high-cut relative to 800-2200 Hz.
	const int speechStart = static_cast<int>( 0.10 * sampleRate );
	const int speechLen = std::min( sampleRate / 2, static_cast<int>( out.size() ) - speechStart - static_cast<int>( keyDownLen ) );
	const double lowDb = BandPowerDb( out, sampleRate, speechStart, speechLen, 80.0, 400.0 );
	const double midDb = BandPowerDb( out, sampleRate, speechStart, speechLen, 800.0, 2200.0 );
	const double hiDb = BandPowerDb( out, sampleRate, speechStart, speechLen, 4000.0, std::min( 10000.0, sampleRate * 0.48 ) );
	CHECK( lowDb - midDb < -18.0 );
	CHECK( hiDb - midDb < -15.0 );

	// Peak limiter must keep peaks under -0.4 dBFS while keeping active speech loud.
	int16_t maxAbs = 0;
	for ( int16_t s : out ) {
		const int v = s < 0 ? -static_cast<int>( s ) : static_cast<int>( s );
		if ( v > maxAbs ) {
			maxAbs = static_cast<int16_t>( v );
		}
	}
	const double peakDb = 20.0 * std::log10( static_cast<double>( maxAbs ) / 32768.0 + 1e-12 );
	const double speechDb = RmsDb( out, static_cast<size_t>( speechStart ), static_cast<size_t>( speechLen ) );
	CHECK( peakDb <= -0.4 );
	CHECK( speechDb > -15.0 && speechDb < -6.0 );

	// Bit-exact determinism (required by EnsureCpuPayload reload verification).
	std::vector<int16_t> out2;
	CHECK( SoundRadioFilter_Process( dry.data(), frames, 1, sampleRate, out2 ) );
	CHECK( out == out2 );

	// Stereo input with identical L/R channels produces identical mono output.
	std::vector<int16_t> stereo( static_cast<size_t>( frames ) * 2 );
	for ( int i = 0; i < frames; ++i ) {
		stereo[static_cast<size_t>( 2 * i )] = dry[static_cast<size_t>( i )];
		stereo[static_cast<size_t>( 2 * i + 1 )] = dry[static_cast<size_t>( i )];
	}
	std::vector<int16_t> outStereo;
	CHECK( SoundRadioFilter_Process( stereo.data(), frames, 2, sampleRate, outStereo ) );
	CHECK( out == outStereo );
}

static void TestInvalidInputs() {
	std::vector<int16_t> out;
	int16_t dummy[16] = {};
	CHECK( !SoundRadioFilter_Process( nullptr, 16, 1, 44100, out ) );
	CHECK( !SoundRadioFilter_Process( dummy, 0, 1, 44100, out ) );
	CHECK( !SoundRadioFilter_Process( dummy, 16, 0, 44100, out ) );
	CHECK( !SoundRadioFilter_Process( dummy, 16, 3, 44100, out ) );
	CHECK( !SoundRadioFilter_Process( dummy, 16, 1, 4000, out ) );
}

int main() {
	TestSampleNames();
	TestMinimumPhaseCausality();
	TestRadioShapingAndClicks( 44100 );
	TestRadioShapingAndClicks( 22050 );
	TestInvalidInputs();
	std::printf( "SoundRadioFilterTest: %d checks passed\n", checks );
	return 0;
}
