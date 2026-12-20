/*
===========================================================================

openQ4 learned level-load manifest and generated-cache coordinator

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

This is an original openQ4 implementation.  Cache and manifest files are
private derived data: the selected VFS source is opened and identified before
any cached payload can be accepted.

===========================================================================
*/

#include "../idlib/precompiled.h"
#include "LevelLoadCacheManager.h"
#include "LevelLoadCacheFormat.h"
#include "LevelLoadPipeline.h"
#include "File.h"

#if defined( __ANDROID__ )
// Android NDK libc++'s <sstream>/<locale> internals call vsnprintf/snprintf
// and use the INT_MAX macro. idlib breaks both inside standard headers:
// Str.h redirects the printf names by macro, and math/Math.h #undefs
// INT_MAX/INT_MIN to reuse the names as idMath members. Undo the redirect and
// restore the macro before the standard includes. Safe in this one TU: the
// idlib headers are fully included above, and this file uses neither the
// printf names nor idMath::INT_MAX (which the macro would mangle) itself.
#if defined( snprintf )
	#undef snprintf
#endif
#if defined( vsnprintf )
	#undef vsnprintf
#endif
#ifndef INT_MAX
	#define INT_MAX 2147483647
#endif

#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iomanip>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined( USE_SDL3 )
	#include <SDL3/SDL_filesystem.h>
#endif
#if defined( _WIN32 )
	#include <windows.h>
	#include <io.h>
#else
	#include <cerrno>
	#include <fcntl.h>
	#include <sys/mman.h>
	#include <sys/stat.h>
	#include <unistd.h>
#endif

extern bool FS_ProbeLevelLoadSourceIdentity( const char *relativePath,
	std::uint64_t &outSize, std::uint64_t &outTimestamp,
	std::uint32_t &outContainerPk4Checksum );

#if defined( min )
	#undef min
#endif
#if defined( max )
	#undef max
#endif

namespace {

static idCVar com_levelLoadModernization(
	"com_levelLoadModernization", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"enable the level-load cache, per-map bundle, preload, and generated-animation paths" );
static idCVar com_levelLoadCache(
	"com_levelLoadCache", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"enable versioned source-authoritative level-load caches and learned manifests" );
static idCVar com_levelLoadCacheWrite(
	"com_levelLoadCacheWrite", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"atomically write learned manifests and generated model/world/collision/animation caches" );
static idCVar com_levelLoadCacheBundle(
	"com_levelLoadCacheBundle", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"consolidate each map's generated level-load caches into one memory-mapped bundle file" );
static idCVar com_levelLoadPreload(
	"com_levelLoadPreload", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"replay a matching learned manifest through the bounded level-load job pipeline" );
static idCVar com_levelLoadCacheSync(
	"com_levelLoadCacheSync", "0", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"flush each generated cache file to disk before promoting it (the promotion is atomic either way, and a torn file fails its integrity check and is rebuilt from source)" );
static idCVar com_levelLoadCacheAsyncWrite(
	"com_levelLoadCacheAsyncWrite", "1", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"encode, hash and write generated cache files on a background thread instead of during the level load" );
static idCVar com_levelLoadCacheReport(
	"com_levelLoadCacheReport", "0", CVAR_BOOL | CVAR_ARCHIVE | CVAR_SYSTEM,
	"print per-map manifest, cancellation, byte, and generated-cache diagnostics" );
static idCVar com_levelLoadPreloadMaxEntries(
	"com_levelLoadPreloadMaxEntries", "512", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"maximum independently opened learned sources admitted per map generation", 1, 2048,
	idCmdSystem::ArgCompletion_Integer<1,2048> );
static idCVar com_levelLoadPreloadMaxFileMB(
	"com_levelLoadPreloadMaxFileMB", "128", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"maximum size of one learned preload source in MiB", 1, 512,
	idCmdSystem::ArgCompletion_Integer<1,512> );
static idCVar com_levelLoadPreloadMaxStagingMB(
	"com_levelLoadPreloadMaxStagingMB", "384", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"maximum aggregate learned preload staging memory in MiB", 8, 2048,
	idCmdSystem::ArgCompletion_Integer<8,2048> );
static idCVar com_levelLoadPreloadMaxDecodeMB(
	"com_levelLoadPreloadMaxDecodeMB", "384", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"maximum aggregate decoded preload result bytes in MiB", 8, 2048,
	idCmdSystem::ArgCompletion_Integer<8,2048> );
static idCVar com_levelLoadPreloadReadChunkKB(
	"com_levelLoadPreloadReadChunkKB", "256", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"cooperative cancellation/read accounting chunk size in KiB", 16, 4096,
	idCmdSystem::ArgCompletion_Integer<16,4096> );
static idCVar com_levelLoadPreloadDecodeChunkKB(
	"com_levelLoadPreloadDecodeChunkKB", "256", CVAR_INTEGER | CVAR_ARCHIVE | CVAR_SYSTEM,
	"cooperative cancellation/decode integrity chunk size in KiB", 16, 4096,
	idCmdSystem::ArgCompletion_Integer<16,4096> );

static constexpr std::uint32_t MANIFEST_PRODUCER_VERSION = 2;
static constexpr std::size_t MAX_GENERATED_FILE_BYTES =
	idLevelLoadCache::DEFAULT_MAX_ENVELOPE_BYTES;
static constexpr std::size_t MAX_BUNDLE_STAGE_BYTES = 512u * 1024u * 1024u;
static constexpr const char *LEVEL_LOAD_CACHE_BASE_PATH = "fs_cachepath";

std::atomic<std::uint64_t> stagedFileSerial( 1 );

#if defined( _WIN32 )
// Windows OS paths are ANSI code page text, as the narrow CRT calls that
// created these directories read them; an unmappable path returns empty.
std::wstring OsPathToWide( const std::string &osPath ) {
	if ( osPath.empty() ) {
		return std::wstring();
	}
	const int needed = MultiByteToWideChar( CP_ACP, MB_ERR_INVALID_CHARS, osPath.c_str(), -1, nullptr, 0 );
	if ( needed <= 1 ) {
		return std::wstring();
	}
	std::wstring wide( static_cast<std::size_t>( needed ), L'\0' );
	if ( MultiByteToWideChar( CP_ACP, MB_ERR_INVALID_CHARS, osPath.c_str(), -1, wide.data(), needed ) <= 0 ) {
		return std::wstring();
	}
	wide.resize( static_cast<std::size_t>( needed - 1 ) );
	return wide;
}
#endif

// Read-only memory-mapped view of a per-map .oqcb cache bundle, with automatic
// fallback to buffered reads if mapping is unavailable (e.g., 32-bit builds).
class MappedBundleFile {
public:
	~MappedBundleFile() {
#if defined( _WIN32 )
		if ( view != nullptr ) {
			UnmapViewOfFile( view );
			view = nullptr;
		}
		if ( mapHandle != nullptr ) {
			CloseHandle( mapHandle );
			mapHandle = nullptr;
		}
		if ( fileHandle != INVALID_HANDLE_VALUE ) {
			CloseHandle( fileHandle );
			fileHandle = INVALID_HANDLE_VALUE;
		}
#else
		if ( view != nullptr && mappedSize > 0 ) {
			munmap( const_cast<std::uint8_t *>( view ), mappedSize );
			view = nullptr;
		}
#endif
	}

	MappedBundleFile( const MappedBundleFile & ) = delete;
	MappedBundleFile &operator=( const MappedBundleFile & ) = delete;

	static std::shared_ptr<const MappedBundleFile> Open( const std::string &osPath,
			const std::size_t maxBytes, bool &fileExists ) {
		fileExists = false;
		if ( osPath.empty() ) {
			return nullptr;
		}
		std::shared_ptr<MappedBundleFile> result( new MappedBundleFile() );
#if defined( _WIN32 )
		const std::wstring widePath = OsPathToWide( osPath );
		if ( widePath.empty() ) {
			return nullptr;
		}
		HANDLE hFile = CreateFileW( widePath.c_str(), GENERIC_READ, FILE_SHARE_READ,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
		if ( hFile == INVALID_HANDLE_VALUE ) {
			const DWORD err = GetLastError();
			if ( err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND ) {
				fileExists = true;
			}
			return nullptr;
		}
		fileExists = true;
		LARGE_INTEGER fileSize{};
		if ( !GetFileSizeEx( hFile, &fileSize ) || fileSize.QuadPart <= 0 ||
			static_cast<std::uint64_t>( fileSize.QuadPart ) > maxBytes ) {
			CloseHandle( hFile );
			return nullptr;
		}
		const std::size_t sizeBytes = static_cast<std::size_t>( fileSize.QuadPart );
		HANDLE hMap = CreateFileMappingW( hFile, nullptr, PAGE_READONLY, 0, 0, nullptr );
		if ( hMap != nullptr ) {
			const void *mapped = MapViewOfFile( hMap, FILE_MAP_READ, 0, 0, 0 );
			if ( mapped != nullptr ) {
				result->fileHandle = hFile;
				result->mapHandle = hMap;
				result->view = static_cast<const std::uint8_t *>( mapped );
				result->mappedSize = sizeBytes;
				return result;
			}
			CloseHandle( hMap );
		}
		// Fallback to buffered read if CreateFileMapping/MapViewOfFile failed.
		try {
			result->fallbackBytes.resize( sizeBytes );
		} catch ( ... ) {
			CloseHandle( hFile );
			return nullptr;
		}
		std::size_t totalRead = 0;
		while ( totalRead < sizeBytes ) {
			const DWORD chunk = static_cast<DWORD>( std::min<std::size_t>(
				sizeBytes - totalRead, 64u * 1024u * 1024u ) );
			DWORD got = 0;
			if ( !ReadFile( hFile, result->fallbackBytes.data() + totalRead, chunk, &got, nullptr ) || got == 0 ) {
				CloseHandle( hFile );
				return nullptr;
			}
			totalRead += got;
		}
		CloseHandle( hFile );
		return result;
#else
		const int fd = open( osPath.c_str(), O_RDONLY );
		if ( fd < 0 ) {
			if ( errno != ENOENT && errno != ENOTDIR ) {
				fileExists = true;
			}
			return nullptr;
		}
		fileExists = true;
		struct stat st{};
		if ( fstat( fd, &st ) != 0 || !S_ISREG( st.st_mode ) || st.st_size <= 0 ||
			static_cast<std::uint64_t>( st.st_size ) > maxBytes ) {
			close( fd );
			return nullptr;
		}
		const std::size_t sizeBytes = static_cast<std::size_t>( st.st_size );
		if ( sizeof( void * ) >= 8 ) {
			void *mapped = mmap( nullptr, sizeBytes, PROT_READ, MAP_PRIVATE, fd, 0 );
			if ( mapped != MAP_FAILED ) {
				close( fd );
				result->view = static_cast<const std::uint8_t *>( mapped );
				result->mappedSize = sizeBytes;
				return result;
			}
		}
		try {
			result->fallbackBytes.resize( sizeBytes );
		} catch ( ... ) {
			close( fd );
			return nullptr;
		}
		std::size_t totalRead = 0;
		while ( totalRead < sizeBytes ) {
			const ssize_t got = read( fd, result->fallbackBytes.data() + totalRead, sizeBytes - totalRead );
			if ( got <= 0 ) {
				if ( got < 0 && errno == EINTR ) {
					continue;
				}
				close( fd );
				return nullptr;
			}
			totalRead += static_cast<std::size_t>( got );
		}
		close( fd );
		return result;
#endif
	}

	const std::uint8_t *Data() const {
		return view != nullptr ? view : fallbackBytes.data();
	}

	std::size_t Size() const {
		return view != nullptr ? mappedSize : fallbackBytes.size();
	}

private:
	MappedBundleFile() = default;

#if defined( _WIN32 )
	HANDLE fileHandle = INVALID_HANDLE_VALUE;
	HANDLE mapHandle = nullptr;
#endif
	const std::uint8_t *view = nullptr;
	std::size_t mappedSize = 0;
	std::vector<std::uint8_t> fallbackBytes;
};

struct BundleLookupKey {
	idLevelLoadCache::CacheKind kind = idLevelLoadCache::CacheKind::RENDER_MODEL;
	std::uint32_t parserVersion = 0;
	std::string normalizedPath;
	idLevelLoadCache::Hash settingsSignature{};

	bool operator==( const BundleLookupKey &other ) const {
		return kind == other.kind && parserVersion == other.parserVersion &&
			normalizedPath == other.normalizedPath && settingsSignature == other.settingsSignature;
	}
};

struct BundleLookupKeyHash {
	std::size_t operator()( const BundleLookupKey &key ) const noexcept {
		std::size_t h = std::hash<std::string>{}( key.normalizedPath );
		h ^= static_cast<std::size_t>( key.kind ) * 0x9e3779b97f4a7c15ull + ( h << 6 ) + ( h >> 2 );
		h ^= static_cast<std::size_t>( key.parserVersion ) * 0xbf58476d1ce4e5b9ull + ( h << 6 ) + ( h >> 2 );
		std::uint64_t sigLow = 0;
		std::memcpy( &sigLow, key.settingsSignature.data(), sizeof( sigLow ) );
		h ^= static_cast<std::size_t>( sigLow ) + 0x9e3779b9u + ( h << 6 ) + ( h >> 2 );
		return h;
	}
};

bool HasFileExtension( const std::string &path ) {
	const std::size_t slash = path.find_last_of( '/' );
	const std::size_t dot = path.find_last_of( '.' );
	return dot != std::string::npos && ( slash == std::string::npos || dot > slash + 1 ) &&
		dot + 1 < path.size();
}

std::string HashHex( const idLevelLoadCache::Hash &hash ) {
	std::ostringstream stream;
	stream << std::hex << std::setfill( '0' );
	for ( const std::uint8_t value : hash ) {
		stream << std::setw( 2 ) << static_cast<unsigned int>( value );
	}
	return stream.str();
}

idLevelLoadCache::Hash HashString( const char *text ) {
	const char *safe = text != nullptr ? text : "";
	return idLevelLoadCache::ComputeHash( safe, std::strlen( safe ) );
}

bool NormalizePath( const char *path, std::string &normalized ) {
	if ( path == nullptr || path[ 0 ] == '\0' ) {
		return false;
	}
	return idLevelLoadCache::NormalizeVirtualPath( path, normalized ).Ok();
}

idLevelLoadCache::CacheKind ToFormatKind( const generatedCacheKind_t kind ) {
	switch ( kind ) {
		case GENERATED_CACHE_RENDER_WORLD:
			return idLevelLoadCache::CacheKind::RENDER_WORLD;
		case GENERATED_CACHE_COLLISION_MODEL:
			return idLevelLoadCache::CacheKind::COLLISION_MODEL;
		case GENERATED_CACHE_ANIMATION:
			return idLevelLoadCache::CacheKind::ANIMATION;
		case GENERATED_CACHE_RENDER_MODEL:
		default:
			return idLevelLoadCache::CacheKind::RENDER_MODEL;
	}
}

bool IsValidCacheKind( const generatedCacheKind_t kind ) {
	return kind == GENERATED_CACHE_RENDER_MODEL ||
		kind == GENERATED_CACHE_RENDER_WORLD ||
		kind == GENERATED_CACHE_COLLISION_MODEL ||
		kind == GENERATED_CACHE_ANIMATION;
}

idLevelLoadCache::ManifestEntryType ToFormatType( const levelLoadResourceType_t type ) {
	const unsigned int value = static_cast<unsigned int>( type );
	if ( value < static_cast<unsigned int>( LEVEL_LOAD_RESOURCE_RENDER_MODEL ) ||
		value > static_cast<unsigned int>( LEVEL_LOAD_RESOURCE_RAW ) ) {
		return idLevelLoadCache::ManifestEntryType::RAW_FILE;
	}
	return static_cast<idLevelLoadCache::ManifestEntryType>( value );
}

levelLoadResourceType_t ClassifyPath( const std::string &path ) {
	const std::size_t dot = path.find_last_of( '.' );
	const std::string extension = dot == std::string::npos ? std::string() : path.substr( dot );
	if ( extension == ".proc" || extension == ".procc" ||
		extension == ".md5rproc" || extension == ".md5rprocc" ) {
		return LEVEL_LOAD_RESOURCE_WORLD;
	}
	if ( extension == ".cm" || extension == ".cmc" ) {
		return LEVEL_LOAD_RESOURCE_COLLISION;
	}
	if ( extension == ".md5anim" || extension == ".md5animc" ) {
		return LEVEL_LOAD_RESOURCE_ANIMATION;
	}
	if ( extension == ".ase" || extension == ".lwo" || extension == ".ma" ||
		extension == ".flt" || extension == ".md5mesh" || extension == ".md5r" ||
		extension == ".md5rc" || extension == ".md5rmesh" || extension == ".md5rmeshc" ) {
		return LEVEL_LOAD_RESOURCE_RENDER_MODEL;
	}
	if ( extension == ".tga" || extension == ".dds" || extension == ".jpg" ||
		extension == ".jpeg" || extension == ".png" || extension == ".bmp" ) {
		return LEVEL_LOAD_RESOURCE_IMAGE;
	}
	if ( extension == ".wav" || extension == ".ogg" ) {
		return LEVEL_LOAD_RESOURCE_SOUND;
	}
	if ( extension == ".gui" ) {
		return LEVEL_LOAD_RESOURCE_GUI;
	}
	if ( extension == ".skin" ) {
		return LEVEL_LOAD_RESOURCE_SKIN;
	}
	if ( extension == ".mtr" || extension == ".def" || extension == ".snd" ||
		extension == ".fx" || extension == ".af" || extension == ".pda" ) {
		return LEVEL_LOAD_RESOURCE_DECL;
	}
	return LEVEL_LOAD_RESOURCE_RAW;
}

unsigned int DefaultPriority( const levelLoadResourceType_t type ) {
	switch ( type ) {
		case LEVEL_LOAD_RESOURCE_WORLD:
		case LEVEL_LOAD_RESOURCE_COLLISION:
			return static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::CRITICAL );
		case LEVEL_LOAD_RESOURCE_RENDER_MODEL:
		case LEVEL_LOAD_RESOURCE_ANIMATION:
			return static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::HIGH );
		default:
			return static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::NORMAL );
	}
}

bool SemanticTypeUsesCompiledSuffix( const levelLoadResourceType_t type ) {
	return type == LEVEL_LOAD_RESOURCE_ANIMATION ||
		type == LEVEL_LOAD_RESOURCE_RENDER_MODEL || type == LEVEL_LOAD_RESOURCE_WORLD;
}

bool SemanticTypeMatchesByStem( const levelLoadResourceType_t type ) {
	return type == LEVEL_LOAD_RESOURCE_IMAGE || type == LEVEL_LOAD_RESOURCE_SOUND;
}

std::string SemanticCompiledKey( const std::string &semanticName ) {
	std::string compiledName = semanticName;
	compiledName += Lexer::sCompiledFileSuffix.c_str();
	return compiledName;
}

std::string SemanticStemKey( const std::string &path ) {
	const std::size_t dot = path.find_last_of( '.' );
	return dot == std::string::npos ? path : path.substr( 0, dot );
}

bool SemanticPathMatchesSource( const levelLoadResourceType_t type,
		const std::string &semanticName, const std::string &sourcePath ) {
	if ( semanticName == sourcePath ) {
		return true;
	}
	if ( SemanticTypeUsesCompiledSuffix( type ) &&
		SemanticCompiledKey( semanticName ) == sourcePath ) {
		return true;
	}
	if ( !SemanticTypeMatchesByStem( type ) ) {
		return false;
	}
	return SemanticStemKey( semanticName ) == SemanticStemKey( sourcePath );
}

bool BuildSourceIdentity( const std::string &normalizedPath, idFile *file,
		idLevelLoadCache::SourceIdentity &identity ) {
	if ( file == nullptr || file->Length() < 0 ) {
		return false;
	}
	identity.normalizedPath = normalizedPath;
	identity.size = static_cast<std::uint64_t>( file->Length() );
	const int checksum = file->GetContainerChecksum();
	if ( checksum != 0 ) {
		identity.containerKind = idLevelLoadCache::SourceContainerKind::PK4_ARCHIVE;
		identity.containerPk4Checksum = static_cast<std::uint32_t>( checksum );
		identity.timestamp = 0;
	} else {
		identity.containerKind = idLevelLoadCache::SourceContainerKind::LOOSE_FILE;
		identity.containerPk4Checksum = 0;
		identity.timestamp = static_cast<std::uint64_t>( file->Timestamp() );
	}
	return true;
}

// True when the open source keeps an OS FILE* until it is closed. A loose file
// always does; a pk4 member does unless it reads its pack's memory mapping
// (fs_mmapPacks 0, a 32-bit build or a failed mapping leave the pack unmapped,
// and unzReOpen then gives every member its own handle on the pack).
bool SourceHoldsFileHandle( const idLevelLoadCache::SourceIdentity &identity, idFile *file ) {
	if ( identity.containerKind != idLevelLoadCache::SourceContainerKind::PK4_ARCHIVE ) {
		return true;
	}
	const idFile_InZip *member = dynamic_cast<const idFile_InZip *>( file );
	return member == nullptr || !member->IsMemoryMapped();
}

int ReadPipelineSource( idFile *file, void *buffer, const int byteCount, void * ) {
	// For PK4 sources the VFS idFile::Read implementation performs archive
	// inflate before returning these member bytes. This is therefore the fused
	// read/decompress stage; DecodePipelineSource below performs worker-safe
	// framing and integrity decode without invoking renderer/game parsers.
	return file != nullptr ? file->Read( buffer, byteCount ) : 0;
}

void ClosePipelineSource( idFile *file, void *userData ) {
	idFileSystem *fs = static_cast<idFileSystem *>( userData );
	if ( fs != nullptr && file != nullptr ) {
		fs->CloseFile( file );
	}
}

std::uint64_t UpdatePipelineTransportChecksum( std::uint64_t checksum,
		const unsigned char *bytes, const std::size_t byteCount ) {
	static constexpr std::uint64_t FNV1A64_PRIME = 1099511628211ull;
	for ( std::size_t index = 0; index < byteCount; ++index ) {
		checksum ^= bytes[index];
		checksum *= FNV1A64_PRIME;
	}
	return checksum;
}

idLevelLoadDecodeStatus DecodePipelineSource(
		const idLevelLoadPipelineSource &source, const unsigned char *bytes,
		const std::size_t byteCount, const idLevelLoadDecodeContext &context,
		idLevelLoadDecodeOutput &output, void * ) {
	if ( bytes == nullptr || byteCount == 0 || source.type == 0 ||
		context.generation == 0 || context.chunkBytes == 0 ) {
		return idLevelLoadDecodeStatus::MALFORMED;
	}
	const idLevelLoadDecodeStatus frameStatus = idLevelLoadDecodeSourceFrame(
		source, bytes, byteCount, output, &context );
	if ( frameStatus != idLevelLoadDecodeStatus::COMPLETE ) {
		return frameStatus;
	}

	static constexpr unsigned char HASH_DOMAIN[] = {
		'o', 'p', 'e', 'n', 'Q', '4', '-', 'l', 'e', 'v', 'e', 'l', '-',
		'l', 'o', 'a', 'd', '-', 'd', 'e', 'c', 'o', 'd', 'e', '-', 'v', '2'
	};
	idLevelLoadCache::Hash chain = idLevelLoadCache::ComputeFastIntegrityHash(
		HASH_DOMAIN, sizeof( HASH_DOMAIN ) );
	std::uint64_t transportChecksum = 14695981039346656037ull;
	std::size_t offset = 0;
	while ( offset < byteCount ) {
		if ( context.IsCancellationRequested() ) {
			return idLevelLoadDecodeStatus::CANCELLED;
		}
		const std::size_t chunkBytes = std::min( context.chunkBytes, byteCount - offset );
		const idLevelLoadCache::Hash chunkHash = idLevelLoadCache::ComputeFastIntegrityHash(
			bytes + offset, chunkBytes );
		std::array<unsigned char, idLevelLoadCache::HASH_BYTES * 2> chained;
		std::copy( chain.begin(), chain.end(), chained.begin() );
		std::copy( chunkHash.begin(), chunkHash.end(),
			chained.begin() + idLevelLoadCache::HASH_BYTES );
		chain = idLevelLoadCache::ComputeFastIntegrityHash( chained.data(), chained.size() );
		transportChecksum = UpdatePipelineTransportChecksum(
			transportChecksum, bytes + offset, chunkBytes );
		if ( !context.ReportDecodedBytes( chunkBytes ) ) {
			return context.IsCancellationRequested()
				? idLevelLoadDecodeStatus::CANCELLED
				: idLevelLoadDecodeStatus::MALFORMED;
		}
		offset += chunkBytes;
	}

	std::array<unsigned char, idLevelLoadCache::HASH_BYTES + 20> finalRecord;
	std::copy( chain.begin(), chain.end(), finalRecord.begin() );
	std::size_t cursor = idLevelLoadCache::HASH_BYTES;
	const std::uint64_t decodedByteCount = static_cast<std::uint64_t>( byteCount );
	for ( std::size_t index = 0; index < 8; ++index ) {
		finalRecord[cursor++] = static_cast<unsigned char>(
			decodedByteCount >> ( index * 8 ) );
	}
	for ( std::size_t index = 0; index < 8; ++index ) {
		finalRecord[cursor++] = static_cast<unsigned char>( context.generation >> ( index * 8 ) );
	}
	const std::uint32_t type = source.type;
	for ( std::size_t index = 0; index < 4; ++index ) {
		finalRecord[cursor++] = static_cast<unsigned char>( type >> ( index * 8 ) );
	}
	output.transportChecksum = transportChecksum;
	output.contentIntegrity = idLevelLoadCache::ComputeFastIntegrityHash(
		finalRecord.data(), finalRecord.size() );
	return idLevelLoadDecodeStatus::COMPLETE;
}

// Zero-copy read-only view over one verified entry inside a memory-mapped
// per-map .oqcb cache bundle. Retains shared ownership of the mapping so
// readers stay safe across bundle release/map teardown.
class idFile_BundleSlice final : public idFile {
public:
	idFile_BundleSlice( const char *cacheName,
			std::shared_ptr<const MappedBundleFile> bundleOwner,
			const std::uint8_t *sliceData, const std::size_t sliceLength,
			const ID_TIME_T verifiedTimestamp, const int verifiedContainerChecksum )
		: owner( std::move( bundleOwner ) )
		, data( sliceData )
		, size( sliceLength )
		, position( 0 )
		, timestamp( verifiedTimestamp )
		, containerChecksum( verifiedContainerChecksum )
		, name( cacheName != nullptr ? cacheName : "" ) {
	}

	const char *GetName() override { return name.c_str(); }
	const char *GetFullPath() override { return name.c_str(); }
	int Read( void *buffer, int length ) override {
		if ( buffer == nullptr || length <= 0 || data == nullptr || position >= size ) {
			return 0;
		}
		const std::size_t requested = static_cast<std::size_t>( length );
		const std::size_t available = size - position;
		const std::size_t copied = std::min( requested, available );
		std::memcpy( buffer, data + position, copied );
		position += copied;
		return static_cast<int>( copied );
	}
	int Write( const void *, int ) override { return 0; }
	int Length() override { return static_cast<int>( size ); }
	ID_TIME_T Timestamp() override { return timestamp; }
	int GetContainerChecksum() const override { return containerChecksum; }
	int Tell() override { return static_cast<int>( position ); }
	int Seek( long offset, fsOrigin_t origin ) override {
		const std::int64_t length = static_cast<std::int64_t>( size );
		std::int64_t requested = 0;
		switch ( origin ) {
			case FS_SEEK_CUR:
				requested = static_cast<std::int64_t>( position ) + offset;
				break;
			case FS_SEEK_END:
				requested = length - offset;
				break;
			case FS_SEEK_SET:
				requested = offset;
				break;
			default:
				return -1;
		}
		if ( requested < 0 ) {
			position = 0;
			return -1;
		}
		if ( requested > length ) {
			position = static_cast<std::size_t>( length );
			return -1;
		}
		position = static_cast<std::size_t>( requested );
		return 0;
	}
	const char *GetDataPtr() const override {
		return size > 0 ? reinterpret_cast<const char *>( data ) : nullptr;
	}

private:
	std::shared_ptr<const MappedBundleFile> owner;
	const std::uint8_t *data;
	std::size_t size;
	std::size_t position;
	ID_TIME_T timestamp;
	int containerChecksum;
	idStr name;
};

// Zero-copy read-only view over a decoded generated-cache payload vector.
class idFile_GeneratedCachePayload final : public idFile {
public:
	idFile_GeneratedCachePayload( const char *cacheName, std::vector<std::uint8_t> &&payloadBytes )
		: bytes( std::move( payloadBytes ) )
		, position( 0 )
		, name( cacheName != nullptr ? cacheName : "" ) {
	}

	const char *GetName() override { return name.c_str(); }
	const char *GetFullPath() override { return name.c_str(); }
	int Read( void *buffer, int length ) override {
		if ( buffer == nullptr || length <= 0 || position >= bytes.size() ) {
			return 0;
		}
		const std::size_t requested = static_cast<std::size_t>( length );
		const std::size_t available = bytes.size() - position;
		const std::size_t copied = std::min( requested, available );
		memcpy( buffer, bytes.data() + position, copied );
		position += copied;
		return static_cast<int>( copied );
	}
	int Write( const void *, int ) override { return 0; }
	int Length() override { return static_cast<int>( bytes.size() ); }
	ID_TIME_T Timestamp() override { return 0; }
	int Tell() override { return static_cast<int>( position ); }
	int Seek( long offset, fsOrigin_t origin ) override {
		const std::int64_t length = static_cast<std::int64_t>( bytes.size() );
		std::int64_t requested = 0;
		switch ( origin ) {
			case FS_SEEK_CUR:
				requested = static_cast<std::int64_t>( position ) + offset;
				break;
			case FS_SEEK_END:
				requested = length - offset;
				break;
			case FS_SEEK_SET:
				requested = offset;
				break;
			default:
				return -1;
		}
		if ( requested < 0 ) {
			position = 0;
			return -1;
		}
		if ( requested > length ) {
			position = static_cast<std::size_t>( length );
			return -1;
		}
		position = static_cast<std::size_t>( requested );
		return 0;
	}
	const char *GetDataPtr() const override {
		return !bytes.empty() ? reinterpret_cast<const char *>( bytes.data() ) : nullptr;
	}

private:
	std::vector<std::uint8_t> bytes;
	std::size_t position;
	idStr name;
};

// Immutable view of bytes owned by a completed pipeline item. The ordinary
// VFS lookup has already run before this object is created, so it retains the
// authoritative file's diagnostics and identity without becoming a second
// source-resolution path.
class idFile_LevelLoadPreloaded final : public idFile {
public:
	idFile_LevelLoadPreloaded( const std::shared_ptr<const std::vector<unsigned char> > &sourceBytes,
			idFile *authoritativeSource )
		: bytes( sourceBytes )
		, position( 0 )
		, timestamp( authoritativeSource != nullptr ? authoritativeSource->Timestamp() : 0 )
		, contentStamp( authoritativeSource != nullptr ? authoritativeSource->ContentStamp() : 0 )
		, containerChecksum( authoritativeSource != nullptr
			? authoritativeSource->GetContainerChecksum() : 0 ) {
		if ( authoritativeSource != nullptr ) {
			const char *sourceName = authoritativeSource->GetName();
			const char *sourceFullPath = authoritativeSource->GetFullPath();
			name = sourceName != nullptr ? sourceName : "";
			fullPath = sourceFullPath != nullptr ? sourceFullPath : name.c_str();
		}
	}

	const char *GetName() override { return name.c_str(); }
	const char *GetFullPath() override { return fullPath.c_str(); }
	int Read( void *buffer, int length ) override {
		if ( buffer == nullptr || length <= 0 || bytes == nullptr || position >= bytes->size() ) {
			return 0;
		}
		const std::size_t requested = static_cast<std::size_t>( length );
		const std::size_t available = bytes->size() - position;
		const std::size_t copied = std::min( requested, available );
		memcpy( buffer, bytes->data() + position, copied );
		position += copied;
		return static_cast<int>( copied );
	}
	int Write( const void *, int ) override { return 0; }
	int Length() override {
		return bytes != nullptr ? static_cast<int>( bytes->size() ) : 0;
	}
	ID_TIME_T Timestamp() override { return timestamp; }
	ID_TIME_T ContentStamp() override { return contentStamp; }
	int GetContainerChecksum() const override { return containerChecksum; }
	int Tell() override { return static_cast<int>( position ); }
	int Seek( long offset, fsOrigin_t origin ) override {
		const std::int64_t length = bytes != nullptr
			? static_cast<std::int64_t>( bytes->size() ) : 0;
		std::int64_t requested = 0;
		switch ( origin ) {
			case FS_SEEK_CUR:
				requested = static_cast<std::int64_t>( position ) + offset;
				break;
			case FS_SEEK_END:
				requested = length - offset;
				break;
			case FS_SEEK_SET:
				requested = offset;
				break;
			default:
				return -1;
		}
		if ( requested < 0 ) {
			position = 0;
			return -1;
		}
		if ( requested > length ) {
			position = static_cast<std::size_t>( length );
			return -1;
		}
		position = static_cast<std::size_t>( requested );
		return 0;
	}
	const char *GetDataPtr() const override {
		return bytes != nullptr && !bytes->empty()
			? reinterpret_cast<const char *>( bytes->data() ) : nullptr;
	}

private:
	std::shared_ptr<const std::vector<unsigned char> > bytes;
	std::size_t position;
	idStr name;
	idStr fullPath;
	ID_TIME_T timestamp;
	ID_TIME_T contentStamp;
	int containerChecksum;
};

bool ReadWholeFile( idFileSystem *fileSystem, const char *qpath,
		std::vector<std::uint8_t> &bytes, const std::size_t maximumBytes,
		bool *invalidFile = nullptr ) {
	bytes.clear();
	if ( invalidFile != nullptr ) {
		*invalidFile = false;
	}
	if ( fileSystem == nullptr || qpath == nullptr ) {
		return false;
	}
	idStr osPath = fileSystem->RelativePathToOSPath( qpath, LEVEL_LOAD_CACHE_BASE_PATH );
	idFile *file = fileSystem->OpenExplicitFileRead( osPath.c_str() );
	if ( file == nullptr ) {
		return false;
	}
	const int length = file->Length();
	if ( length <= 0 || static_cast<std::size_t>( length ) > maximumBytes ) {
		fileSystem->CloseFile( file );
		if ( invalidFile != nullptr ) {
			*invalidFile = true;
		}
		return false;
	}
	try {
		bytes.resize( static_cast<std::size_t>( length ) );
	} catch ( ... ) {
		fileSystem->CloseFile( file );
		return false;
	}
	const int read = file->Read( bytes.data(), length );
	fileSystem->CloseFile( file );
	if ( read != length ) {
		bytes.clear();
		if ( invalidFile != nullptr ) {
			*invalidFile = true;
		}
		return false;
	}
	return true;
}

bool WriteAtomic( idFileSystem *fileSystem, const std::string &finalPath,
		const std::vector<std::uint8_t> &bytes ) {
	if ( fileSystem == nullptr || bytes.empty() ||
		bytes.size() > static_cast<std::size_t>( std::numeric_limits<int>::max() ) ) {
		return false;
	}
	const std::uint64_t serial = stagedFileSerial.fetch_add( 1, std::memory_order_relaxed );
	std::ostringstream stage;
	stage << finalPath << '.' << serial << ".tmp";
	const std::string stagedPath = stage.str();
	idFile *file = fileSystem->OpenFileWrite( stagedPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
	if ( file == nullptr ) {
		return false;
	}
	const int requested = static_cast<int>( bytes.size() );
	const bool complete = file->Write( bytes.data(), requested ) == requested;
	const bool synced = complete && ( !com_levelLoadCacheSync.GetBool() || file->Sync() );
	fileSystem->CloseFile( file );
	if ( !synced || !fileSystem->PromoteFile( stagedPath.c_str(), finalPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH ) ) {
		fileSystem->RemoveFileChecked( stagedPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		return false;
	}
	return true;
}

bool WriteBundleAtomic( idFileSystem *fileSystem, const std::string &finalPath,
		const idLevelLoadCache::BundleExpectation &header,
		std::vector<idLevelLoadCache::BundleWriteEntry> &entries ) {
	if ( fileSystem == nullptr || entries.empty() ) {
		return false;
	}
	std::vector<std::uint8_t> headerBytes;
	std::vector<std::uint8_t> dirAndTrailerBytes;
	std::vector<idLevelLoadCache::BundleEntryMetadata> metadata;
	const idLevelLoadCache::Result layout = idLevelLoadCache::BuildBundleLayout(
		header, entries, headerBytes, dirAndTrailerBytes, metadata );
	if ( !layout ) {
		return false;
	}
	const std::uint64_t serial = stagedFileSerial.fetch_add( 1, std::memory_order_relaxed );
	std::ostringstream stage;
	stage << finalPath << '.' << serial << ".tmp";
	const std::string stagedPath = stage.str();
	idFile *file = fileSystem->OpenFileWrite( stagedPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
	if ( file == nullptr ) {
		return false;
	}
	static constexpr std::uint8_t ZERO_PAD[ idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT ] = {};
	auto writeAll = [file]( const void *data, const std::size_t length ) -> bool {
		const std::uint8_t *ptr = static_cast<const std::uint8_t *>( data );
		std::size_t remaining = length;
		while ( remaining > 0 ) {
			const int chunk = static_cast<int>( std::min<std::size_t>( remaining, 64u * 1024u * 1024u ) );
			if ( file->Write( ptr, chunk ) != chunk ) {
				return false;
			}
			ptr += chunk;
			remaining -= static_cast<std::size_t>( chunk );
		}
		return true;
	};
	std::uint64_t cursor = 0;
	bool ok = writeAll( headerBytes.data(), headerBytes.size() );
	cursor += headerBytes.size();
	for ( std::size_t i = 0; ok && i < entries.size(); ++i ) {
		const std::uint64_t pad = metadata[i].payloadOffset - cursor;
		if ( pad > sizeof( ZERO_PAD ) || ( pad > 0 && !writeAll( ZERO_PAD, static_cast<std::size_t>( pad ) ) ) ) {
			ok = false;
			break;
		}
		cursor += pad;
		if ( !entries[i].payload.empty() && !writeAll( entries[i].payload.data(), entries[i].payload.size() ) ) {
			ok = false;
			break;
		}
		cursor += entries[i].payload.size();
	}
	if ( ok ) {
		const std::uint64_t dirOffset =
			( cursor + idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT - 1ull ) &
			~( static_cast<std::uint64_t>( idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT ) - 1ull );
		const std::uint64_t pad = dirOffset - cursor;
		if ( pad > sizeof( ZERO_PAD ) || ( pad > 0 && !writeAll( ZERO_PAD, static_cast<std::size_t>( pad ) ) ) ) {
			ok = false;
		} else {
			ok = writeAll( dirAndTrailerBytes.data(), dirAndTrailerBytes.size() );
		}
	}
	const bool synced = ok && ( !com_levelLoadCacheSync.GetBool() || file->Sync() );
	fileSystem->CloseFile( file );
	if ( !synced || !fileSystem->PromoteFile( stagedPath.c_str(), finalPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH ) ) {
		fileSystem->RemoveFileChecked( stagedPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		return false;
	}
	return true;
}

std::string ManifestPath( const idLevelLoadCache::ManifestExpectation &expected ) {
	std::ostringstream key;
	key << expected.producerVersion << '|' << expected.mapKey << '|'
		<< HashHex( expected.gameMode ) << '|' << HashHex( expected.entityFilter ) << '|'
		<< HashHex( expected.contentSignature ) << '|' << HashHex( expected.settingsSignature );
	return std::string( "generated/manifests/" ) + HashHex( HashString( key.str().c_str() ) ) + ".oqpm";
}

std::string BundlePath( const idLevelLoadCache::BundleExpectation &expected ) {
	std::ostringstream key;
	key << idLevelLoadCache::BUNDLE_FORMAT_VERSION << '|' << expected.mapKey << '|'
		<< HashHex( expected.gameMode ) << '|' << HashHex( expected.entityFilter ) << '|'
		<< HashHex( expected.contentSignature ) << '|' << HashHex( expected.settingsSignature );
	return std::string( "generated/bundles/" ) + HashHex( HashString( key.str().c_str() ) ) + ".oqcb";
}

std::string CachePath( const idLevelLoadCache::EnvelopeExpectation &expected ) {
	const char *subdirectory = "models";
	if ( expected.kind == idLevelLoadCache::CacheKind::RENDER_WORLD ) {
		subdirectory = "worlds";
	} else if ( expected.kind == idLevelLoadCache::CacheKind::COLLISION_MODEL ) {
		subdirectory = "collision";
	} else if ( expected.kind == idLevelLoadCache::CacheKind::ANIMATION ) {
		subdirectory = "animations";
	}
	std::ostringstream key;
	key << static_cast<unsigned int>( expected.kind ) << '|' << expected.parserVersion << '|'
		<< expected.source.normalizedPath << '|' << expected.source.size << '|'
		<< expected.source.timestamp << '|' << static_cast<unsigned int>( expected.source.containerKind ) << '|'
		<< expected.source.containerPk4Checksum << '|' << HashHex( expected.contentSignature ) << '|'
		<< HashHex( expected.settingsSignature );
	return std::string( "generated/" ) + subdirectory + '/' +
		HashHex( HashString( key.str().c_str() ) ) + ".oqgc";
}

/*
================
GeneratedCacheWriter

Generated caches are derived data: a level load does not need them, only the
next one. The owner thread hands over the finished per-map bundle, envelope, or
learned manifest and the absolute staging/final paths (resolved there, because
path building uses shared buffers, and with the directories already created);
this thread encodes/streams it, writes the staging file with plain C stdio and
promotes it with the same atomic rename PromoteFile uses. Encoding a bundle or
CACHE_FORMAT_VERSION 2 envelope hashes each payload once with
ComputeFastIntegrityHash; a manifest is sealed with one SHA-256 pass. It never
calls into idFileSystem. Queued payloads are capped at MAX_QUEUED_BYTES; past
that the owner waits for the writer to catch up. The manager is destroyed at
file-system shutdown, which drains the queue.
================
*/
class GeneratedCacheWriter {
public:
	struct Job {
		std::string										stagedOSPath;
		std::string										finalOSPath;
		idLevelLoadCache::CacheEnvelope					envelope;
		idLevelLoadCache::Manifest						manifest;
		idLevelLoadCache::BundleExpectation				bundleHeader;
		std::vector<idLevelLoadCache::BundleWriteEntry>	bundleEntries;
		std::uint64_t									estimatedBytes = 0;
		bool											isManifest = false;
		bool											isBundle = false;
		bool											sync = false;
	};

	~GeneratedCacheWriter() {
		Drain();
	}

	static std::uint64_t JobBytes( const Job &job ) {
		if ( job.isBundle ) {
			return job.estimatedBytes;
		}
		if ( job.isManifest ) {
			return static_cast<std::uint64_t>( job.manifest.entries.size() ) * 128ull;
		}
		return static_cast<std::uint64_t>( job.envelope.payload.size() );
	}

	// Takes the job and returns true once it is queued. Returns false and
	// leaves the job with the caller when the writer thread cannot start, so
	// the caller can write it in place instead.
	bool Enqueue( Job &job ) {
		{
			std::unique_lock<std::mutex> lock( mutex );
			if ( !worker.joinable() ) {
				stop = false;
				try {
					worker = std::thread( [this] { Run(); } );
				} catch ( ... ) {
					return false;
				}
			}
			const std::uint64_t bytes = JobBytes( job );
			room.wait( lock, [this, bytes] {
				return queuedBytes == 0 || queuedBytes + bytes <= MAX_QUEUED_BYTES;
			} );
			try {
				queue.push_back( std::move( job ) );
			} catch ( ... ) {
				return false;
			}
			queuedBytes += bytes;
		}
		wake.notify_one();
		return true;
	}

	// Blocks only while a queued or in-flight write targets this exact final
	// path, so an immediate reload of the same map waits for its new bundle to
	// promote without slowing down transitions to different maps.
	void WaitForPath( const std::string &targetFinalOSPath ) {
		if ( targetFinalOSPath.empty() ) {
			return;
		}
		std::unique_lock<std::mutex> lock( mutex );
		room.wait( lock, [this, &targetFinalOSPath] {
			if ( busy && activeFinalOSPath == targetFinalOSPath ) {
				return false;
			}
			for ( const Job &queued : queue ) {
				if ( queued.finalOSPath == targetFinalOSPath ) {
					return false;
				}
			}
			return true;
		} );
	}

	// blocks until every queued file has been written (shutdown)
	void Drain() {
		{
			std::lock_guard<std::mutex> lock( mutex );
			stop = true;
		}
		wake.notify_one();
		if ( worker.joinable() ) {
			worker.join();
		}
	}

	std::uint64_t Written() const { return written.load( std::memory_order_relaxed ); }
	std::uint64_t Failed() const { return failed.load( std::memory_order_relaxed ); }
	std::size_t Pending() {
		std::lock_guard<std::mutex> lock( mutex );
		return queue.size() + ( busy ? 1 : 0 );
	}

private:
	void Run() {
		for ( ;; ) {
			Job job;
			{
				std::unique_lock<std::mutex> lock( mutex );
				wake.wait( lock, [this] { return stop || !queue.empty(); } );
				if ( queue.empty() ) {
					return;		// stop requested and nothing left
				}
				job = std::move( queue.front() );
				queue.pop_front();
				activeFinalOSPath = job.finalOSPath;
				busy = true;
			}
			const std::uint64_t bytes = JobBytes( job );
			bool ok = false;
			try {
				ok = Write( job );
			} catch ( ... ) {
				// an allocation failure while encoding only loses this cache
#if defined( _WIN32 )
				const std::wstring stagedWide = OsPathToWide( job.stagedOSPath );
				if ( !stagedWide.empty() ) {
					_wremove( stagedWide.c_str() );
				}
#else
				std::remove( job.stagedOSPath.c_str() );
#endif
				ok = false;
			}
			job.bundleEntries.clear();
			job.envelope.payload.clear();
			( ok ? written : failed ).fetch_add( 1, std::memory_order_relaxed );
			{
				std::lock_guard<std::mutex> lock( mutex );
				busy = false;
				activeFinalOSPath.clear();
				queuedBytes -= bytes;
			}
			room.notify_all();
		}
	}

	static bool Write( Job &job ) {
		std::vector<std::uint8_t> encoded;
		std::vector<std::uint8_t> bundleHeaderBytes;
		std::vector<std::uint8_t> bundleDirAndTrailerBytes;
		std::vector<idLevelLoadCache::BundleEntryMetadata> bundleMeta;
		if ( job.isBundle ) {
			if ( job.bundleEntries.empty() ||
				!idLevelLoadCache::BuildBundleLayout( job.bundleHeader, job.bundleEntries,
					bundleHeaderBytes, bundleDirAndTrailerBytes, bundleMeta ) ) {
				return false;
			}
		} else if ( job.isManifest ) {
			if ( !idLevelLoadCache::EncodeManifest( job.manifest, encoded ) || encoded.empty() ) {
				return false;
			}
		} else {
			if ( !idLevelLoadCache::EncodeEnvelope( job.envelope, encoded ) || encoded.empty() ) {
				return false;
			}
		}
#if defined( _WIN32 )
		const std::wstring stagedWide = OsPathToWide( job.stagedOSPath );
		const std::wstring finalWide = OsPathToWide( job.finalOSPath );
		if ( stagedWide.empty() || finalWide.empty() ) {
			return false;
		}
		FILE *f = _wfopen( stagedWide.c_str(), L"wb" );
#else
		FILE *f = std::fopen( job.stagedOSPath.c_str(), "wb" );
#endif
		if ( f == nullptr ) {
			return false;
		}
		bool ok = true;
		if ( job.isBundle ) {
			static constexpr std::uint8_t ZERO_PAD[ idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT ] = {};
			std::uint64_t cursor = 0;
			ok = std::fwrite( bundleHeaderBytes.data(), 1, bundleHeaderBytes.size(), f ) == bundleHeaderBytes.size();
			cursor += bundleHeaderBytes.size();
			for ( std::size_t i = 0; ok && i < job.bundleEntries.size(); ++i ) {
				const std::uint64_t pad = bundleMeta[i].payloadOffset - cursor;
				if ( pad > sizeof( ZERO_PAD ) ||
					( pad > 0 && std::fwrite( ZERO_PAD, 1, static_cast<std::size_t>( pad ), f ) != pad ) ) {
					ok = false;
					break;
				}
				cursor += pad;
				const auto &payload = job.bundleEntries[i].payload;
				if ( !payload.empty() && std::fwrite( payload.data(), 1, payload.size(), f ) != payload.size() ) {
					ok = false;
					break;
				}
				cursor += payload.size();
			}
			if ( ok ) {
				const std::uint64_t dirOffset =
					( cursor + idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT - 1ull ) &
					~( static_cast<std::uint64_t>( idLevelLoadCache::BUNDLE_PAYLOAD_ALIGNMENT ) - 1ull );
				const std::uint64_t pad = dirOffset - cursor;
				if ( pad > sizeof( ZERO_PAD ) ||
					( pad > 0 && std::fwrite( ZERO_PAD, 1, static_cast<std::size_t>( pad ), f ) != pad ) ) {
					ok = false;
				} else {
					ok = std::fwrite( bundleDirAndTrailerBytes.data(), 1,
						bundleDirAndTrailerBytes.size(), f ) == bundleDirAndTrailerBytes.size();
				}
			}
		} else {
			ok = std::fwrite( encoded.data(), 1, encoded.size(), f ) == encoded.size();
		}
		ok = ( std::fflush( f ) == 0 ) && ok;
		if ( ok && job.sync ) {
#if defined( _WIN32 )
			ok = _commit( _fileno( f ) ) == 0;
#else
			ok = fsync( fileno( f ) ) == 0;
#endif
		}
		ok = ( std::fclose( f ) == 0 ) && ok;
		if ( ok ) {
			// the same atomic replace idFileSystem::PromoteFile uses; Windows
			// takes the decoded names, as SDL_RenamePath would read UTF-8
#if defined( _WIN32 )
			ok = MoveFileExW( stagedWide.c_str(), finalWide.c_str(),
				MOVEFILE_REPLACE_EXISTING | ( job.sync ? MOVEFILE_WRITE_THROUGH : 0 ) ) != FALSE;
#elif defined( USE_SDL3 )
			ok = SDL_RenamePath( job.stagedOSPath.c_str(), job.finalOSPath.c_str() );
#else
			ok = std::rename( job.stagedOSPath.c_str(), job.finalOSPath.c_str() ) == 0;
#endif
		}
		if ( !ok ) {
#if defined( _WIN32 )
			_wremove( stagedWide.c_str() );
#else
			std::remove( job.stagedOSPath.c_str() );
#endif
		}
		return ok;
	}

	static constexpr std::uint64_t MAX_QUEUED_BYTES = 512ull * 1024ull * 1024ull;

	std::mutex				mutex;
	std::condition_variable	wake;
	std::condition_variable	room;
	std::deque<Job>			queue;
	std::string				activeFinalOSPath;
	std::uint64_t			queuedBytes = 0;
	std::thread				worker;
	bool					stop = false;
	bool					busy = false;
	std::atomic<std::uint64_t>	written{ 0 };
	std::atomic<std::uint64_t>	failed{ 0 };
};

} // namespace

struct idLevelLoadCacheManager::Impl {
	struct SemanticHint {
		levelLoadResourceType_t type;
		std::string normalizedName;
		std::vector<std::uint8_t> options;
		unsigned int flags;
		unsigned int priority;
	};

	explicit Impl( idFileSystem *owner )
		: fileSystem( owner )
		, generation( 0 )
		, firstUseOrder( 0 )
		, recording( false )
		, preloadActive( false )
		, hasActiveBundle( false )
		, completedGeneration( false )
		, manifestMatched( false )
		, manifestRemoved( false )
		, manifestDirty( false )
		, bundleSessionActive( false )
		, bundleDirty( false )
		, pendingBundleBytes( 0 )
		, generatedHits( 0 )
		, generatedMisses( 0 )
		, generatedWrites( 0 )
		, generatedCorruptions( 0 ) {
	}

	idFileSystem *fileSystem;
	idLevelLoadPipeline pipeline;
	GeneratedCacheWriter writer;
	std::uint64_t generation;
	std::uint64_t firstUseOrder;
	std::atomic<bool> recording;
	std::atomic<bool> preloadActive;
	std::atomic<bool> hasActiveBundle;
	bool completedGeneration;
	bool manifestMatched;
	bool manifestRemoved;
	bool manifestDirty;
	bool bundleSessionActive;
	bool bundleDirty;
	std::size_t pendingBundleBytes;
	std::atomic<std::uint64_t> generatedHits;
	std::atomic<std::uint64_t> generatedMisses;
	std::atomic<std::uint64_t> generatedWrites;
	std::atomic<std::uint64_t> generatedCorruptions;
	idLevelLoadCache::Manifest learned;
	idLevelLoadCache::ManifestExpectation expectation;
	idLevelLoadCache::BundleExpectation bundleExpectation;
	std::string activeBundlePath;
	std::shared_ptr<const MappedBundleFile> activeBundleMapping;
	idLevelLoadCache::BundleIndex activeBundleIndex;
	std::unordered_map<BundleLookupKey, std::size_t, BundleLookupKeyHash> activeBundleLookup;
	std::unordered_set<std::string> bundleCoveredPaths;
	std::unordered_set<std::size_t> invalidatedBundleEntries;
	std::unordered_map<BundleLookupKey, idLevelLoadCache::BundleWriteEntry, BundleLookupKeyHash> pendingBundleEntries;
	std::unordered_set<std::string> matchedManifestSourcePaths;
	std::unordered_map<std::string, idLevelLoadCache::SourceIdentity> openedSourceIdentities;
	std::string cachedContentKey;
	idLevelLoadCache::Hash cachedContentHash{};
	std::unordered_map<std::string, idLevelLoadCache::Hash> settingsHashCache;
	std::vector<SemanticHint> hints;
	// Every opened source used to be matched against the whole hint vector,
	// and each recorded hint re-opened its own source, so recording a level's
	// media was quadratic in the hint count.  These indexes answer the same
	// three match rules directly.  A key always maps to the newest hint that
	// owns it, and lookup takes the highest matching hint index, which is the
	// hint the old reverse scan would have stopped on.
	std::unordered_map<std::string, std::size_t> hintExactIndex;
	std::unordered_map<std::string, std::size_t> hintCompiledIndex;
	std::unordered_map<std::string, std::size_t> hintStemIndex;

	idLevelLoadCache::Hash GetOrHashContent( const char *contentKey ) {
		const char *safe = contentKey != nullptr ? contentKey : "";
		std::lock_guard<std::mutex> lock( mutex );
		if ( !cachedContentKey.empty() && cachedContentKey == safe ) {
			return cachedContentHash;
		}
		const idLevelLoadCache::Hash digest = HashString( safe );
		cachedContentKey = safe;
		cachedContentHash = digest;
		return digest;
	}

	idLevelLoadCache::Hash GetOrHashSettings( const char *settingsKey ) {
		const char *safe = settingsKey != nullptr ? settingsKey : "";
		std::lock_guard<std::mutex> lock( mutex );
		const auto it = settingsHashCache.find( safe );
		if ( it != settingsHashCache.end() ) {
			return it->second;
		}
		const idLevelLoadCache::Hash digest = HashString( safe );
		if ( settingsHashCache.size() < 4096 ) {
			settingsHashCache.emplace( safe, digest );
		}
		return digest;
	}

	bool ResolveSourceIdentity( const std::string &normalizedPath,
			idLevelLoadCache::SourceIdentity &identity ) const {
		std::uint64_t size = 0;
		std::uint64_t timestamp = 0;
		std::uint32_t pk4Checksum = 0;
		if ( !FS_ProbeLevelLoadSourceIdentity( normalizedPath.c_str(), size, timestamp, pk4Checksum ) ) {
			return false;
		}
		identity.normalizedPath = normalizedPath;
		identity.size = size;
		if ( pk4Checksum != 0 ) {
			identity.containerKind = idLevelLoadCache::SourceContainerKind::PK4_ARCHIVE;
			identity.containerPk4Checksum = pk4Checksum;
			identity.timestamp = 0;
		} else {
			identity.containerKind = idLevelLoadCache::SourceContainerKind::LOOSE_FILE;
			identity.containerPk4Checksum = 0;
			identity.timestamp = timestamp;
		}
		return true;
	}

	// Returns true when this exact semantic name had already been indexed
	// during this generation, meaning its source identity is already learned.
	bool IndexHint( const std::size_t hintIndex ) {
		const SemanticHint &hint = hints[ hintIndex ];
		const bool alreadyIndexed = hintExactIndex.find( hint.normalizedName ) != hintExactIndex.end();
		hintExactIndex[ hint.normalizedName ] = hintIndex;
		if ( SemanticTypeUsesCompiledSuffix( hint.type ) ) {
			hintCompiledIndex[ SemanticCompiledKey( hint.normalizedName ) ] = hintIndex;
		}
		if ( SemanticTypeMatchesByStem( hint.type ) ) {
			hintStemIndex[ SemanticStemKey( hint.normalizedName ) ] = hintIndex;
		}
		return alreadyIndexed;
	}

	void ClearHints() {
		hints.clear();
		hintExactIndex.clear();
		hintCompiledIndex.clear();
		hintStemIndex.clear();
		openedSourceIdentities.clear();
		matchedManifestSourcePaths.clear();
		settingsHashCache.clear();
	}

	const SemanticHint *FindHintForSource( const std::string &sourcePath,
			const levelLoadResourceType_t classifiedType ) const {
		bool found = false;
		std::size_t best = 0;
		const auto consider = [&]( const std::unordered_map<std::string, std::size_t> &index,
				const std::string &key ) {
			const auto it = index.find( key );
			if ( it == index.end() ) {
				return;
			}
			if ( !found || it->second > best ) {
				found = true;
				best = it->second;
			}
		};
		if ( !hintExactIndex.empty() ) {
			consider( hintExactIndex, sourcePath );
		}
		if ( !hintCompiledIndex.empty() && SemanticTypeUsesCompiledSuffix( classifiedType ) ) {
			consider( hintCompiledIndex, sourcePath );
		}
		if ( !hintStemIndex.empty() && SemanticTypeMatchesByStem( classifiedType ) ) {
			consider( hintStemIndex, SemanticStemKey( sourcePath ) );
		}
		return found ? &hints[ best ] : nullptr;
	}
	std::mutex mutex;

	void ClosePipelineFiles() {
		std::vector<idFile *> files;
		pipeline.DrainOpenFiles( files );
		for ( idFile *file : files ) {
			if ( file != nullptr ) {
				fileSystem->CloseFile( file );
			}
		}
	}

	void StopPipeline( const bool cancel ) {
		if ( cancel ) {
			pipeline.CancelAndWait();
		} else {
			pipeline.Wait();
		}
		ClosePipelineFiles();
	}

	// Resolves file-backed semantic hints whose manager object stayed resident
	// across map loads (so no OpenFileRead occurred during this load), using
	// the zero-inflate VFS identity probe instead of speculative file opens.
	void ResolveDeferredResidentHints() {
		std::vector<SemanticHint> unresolved;
		{
			std::lock_guard<std::mutex> lock( mutex );
			if ( !manifestDirty || learned.mapKey.empty() || generation <= 1 ) {
				return;
			}
			std::unordered_set<std::string> seen;
			for ( const SemanticHint &hint : hints ) {
				if ( hint.type == LEVEL_LOAD_RESOURCE_IMAGE ||
					( bundleSessionActive && ( hint.type == LEVEL_LOAD_RESOURCE_ANIMATION ||
						hint.type == LEVEL_LOAD_RESOURCE_RENDER_MODEL ||
						hint.type == LEVEL_LOAD_RESOURCE_WORLD ||
						hint.type == LEVEL_LOAD_RESOURCE_COLLISION ) ) ||
					!HasFileExtension( hint.normalizedName ) ) {
					continue;
				}
				if ( openedSourceIdentities.count( hint.normalizedName ) != 0 ||
					!seen.insert( hint.normalizedName ).second ) {
					continue;
				}
				unresolved.push_back( hint );
			}
		}
		for ( const SemanticHint &hint : unresolved ) {
			idLevelLoadCache::SourceIdentity identity;
			if ( !ResolveSourceIdentity( hint.normalizedName, identity ) ) {
				continue;
			}
			std::lock_guard<std::mutex> lock( mutex );
			if ( learned.entries.size() >= idLevelLoadCache::DEFAULT_MAX_MANIFEST_ENTRIES ) {
				break;
			}
			idLevelLoadCache::ManifestEntry entry;
			entry.type = ToFormatType( hint.type );
			entry.priority = static_cast<idLevelLoadCache::ManifestPriority>(
				std::min<unsigned int>( hint.priority,
					static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::CRITICAL ) ) );
			entry.firstUseOrder = firstUseOrder++;
			entry.useCount = 1;
			entry.flags = hint.flags;
			entry.normalizedName = hint.normalizedName;
			entry.source = identity;
			entry.options = hint.options;
			learned.entries.push_back( std::move( entry ) );
			openedSourceIdentities[ hint.normalizedName ] = std::move( identity );
		}
	}

	bool WriteLearnedManifest() {
		if ( !com_levelLoadModernization.GetBool() || !com_levelLoadCache.GetBool() ||
			!com_levelLoadCacheWrite.GetBool() ||
			learned.mapKey.empty() ) {
			return false;
		}
		idLevelLoadCache::Manifest snapshot;
		{
			std::lock_guard<std::mutex> lock( mutex );
			if ( !manifestDirty ) {
				return false;
			}
			snapshot = learned;
			manifestDirty = false;
		}
		const std::string finalRelative = ManifestPath( expectation );
		if ( com_levelLoadCacheAsyncWrite.GetBool() ) {
			std::ostringstream staged;
			staged << finalRelative << '.' << stagedFileSerial.fetch_add( 1, std::memory_order_relaxed ) << ".tmp";
			GeneratedCacheWriter::Job job;
			job.finalOSPath = fileSystem->RelativePathToOSPath( finalRelative.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			job.stagedOSPath = fileSystem->RelativePathToOSPath( staged.str().c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			job.sync = com_levelLoadCacheSync.GetBool();
			job.isManifest = true;
			job.manifest = std::move( snapshot );
			fileSystem->CreateOSPath( job.finalOSPath.c_str() );
			if ( writer.Enqueue( job ) ) {
				return true;
			}
			snapshot = std::move( job.manifest );
		}
		std::vector<std::uint8_t> encoded;
		const idLevelLoadCache::Result result = idLevelLoadCache::EncodeManifest( snapshot, encoded );
		if ( !result ) {
			common->Warning( "Could not encode level-load manifest: %s (%s)",
				idLevelLoadCache::StatusName( result.status ), result.diagnostic.c_str() );
			return false;
		}
		return WriteAtomic( fileSystem, finalRelative, encoded );
	}

	void ClearBundleReadStateLocked() {
		hasActiveBundle.store( false, std::memory_order_release );
		activeBundleMapping.reset();
		activeBundleIndex = idLevelLoadCache::BundleIndex();
		activeBundleLookup.clear();
		bundleCoveredPaths.clear();
		invalidatedBundleEntries.clear();
	}

	// Flushes staged/repaired per-map cache entries into one atomic .oqcb file
	// and always releases any read-only memory mapping before promoting (so
	// Windows MoveFileExW never collides with an open map view and Clear Cache
	// never encounters an in-use bundle handle).
	void FlushPendingBundle( const bool allowWrite ) {
		std::shared_ptr<const MappedBundleFile> oldMapping;
		idLevelLoadCache::BundleIndex oldIndex;
		std::unordered_set<std::size_t> invalidated;
		std::unordered_map<BundleLookupKey, idLevelLoadCache::BundleWriteEntry, BundleLookupKeyHash> pending;
		idLevelLoadCache::BundleExpectation header;
		std::string bundleRelPath;
		bool dirty = false;
		bool active = false;
		{
			std::lock_guard<std::mutex> lock( mutex );
			active = bundleSessionActive;
			dirty = bundleDirty;
			bundleRelPath = activeBundlePath;
			header = bundleExpectation;
			oldMapping = std::move( activeBundleMapping );
			oldIndex = std::move( activeBundleIndex );
			invalidated = std::move( invalidatedBundleEntries );
			pending = std::move( pendingBundleEntries );
			activeBundleLookup.clear();
			bundleCoveredPaths.clear();
			activeBundleIndex = idLevelLoadCache::BundleIndex();
			pendingBundleBytes = 0;
			bundleDirty = false;
			bundleSessionActive = false;
		}

		const bool shouldWrite = active && allowWrite &&
			com_levelLoadCacheBundle.GetBool() &&
			com_levelLoadModernization.GetBool() &&
			com_levelLoadCache.GetBool() &&
			com_levelLoadCacheWrite.GetBool() &&
			fileSystem->GeneratedCacheWritesEnabled( GENERATED_CACHE_RENDER_MODEL ) &&
			!bundleRelPath.empty() &&
			( dirty || !pending.empty() );

		if ( !shouldWrite ) {
			// Drop the read mapping before any removal attempt on Windows.
			oldMapping.reset();
			if ( dirty && !bundleRelPath.empty() ) {
				fileSystem->RemoveFileChecked( bundleRelPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			}
			return;
		}

		std::vector<idLevelLoadCache::BundleWriteEntry> merged;
		merged.reserve( oldIndex.entries.size() + pending.size() );
		std::uint64_t totalPayloadBytes = 0;

		if ( oldMapping != nullptr ) {
			const std::uint8_t *base = oldMapping->Data();
			const std::size_t totalSize = oldMapping->Size();
			for ( std::size_t idx = 0; idx < oldIndex.entries.size(); ++idx ) {
				if ( invalidated.count( idx ) != 0 ) {
					continue;
				}
				const idLevelLoadCache::BundleEntryMetadata &meta = oldIndex.entries[idx];
				BundleLookupKey key;
				key.kind = meta.kind;
				key.parserVersion = meta.parserVersion;
				key.normalizedPath = meta.source.normalizedPath;
				key.settingsSignature = meta.settingsSignature;
				if ( pending.count( key ) != 0 ) {
					continue;
				}
				if ( !idLevelLoadCache::ValidateBundleEntryPayload( meta, base, totalSize ) ) {
					continue;
				}
				if ( totalPayloadBytes + meta.payloadBytes > MAX_BUNDLE_STAGE_BYTES ) {
					continue;
				}
				idLevelLoadCache::BundleWriteEntry carried;
				carried.kind = meta.kind;
				carried.parserVersion = meta.parserVersion;
				carried.codec = meta.codec;
				carried.source = meta.source;
				carried.settingsSignature = meta.settingsSignature;
				if ( meta.payloadBytes > 0 ) {
					const std::uint8_t *src = base + static_cast<std::size_t>( meta.payloadOffset );
					carried.payload.assign( src, src + static_cast<std::size_t>( meta.payloadBytes ) );
				}
				totalPayloadBytes += meta.payloadBytes;
				merged.push_back( std::move( carried ) );
			}
		}

		// Release the OS mapping BEFORE enqueueing/promoting the replacement file.
		oldMapping.reset();

		for ( auto &kv : pending ) {
			totalPayloadBytes += kv.second.payload.size();
			merged.push_back( std::move( kv.second ) );
		}
		pending.clear();

		if ( merged.empty() ) {
			if ( dirty ) {
				fileSystem->RemoveFileChecked( bundleRelPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			}
			return;
		}

		if ( com_levelLoadCacheAsyncWrite.GetBool() ) {
			std::ostringstream staged;
			staged << bundleRelPath << '.' << stagedFileSerial.fetch_add( 1, std::memory_order_relaxed ) << ".tmp";
			GeneratedCacheWriter::Job job;
			job.finalOSPath = fileSystem->RelativePathToOSPath( bundleRelPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			job.stagedOSPath = fileSystem->RelativePathToOSPath( staged.str().c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			job.sync = com_levelLoadCacheSync.GetBool();
			job.isBundle = true;
			job.bundleHeader = header;
			job.bundleEntries = std::move( merged );
			job.estimatedBytes = totalPayloadBytes;
			fileSystem->CreateOSPath( job.finalOSPath.c_str() );
			const std::size_t entryCount = job.bundleEntries.size();
			if ( writer.Enqueue( job ) ) {
				if ( com_levelLoadCacheReport.GetBool() ) {
					common->Printf( "Level-load cache bundle queued: %s (entries=%u payloadBytes=%llu)\n",
						bundleRelPath.c_str(), static_cast<unsigned int>( entryCount ),
						static_cast<unsigned long long>( totalPayloadBytes ) );
				}
				return;
			}
			merged = std::move( job.bundleEntries );
		}

		const bool wrote = WriteBundleAtomic( fileSystem, bundleRelPath, header, merged );
		if ( com_levelLoadCacheReport.GetBool() ) {
			common->Printf( "Level-load cache bundle %s: %s (entries=%u payloadBytes=%llu)\n",
				wrote ? "stored" : "write failed", bundleRelPath.c_str(),
				static_cast<unsigned int>( merged.size() ),
				static_cast<unsigned long long>( totalPayloadBytes ) );
		}
	}

	idLevelLoadCache::EnvelopeExpectation BuildExpectation(
			const generatedCacheKind_t kind, const std::string &normalizedPath,
			const unsigned int parserVersion, const char *settingsKey,
			const char *contentKey, const idLevelLoadCache::SourceIdentity &source ) {
		idLevelLoadCache::EnvelopeExpectation result;
		result.kind = ToFormatKind( kind );
		result.parserVersion = parserVersion;
		result.source = source;
		result.contentSignature = GetOrHashContent( contentKey );
		result.settingsSignature = GetOrHashSettings( settingsKey );
		return result;
	}
};

idLevelLoadCacheManager::idLevelLoadCacheManager( idFileSystem *fileSystem )
	: impl( new Impl( fileSystem ) ) {
}

idLevelLoadCacheManager::~idLevelLoadCacheManager() {
	Cancel();
}

void idLevelLoadCacheManager::Begin( const char *mapKey, const char *gameMode,
		const char *entityFilter, const char *contentKey, const char *settingsKey ) {
	Cancel();
	if ( impl->fileSystem == nullptr || !com_levelLoadModernization.GetBool() ||
			!com_levelLoadCache.GetBool() ) {
		return;
	}

	std::string normalizedMap;
	if ( !NormalizePath( mapKey, normalizedMap ) ) {
		common->Warning( "Level-load cache rejected invalid map key '%s'", mapKey != nullptr ? mapKey : "<null>" );
		return;
	}

	impl->generation++;
	impl->firstUseOrder = 0;
	impl->completedGeneration = false;
	impl->learned = idLevelLoadCache::Manifest();
	impl->learned.entries.reserve( 8192 );
	impl->learned.producerVersion = MANIFEST_PRODUCER_VERSION;
	impl->learned.mapKey = normalizedMap;
	impl->learned.gameMode = HashString( gameMode );
	impl->learned.entityFilter = HashString( entityFilter );
	impl->learned.contentSignature = impl->GetOrHashContent( contentKey );
	impl->learned.settingsSignature = HashString( settingsKey );
	impl->expectation.producerVersion = impl->learned.producerVersion;
	impl->expectation.mapKey = impl->learned.mapKey;
	impl->expectation.gameMode = impl->learned.gameMode;
	impl->expectation.entityFilter = impl->learned.entityFilter;
	impl->expectation.contentSignature = impl->learned.contentSignature;
	impl->expectation.settingsSignature = impl->learned.settingsSignature;
	impl->bundleExpectation.mapKey = impl->learned.mapKey;
	impl->bundleExpectation.gameMode = impl->learned.gameMode;
	impl->bundleExpectation.entityFilter = impl->learned.entityFilter;
	impl->bundleExpectation.contentSignature = impl->learned.contentSignature;
	impl->bundleExpectation.settingsSignature = impl->learned.settingsSignature;
	impl->ClearHints();
	impl->hints.reserve( 4096 );
	impl->manifestMatched = false;
	impl->manifestRemoved = false;
	impl->manifestDirty = true;
	impl->generatedHits.store( 0, std::memory_order_relaxed );
	impl->generatedMisses.store( 0, std::memory_order_relaxed );
	impl->generatedWrites.store( 0, std::memory_order_relaxed );
	impl->generatedCorruptions.store( 0, std::memory_order_relaxed );

	// Mount the per-map single-container .oqcb bundle when allowed (never under
	// a pure lock or fs_restrict, which GeneratedCacheReadsEnabled refuses).
	if ( com_levelLoadCacheBundle.GetBool() ) {
		impl->activeBundlePath = BundlePath( impl->bundleExpectation );
		impl->bundleSessionActive = true;
		impl->bundleDirty = false;
		if ( impl->fileSystem->GeneratedCacheReadsEnabled( GENERATED_CACHE_RENDER_MODEL ) ) {
			const idStr bundleOSPath = impl->fileSystem->RelativePathToOSPath(
				impl->activeBundlePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			impl->writer.WaitForPath( bundleOSPath.c_str() );
			bool bundleFileExists = false;
			std::shared_ptr<const MappedBundleFile> mapped = MappedBundleFile::Open(
				bundleOSPath.c_str(), idLevelLoadCache::DEFAULT_MAX_BUNDLE_BYTES, bundleFileExists );
			if ( mapped != nullptr ) {
				idLevelLoadCache::BundleIndex decodedIndex;
				const idLevelLoadCache::Result bundleDecoded = idLevelLoadCache::DecodeBundleIndexForKey(
					mapped->Data(), mapped->Size(), impl->bundleExpectation, decodedIndex );
				if ( !bundleDecoded ) {
					mapped.reset();
					impl->fileSystem->RemoveFileChecked( impl->activeBundlePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
					impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
					if ( com_levelLoadCacheReport.GetBool() ) {
						common->Printf( "Level-load cache bundle ignored and removed (%s at %u): %s\n",
							idLevelLoadCache::StatusName( bundleDecoded.status ),
							static_cast<unsigned int>( bundleDecoded.offset ),
							bundleDecoded.diagnostic.c_str() );
					}
				} else {
					impl->activeBundleLookup.reserve( decodedIndex.entries.size() );
					impl->bundleCoveredPaths.reserve( decodedIndex.entries.size() );
					for ( std::size_t idx = 0; idx < decodedIndex.entries.size(); ++idx ) {
						const idLevelLoadCache::BundleEntryMetadata &meta = decodedIndex.entries[idx];
						BundleLookupKey key;
						key.kind = meta.kind;
						key.parserVersion = meta.parserVersion;
						key.normalizedPath = meta.source.normalizedPath;
						key.settingsSignature = meta.settingsSignature;
						impl->activeBundleLookup.emplace( std::move( key ), idx );
						impl->bundleCoveredPaths.insert( meta.source.normalizedPath );
					}
					impl->activeBundleIndex = std::move( decodedIndex );
					impl->activeBundleMapping = std::move( mapped );
					impl->hasActiveBundle.store( true, std::memory_order_release );
					if ( com_levelLoadCacheReport.GetBool() ) {
						common->Printf( "Level-load cache bundle mounted: %s (entries=%u bytes=%llu)\n",
							impl->activeBundlePath.c_str(),
							static_cast<unsigned int>( impl->activeBundleIndex.entries.size() ),
							static_cast<unsigned long long>( impl->activeBundleMapping->Size() ) );
					}
				}
			} else if ( bundleFileExists ) {
				impl->fileSystem->RemoveFileChecked( impl->activeBundlePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
				impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
			}
		}
	}

	const std::size_t replayMaxEntries =
		static_cast<std::size_t>( com_levelLoadPreloadMaxEntries.GetInteger() );
	const std::uint64_t replayMaxSourceBytes =
		static_cast<std::uint64_t>( com_levelLoadPreloadMaxFileMB.GetInteger() ) * 1024ull * 1024ull;
	const std::uint64_t replayMaxTotalBytes =
		static_cast<std::uint64_t>( com_levelLoadPreloadMaxStagingMB.GetInteger() ) * 1024ull * 1024ull;
	const std::uint64_t replayMaxDecodedBytes =
		static_cast<std::uint64_t>( com_levelLoadPreloadMaxDecodeMB.GetInteger() ) * 1024ull * 1024ull;
	std::uint64_t replayAdmittedBytes = 0;

	std::vector<idLevelLoadPipelineSource> sources;
	const std::string manifestPath = ManifestPath( impl->expectation );
	if ( com_levelLoadPreload.GetBool() ) {
		const idStr manifestOSPath = impl->fileSystem->RelativePathToOSPath(
			manifestPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		impl->writer.WaitForPath( manifestOSPath.c_str() );
		std::vector<std::uint8_t> encoded;
		bool invalidManifestFile = false;
		if ( ReadWholeFile( impl->fileSystem, manifestPath.c_str(), encoded,
				idLevelLoadCache::DEFAULT_MAX_MANIFEST_BYTES, &invalidManifestFile ) ) {
			idLevelLoadCache::Manifest replay;
			const idLevelLoadCache::Result decoded = idLevelLoadCache::DecodeManifestForKey(
				encoded, impl->expectation, replay );
			if ( !decoded ) {
				impl->fileSystem->RemoveFileChecked( manifestPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
				impl->manifestRemoved = true;
				if ( com_levelLoadCacheReport.GetBool() ) {
					common->Printf( "Level-load manifest ignored and removed (%s at %u): %s\n",
						idLevelLoadCache::StatusName( decoded.status ),
						static_cast<unsigned int>( decoded.offset ), decoded.diagnostic.c_str() );
				}
			} else {
				impl->manifestMatched = true;
				impl->manifestDirty = false;
				impl->matchedManifestSourcePaths.reserve( replay.entries.size() );
				for ( const idLevelLoadCache::ManifestEntry &entry : replay.entries ) {
					impl->matchedManifestSourcePaths.insert( entry.source.normalizedPath );
				}
				std::set<std::string> admittedIdentities;
				// Every admitted source stays open until a pipeline worker has staged
				// it. Loose files and members of unmapped packs each hold an OS FILE*
				// for that time, so together they share one cap; members of mapped
				// packs hold no handle and are limited only by replayMaxEntries.
				static constexpr std::size_t MAX_CONCURRENT_PRELOAD_HANDLES = 32;
				std::size_t openHandles = 0;
				std::set<std::uint32_t> unmappedPackChecksums;
				for ( const idLevelLoadCache::ManifestEntry &entry : replay.entries ) {
					// Decode canonicalizes entries into replay priority/first-use order.
					// Apply all admission budgets before opening a handle so an otherwise
					// valid but very large manifest cannot exhaust process resources.
					if ( sources.size() >= replayMaxEntries ) {
						break;
					}
					// Skip raw sources already served by the active .oqcb bundle so
					// preload workers do not inflate and discard cached .proc/.cm/
					// model/.md5anim sources; reserve slots for real warm-read files.
					if ( impl->bundleCoveredPaths.count( entry.source.normalizedPath ) != 0 ) {
						continue;
					}
					if ( openHandles >= MAX_CONCURRENT_PRELOAD_HANDLES &&
						( entry.source.containerKind == idLevelLoadCache::SourceContainerKind::LOOSE_FILE ||
							unmappedPackChecksums.count( entry.source.containerPk4Checksum ) != 0 ) ) {
						continue;
					}
					if ( entry.source.size == 0 || entry.source.size > replayMaxSourceBytes ||
						entry.source.size > replayMaxTotalBytes - replayAdmittedBytes ) {
						continue;
					}
					std::ostringstream identityKey;
					identityKey << entry.source.normalizedPath << '|' << entry.source.size << '|'
						<< entry.source.timestamp << '|' << entry.source.containerPk4Checksum;
					if ( !admittedIdentities.insert( identityKey.str() ).second ) {
						continue;
					}
					idFile *file = impl->fileSystem->OpenFileRead(
						entry.source.normalizedPath.c_str(), false );
					if ( file == nullptr ) {
						continue;
					}
					idLevelLoadCache::SourceIdentity current;
					if ( !BuildSourceIdentity( entry.source.normalizedPath, file, current ) ||
						current != entry.source ) {
						impl->fileSystem->CloseFile( file );
						continue;
					}
					// a member shows whether its pack is mapped only once it is open
					if ( SourceHoldsFileHandle( current, file ) ) {
						if ( current.containerKind == idLevelLoadCache::SourceContainerKind::PK4_ARCHIVE ) {
							unmappedPackChecksums.insert( current.containerPk4Checksum );
						}
						if ( openHandles >= MAX_CONCURRENT_PRELOAD_HANDLES ) {
							impl->fileSystem->CloseFile( file );
							continue;
						}
						openHandles++;
					}
					idLevelLoadPipelineSource source;
					source.normalizedPath = entry.source.normalizedPath;
					source.type = static_cast<std::uint32_t>( entry.type );
					source.priority = static_cast<std::uint32_t>( entry.priority );
					source.firstUseOrder = entry.firstUseOrder > std::numeric_limits<std::uint32_t>::max()
						? std::numeric_limits<std::uint32_t>::max()
						: static_cast<std::uint32_t>( entry.firstUseOrder );
					source.file = file;
					source.sourceBytes = entry.source.size;
					source.sourceTimestamp = entry.source.timestamp;
					source.containerChecksum = entry.source.containerPk4Checksum;
					sources.push_back( std::move( source ) );
					replayAdmittedBytes += entry.source.size;
				}
			}
		} else if ( invalidManifestFile ) {
			impl->fileSystem->RemoveFileChecked( manifestPath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			impl->manifestRemoved = true;
		}
	}

	idLevelLoadPipelineConfig config;
	config.maxEntries = replayMaxEntries;
	config.maxSourceBytes = replayMaxSourceBytes;
	config.maxTotalBytes = replayMaxTotalBytes;
	config.maxDecodedBytes = replayMaxDecodedBytes;
	config.readChunkBytes = static_cast<std::size_t>( com_levelLoadPreloadReadChunkKB.GetInteger() ) * 1024u;
	config.decodeChunkBytes = static_cast<std::size_t>( com_levelLoadPreloadDecodeChunkKB.GetInteger() ) * 1024u;
	const bool hasPreloadSources = !sources.empty();
	if ( !impl->pipeline.Begin( impl->generation, config, std::move( sources ),
			&ReadPipelineSource, nullptr, &DecodePipelineSource, nullptr,
			&ClosePipelineSource, impl->fileSystem ) ) {
		impl->ClosePipelineFiles();
		common->Warning( "Could not start level-load preload generation %llu",
			static_cast<unsigned long long>( impl->generation ) );
	} else {
		impl->preloadActive.store( hasPreloadSources, std::memory_order_release );
	}
	impl->recording.store( true, std::memory_order_release );
}

void idLevelLoadCacheManager::Finish( const bool successful ) {
	if ( impl == nullptr ) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock( impl->mutex );
		impl->recording.store( false, std::memory_order_release );
	}
	impl->StopPipeline( !successful );
	const idLevelLoadPipelineMetrics metrics = impl->pipeline.GetMetrics();

	if ( successful ) {
		impl->ResolveDeferredResidentHints();
	}
	const bool wroteManifest = successful && impl->WriteLearnedManifest();

	if ( com_levelLoadCacheReport.GetBool() && !impl->learned.mapKey.empty() ) {
		common->Printf(
			"Level-load cache: map=%s learned=%u manifestMatch=%d manifestRemoved=%d replayed=%llu rejected=%llu failed=%llu cancelled=%llu readInflatedBytes=%llu peakStaging=%llu decodeStarted=%llu decoded=%llu decodeFailed=%llu decodeCancelled=%llu decodeBudgetRejected=%llu decodeBytes=%llu decodeAdmitted=%llu decodeBudget=%llu peakDecoded=%llu acquired=%llu generatedHits=%llu generatedMisses=%llu generatedWrites=%llu generatedCorrupt=%llu syncFallback=%d wrote=%d\n",
			impl->learned.mapKey.c_str(),
			static_cast<unsigned int>( impl->learned.entries.size() ),
			impl->manifestMatched ? 1 : 0,
			impl->manifestRemoved ? 1 : 0,
			static_cast<unsigned long long>( metrics.completedEntries ),
			static_cast<unsigned long long>( metrics.rejectedEntries ),
			static_cast<unsigned long long>( metrics.failedEntries ),
			static_cast<unsigned long long>( metrics.cancelledEntries ),
			static_cast<unsigned long long>( metrics.bytesRead ),
			static_cast<unsigned long long>( metrics.peakStagingBytes ),
			static_cast<unsigned long long>( metrics.decodeStartedEntries ),
			static_cast<unsigned long long>( metrics.decodeCompletedEntries ),
			static_cast<unsigned long long>( metrics.decodeFailedEntries ),
			static_cast<unsigned long long>( metrics.decodeCancelledEntries ),
			static_cast<unsigned long long>( metrics.decodeBudgetRejectedEntries ),
			static_cast<unsigned long long>( metrics.bytesDecoded ),
			static_cast<unsigned long long>( metrics.admittedDecodedBytes ),
			static_cast<unsigned long long>( metrics.decodeBudgetBytes ),
			static_cast<unsigned long long>( metrics.peakDecodedBytes ),
			static_cast<unsigned long long>( metrics.cacheHits ),
			static_cast<unsigned long long>( impl->generatedHits.load( std::memory_order_relaxed ) ),
			static_cast<unsigned long long>( impl->generatedMisses.load( std::memory_order_relaxed ) ),
			static_cast<unsigned long long>( impl->generatedWrites.load( std::memory_order_relaxed ) ),
			static_cast<unsigned long long>( impl->generatedCorruptions.load( std::memory_order_relaxed ) ),
			metrics.synchronousFallback ? 1 : 0, wroteManifest ? 1 : 0 );
		if ( com_levelLoadCacheAsyncWrite.GetBool() ) {
			common->Printf( "Generated cache writer: written=%llu failed=%llu pending=%llu\n",
				static_cast<unsigned long long>( impl->writer.Written() ),
				static_cast<unsigned long long>( impl->writer.Failed() ),
				static_cast<unsigned long long>( impl->writer.Pending() ) );
		}
	}
	if ( successful ) {
		// Continue learning source-backed resources that first become visible or
		// are demanded after map publication. Unload writes that completed
		// generation once more before teardown only if new resources appeared.
		std::lock_guard<std::mutex> lock( impl->mutex );
		impl->completedGeneration = true;
		impl->recording.store( true, std::memory_order_release );
	} else {
		impl->preloadActive.store( false, std::memory_order_release );
		impl->FlushPendingBundle( false );
		impl->ClearHints();
		impl->learned = idLevelLoadCache::Manifest();
		impl->completedGeneration = false;
	}
}

void idLevelLoadCacheManager::Release() {
	if ( impl != nullptr ) {
		impl->preloadActive.store( false, std::memory_order_release );
		impl->pipeline.Reset();
		impl->FlushPendingBundle( impl->completedGeneration );
	}
}

void idLevelLoadCacheManager::Cancel() {
	if ( impl == nullptr ) {
		return;
	}
	bool hadGeneration = false;
	{
		std::lock_guard<std::mutex> lock( impl->mutex );
		hadGeneration = impl->recording.load( std::memory_order_relaxed ) || !impl->learned.mapKey.empty();
		impl->recording.store( false, std::memory_order_release );
	}
	impl->preloadActive.store( false, std::memory_order_release );
	impl->StopPipeline( true );
	impl->FlushPendingBundle( impl->completedGeneration );
	const bool wroteFinalManifest = impl->completedGeneration && impl->WriteLearnedManifest();
	if ( hadGeneration && com_levelLoadCacheReport.GetBool() ) {
		const idLevelLoadPipelineMetrics metrics = impl->pipeline.GetMetrics();
		common->Printf( "Level-load cache generation %llu closed and joined (%llu completed, %llu cancelled, finalManifest=%d)\n",
			static_cast<unsigned long long>( impl->generation ),
			static_cast<unsigned long long>( metrics.completedEntries ),
			static_cast<unsigned long long>( metrics.cancelledEntries ),
			wroteFinalManifest ? 1 : 0 );
	}
	impl->pipeline.Reset();
	impl->ClearHints();
	impl->learned = idLevelLoadCache::Manifest();
	impl->completedGeneration = false;
}

void idLevelLoadCacheManager::RecordSemantic( const levelLoadResourceType_t type,
		const char *name, const char *options, const unsigned int flags,
		const unsigned int priority ) {
	if ( impl == nullptr || !impl->recording.load( std::memory_order_acquire ) ) {
		return;
	}
	std::string normalized;
	{
		std::lock_guard<std::mutex> lock( impl->mutex );
		if ( !impl->recording.load( std::memory_order_relaxed ) || impl->hints.size() >= 65536 ) {
			return;
		}
		if ( !NormalizePath( name, normalized ) ) {
			return;
		}
		Impl::SemanticHint hint;
		hint.type = type;
		hint.normalizedName = std::move( normalized );
		hint.flags = flags;
		hint.priority = std::min<unsigned int>( priority,
			static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::CRITICAL ) );
		if ( options != nullptr ) {
			const std::size_t length = std::min<std::size_t>( std::strlen( options ),
				idLevelLoadCache::DEFAULT_MAX_ENTRY_OPTIONS_BYTES );
			hint.options.assign( options, options + length );
		}
		impl->hints.push_back( std::move( hint ) );
		impl->IndexHint( impl->hints.size() - 1 );
	}
}

void idLevelLoadCacheManager::RecordOpenedSource( const char *path, idFile *source ) {
	std::string normalized;
	if ( impl == nullptr || source == nullptr || !impl->recording.load( std::memory_order_acquire ) ||
		!NormalizePath( path, normalized ) ||
		normalized.rfind( "generated/", 0 ) == 0 ) {
		return;
	}
	idLevelLoadCache::SourceIdentity identity;
	if ( !BuildSourceIdentity( normalized, source, identity ) ) {
		return;
	}

	std::lock_guard<std::mutex> lock( impl->mutex );
	if ( !impl->recording.load( std::memory_order_relaxed ) ||
		impl->learned.entries.size() >= idLevelLoadCache::DEFAULT_MAX_MANIFEST_ENTRIES ) {
		return;
	}
	if ( !impl->manifestMatched || impl->matchedManifestSourcePaths.count( normalized ) == 0 ) {
		impl->manifestDirty = true;
	}
	levelLoadResourceType_t type = ClassifyPath( normalized );
	unsigned int priority = DefaultPriority( type );
	unsigned int flags = 0;
	std::vector<std::uint8_t> options;
	if ( const Impl::SemanticHint *hint = impl->FindHintForSource( normalized, type ) ) {
		type = hint->type;
		priority = hint->priority;
		flags = hint->flags;
		options = hint->options;
	}
	if ( impl->generation > 1 ||
		type == LEVEL_LOAD_RESOURCE_RENDER_MODEL ||
		type == LEVEL_LOAD_RESOURCE_WORLD ||
		type == LEVEL_LOAD_RESOURCE_COLLISION ||
		type == LEVEL_LOAD_RESOURCE_ANIMATION ) {
		impl->openedSourceIdentities[ normalized ] = identity;
	}
	idLevelLoadCache::ManifestEntry entry;
	entry.type = ToFormatType( type );
	entry.priority = static_cast<idLevelLoadCache::ManifestPriority>(
		std::min<unsigned int>( priority,
			static_cast<unsigned int>( idLevelLoadCache::ManifestPriority::CRITICAL ) ) );
	entry.firstUseOrder = impl->firstUseOrder++;
	entry.useCount = 1;
	entry.flags = flags;
	entry.normalizedName = normalized;
	entry.source = identity;
	entry.options = std::move( options );
	impl->learned.entries.push_back( std::move( entry ) );
}

idFile *idLevelLoadCacheManager::OpenPreloadedSource( const char *path,
		idFile *authoritativeSource ) {
	if ( impl == nullptr || authoritativeSource == nullptr ||
		!impl->preloadActive.load( std::memory_order_acquire ) ) {
		return nullptr;
	}
	std::string normalized;
	idLevelLoadCache::SourceIdentity identity;
	if ( !NormalizePath( path, normalized ) ||
		!BuildSourceIdentity( normalized, authoritativeSource, identity ) ||
		identity.size > static_cast<std::uint64_t>( ( std::numeric_limits<int>::max )() ) ) {
		return nullptr;
	}

	const std::uint32_t expectedType = static_cast<std::uint32_t>( ClassifyPath( normalized ) );
	std::shared_ptr<const idLevelLoadDecodedSource> decoded = impl->pipeline.Acquire(
		impl->generation, normalized.c_str(), expectedType, identity.size, identity.timestamp,
		identity.containerPk4Checksum );
	if ( decoded == nullptr || decoded->bytes == nullptr ||
		decoded->bytes->size() != identity.size || decoded->generation != impl->generation ||
		decoded->type != expectedType ) {
		return nullptr;
	}
	try {
		return new idFile_LevelLoadPreloaded( decoded->bytes, authoritativeSource );
	} catch ( ... ) {
		return nullptr;
	}
}

bool idLevelLoadCacheManager::GeneratedCacheReadsEnabled( const generatedCacheKind_t kind ) const {
	if ( impl == nullptr || !com_levelLoadModernization.GetBool() ) {
		return false;
	}
	// The game module reads its own animation cache under
	// g_useGeneratedAnimCache; com_levelLoadCache has never governed loose
	// animation reads.
	if ( kind == GENERATED_CACHE_ANIMATION ) {
		return true;
	}
	return com_levelLoadCache.GetBool() && IsValidCacheKind( kind );
}

bool idLevelLoadCacheManager::GeneratedCacheWritesEnabled( const generatedCacheKind_t kind ) const {
	if ( !IsValidCacheKind( kind ) ) {
		return false;
	}
	return GeneratedCacheReadsEnabled( kind ) && com_levelLoadCache.GetBool() &&
		com_levelLoadCacheWrite.GetBool();
}

idFile *idLevelLoadCacheManager::OpenGeneratedCacheRead(
		const generatedCacheKind_t kind, const char *sourcePath,
		const unsigned int parserVersion, const char *settingsKey,
		const char *contentKey ) {
	if ( !IsValidCacheKind( kind ) || !GeneratedCacheReadsEnabled( kind ) || parserVersion == 0 ) {
		return nullptr;
	}
	if ( kind == GENERATED_CACHE_ANIMATION && !com_levelLoadCache.GetBool() ) {
		return nullptr;
	}

	// Fast per-map .oqcb bundle path: lock-free O(1) miss on cold loads
	// (zero NormalizePath, zero settings hash, zero VFS probe, zero NTFS stat)
	// and zero-copy memory-mapped hit on warm loads after authoritative VFS
	// source-identity and per-entry integrity verification.
	if ( com_levelLoadCacheBundle.GetBool() ) {
		if ( !impl->hasActiveBundle.load( std::memory_order_acquire ) ) {
			if ( impl->bundleSessionActive ) {
				impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
			}
			return nullptr;
		}
		std::string normalized;
		if ( !NormalizePath( sourcePath, normalized ) ) {
			return nullptr;
		}
		std::shared_ptr<const MappedBundleFile> mapping;
		idLevelLoadCache::BundleEntryMetadata meta;
		std::size_t entryIndex = 0;
		bool foundInBundle = false;
		const idLevelLoadCache::Hash settingsSig = impl->GetOrHashSettings( settingsKey );
		{
			std::lock_guard<std::mutex> lock( impl->mutex );
			if ( impl->activeBundleMapping == nullptr ) {
				impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
				return nullptr;
			}
			BundleLookupKey lookup;
			lookup.kind = ToFormatKind( kind );
			lookup.parserVersion = parserVersion;
			lookup.normalizedPath = normalized;
			lookup.settingsSignature = settingsSig;
			const auto it = impl->activeBundleLookup.find( lookup );
			if ( it != impl->activeBundleLookup.end() &&
				impl->invalidatedBundleEntries.count( it->second ) == 0 ) {
				entryIndex = it->second;
				meta = impl->activeBundleIndex.entries[entryIndex];
				mapping = impl->activeBundleMapping;
				foundInBundle = true;
			}
		}
		if ( !foundInBundle ) {
			impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
			return nullptr;
		}

		// Resolve authoritative VFS source identity before accepting any cached payload.
		idLevelLoadCache::SourceIdentity current;
		if ( !impl->ResolveSourceIdentity( normalized, current ) || current != meta.source ) {
			impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
			return nullptr;
		}

		if ( meta.codec != idLevelLoadCache::CompressionCodec::NONE ||
			meta.payloadBytes > static_cast<std::uint64_t>( ( std::numeric_limits<int>::max )() ) ||
			!idLevelLoadCache::ValidateBundleEntryPayload( meta, mapping->Data(), mapping->Size() ) ) {
			{
				std::lock_guard<std::mutex> lock( impl->mutex );
				impl->invalidatedBundleEntries.insert( entryIndex );
				impl->bundleDirty = true;
			}
			impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
			impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
			if ( com_levelLoadCacheReport.GetBool() ) {
				common->Printf( "Generated bundle entry rejected for %s (payload-hash-mismatch)\n",
					normalized.c_str() );
			}
			return nullptr;
		}

		const std::uint8_t *slicePtr = mapping->Data() + static_cast<std::size_t>( meta.payloadOffset );
		const ID_TIME_T verifiedTimestamp = static_cast<ID_TIME_T>( current.timestamp );
		const int verifiedContainerChecksum =
			current.containerKind == idLevelLoadCache::SourceContainerKind::PK4_ARCHIVE
				? static_cast<int>( current.containerPk4Checksum )
				: 0;
		idFile_BundleSlice *slice = new idFile_BundleSlice(
			impl->activeBundlePath.c_str(), std::move( mapping ), slicePtr,
			static_cast<std::size_t>( meta.payloadBytes ), verifiedTimestamp,
			verifiedContainerChecksum );
		impl->generatedHits.fetch_add( 1, std::memory_order_relaxed );
		return slice;
	}

	std::string normalized;
	if ( !NormalizePath( sourcePath, normalized ) ) {
		return nullptr;
	}

	// Loose .oqgc fallback path when com_levelLoadCacheBundle is 0 (non-animation kinds).
	if ( kind == GENERATED_CACHE_ANIMATION ) {
		return nullptr;
	}
	// Resolve the authoritative retail/mod source first.  The generated file is
	// never searched through VFS and therefore cannot affect pure negotiation.
	idLevelLoadCache::SourceIdentity sourceIdentity;
	if ( !impl->ResolveSourceIdentity( normalized, sourceIdentity ) ) {
		impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
		return nullptr;
	}
	const idLevelLoadCache::EnvelopeExpectation expected = impl->BuildExpectation(
		kind, normalized, parserVersion, settingsKey, contentKey, sourceIdentity );
	const std::string cachePath = CachePath( expected );
	std::vector<std::uint8_t> encoded;
	bool invalidCacheFile = false;
	if ( !ReadWholeFile( impl->fileSystem, cachePath.c_str(), encoded,
			MAX_GENERATED_FILE_BYTES, &invalidCacheFile ) ) {
		impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
		if ( invalidCacheFile ) {
			impl->fileSystem->RemoveFileChecked( cachePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
			impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
		}
		return nullptr;
	}

	idLevelLoadCache::CacheEnvelope envelope;
	idLevelLoadCache::Result result = idLevelLoadCache::DecodeEnvelopeForKey( encoded, expected, envelope );
	// DecodeEnvelope has already checked an uncompressed payload against its
	// stored digest, so ValidateDecodedPayload would only hash the same bytes
	// a third time. A compressed codec would need it after decompression.
	if ( result && envelope.codec != idLevelLoadCache::CompressionCodec::NONE ) {
		result.status = idLevelLoadCache::Status::INVALID_ENUM_VALUE;
		result.diagnostic = "runtime does not support this generated-cache codec";
	}
	if ( !result || envelope.payload.size() > static_cast<std::size_t>( ( std::numeric_limits<int>::max )() ) ) {
		impl->fileSystem->RemoveFileChecked( cachePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		impl->generatedMisses.fetch_add( 1, std::memory_order_relaxed );
		impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
		if ( com_levelLoadCacheReport.GetBool() ) {
			common->Printf( "Generated cache ignored and removed for %s (%s): %s\n",
				normalized.c_str(), idLevelLoadCache::StatusName( result.status ),
				result.diagnostic.c_str() );
		}
		return nullptr;
	}

	idFile_GeneratedCachePayload *memory = new idFile_GeneratedCachePayload(
		cachePath.c_str(), std::move( envelope.payload ) );
	impl->generatedHits.fetch_add( 1, std::memory_order_relaxed );
	return memory;
}

bool idLevelLoadCacheManager::WriteGeneratedCache( const generatedCacheKind_t kind,
		const char *sourcePath, const unsigned int parserVersion,
		const char *settingsKey, const void *payload, const unsigned int payloadBytes,
		const char *contentKey ) {
	if ( !GeneratedCacheWritesEnabled( kind ) || parserVersion == 0 ||
		( payload == nullptr && payloadBytes != 0 ) || payloadBytes > idLevelLoadCache::DEFAULT_MAX_PAYLOAD_BYTES ) {
		return false;
	}
	std::string normalized;
	if ( !NormalizePath( sourcePath, normalized ) ) {
		return false;
	}
	idLevelLoadCache::SourceIdentity sourceIdentity;
	bool resolvedIdentity = false;
	{
		std::lock_guard<std::mutex> lock( impl->mutex );
		const auto it = impl->openedSourceIdentities.find( normalized );
		if ( it != impl->openedSourceIdentities.end() ) {
			sourceIdentity = it->second;
			resolvedIdentity = true;
		}
	}
	if ( !resolvedIdentity && !impl->ResolveSourceIdentity( normalized, sourceIdentity ) ) {
		return false;
	}

	// Single-container per-map bundle mode: stage in memory during load and
	// flush once asynchronously in Release(), eliminating loose NTFS file storms.
	if ( com_levelLoadCacheBundle.GetBool() ) {
		if ( !impl->bundleSessionActive ) {
			return false;
		}
		const idLevelLoadCache::Hash settingsSig = impl->GetOrHashSettings( settingsKey );
		BundleLookupKey key;
		key.kind = ToFormatKind( kind );
		key.parserVersion = parserVersion;
		key.normalizedPath = normalized;
		key.settingsSignature = settingsSig;

		idLevelLoadCache::BundleWriteEntry entry;
		entry.kind = key.kind;
		entry.parserVersion = parserVersion;
		entry.codec = idLevelLoadCache::CompressionCodec::NONE;
		entry.source = std::move( sourceIdentity );
		entry.settingsSignature = settingsSig;
		try {
			const std::uint8_t *begin = static_cast<const std::uint8_t *>( payload );
			if ( payloadBytes != 0 ) {
				entry.payload.assign( begin, begin + payloadBytes );
			}
		} catch ( ... ) {
			return false;
		}
		{
			std::lock_guard<std::mutex> lock( impl->mutex );
			if ( !impl->bundleSessionActive ) {
				return false;
			}
			const auto existing = impl->pendingBundleEntries.find( key );
			const std::size_t previousBytes = existing != impl->pendingBundleEntries.end()
				? existing->second.payload.size() : 0;
			if ( payloadBytes > previousBytes &&
				( payloadBytes - previousBytes ) > MAX_BUNDLE_STAGE_BYTES - std::min( MAX_BUNDLE_STAGE_BYTES, impl->pendingBundleBytes ) ) {
				return false;
			}
			impl->pendingBundleBytes = impl->pendingBundleBytes - previousBytes + payloadBytes;
			impl->pendingBundleEntries[ std::move( key ) ] = std::move( entry );
			impl->bundleDirty = true;
		}
		impl->generatedWrites.fetch_add( 1, std::memory_order_relaxed );
		if ( com_levelLoadCacheReport.GetInteger() > 1 ) {
			common->Printf( "Generated cache staged for bundle: %s (%u payload bytes)\n",
				normalized.c_str(), payloadBytes );
		}
		return true;
	}

	if ( kind == GENERATED_CACHE_ANIMATION ) {
		return false;
	}

	const idLevelLoadCache::EnvelopeExpectation expected = impl->BuildExpectation(
		kind, normalized, parserVersion, settingsKey, contentKey, sourceIdentity );

	idLevelLoadCache::CacheEnvelope envelope;
	envelope.kind = expected.kind;
	envelope.parserVersion = expected.parserVersion;
	envelope.codec = idLevelLoadCache::CompressionCodec::NONE;
	envelope.source = expected.source;
	envelope.contentSignature = expected.contentSignature;
	envelope.settingsSignature = expected.settingsSignature;
	// EncodeEnvelope derives an uncompressed payload's length and digest from
	// the stored bytes itself; hashing the payload here as well was discarded
	envelope.decodedPayloadBytes = payloadBytes;
	try {
		const std::uint8_t *begin = static_cast<const std::uint8_t *>( payload );
		if ( payloadBytes != 0 ) {
			envelope.payload.assign( begin, begin + payloadBytes );
		}
	} catch ( ... ) {
		return false;
	}
	if ( com_levelLoadCacheAsyncWrite.GetBool() ) {
		const std::string finalRelative = CachePath( expected );
		std::ostringstream staged;
		staged << finalRelative << '.' << stagedFileSerial.fetch_add( 1, std::memory_order_relaxed ) << ".tmp";
		GeneratedCacheWriter::Job job;
		job.finalOSPath = impl->fileSystem->RelativePathToOSPath( finalRelative.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		job.stagedOSPath = impl->fileSystem->RelativePathToOSPath( staged.str().c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
		job.sync = com_levelLoadCacheSync.GetBool();
		job.envelope = std::move( envelope );
		impl->fileSystem->CreateOSPath( job.finalOSPath.c_str() );
		if ( impl->writer.Enqueue( job ) ) {
			impl->generatedWrites.fetch_add( 1, std::memory_order_relaxed );
			if ( com_levelLoadCacheReport.GetBool() ) {
				common->Printf( "Generated cache queued for %s (%u payload bytes)\n", normalized.c_str(), payloadBytes );
			}
			return true;
		}
		// no writer thread: write it during the load as before
		envelope = std::move( job.envelope );
	}
	std::vector<std::uint8_t> encoded;
	const idLevelLoadCache::Result result = idLevelLoadCache::EncodeEnvelope( envelope, encoded );
	if ( !result ) {
		common->Warning( "Could not encode generated cache for %s: %s (%s)",
			normalized.c_str(), idLevelLoadCache::StatusName( result.status ),
			result.diagnostic.c_str() );
		return false;
	}
	const bool wrote = WriteAtomic( impl->fileSystem, CachePath( expected ), encoded );
	if ( wrote ) {
		impl->generatedWrites.fetch_add( 1, std::memory_order_relaxed );
	}
	if ( com_levelLoadCacheReport.GetBool() ) {
		common->Printf( "Generated cache %s for %s (%u payload bytes)\n",
			wrote ? "stored" : "write failed", normalized.c_str(), payloadBytes );
	}
	return wrote;
}

void idLevelLoadCacheManager::DiscardGeneratedCache( const generatedCacheKind_t kind,
		const char *sourcePath, const unsigned int parserVersion,
		const char *settingsKey, const char *contentKey ) {
	if ( impl == nullptr || !IsValidCacheKind( kind ) || parserVersion == 0 ) {
		return;
	}
	std::string normalized;
	if ( !NormalizePath( sourcePath, normalized ) ) {
		return;
	}

	if ( com_levelLoadCacheBundle.GetBool() && impl->bundleSessionActive ) {
		const idLevelLoadCache::Hash settingsSig = impl->GetOrHashSettings( settingsKey );
		BundleLookupKey key;
		key.kind = ToFormatKind( kind );
		key.parserVersion = parserVersion;
		key.normalizedPath = normalized;
		key.settingsSignature = settingsSig;
		{
			std::lock_guard<std::mutex> lock( impl->mutex );
			const auto it = impl->activeBundleLookup.find( key );
			if ( it != impl->activeBundleLookup.end() ) {
				impl->invalidatedBundleEntries.insert( it->second );
			}
			const auto pendingIt = impl->pendingBundleEntries.find( key );
			if ( pendingIt != impl->pendingBundleEntries.end() ) {
				impl->pendingBundleBytes -= pendingIt->second.payload.size();
				impl->pendingBundleEntries.erase( pendingIt );
			}
			impl->bundleDirty = true;
		}
		impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
		if ( com_levelLoadCacheReport.GetBool() ) {
			common->Printf( "Generated cache owner payload rejected and removed for %s\n",
				normalized.c_str() );
		}
		return;
	}

	if ( kind == GENERATED_CACHE_ANIMATION ) {
		return;
	}
	idLevelLoadCache::SourceIdentity sourceIdentity;
	if ( !impl->ResolveSourceIdentity( normalized, sourceIdentity ) ) {
		return;
	}
	const idLevelLoadCache::EnvelopeExpectation expected = impl->BuildExpectation(
		kind, normalized, parserVersion, settingsKey, contentKey, sourceIdentity );
	const std::string cachePath = CachePath( expected );
	impl->fileSystem->RemoveFileChecked( cachePath.c_str(), LEVEL_LOAD_CACHE_BASE_PATH );
	impl->generatedCorruptions.fetch_add( 1, std::memory_order_relaxed );
	if ( com_levelLoadCacheReport.GetBool() ) {
		common->Printf( "Generated cache owner payload rejected and removed for %s\n",
			normalized.c_str() );
	}
}
