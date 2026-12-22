// SPDX-License-Identifier: GPL-3.0-or-later
#include "src/framework/StartupLogo.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

using Bytes = std::vector<unsigned char>;
using Movie = openq4::StartupMovie;

static void Check( bool ok, int line ) {
	if ( !ok ) {
		std::fprintf( stderr, "Startup movie check failed at line %d\n", line );
		std::exit( 1 );
	}
}
#define CHECK( condition ) Check( ( condition ), __LINE__ )

static void Set( Bytes &bytes, size_t pos, uint32_t value ) {
	for ( int i = 0; i < 4; ++i ) bytes.at( pos + i ) = static_cast<unsigned char>( value >> ( i * 8 ) );
}

static size_t Chunk( Bytes &out, const char *tag, const Bytes &data ) {
	out.insert( out.end(), tag, tag + 4 );
	const size_t size = out.size();
	out.resize( size + 4 );
	Set( out, size, uint32_t( data.size() ) );
	out.insert( out.end(), data.begin(), data.end() );
	if ( data.size() & 1 ) out.push_back( 0 );
	return size + 4;
}

static Bytes Fixture() {
	Bytes header = { 'h','d','r','l' }, main( 56 );
	Set( main, 16, 1 );
	Set( main, 24, 2 );
	Set( main, 32, Movie::Width );
	Set( main, 36, Movie::Height );
	Chunk( header, "avih", main );
	for ( bool video : { true, false } ) {
		Bytes stream = { 's','t','r','l' }, info( 56 ), format( video ? 40 : 16 );
		std::memcpy( info.data(), video ? "vids" : "auds", 4 );
		Set( info, 20, 1 );
		Set( info, 24, video ? Movie::FPS : Movie::Rate );
		Set( info, 32, video ? 1 : Movie::Rate / Movie::FPS );
		if ( video ) {
			Set( format, 0, 40 );
			Set( format, 4, Movie::Width );
			Set( format, 8, Movie::Height );
			std::memcpy( format.data() + 16, "MJPG", 4 );
		} else {
			Set( format, 0, 0x00020001 );
			Set( format, 4, Movie::Rate );
			Set( format, 8, Movie::Rate * 4 );
			Set( format, 12, 0x00100004 );
		}
		Chunk( stream, "strh", info );
		Chunk( stream, "strf", format );
		Chunk( header, "LIST", stream );
	}
	Bytes data = { 'm','o','v','i' };
	Chunk( data, "01wb", Bytes( 4, 42 ) );
	Chunk( data, "00dc", { 255, 216, 0, 255, 217 } );
	Chunk( data, "01wb", Bytes( Movie::BytesPerFrame - 4, 7 ) );
	Bytes avi = { 'A','V','I',' ' }, result;
	Chunk( avi, "LIST", header );
	Chunk( avi, "LIST", data );
	Chunk( result, "RIFF", avi );
	return result;
}

static bool Parse( Movie &movie, const Bytes &data ) {
	return movie.Parse( int( data.size() ), [&]( int pos, void *dest, int size ) {
		CHECK( pos >= 0 && size >= 0 && size_t( pos ) + size <= data.size() );
		std::memcpy( dest, data.data() + pos, size );
		return true;
	} );
}

static void CheckRetailPlayback() {
	using Logo = openq4::StartupLogo;
	Logo logo;
	Bytes source( 512 * 512 * 4, 0 ), output;
	CHECK( !logo.Render( Logo::Id, 300, nullptr, 512, 512, output ) );
	CHECK( !logo.Render( Logo::Raven, 0, source.data(), 320, 240, output ) );
	CHECK( !logo.Render( Logo::Id, 300, source.data(), 512, 512, output ) );
	// The wide shot has a horizontal ramp. The close-up contains none of
	// that pattern. Both sides must retain detail, then fade with the shot.
	for ( int i = 0; i < 512 * 512; ++i ) source[4*i] = static_cast<unsigned char>( i % 512 / 2 );
	logo.KeepWideFrame( source.data() );
	std::fill( source.begin(), source.end(), 0 );
	auto red = [&]( int x ) { return output[4 * ( 540 * Movie::Width + x )]; };
	for ( int frame : { 300, 307, 310, 317 } ) {
		CHECK( logo.Render( Logo::Id, frame, source.data(), 512, 512, output ) );
		CHECK( output.size() == 1920 * 1080 * 4 && red( 960 ) == 0 );
		CHECK( red( 0 ) > 0 && red( 0 ) < red( 100 ) && red( 1819 ) < red( 1919 ) );
	}
	CHECK( logo.Render( Logo::Id, 341, source.data(), 512, 512, output ) );
	CHECK( red( 0 ) == 0 && red( 1919 ) == 0 );
	std::fill( source.begin(), source.end(), 255 );
	for ( auto clip : { Logo::Raven, Logo::Bethesda } ) {
		CHECK( logo.Render( clip, 290, source.data(), 512, clip == Logo::Bethesda ? 288 : 512, output ) );
		CHECK( std::all_of( output.begin(), output.end(), []( unsigned char x ) { return x == 255; } ) );
	}
}

int main( int argc, char **argv ) {
	CheckRetailPlayback();
	Movie movie;
	const Bytes original = Fixture();
	CHECK( Parse( movie, original ) );
	CHECK( movie.video.size() == 1 && movie.audio.size() == 2 );
	CHECK( original[movie.video[0].offset] == 255 && movie.video[0].size == 5 );
	CHECK( original[movie.audio[0].offset] == 42 && original[movie.audio[1].offset] == 7 );
	for ( const char *tag : { "RIFF", "LIST", "00dc", "01wb" } ) {
		Bytes bad = original;
		auto pos = std::search( bad.begin(), bad.end(), tag, tag + 4 );
		Set( bad, size_t( pos - bad.begin() ) + 4, 0xffffffffu );
		CHECK( !Parse( movie, bad ) );
	}
	for ( const char *tag : { "AVI ", "hdrl", "avih", "vids", "MJPG", "auds", "movi", "00dc", "01wb" } ) {
		Bytes bad = original;
		*std::search( bad.begin(), bad.end(), tag, tag + 4 ) = 'X';
		CHECK( !Parse( movie, bad ) );
	}
	for ( size_t size = 12; size < original.size(); ++size ) {
		Bytes truncated( original.begin(), original.begin() + size );
		Set( truncated, 4, uint32_t( size - 8 ) );
		CHECK( !Parse( movie, truncated ) );
	}
	// Optional local round trip with the actual encoder's output.
	for ( int i = 1; i < argc; ++i ) {
		std::ifstream file( argv[i], std::ios::binary );
		Bytes data( ( std::istreambuf_iterator<char>( file ) ), {} );
		CHECK( Parse( movie, data ) );
		std::printf( "%s  %zu frames\n", argv[i], movie.video.size() );
	}
}
