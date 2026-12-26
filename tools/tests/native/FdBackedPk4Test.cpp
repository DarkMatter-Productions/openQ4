// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host/native verification for AND-03 FD-backed PK4 mounting (src/framework/FdBackedPk4.h
// and src/framework/Unzip.cpp unzOpenFd/unzReOpen):
// - Spec parsing, bounds, traversal, duplicate-name and duplicate-FD rejection
// - Seekable regular-file FD probing and rejection of non-seekable pipe FDs
// - Offset-sliced [offset, offset+length) ZIP reading (zero, unaligned, page-aligned)
// - Both mapped (allowMemoryMapping=true) and non-mapped FD-dup (allowMemoryMapping=false) modes
// - Concurrent unzReOpen readers against virtual non-existent paths (never calling fopen(path))
// - Stored + deflated decompression and bit-exact CRC/payload parity with path-based unzOpen

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if defined( _WIN32 )
#  include <fcntl.h>
#  include <io.h>
#  include <sys/stat.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

// Unzip.cpp uses ALLOC / TRYFREE mapped to Mem_Alloc / Mem_Free by default.
static void *Mem_Alloc( size_t size ) { return std::malloc( size ); }
static void Mem_Free( void *ptr ) { std::free( ptr ); }

#include "src/framework/FdBackedPk4.h"
#include "src/framework/Unzip.cpp"

namespace {

std::atomic<int> gChecks{ 0 };

void Check( bool cond, const char *msg ) {
	gChecks.fetch_add( 1, std::memory_order_relaxed );
	if ( !cond ) {
		std::fprintf( stderr, "FAIL: %s\n", msg );
		std::exit( 1 );
	}
}

void AppendLE16( std::vector<uint8_t> &buf, uint16_t v ) {
	buf.push_back( static_cast<uint8_t>( v & 0xffu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 8 ) & 0xffu ) );
}

void AppendLE32( std::vector<uint8_t> &buf, uint32_t v ) {
	buf.push_back( static_cast<uint8_t>( v & 0xffu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 8 ) & 0xffu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 16 ) & 0xffu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 24 ) & 0xffu ) );
}

std::vector<uint8_t> DeflateRaw( const std::vector<uint8_t> &input ) {
	zng_stream strm = {};
	Check( zng_deflateInit2( &strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY ) == Z_OK,
		"deflateInit2 failed" );
	std::vector<uint8_t> out( zng_deflateBound( &strm, static_cast<unsigned long>( input.size() ) ) + 64u );
	strm.next_in = input.empty() ? nullptr : input.data();
	strm.avail_in = static_cast<uint32_t>( input.size() );
	strm.next_out = out.data();
	strm.avail_out = static_cast<uint32_t>( out.size() );
	const int ret = zng_deflate( &strm, Z_FINISH );
	Check( ret == Z_STREAM_END, "deflate Z_FINISH failed" );
	out.resize( strm.total_out );
	zng_deflateEnd( &strm );
	return out;
}

struct ZipEntrySpec {
	std::string name;
	std::vector<uint8_t> data;
	bool deflate = false;
};

std::vector<uint8_t> BuildZip( const std::vector<ZipEntrySpec> &entries ) {
	std::vector<uint8_t> zip;
	std::vector<uint8_t> cd;
	for ( const ZipEntrySpec &e : entries ) {
		const uint32_t localOffset = static_cast<uint32_t>( zip.size() );
		const uint32_t crc = e.data.empty() ? 0u : static_cast<uint32_t>( zng_crc32_z( 0, e.data.data(), e.data.size() ) );
		const std::vector<uint8_t> payload = e.deflate ? DeflateRaw( e.data ) : e.data;
		const uint16_t method = e.deflate ? Z_DEFLATED : 0u;

		AppendLE32( zip, 0x04034b50u );
		AppendLE16( zip, 20u );
		AppendLE16( zip, 0u );
		AppendLE16( zip, method );
		AppendLE32( zip, 0u );
		AppendLE32( zip, crc );
		AppendLE32( zip, static_cast<uint32_t>( payload.size() ) );
		AppendLE32( zip, static_cast<uint32_t>( e.data.size() ) );
		AppendLE16( zip, static_cast<uint16_t>( e.name.size() ) );
		AppendLE16( zip, 0u );
		zip.insert( zip.end(), e.name.begin(), e.name.end() );
		zip.insert( zip.end(), payload.begin(), payload.end() );

		AppendLE32( cd, 0x02014b50u );
		AppendLE16( cd, 20u );
		AppendLE16( cd, 20u );
		AppendLE16( cd, 0u );
		AppendLE16( cd, method );
		AppendLE32( cd, 0u );
		AppendLE32( cd, crc );
		AppendLE32( cd, static_cast<uint32_t>( payload.size() ) );
		AppendLE32( cd, static_cast<uint32_t>( e.data.size() ) );
		AppendLE16( cd, static_cast<uint16_t>( e.name.size() ) );
		AppendLE16( cd, 0u );
		AppendLE16( cd, 0u );
		AppendLE16( cd, 0u );
		AppendLE16( cd, 0u );
		AppendLE32( cd, 0u );
		AppendLE32( cd, localOffset );
		cd.insert( cd.end(), e.name.begin(), e.name.end() );
	}
	const uint32_t cdOffset = static_cast<uint32_t>( zip.size() );
	zip.insert( zip.end(), cd.begin(), cd.end() );

	AppendLE32( zip, 0x06054b50u );
	AppendLE16( zip, 0u );
	AppendLE16( zip, 0u );
	AppendLE16( zip, static_cast<uint16_t>( entries.size() ) );
	AppendLE16( zip, static_cast<uint16_t>( entries.size() ) );
	AppendLE32( zip, static_cast<uint32_t>( cd.size() ) );
	AppendLE32( zip, cdOffset );
	AppendLE16( zip, 0u );
	return zip;
}

int OpenReadOnlyFd( const std::filesystem::path &path ) {
#if defined( _WIN32 )
	return _open( path.string().c_str(), _O_RDONLY | _O_BINARY );
#else
	return open( path.c_str(), O_RDONLY );
#endif
}

std::vector<uint8_t> ReadMember( unzFile uf, const char *name ) {
	Check( unzGoToFirstFile( uf ) == UNZ_OK, "unzGoToFirstFile failed" );
	Check( unzLocateFile( uf, name, 2 ) == UNZ_OK, "unzLocateFile failed" );
	unz_file_info info = {};
	Check( unzGetCurrentFileInfo( uf, &info, nullptr, 0, nullptr, 0, nullptr, 0 ) == UNZ_OK, "unzGetCurrentFileInfo failed" );
	Check( unzOpenCurrentFile( uf ) == UNZ_OK, "unzOpenCurrentFile failed" );
	std::vector<uint8_t> out( static_cast<size_t>( info.uncompressed_size ) );
	size_t total = 0;
	while ( total < out.size() ) {
		const int got = unzReadCurrentFile( uf, out.data() + total, static_cast<unsigned>( out.size() - total ) );
		Check( got > 0, "unzReadCurrentFile short read" );
		total += static_cast<size_t>( got );
	}
	uint8_t eofByte = 0;
	Check( unzReadCurrentFile( uf, &eofByte, 1 ) == 0, "expected EOF after full read" );
	Check( unzCloseCurrentFile( uf ) == UNZ_OK, "unzCloseCurrentFile CRC check failed" );
	return out;
}

void TestSpecParser() {
	using namespace openq4::fd_pk4;
	std::vector<Entry> entries;
	std::string err;

	Check( ParseSpec( nullptr, entries, &err ) && entries.empty(), "null spec should parse empty" );
	Check( ParseSpec( "", entries, &err ) && entries.empty(), "empty spec should parse empty" );

	Check( ParseSpec( "pak001.pk4=12:0:4096;ZPAK_ENGLISH.PK4=13:137:987654", entries, &err ), "valid multi-entry spec" );
	Check( entries.size() == 2, "expected 2 entries" );
	Check( entries[0].name == "pak001.pk4" && entries[0].fd == 12 && entries[0].offset == 0 && entries[0].length == 4096, "entry 0 fields" );
	Check( entries[1].name == "ZPAK_ENGLISH.PK4" && entries[1].fd == 13 && entries[1].offset == 137 && entries[1].length == 987654, "entry 1 fields" );

	const char *invalidSpecs[] = {
		"../pak001.pk4=5:0:100",
		"sub/pak001.pk4=5:0:100",
		"sub\\pak001.pk4=5:0:100",
		".hidden.pk4=5:0:100",
		"pak001.zip=5:0:100",
		"pak001.pk4=-1:0:100",
		"pak001.pk4=5:0:21",
		"pak001.pk4=5:0:0",
		"pak001.pk4=5:0",
		"pak001.pk4=5:0:100:extra",
		"pak001.pk4=5:0:100;",
		";pak001.pk4=5:0:100",
		"pak001.pk4=5:0:100;;pak002.pk4=6:0:100",
		"pak001.pk4=5:0:100;PAK001.PK4=6:0:100",
		"pak001.pk4=5:0:100;pak002.pk4=5:0:100",
		"pak001.pk4=5:9223372036854775800:100",
	};
	for ( const char *bad : invalidSpecs ) {
		Check( !ParseSpec( bad, entries, &err ) && entries.empty() && !err.empty(), bad );
	}

	std::string tooMany;
	for ( size_t i = 0; i <= kMaxEntries; ++i ) {
		if ( i > 0 ) {
			tooMany.push_back( ';' );
		}
		tooMany += "pak" + std::to_string( i ) + ".pk4=" + std::to_string( i + 10 ) + ":0:100";
	}
	Check( !ParseSpec( tooMany.c_str(), entries, &err ) && entries.empty(), "spec above kMaxEntries rejected" );
}

void TestPipeRejected() {
	int pipeFds[2] = { -1, -1 };
#if defined( _WIN32 )
	Check( _pipe( pipeFds, 4096, _O_BINARY ) == 0, "_pipe failed" );
#else
	Check( pipe( pipeFds ) == 0, "pipe failed" );
#endif
	Check( !openq4::fd_pk4::ProbeSeekableRegularFd( pipeFds[0], 0, 64 ), "pipe read fd must be rejected as non-seekable" );
	Check( unzOpenFd( pipeFds[0], 0, 64, true, false ) == nullptr, "unzOpenFd must reject pipe fd" );
	openq4::fd_pk4::CloseFd( pipeFds[1] );
}

void TestFdArchive( const std::filesystem::path &tempDir, const std::vector<ZipEntrySpec> &specs, const std::vector<uint8_t> &zipBytes ) {
	const std::filesystem::path rawPath = tempDir / "direct.pk4";
	{
		std::ofstream out( rawPath, std::ios::binary );
		out.write( reinterpret_cast<const char *>( zipBytes.data() ), static_cast<std::streamsize>( zipBytes.size() ) );
	}

	unzFile ref = unzOpen( rawPath.string().c_str() );
	Check( ref != nullptr, "reference unzOpen failed" );
	unz_global_info refGi = {};
	Check( unzGetGlobalInfo( ref, &refGi ) == UNZ_OK && refGi.number_entry == specs.size(), "reference entry count" );

	const uint64_t offsets[] = { 0u, 137u, 65536u };
	for ( uint64_t prefixLen : offsets ) {
		const std::filesystem::path slicedPath = tempDir / ( "sliced_" + std::to_string( prefixLen ) + ".container" );
		{
			std::ofstream out( slicedPath, std::ios::binary );
			std::vector<uint8_t> prefix( static_cast<size_t>( prefixLen ), 0xA5u );
			std::vector<uint8_t> suffix( 73u, 0x5Au );
			if ( !prefix.empty() ) {
				out.write( reinterpret_cast<const char *>( prefix.data() ), static_cast<std::streamsize>( prefix.size() ) );
			}
			out.write( reinterpret_cast<const char *>( zipBytes.data() ), static_cast<std::streamsize>( zipBytes.size() ) );
			out.write( reinterpret_cast<const char *>( suffix.data() ), static_cast<std::streamsize>( suffix.size() ) );
		}

		for ( bool allowMmap : { false, true } ) {
			unzSetMemoryMapping( true );
			const int fd = OpenReadOnlyFd( slicedPath );
			Check( fd >= 0, "OpenReadOnlyFd failed" );

			// Reject out-of-bounds slice length
			Check( !openq4::fd_pk4::ProbeSeekableRegularFd( fd, prefixLen, zipBytes.size() + 100u ), "oversized slice rejected" );

			unzFile uf = unzOpenFd( fd, prefixLen, zipBytes.size(), true, allowMmap );
			Check( uf != nullptr, "unzOpenFd failed" );
			if ( !allowMmap ) {
				Check( !unzIsMemoryMapped( uf ), "allowMemoryMapping=false must not mmap" );
			}

			unz_global_info gi = {};
			Check( unzGetGlobalInfo( uf, &gi ) == UNZ_OK && gi.number_entry == refGi.number_entry, "fd global info matches reference" );

			// Concurrent unzReOpen readers with a virtual non-existent path must never call fopen(path).
			unzFile r1 = unzReOpen( "q4base/virtual_saf_only_nonexistent.pk4", uf );
			unzFile r2 = unzReOpen( nullptr, uf );
			Check( r1 != nullptr && r2 != nullptr, "unzReOpen on fd-backed archive failed" );

			for ( const ZipEntrySpec &spec : specs ) {
				const std::vector<uint8_t> gotMain = ReadMember( uf, spec.name.c_str() );
				const std::vector<uint8_t> gotR1 = ReadMember( r1, spec.name.c_str() );
				const std::vector<uint8_t> gotR2 = ReadMember( r2, spec.name.c_str() );
				const std::vector<uint8_t> gotRef = ReadMember( ref, spec.name.c_str() );
				Check( gotMain == spec.data && gotR1 == spec.data && gotR2 == spec.data && gotRef == spec.data,
					"decompressed bytes mismatch across fd/reopen/reference readers" );
			}

			// Real multi-threaded interleaved unzReOpen reads sharing the same underlying FD.
			if ( !allowMmap ) {
				std::atomic<bool> threadOk{ true };
				std::vector<std::thread> threads;
				threads.reserve( 4 );
				for ( int t = 0; t < 4; ++t ) {
					threads.emplace_back( [&, t]() {
						unzFile rt = unzReOpen( "q4base/virtual_mt_saf.pk4", uf );
						if ( rt == nullptr ) {
							threadOk.store( false );
							return;
						}
						for ( int round = 0; round < 3; ++round ) {
							const ZipEntrySpec &spec = specs[static_cast<size_t>( ( t + round ) % static_cast<int>( specs.size() ) )];
							if ( ReadMember( rt, spec.name.c_str() ) != spec.data ) {
								threadOk.store( false );
								break;
							}
						}
						if ( unzClose( rt ) != UNZ_OK ) {
							threadOk.store( false );
						}
					} );
				}
				for ( std::thread &th : threads ) {
					th.join();
				}
				Check( threadOk.load(), "multithreaded unzReOpen readers failed" );
			}

			Check( unzClose( r1 ) == UNZ_OK, "close r1" );
			Check( unzClose( r2 ) == UNZ_OK, "close r2" );
			Check( unzClose( uf ) == UNZ_OK, "close uf" );
		}
	}

	// Corrupt payload CRC inside FD-backed slice must fail with UNZ_CRCERROR cleanly.
	std::vector<uint8_t> corrupt = zipBytes;
	const size_t pos = 30u + specs[0].name.size();
	Check( pos < corrupt.size(), "corrupt offset in bounds" );
	corrupt[pos] ^= 0xffu;
	const std::filesystem::path corruptPath = tempDir / "corrupt.pk4";
	{
		std::ofstream out( corruptPath, std::ios::binary );
		out.write( reinterpret_cast<const char *>( corrupt.data() ), static_cast<std::streamsize>( corrupt.size() ) );
	}
	for ( bool allowMmap : { false, true } ) {
		const int fd = OpenReadOnlyFd( corruptPath );
		Check( fd >= 0, "open corrupt fd" );
		unzFile uf = unzOpenFd( fd, 0, corrupt.size(), true, allowMmap );
		Check( uf != nullptr, "open corrupt central dir" );
		Check( unzGoToFirstFile( uf ) == UNZ_OK, "go to first corrupt entry" );
		Check( unzLocateFile( uf, specs[0].name.c_str(), 2 ) == UNZ_OK, "locate corrupt entry" );
		Check( unzOpenCurrentFile( uf ) == UNZ_OK, "open corrupt entry" );
		std::vector<uint8_t> buf( specs[0].data.size() );
		Check( unzReadCurrentFile( uf, buf.data(), static_cast<unsigned>( buf.size() ) ) == static_cast<int>( buf.size() ), "read corrupt bytes" );
		Check( unzCloseCurrentFile( uf ) == UNZ_CRCERROR, "corrupt entry must return UNZ_CRCERROR" );
		Check( unzClose( uf ) == UNZ_OK, "close corrupt archive" );
	}

	// Truncated archive rejected at open.
	const int truncFd = OpenReadOnlyFd( rawPath );
	Check( truncFd >= 0, "open raw for trunc check" );
	Check( unzOpenFd( truncFd, 0, zipBytes.size() - 10u, true, false ) == nullptr, "truncated slice must fail unzOpenFd" );

#if !defined( _WIN32 )
	// On POSIX, an unlinked file whose FD is still open remains readable via unzOpenFd + unzReOpen!
	const std::filesystem::path unlinkedPath = tempDir / "unlinked.pk4";
	{
		std::ofstream out( unlinkedPath, std::ios::binary );
		out.write( reinterpret_cast<const char *>( zipBytes.data() ), static_cast<std::streamsize>( zipBytes.size() ) );
	}
	const int unlinkedFd = OpenReadOnlyFd( unlinkedPath );
	Check( unlinkedFd >= 0, "open unlinked fd" );
	std::filesystem::remove( unlinkedPath );
	unzFile unlinkedUf = unzOpenFd( unlinkedFd, 0, zipBytes.size(), true, false );
	Check( unlinkedUf != nullptr, "unlinked POSIX fd must still open via unzOpenFd" );
	unzFile unlinkedReopen = unzReOpen( "q4base/unlinked_virtual.pk4", unlinkedUf );
	Check( unlinkedReopen != nullptr, "unlinked POSIX fd must still unzReOpen without path" );
	Check( ReadMember( unlinkedReopen, specs[1].name.c_str() ) == specs[1].data, "unlinked POSIX deflated read" );
	Check( unzClose( unlinkedReopen ) == UNZ_OK && unzClose( unlinkedUf ) == UNZ_OK, "close unlinked archive" );
#endif

	Check( unzClose( ref ) == UNZ_OK, "close reference" );
}

} // namespace

int main() {
	TestSpecParser();
	TestPipeRejected();

	std::vector<uint8_t> storedData( 128 * 1024 );
	for ( size_t i = 0; i < storedData.size(); ++i ) {
		storedData[i] = static_cast<uint8_t>( ( i * 37u + 11u ) & 0xffu );
	}
	std::vector<uint8_t> deflatedData( 200 * 1024 );
	for ( size_t i = 0; i < deflatedData.size(); ++i ) {
		deflatedData[i] = static_cast<uint8_t>( ( ( i / 13u ) ^ ( i % 29u ) ) & 0xffu );
	}

	const std::vector<ZipEntrySpec> specs = {
		{ "textures/stored.bin", storedData, false },
		{ "maps/deflated.bin", deflatedData, true },
		{ "empty.txt", {}, false },
	};
	const std::vector<uint8_t> zipBytes = BuildZip( specs );

	const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "openq4-fd-pk4-test";
	std::error_code ec;
	std::filesystem::remove_all( tempDir, ec );
	std::filesystem::create_directories( tempDir );
	TestFdArchive( tempDir, specs, zipBytes );
	std::filesystem::remove_all( tempDir, ec );

	std::printf( "PASS: FdBackedPk4Test (%d checks passed)\n", gChecks.load() );
	return 0;
}
