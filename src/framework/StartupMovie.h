// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef OPENQ4_STARTUP_MOVIE_H
#define OPENQ4_STARTUP_MOVIE_H

#include <cstdint>
#include <cstring>
#include <vector>

namespace openq4 {

// The single-RIFF AVI profile written by remaster_logos.py. Build the index
// from the actual interleaved chunks, never from offsets supplied by idx1.
struct StartupMovie {
	static constexpr int Width = 1920, Height = 1080, FPS = 30, Rate = 44100;
	static constexpr int MaxFrames = 30 * FPS;
	static constexpr int BytesPerFrame = Rate / FPS * 4; // stereo PCM16
	struct Chunk { int offset, size; };
	std::vector<Chunk> video, audio;

	template<class Read>
	bool Parse( int length, Read read ) {
		video.clear();
		audio.clear();
		unsigned char riff[12];
		if ( length < 12 || length > 256 * 1024 * 1024 || !read( 0, riff, 12 ) ||
			!Tag( riff, "RIFF" ) || !Tag( riff + 8, "AVI " ) || LE32( riff + 4 ) != unsigned( length - 8 ) ) return false;

		// Every walk checks both the payload and its word alignment against
		// the containing list. Only descend the three known levels.
		int budget = 8192;
		auto walk = [&]( int pos, int end, auto visit ) {
			while ( pos < end ) {
				unsigned char header[12];
				if ( --budget < 0 || end - pos < 8 || !read( pos, header, 8 ) ) return false;
				pos += 8;
				const uint32_t size = LE32( header + 4 );
				if ( size > unsigned( end - pos ) || size + ( size & 1 ) > unsigned( end - pos ) ) return false;
				const bool list = Tag( header, "LIST" );
				if ( list && ( size < 4 || !read( pos, header + 8, 4 ) ) ) return false;
				if ( !visit( header, pos, int( size ) ) ) return false;
				pos += int( size + ( size & 1 ) );
			}
			return true;
		};

		int frames = 0, streams = 0, pcmBytes = 0;
		bool haveHeader = false, haveData = false;
		auto stream = [&]( int begin, int end ) {
			bool format = false, header = false;
			const bool picture = streams == 0;
			if ( ++streams > 2 ) return false;
			return walk( begin, end, [&]( const unsigned char *tag, int pos, int size ) {
				unsigned char data[56];
				if ( Tag( tag, "strh" ) ) {
					if ( header || size < 56 || !read( pos, data, 56 ) ) return false;
					header = true;
					return Tag( data, picture ? "vids" : "auds" ) && LE32( data + 20 ) == 1 &&
						LE32( data + 24 ) == ( picture ? FPS : Rate ) && LE32( data + 28 ) == 0 &&
						LE32( data + 32 ) == unsigned( picture ? frames : frames * ( Rate / FPS ) );
				}
				if ( Tag( tag, "strf" ) ) {
					const int bytes = picture ? 40 : 16;
					if ( format || size < bytes || !read( pos, data, bytes ) ) return false;
					format = true;
					if ( picture ) return LE32( data + 4 ) == Width && LE32( data + 8 ) == Height && Tag( data + 16, "MJPG" );
					return LE32( data ) == ( 1 | ( 2 << 16 ) ) && LE32( data + 4 ) == Rate &&
						LE32( data + 8 ) == Rate * 4 && LE32( data + 12 ) == ( 4 | ( 16 << 16 ) );
				}
				return true;
			} ) && header && format;
		};

		const bool valid = walk( 12, length, [&]( const unsigned char *tag, int pos, int size ) {
			if ( !Tag( tag, "LIST" ) ) return true;
			if ( Tag( tag + 8, "hdrl" ) ) {
				if ( haveHeader ) return false;
				haveHeader = true;
				return walk( pos + 4, pos + size, [&]( const unsigned char *key, int offset, int bytes ) {
					if ( Tag( key, "avih" ) ) {
						unsigned char data[40];
						if ( frames || bytes < 40 || !read( offset, data, 40 ) ) return false;
						const uint32_t count = LE32( data + 16 );
						if ( !count || count > MaxFrames || LE32( data + 24 ) != 2 ||
							 LE32( data + 32 ) != Width || LE32( data + 36 ) != Height ) return false;
						frames = int( count );
					}
					if ( Tag( key, "LIST" ) && Tag( key + 8, "strl" ) ) return frames && stream( offset + 4, offset + bytes );
					return true;
				} );
			}
			if ( !Tag( tag + 8, "movi" ) ) return true;
			if ( haveData || streams != 2 ) return false;
			haveData = true;
			return walk( pos + 4, pos + size, [&]( const unsigned char *key, int offset, int bytes ) {
				if ( Tag( key, "00dc" ) ) {
					if ( bytes < 4 || bytes > 4 * 1024 * 1024 || video.size() >= size_t( frames ) ) return false;
					video.push_back( { offset, bytes } );
				} else if ( Tag( key, "01wb" ) ) {
					if ( !bytes || bytes % 4 || bytes > frames * BytesPerFrame - pcmBytes ) return false;
					pcmBytes += bytes;
					audio.push_back( { offset, bytes } );
				} else if ( !Tag( key, "JUNK" ) ) {
					return false;
				}
				return true;
			} );
		} );
		return valid && haveData && video.size() == size_t( frames ) && pcmBytes == frames * BytesPerFrame;
	}

private:
	static bool Tag( const unsigned char *p, const char *tag ) { return !std::memcmp( p, tag, 4 ); }
	static uint32_t LE32( const unsigned char *p ) {
		return p[0] | ( p[1] << 8 ) | ( p[2] << 16 ) | ( uint32_t( p[3] ) << 24 );
	}
};

} // namespace openq4
#endif
