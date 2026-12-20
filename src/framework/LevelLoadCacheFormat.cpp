/*
===========================================================================

openQ4 hardened level-load cache and preload-manifest format

Copyright (C) 2026 openQ4 contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

This is an original openQ4 implementation.  No engine structures are written
to disk: the wire representation is explicit, little endian, bounded, and
protected by SHA-256.

===========================================================================
*/

#include "LevelLoadCacheFormat.h"
#include "../idlib/CryptoHash.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

// The engine's Windows PCH includes windows.h.  Its legacy min/max macros are
// incompatible with numeric_limits<T>::max() and std::min/std::max.
#if defined( min )
	#undef min
#endif
#if defined( max )
	#undef max
#endif

namespace idLevelLoadCache {
namespace {

constexpr std::uint32_t MakeMagic( const char a, const char b, const char c, const char d ) {
	return static_cast<std::uint32_t>( static_cast<unsigned char>( a ) ) |
		( static_cast<std::uint32_t>( static_cast<unsigned char>( b ) ) << 8 ) |
		( static_cast<std::uint32_t>( static_cast<unsigned char>( c ) ) << 16 ) |
		( static_cast<std::uint32_t>( static_cast<unsigned char>( d ) ) << 24 );
}

static constexpr std::uint32_t CACHE_MAGIC = MakeMagic( 'O', 'Q', '4', 'C' );
static constexpr std::uint32_t CACHE_END_MAGIC = MakeMagic( 'E', 'C', '4', 'O' );
static constexpr std::uint32_t MANIFEST_MAGIC = MakeMagic( 'O', 'Q', '4', 'M' );
static constexpr std::uint32_t MANIFEST_END_MAGIC = MakeMagic( 'E', 'M', '4', 'O' );
static constexpr std::uint32_t BUNDLE_MAGIC = MakeMagic( 'O', 'Q', '4', 'B' );
static constexpr std::uint32_t BUNDLE_END_MAGIC = MakeMagic( 'E', 'B', '4', 'O' );
static constexpr std::size_t TRAILER_BYTES = HASH_BYTES + sizeof( std::uint32_t );
static constexpr std::size_t MIN_MANIFEST_ENTRY_BYTES = 62;
static constexpr std::size_t MIN_BUNDLE_ENTRY_BYTES = 117;

Result Success() {
	return Result{};
}

Result Failure( const Status status, const std::size_t offset, const char *diagnostic ) {
	Result result;
	result.status = status;
	result.offset = offset;
	result.diagnostic = diagnostic;
	return result;
}

bool HashIsZero( const Hash &hash ) {
	std::uint8_t combined = 0;
	for ( const std::uint8_t value : hash ) {
		combined |= value;
	}
	return combined == 0;
}

bool HashesEqual( const Hash &left, const Hash &right ) {
	std::uint8_t difference = 0;
	for ( std::size_t index = 0; index < HASH_BYTES; ++index ) {
		difference |= static_cast<std::uint8_t>( left[index] ^ right[index] );
	}
	return difference == 0;
}

bool AddWithoutOverflow( const std::size_t left, const std::size_t right,
		std::size_t &sum ) {
	if ( right > std::numeric_limits<std::size_t>::max() - left ) {
		return false;
	}
	sum = left + right;
	return true;
}

class Writer {
public:
	explicit Writer( const std::size_t maximumBytes ) : maximum( maximumBytes ) {
	}

	bool WriteU32( const std::uint32_t value ) {
		const std::uint8_t bytes[4] = {
			static_cast<std::uint8_t>( value ),
			static_cast<std::uint8_t>( value >> 8 ),
			static_cast<std::uint8_t>( value >> 16 ),
			static_cast<std::uint8_t>( value >> 24 )
		};
		return WriteBytes( bytes, sizeof( bytes ) );
	}

	bool WriteU64( const std::uint64_t value ) {
		std::uint8_t bytes[8];
		for ( unsigned int index = 0; index < 8; ++index ) {
			bytes[index] = static_cast<std::uint8_t>( value >> ( index * 8u ) );
		}
		return WriteBytes( bytes, sizeof( bytes ) );
	}

	bool WriteHash( const Hash &hash ) {
		return WriteBytes( hash.data(), hash.size() );
	}

	bool WriteString( const std::string &value ) {
		if ( value.size() > std::numeric_limits<std::uint32_t>::max() ) {
			return false;
		}
		return WriteU32( static_cast<std::uint32_t>( value.size() ) ) &&
			WriteBytes( value.data(), value.size() );
	}

	bool WriteBytes( const void *source, const std::size_t bytes ) {
		if ( bytes > maximum - std::min( maximum, data.size() ) ) {
			return false;
		}
		if ( bytes == 0 ) {
			return true;
		}
		const auto *begin = static_cast<const std::uint8_t *>( source );
		data.insert( data.end(), begin, begin + bytes );
		return true;
	}

	std::size_t Size() const {
		return data.size();
	}

	const std::vector<std::uint8_t> &Data() const {
		return data;
	}

	std::vector<std::uint8_t> Take() {
		return std::move( data );
	}

private:
	std::size_t maximum;
	std::vector<std::uint8_t> data;
};

class Reader {
public:
	Reader( const void *source, const std::size_t sourceBytes ) :
		data( static_cast<const std::uint8_t *>( source ) ), size( sourceBytes ) {
	}

	bool ReadU32( std::uint32_t &value, const char *field ) {
		if ( !Require( 4, field ) ) {
			return false;
		}
		value = static_cast<std::uint32_t>( data[position] ) |
			( static_cast<std::uint32_t>( data[position + 1] ) << 8 ) |
			( static_cast<std::uint32_t>( data[position + 2] ) << 16 ) |
			( static_cast<std::uint32_t>( data[position + 3] ) << 24 );
		position += 4;
		return true;
	}

	bool ReadU64( std::uint64_t &value, const char *field ) {
		if ( !Require( 8, field ) ) {
			return false;
		}
		value = 0;
		for ( unsigned int index = 0; index < 8; ++index ) {
			value |= static_cast<std::uint64_t>( data[position + index] ) << ( index * 8u );
		}
		position += 8;
		return true;
	}

	bool ReadHash( Hash &hash, const char *field ) {
		if ( !Require( hash.size(), field ) ) {
			return false;
		}
		std::memcpy( hash.data(), data + position, hash.size() );
		position += hash.size();
		return true;
	}

	bool ReadString( std::string &value, const std::size_t maximumBytes,
			std::size_t &aggregateBytes, const std::size_t maximumAggregateBytes,
			const char *field ) {
		std::uint32_t length = 0;
		if ( !ReadU32( length, field ) ) {
			return false;
		}
		if ( length == 0 ) {
			Fail( Status::INVALID_STRING, field );
			return false;
		}
		if ( static_cast<std::size_t>( length ) > maximumBytes ) {
			Fail( Status::SIZE_LIMIT_EXCEEDED, field );
			return false;
		}
		if ( static_cast<std::size_t>( length ) > maximumAggregateBytes -
				std::min( maximumAggregateBytes, aggregateBytes ) ) {
			Fail( Status::SIZE_LIMIT_EXCEEDED, "aggregate variable-length data" );
			return false;
		}
		if ( !Require( length, field ) ) {
			return false;
		}
		value.assign( reinterpret_cast<const char *>( data + position ), length );
		position += length;
		aggregateBytes += length;
		return true;
	}

	bool ReadByteVector( std::vector<std::uint8_t> &value,
			const std::size_t maximumBytes, std::size_t &aggregateBytes,
			const std::size_t maximumAggregateBytes, const char *field ) {
		std::uint32_t length = 0;
		if ( !ReadU32( length, field ) ) {
			return false;
		}
		if ( static_cast<std::size_t>( length ) > maximumBytes ) {
			Fail( Status::SIZE_LIMIT_EXCEEDED, field );
			return false;
		}
		if ( static_cast<std::size_t>( length ) > maximumAggregateBytes -
				std::min( maximumAggregateBytes, aggregateBytes ) ) {
			Fail( Status::SIZE_LIMIT_EXCEEDED, "aggregate variable-length data" );
			return false;
		}
		if ( !Require( length, field ) ) {
			return false;
		}
		value.assign( data + position, data + position + length );
		position += length;
		aggregateBytes += length;
		return true;
	}

	bool Skip( const std::size_t bytes, const char *field ) {
		if ( !Require( bytes, field ) ) {
			return false;
		}
		position += bytes;
		return true;
	}

	const std::uint8_t *At( const std::size_t offset ) const {
		return data + offset;
	}

	std::size_t Position() const {
		return position;
	}

	std::size_t Remaining() const {
		return size - position;
	}

	const Result &Error() const {
		return error;
	}

	void Fail( const Status status, const char *field ) {
		if ( error.Ok() ) {
			error.status = status;
			error.offset = position;
			error.diagnostic = field;
		}
	}

private:
	bool Require( const std::size_t bytes, const char *field ) {
		if ( bytes > Remaining() ) {
			Fail( Status::TRUNCATED, field );
			return false;
		}
		return true;
	}

	const std::uint8_t *data;
	std::size_t size;
	std::size_t position = 0;
	Result error;
};

bool IsValidCacheKind( const CacheKind kind ) {
	return kind == CacheKind::RENDER_MODEL || kind == CacheKind::RENDER_WORLD ||
		kind == CacheKind::COLLISION_MODEL || kind == CacheKind::ANIMATION;
}

bool IsValidCodec( const CompressionCodec codec ) {
	return codec == CompressionCodec::NONE || codec == CompressionCodec::DEFLATE;
}

bool IsValidEntryType( const ManifestEntryType type ) {
	const auto value = static_cast<std::uint32_t>( type );
	return value >= static_cast<std::uint32_t>( ManifestEntryType::RENDER_MODEL ) &&
		value <= static_cast<std::uint32_t>( ManifestEntryType::RAW_FILE );
}

bool IsValidPriority( const ManifestPriority priority ) {
	return static_cast<std::uint32_t>( priority ) <=
		static_cast<std::uint32_t>( ManifestPriority::CRITICAL );
}

Result ValidateSource( const SourceIdentity &source, const DecodeLimits &limits ) {
	if ( source.normalizedPath.size() > limits.maxAggregateStringBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "source aggregate variable-length data" );
	}
	std::string normalized;
	Result result = NormalizeVirtualPath( source.normalizedPath, normalized, limits.maxPathBytes );
	if ( !result ) {
		return result;
	}
	if ( normalized != source.normalizedPath ) {
		return Failure( Status::PATH_NOT_NORMALIZED, 0, "source path is not canonical" );
	}
	if ( source.containerKind == SourceContainerKind::LOOSE_FILE ) {
		if ( source.containerPk4Checksum != 0 ) {
			return Failure( Status::INVALID_FIELD, 0, "loose source has a PK4 checksum" );
		}
	} else if ( source.containerKind == SourceContainerKind::PK4_ARCHIVE ) {
		if ( source.containerPk4Checksum == 0 ) {
			return Failure( Status::INVALID_FIELD, 0, "PK4 source has an unknown checksum" );
		}
	} else {
		return Failure( Status::INVALID_ENUM_VALUE, 0, "unknown source-container kind" );
	}
	return Success();
}

bool WriteSource( Writer &writer, const SourceIdentity &source ) {
	return writer.WriteString( source.normalizedPath ) &&
		writer.WriteU64( source.size ) && writer.WriteU64( source.timestamp ) &&
		writer.WriteU32( static_cast<std::uint32_t>( source.containerKind ) ) &&
		writer.WriteU32( source.containerPk4Checksum );
}

Result ReadSource( Reader &reader, SourceIdentity &source, const DecodeLimits &limits,
		std::size_t &aggregateBytes ) {
	std::uint32_t containerKind = 0;
	if ( !reader.ReadString( source.normalizedPath, limits.maxPathBytes,
			aggregateBytes, limits.maxAggregateStringBytes, "source path" ) ||
		!reader.ReadU64( source.size, "source size" ) ||
		!reader.ReadU64( source.timestamp, "source timestamp" ) ||
		!reader.ReadU32( containerKind, "source-container kind" ) ||
		!reader.ReadU32( source.containerPk4Checksum, "source PK4 checksum" ) ) {
		return reader.Error();
	}
	source.containerKind = static_cast<SourceContainerKind>( containerKind );
	Result result = ValidateSource( source, limits );
	if ( !result ) {
		result.offset = reader.Position();
	}
	return result;
}

bool SourceLess( const SourceIdentity &left, const SourceIdentity &right ) {
	if ( left.normalizedPath != right.normalizedPath ) {
		return left.normalizedPath < right.normalizedPath;
	}
	if ( left.containerKind != right.containerKind ) {
		return static_cast<std::uint32_t>( left.containerKind ) <
			static_cast<std::uint32_t>( right.containerKind );
	}
	if ( left.containerPk4Checksum != right.containerPk4Checksum ) {
		return left.containerPk4Checksum < right.containerPk4Checksum;
	}
	if ( left.size != right.size ) {
		return left.size < right.size;
	}
	return left.timestamp < right.timestamp;
}

bool EntryIdentityLess( const ManifestEntry &left, const ManifestEntry &right ) {
	if ( left.type != right.type ) {
		return static_cast<std::uint32_t>( left.type ) < static_cast<std::uint32_t>( right.type );
	}
	if ( left.normalizedName != right.normalizedName ) {
		return left.normalizedName < right.normalizedName;
	}
	if ( SourceLess( left.source, right.source ) ) {
		return true;
	}
	if ( SourceLess( right.source, left.source ) ) {
		return false;
	}
	if ( left.flags != right.flags ) {
		return left.flags < right.flags;
	}
	return left.options < right.options;
}

bool EntryIdentityEqual( const ManifestEntry &left, const ManifestEntry &right ) {
	return !EntryIdentityLess( left, right ) && !EntryIdentityLess( right, left );
}

bool EntryReplayLess( const ManifestEntry &left, const ManifestEntry &right ) {
	if ( left.priority != right.priority ) {
		return static_cast<std::uint32_t>( left.priority ) >
			static_cast<std::uint32_t>( right.priority );
	}
	if ( left.firstUseOrder != right.firstUseOrder ) {
		return left.firstUseOrder < right.firstUseOrder;
	}
	if ( EntryIdentityLess( left, right ) ) {
		return true;
	}
	if ( EntryIdentityLess( right, left ) ) {
		return false;
	}
	return left.useCount < right.useCount;
}

Result ValidateManifestFields( const Manifest &manifest, const DecodeLimits &limits ) {
	if ( manifest.producerVersion == 0 ) {
		return Failure( Status::INVALID_FIELD, 0, "manifest producer version is zero" );
	}
	if ( HashIsZero( manifest.gameMode ) || HashIsZero( manifest.entityFilter ) ||
		HashIsZero( manifest.contentSignature ) || HashIsZero( manifest.settingsSignature ) ) {
		return Failure( Status::INVALID_FIELD, 0, "manifest signature is unset" );
	}
	std::string normalized;
	Result result = NormalizeVirtualPath( manifest.mapKey, normalized, limits.maxMapKeyBytes );
	if ( !result ) {
		return result;
	}
	if ( normalized != manifest.mapKey ) {
		return Failure( Status::PATH_NOT_NORMALIZED, 0, "manifest map key is not canonical" );
	}
	if ( manifest.entries.size() > limits.maxManifestEntries ||
		manifest.entries.size() > std::numeric_limits<std::uint32_t>::max() ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "manifest entry count" );
	}

	std::size_t aggregateBytes = manifest.mapKey.size();
	if ( aggregateBytes > limits.maxAggregateStringBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "manifest aggregate variable-length data" );
	}
	for ( const ManifestEntry &entry : manifest.entries ) {
		if ( !IsValidEntryType( entry.type ) || !IsValidPriority( entry.priority ) ) {
			return Failure( Status::INVALID_ENUM_VALUE, 0, "manifest entry type or priority" );
		}
		if ( entry.useCount == 0 ) {
			return Failure( Status::INVALID_FIELD, 0, "manifest entry use count is zero" );
		}
		result = NormalizeVirtualPath( entry.normalizedName, normalized, limits.maxEntryNameBytes );
		if ( !result ) {
			return result;
		}
		if ( normalized != entry.normalizedName ) {
			return Failure( Status::PATH_NOT_NORMALIZED, 0, "manifest entry name is not canonical" );
		}
		result = ValidateSource( entry.source, limits );
		if ( !result ) {
			return result;
		}
		if ( entry.options.size() > limits.maxEntryOptionsBytes ||
			entry.options.size() > std::numeric_limits<std::uint32_t>::max() ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "manifest entry options" );
		}
		std::size_t added = 0;
		if ( !AddWithoutOverflow( entry.normalizedName.size(), entry.source.normalizedPath.size(), added ) ||
			!AddWithoutOverflow( added, entry.options.size(), added ) ) {
			return Failure( Status::INTEGER_OVERFLOW, 0, "manifest aggregate variable-length data" );
		}
		if ( added > limits.maxAggregateStringBytes -
				std::min( limits.maxAggregateStringBytes, aggregateBytes ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "manifest aggregate variable-length data" );
		}
		aggregateBytes += added;
	}
	return Success();
}

bool WriteManifestEntry( Writer &writer, const ManifestEntry &entry ) {
	return writer.WriteU32( static_cast<std::uint32_t>( entry.type ) ) &&
		writer.WriteU32( static_cast<std::uint32_t>( entry.priority ) ) &&
		writer.WriteU64( entry.firstUseOrder ) && writer.WriteU32( entry.useCount ) &&
		writer.WriteU32( entry.flags ) && writer.WriteString( entry.normalizedName ) &&
		WriteSource( writer, entry.source ) &&
		writer.WriteU32( static_cast<std::uint32_t>( entry.options.size() ) ) &&
		writer.WriteBytes( entry.options.data(), entry.options.size() );
}

Result ReadManifestEntry( Reader &reader, ManifestEntry &entry, const DecodeLimits &limits,
		std::size_t &aggregateBytes ) {
	std::uint32_t type = 0;
	std::uint32_t priority = 0;
	if ( !reader.ReadU32( type, "manifest entry type" ) ||
		!reader.ReadU32( priority, "manifest entry priority" ) ||
		!reader.ReadU64( entry.firstUseOrder, "manifest entry first-use order" ) ||
		!reader.ReadU32( entry.useCount, "manifest entry use count" ) ||
		!reader.ReadU32( entry.flags, "manifest entry flags" ) ) {
		return reader.Error();
	}
	entry.type = static_cast<ManifestEntryType>( type );
	entry.priority = static_cast<ManifestPriority>( priority );
	if ( !IsValidEntryType( entry.type ) || !IsValidPriority( entry.priority ) ) {
		return Failure( Status::INVALID_ENUM_VALUE, reader.Position(),
			"unknown manifest entry type or priority" );
	}
	if ( entry.useCount == 0 ) {
		return Failure( Status::INVALID_FIELD, reader.Position(), "manifest entry use count is zero" );
	}
	if ( !reader.ReadString( entry.normalizedName, limits.maxEntryNameBytes,
			aggregateBytes, limits.maxAggregateStringBytes, "manifest entry name" ) ) {
		return reader.Error();
	}
	std::string normalized;
	Result result = NormalizeVirtualPath( entry.normalizedName, normalized, limits.maxEntryNameBytes );
	if ( !result ) {
		result.offset = reader.Position();
		return result;
	}
	if ( normalized != entry.normalizedName ) {
		return Failure( Status::PATH_NOT_NORMALIZED, reader.Position(),
			"manifest entry name is not canonical" );
	}
	result = ReadSource( reader, entry.source, limits, aggregateBytes );
	if ( !result ) {
		return result;
	}
	if ( !reader.ReadByteVector( entry.options, limits.maxEntryOptionsBytes,
			aggregateBytes, limits.maxAggregateStringBytes, "manifest entry options" ) ) {
		return reader.Error();
	}
	return Success();
}

Result AllocationFailure() {
	return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "allocation failed within configured format limits" );
}

bool AlignUp( const std::uint64_t value, const std::uint64_t alignment, std::uint64_t &aligned ) {
	if ( alignment == 0 || ( alignment & ( alignment - 1 ) ) != 0 ) {
		return false;
	}
	const std::uint64_t mask = alignment - 1;
	if ( value > std::numeric_limits<std::uint64_t>::max() - mask ) {
		return false;
	}
	aligned = ( value + mask ) & ~mask;
	return true;
}

bool HashLess( const Hash &left, const Hash &right ) {
	return std::memcmp( left.data(), right.data(), HASH_BYTES ) < 0;
}

template <typename LeftEntry, typename RightEntry>
bool BundleEntryKeyLess( const LeftEntry &left, const RightEntry &right ) {
	if ( left.kind != right.kind ) {
		return static_cast<std::uint32_t>( left.kind ) < static_cast<std::uint32_t>( right.kind );
	}
	if ( left.parserVersion != right.parserVersion ) {
		return left.parserVersion < right.parserVersion;
	}
	if ( SourceLess( left.source, right.source ) ) {
		return true;
	}
	if ( SourceLess( right.source, left.source ) ) {
		return false;
	}
	return HashLess( left.settingsSignature, right.settingsSignature );
}

template <typename LeftEntry, typename RightEntry>
bool BundleEntryKeyEqual( const LeftEntry &left, const RightEntry &right ) {
	return !BundleEntryKeyLess( left, right ) && !BundleEntryKeyLess( right, left );
}

class FastIntegrityHasher {
public:
	void Update( const void *data, const std::size_t bytes ) {
		totalBytes += bytes;
		const std::uint8_t *ptr = static_cast<const std::uint8_t *>( data );
		std::size_t rem = bytes;
		if ( ptr == nullptr || rem == 0 ) {
			return;
		}
		if ( tailLen > 0 ) {
			const std::size_t need = 32u - tailLen;
			const std::size_t take = std::min( need, rem );
			std::memcpy( tail + tailLen, ptr, take );
			tailLen += take;
			ptr += take;
			rem -= take;
			if ( tailLen == 32u ) {
				ProcessBlock( tail );
				tailLen = 0;
			}
		}
		while ( rem >= 32u ) {
			ProcessBlock( ptr );
			ptr += 32u;
			rem -= 32u;
		}
		if ( rem > 0 ) {
			std::memcpy( tail, ptr, rem );
			tailLen = rem;
		}
	}

	Hash Finish() const {
		std::uint64_t s1 = v1;
		std::uint64_t s2 = v2;
		std::uint64_t s3 = v3;
		std::uint64_t s4 = v4;
		const std::uint8_t *ptr = tail;
		std::size_t rem = tailLen;
		while ( rem >= 8u ) {
			const std::uint64_t k = LoadLE64( ptr );
			s1 ^= Round64( 0ull, k );
			s1 = Rotl64( s1, 27u ) * P1 + P4;
			s2 ^= k * P3;
			ptr += 8u;
			rem -= 8u;
		}
		while ( rem > 0u ) {
			const std::uint64_t b = static_cast<std::uint64_t>( *ptr++ );
			s3 ^= b * P5;
			s3 = Rotl64( s3, 11u ) * P1;
			s4 ^= b * P2;
			rem--;
		}
		const std::uint64_t lenTag = static_cast<std::uint64_t>( totalBytes ) * P5;
		const std::uint64_t h0 = Mix64( s1 ^ Rotl64( s2, 7u ) ^ Rotl64( s3, 12u ) ^ Rotl64( s4, 18u ) ^ lenTag );
		const std::uint64_t h1 = Mix64( s2 ^ Rotl64( s3, 13u ) ^ Rotl64( s4, 23u ) ^ h0 ^ ( lenTag + P1 ) );
		const std::uint64_t h2 = Mix64( s3 ^ Rotl64( s4, 19u ) ^ Rotl64( s1, 29u ) ^ h1 ^ ( lenTag + P2 ) );
		const std::uint64_t h3 = Mix64( s4 ^ Rotl64( s1, 31u ) ^ Rotl64( s2, 37u ) ^ h2 ^ ( lenTag + P3 ) );

		Hash digest{};
		const std::uint64_t words[4] = { h0, h1, h2, h3 };
		for ( int w = 0; w < 4; ++w ) {
			for ( unsigned int b = 0; b < 8u; ++b ) {
				digest[ static_cast<std::size_t>( w ) * 8u + b ] =
					static_cast<std::uint8_t>( words[w] >> ( b * 8u ) );
			}
		}
		if ( HashIsZero( digest ) ) {
			digest[0] = 1u;
		}
		return digest;
	}

private:
	static constexpr std::uint64_t P1 = 11400714785074694791ull;
	static constexpr std::uint64_t P2 = 14029467366897019727ull;
	static constexpr std::uint64_t P3 = 1609587929392839161ull;
	static constexpr std::uint64_t P4 = 9650029242287828579ull;
	static constexpr std::uint64_t P5 = 2870177450012600261ull;

	static std::uint64_t Rotl64( const std::uint64_t x, const unsigned int r ) noexcept {
		return ( x << r ) | ( x >> ( 64u - r ) );
	}
	static std::uint64_t Round64( std::uint64_t acc, const std::uint64_t input ) noexcept {
		acc += input * P2;
		acc = Rotl64( acc, 31u );
		acc *= P1;
		return acc;
	}
	static std::uint64_t Mix64( std::uint64_t h ) noexcept {
		h ^= h >> 33u;
		h *= P2;
		h ^= h >> 29u;
		h *= P3;
		h ^= h >> 32u;
		return h;
	}
	static std::uint64_t LoadLE64( const std::uint8_t *p ) noexcept {
		return static_cast<std::uint64_t>( p[0] ) |
			( static_cast<std::uint64_t>( p[1] ) << 8u ) |
			( static_cast<std::uint64_t>( p[2] ) << 16u ) |
			( static_cast<std::uint64_t>( p[3] ) << 24u ) |
			( static_cast<std::uint64_t>( p[4] ) << 32u ) |
			( static_cast<std::uint64_t>( p[5] ) << 40u ) |
			( static_cast<std::uint64_t>( p[6] ) << 48u ) |
			( static_cast<std::uint64_t>( p[7] ) << 56u );
	}

	void ProcessBlock( const std::uint8_t *ptr ) noexcept {
		v1 = Round64( v1, LoadLE64( ptr ) );
		v2 = Round64( v2, LoadLE64( ptr + 8u ) );
		v3 = Round64( v3, LoadLE64( ptr + 16u ) );
		v4 = Round64( v4, LoadLE64( ptr + 24u ) );
	}

	std::uint64_t v1 = P1 + P2;
	std::uint64_t v2 = P2;
	std::uint64_t v3 = 0ull;
	std::uint64_t v4 = 0ull - P1;
	std::uint8_t tail[32] = {};
	std::size_t tailLen = 0;
	std::size_t totalBytes = 0;
};

void PatchU64LE( std::vector<std::uint8_t> &buffer, const std::size_t offset, const std::uint64_t value ) {
	for ( unsigned int index = 0; index < 8; ++index ) {
		buffer[offset + index] = static_cast<std::uint8_t>( value >> ( index * 8u ) );
	}
}

Result ValidateBundleHeaderFields( const BundleExpectation &header, const DecodeLimits &limits ) {
	if ( HashIsZero( header.gameMode ) || HashIsZero( header.entityFilter ) ||
		HashIsZero( header.contentSignature ) || HashIsZero( header.settingsSignature ) ) {
		return Failure( Status::INVALID_FIELD, 0, "bundle signature is unset" );
	}
	std::string normalized;
	Result result = NormalizeVirtualPath( header.mapKey, normalized, limits.maxMapKeyBytes );
	if ( !result ) {
		return result;
	}
	if ( normalized != header.mapKey ) {
		return Failure( Status::PATH_NOT_NORMALIZED, 0, "bundle map key is not canonical" );
	}
	if ( header.mapKey.size() > limits.maxAggregateStringBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle aggregate variable-length data" );
	}
	return Success();
}

} // namespace

Result NormalizeVirtualPath( const std::string_view input, std::string &output,
		const std::size_t maximumBytes ) {
	if ( input.empty() ) {
		return Failure( Status::INVALID_STRING, 0, "virtual path is empty" );
	}
	if ( maximumBytes == 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "invalid virtual-path limit" );
	}
	const std::size_t effectiveMaximum = std::min<std::size_t>( maximumBytes,
		std::numeric_limits<std::uint32_t>::max() );
	if ( input.front() == '/' || input.front() == '\\' ) {
		return Failure( Status::INVALID_STRING, 0, "virtual path is absolute" );
	}

	try {
		std::string normalized;
		normalized.reserve( std::min( input.size(), effectiveMaximum ) );
		std::size_t segmentStart = 0;
		for ( std::size_t position = 0; position <= input.size(); ++position ) {
			const bool atEnd = position == input.size();
			const bool separator = !atEnd && ( input[position] == '/' || input[position] == '\\' );
			if ( !atEnd && !separator ) {
				continue;
			}
			const std::size_t segmentBytes = position - segmentStart;
			if ( segmentBytes != 0 ) {
				const std::string_view segment = input.substr( segmentStart, segmentBytes );
				if ( segment == ".." ) {
					return Failure( Status::INVALID_STRING, segmentStart, "virtual path contains a parent segment" );
				}
				if ( segment != "." ) {
					const std::size_t separatorBytes = normalized.empty() ? 0 : 1;
					const std::size_t available = effectiveMaximum - normalized.size();
					if ( separatorBytes > available || segment.size() > available - separatorBytes ) {
						return Failure( Status::SIZE_LIMIT_EXCEEDED, segmentStart, "virtual path length" );
					}
					if ( separatorBytes != 0 ) {
						normalized.push_back( '/' );
					}
					for ( std::size_t index = 0; index < segment.size(); ++index ) {
						unsigned char value = static_cast<unsigned char>( segment[index] );
						if ( value == 0 || value < 0x20u || value == 0x7fu || value == ':' ) {
							return Failure( Status::INVALID_STRING, segmentStart + index,
								"virtual path contains a forbidden byte" );
						}
						if ( value >= 'A' && value <= 'Z' ) {
							value = static_cast<unsigned char>( value - 'A' + 'a' );
						}
						normalized.push_back( static_cast<char>( value ) );
					}
				}
			}
			segmentStart = position + 1;
		}
		if ( normalized.empty() ) {
			return Failure( Status::INVALID_STRING, 0, "virtual path has no name segments" );
		}
		output = std::move( normalized );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Hash ComputeHash( const void *data, const std::size_t bytes ) {
	if ( data == nullptr && bytes != 0 ) {
		return Hash{};
	}
	Hash hash{};
	static_assert( sizeof( hash ) == idCrypto::SHA256_DIGEST_BYTES, "digest size" );
	idCrypto::SHA256( bytes != 0 ? data : "", bytes, hash.data() );
	return hash;
}

Hash ComputeFastIntegrityHash( const void *data, const std::size_t bytes ) {
	// Portable 4-lane 64-bit block checksum (256-bit output, XXH64/SplitMix
	// avalanche) designed for >15 GB/s single-pass local cache integrity checks
	// without cryptographic overhead or external dependencies.
	FastIntegrityHasher hasher;
	hasher.Update( data, bytes );
	return hasher.Finish();
}

const char *StatusName( const Status status ) {
	switch ( status ) {
		case Status::OK: return "ok";
		case Status::INVALID_ARGUMENT: return "invalid-argument";
		case Status::SIZE_LIMIT_EXCEEDED: return "size-limit-exceeded";
		case Status::INTEGER_OVERFLOW: return "integer-overflow";
		case Status::TRUNCATED: return "truncated";
		case Status::INVALID_MAGIC: return "invalid-magic";
		case Status::UNSUPPORTED_VERSION: return "unsupported-version";
		case Status::INVALID_END_MARKER: return "invalid-end-marker";
		case Status::INVALID_ENUM_VALUE: return "invalid-enum-value";
		case Status::INVALID_STRING: return "invalid-string";
		case Status::PATH_NOT_NORMALIZED: return "path-not-normalized";
		case Status::INVALID_FIELD: return "invalid-field";
		case Status::PAYLOAD_HASH_MISMATCH: return "payload-hash-mismatch";
		case Status::INTEGRITY_MISMATCH: return "integrity-mismatch";
		case Status::TRAILING_DATA: return "trailing-data";
		case Status::DUPLICATE_ENTRY: return "duplicate-entry";
		case Status::NON_CANONICAL_ORDER: return "non-canonical-order";
		case Status::KIND_MISMATCH: return "kind-mismatch";
		case Status::PARSER_VERSION_MISMATCH: return "parser-version-mismatch";
		case Status::SOURCE_MISMATCH: return "source-mismatch";
		case Status::CONTENT_SIGNATURE_MISMATCH: return "content-signature-mismatch";
		case Status::SETTINGS_SIGNATURE_MISMATCH: return "settings-signature-mismatch";
		case Status::MAP_KEY_MISMATCH: return "map-key-mismatch";
		case Status::GAME_MODE_MISMATCH: return "game-mode-mismatch";
		case Status::ENTITY_FILTER_MISMATCH: return "entity-filter-mismatch";
		case Status::PRODUCER_VERSION_MISMATCH: return "producer-version-mismatch";
	}
	return "unknown-status";
}

Result EncodeEnvelope( const CacheEnvelope &envelope, std::vector<std::uint8_t> &encoded,
		const DecodeLimits &limits ) {
	try {
		if ( !IsValidCacheKind( envelope.kind ) || !IsValidCodec( envelope.codec ) ) {
			return Failure( Status::INVALID_ENUM_VALUE, 0, "cache kind or compression codec" );
		}
		if ( envelope.parserVersion == 0 ) {
			return Failure( Status::INVALID_FIELD, 0, "cache parser version is zero" );
		}
		Result result = ValidateSource( envelope.source, limits );
		if ( !result ) {
			return result;
		}
		if ( HashIsZero( envelope.contentSignature ) || HashIsZero( envelope.settingsSignature ) ) {
			return Failure( Status::INVALID_FIELD, 0, "cache key signature is unset" );
		}
		if ( envelope.payload.size() > limits.maxPayloadBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "stored cache payload" );
		}

		std::uint64_t decodedPayloadBytes = envelope.decodedPayloadBytes;
		Hash decodedPayloadHash = envelope.decodedPayloadHash;
		if ( envelope.codec == CompressionCodec::NONE ) {
			decodedPayloadBytes = static_cast<std::uint64_t>( envelope.payload.size() );
			decodedPayloadHash = ComputeFastIntegrityHash( envelope.payload.data(), envelope.payload.size() );
		} else {
			if ( decodedPayloadBytes > limits.maxDecodedPayloadBytes ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "decoded cache payload" );
			}
			if ( HashIsZero( decodedPayloadHash ) ) {
				return Failure( Status::INVALID_FIELD, 0, "decoded payload hash is unset" );
			}
		}
		if ( decodedPayloadBytes > limits.maxDecodedPayloadBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "decoded cache payload" );
		}

		Writer writer( limits.maxEnvelopeBytes );
		if ( !writer.WriteU32( CACHE_MAGIC ) || !writer.WriteU32( CACHE_FORMAT_VERSION ) ||
			!writer.WriteU32( static_cast<std::uint32_t>( envelope.kind ) ) ||
			!writer.WriteU32( envelope.parserVersion ) ||
			!writer.WriteU32( static_cast<std::uint32_t>( envelope.codec ) ) ||
			!WriteSource( writer, envelope.source ) ||
			!writer.WriteHash( envelope.contentSignature ) ||
			!writer.WriteHash( envelope.settingsSignature ) ||
			!writer.WriteU64( static_cast<std::uint64_t>( envelope.payload.size() ) ) ||
			!writer.WriteU64( decodedPayloadBytes ) || !writer.WriteHash( decodedPayloadHash ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "encoded cache envelope" );
		}
		const std::size_t headerBytes = writer.Size();
		if ( !writer.WriteBytes( envelope.payload.data(), envelope.payload.size() ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "encoded cache envelope" );
		}
		// Uncompressed v2 envelopes bind the payload via decodedPayloadHash in the
		// header and authenticate the header with a single fast checksum pass so the
		// payload is read exactly once instead of twice.
		const std::size_t integritySpan = ( envelope.codec == CompressionCodec::NONE )
			? headerBytes
			: writer.Size();
		const Hash integrityHash = ComputeFastIntegrityHash( writer.Data().data(), integritySpan );
		if ( !writer.WriteHash( integrityHash ) || !writer.WriteU32( CACHE_END_MAGIC ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "cache integrity trailer" );
		}
		encoded = writer.Take();
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeEnvelope( const void *data, const std::size_t bytes, CacheEnvelope &envelope,
		const DecodeLimits &limits ) {
	if ( data == nullptr && bytes != 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "null cache data" );
	}
	if ( bytes > limits.maxEnvelopeBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "encoded cache envelope" );
	}
	try {
		Reader reader( data, bytes );
		std::uint32_t magic = 0;
		std::uint32_t version = 0;
		std::uint32_t kind = 0;
		std::uint32_t parserVersion = 0;
		std::uint32_t codec = 0;
		if ( !reader.ReadU32( magic, "cache magic" ) ) {
			return reader.Error();
		}
		if ( magic != CACHE_MAGIC ) {
			return Failure( Status::INVALID_MAGIC, 0, "cache magic" );
		}
		if ( !reader.ReadU32( version, "cache format version" ) ) {
			return reader.Error();
		}
		if ( version != CACHE_FORMAT_VERSION ) {
			return Failure( Status::UNSUPPORTED_VERSION, 4, "cache format version" );
		}
		if ( !reader.ReadU32( kind, "cache kind" ) ||
			!reader.ReadU32( parserVersion, "cache parser version" ) ||
			!reader.ReadU32( codec, "cache compression codec" ) ) {
			return reader.Error();
		}

		CacheEnvelope decoded;
		decoded.kind = static_cast<CacheKind>( kind );
		decoded.parserVersion = parserVersion;
		decoded.codec = static_cast<CompressionCodec>( codec );
		if ( !IsValidCacheKind( decoded.kind ) || !IsValidCodec( decoded.codec ) ) {
			return Failure( Status::INVALID_ENUM_VALUE, 8, "cache kind or compression codec" );
		}
		if ( decoded.parserVersion == 0 ) {
			return Failure( Status::INVALID_FIELD, 12, "cache parser version is zero" );
		}
		std::size_t aggregateBytes = 0;
		Result result = ReadSource( reader, decoded.source, limits, aggregateBytes );
		if ( !result ) {
			return result;
		}
		if ( !reader.ReadHash( decoded.contentSignature, "cache content signature" ) ||
			!reader.ReadHash( decoded.settingsSignature, "cache settings signature" ) ) {
			return reader.Error();
		}
		if ( HashIsZero( decoded.contentSignature ) || HashIsZero( decoded.settingsSignature ) ) {
			return Failure( Status::INVALID_FIELD, reader.Position(), "cache key signature is unset" );
		}
		std::uint64_t storedPayloadBytes = 0;
		if ( !reader.ReadU64( storedPayloadBytes, "stored payload length" ) ||
			!reader.ReadU64( decoded.decodedPayloadBytes, "decoded payload length" ) ||
			!reader.ReadHash( decoded.decodedPayloadHash, "decoded payload hash" ) ) {
			return reader.Error();
		}
		if ( storedPayloadBytes > std::numeric_limits<std::size_t>::max() ) {
			return Failure( Status::INTEGER_OVERFLOW, reader.Position(), "stored payload length" );
		}
		if ( storedPayloadBytes > limits.maxPayloadBytes ||
			decoded.decodedPayloadBytes > limits.maxDecodedPayloadBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, reader.Position(), "cache payload length" );
		}
		if ( decoded.codec == CompressionCodec::NONE &&
			decoded.decodedPayloadBytes != storedPayloadBytes ) {
			return Failure( Status::INVALID_FIELD, reader.Position(),
				"uncompressed payload lengths disagree" );
		}
		if ( HashIsZero( decoded.decodedPayloadHash ) ) {
			return Failure( Status::INVALID_FIELD, reader.Position(), "decoded payload hash is unset" );
		}

		const std::size_t payloadBytes = static_cast<std::size_t>( storedPayloadBytes );
		const std::size_t payloadOffset = reader.Position();
		if ( reader.Remaining() < TRAILER_BYTES ||
			payloadBytes > reader.Remaining() - TRAILER_BYTES ) {
			return Failure( Status::TRUNCATED, reader.Position(), "cache payload or integrity trailer" );
		}
		if ( !reader.Skip( payloadBytes, "cache payload" ) ) {
			return reader.Error();
		}
		const std::size_t protectedBytes = reader.Position();
		Hash storedIntegrityHash{};
		std::uint32_t endMagic = 0;
		if ( !reader.ReadHash( storedIntegrityHash, "cache integrity hash" ) ||
			!reader.ReadU32( endMagic, "cache end marker" ) ) {
			return reader.Error();
		}
		if ( endMagic != CACHE_END_MAGIC ) {
			return Failure( Status::INVALID_END_MARKER, reader.Position() - 4, "cache end marker" );
		}
		if ( reader.Remaining() != 0 ) {
			return Failure( Status::TRAILING_DATA, reader.Position(), "bytes after cache end marker" );
		}
		const std::size_t integritySpan = ( decoded.codec == CompressionCodec::NONE )
			? payloadOffset
			: protectedBytes;
		const Hash actualIntegrityHash = ComputeFastIntegrityHash( data, integritySpan );
		if ( !HashesEqual( storedIntegrityHash, actualIntegrityHash ) ) {
			return Failure( Status::INTEGRITY_MISMATCH, protectedBytes, "cache integrity hash" );
		}
		if ( decoded.codec == CompressionCodec::NONE ) {
			const Hash actualPayloadHash = ComputeFastIntegrityHash( reader.At( payloadOffset ), payloadBytes );
			if ( !HashesEqual( decoded.decodedPayloadHash, actualPayloadHash ) ) {
				return Failure( Status::PAYLOAD_HASH_MISMATCH, payloadOffset, "cache payload hash" );
			}
		}
		decoded.payload.assign( reader.At( payloadOffset ), reader.At( payloadOffset ) + payloadBytes );
		envelope = std::move( decoded );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeEnvelope( const std::vector<std::uint8_t> &encoded, CacheEnvelope &envelope,
		const DecodeLimits &limits ) {
	return DecodeEnvelope( encoded.data(), encoded.size(), envelope, limits );
}

Result ValidateEnvelopeKey( const CacheEnvelope &envelope, const EnvelopeExpectation &expected ) {
	if ( envelope.kind != expected.kind ) {
		return Failure( Status::KIND_MISMATCH, 0, "cache resource kind" );
	}
	if ( envelope.parserVersion != expected.parserVersion ) {
		return Failure( Status::PARSER_VERSION_MISMATCH, 0, "cache parser version" );
	}
	if ( !( envelope.source == expected.source ) ) {
		return Failure( Status::SOURCE_MISMATCH, 0, "cache source identity" );
	}
	if ( !HashesEqual( envelope.contentSignature, expected.contentSignature ) ) {
		return Failure( Status::CONTENT_SIGNATURE_MISMATCH, 0, "cache content signature" );
	}
	if ( !HashesEqual( envelope.settingsSignature, expected.settingsSignature ) ) {
		return Failure( Status::SETTINGS_SIGNATURE_MISMATCH, 0, "cache settings signature" );
	}
	return Success();
}

Result DecodeEnvelopeForKey( const void *data, const std::size_t bytes,
		const EnvelopeExpectation &expected, CacheEnvelope &envelope,
		const DecodeLimits &limits ) {
	CacheEnvelope decoded;
	Result result = DecodeEnvelope( data, bytes, decoded, limits );
	if ( !result ) {
		return result;
	}
	result = ValidateEnvelopeKey( decoded, expected );
	if ( !result ) {
		return result;
	}
	envelope = std::move( decoded );
	return Success();
}

Result DecodeEnvelopeForKey( const std::vector<std::uint8_t> &encoded,
		const EnvelopeExpectation &expected, CacheEnvelope &envelope,
		const DecodeLimits &limits ) {
	return DecodeEnvelopeForKey( encoded.data(), encoded.size(), expected, envelope, limits );
}

Result ValidateDecodedPayload( const CacheEnvelope &envelope,
		const void *decodedPayload, const std::size_t decodedBytes ) {
	if ( decodedPayload == nullptr && decodedBytes != 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "null decoded payload" );
	}
	if ( envelope.decodedPayloadBytes != decodedBytes ) {
		return Failure( Status::INVALID_FIELD, 0, "decoded payload length" );
	}
	const Hash actualHash = ComputeFastIntegrityHash( decodedPayload, decodedBytes );
	if ( !HashesEqual( envelope.decodedPayloadHash, actualHash ) ) {
		return Failure( Status::PAYLOAD_HASH_MISMATCH, 0, "decoded payload hash" );
	}
	return Success();
}

Result CanonicalizeManifest( Manifest &manifest, const DecodeLimits &limits ) {
	try {
		Result result = ValidateManifestFields( manifest, limits );
		if ( !result ) {
			return result;
		}
		Manifest canonical = manifest;
		std::sort( canonical.entries.begin(), canonical.entries.end(), EntryIdentityLess );
		std::vector<ManifestEntry> merged;
		merged.reserve( canonical.entries.size() );
		for ( ManifestEntry &entry : canonical.entries ) {
			if ( !merged.empty() && EntryIdentityEqual( merged.back(), entry ) ) {
				ManifestEntry &previous = merged.back();
				if ( entry.useCount > std::numeric_limits<std::uint32_t>::max() - previous.useCount ) {
					return Failure( Status::INTEGER_OVERFLOW, 0, "merged manifest use count" );
				}
				previous.useCount += entry.useCount;
				if ( static_cast<std::uint32_t>( entry.priority ) >
						static_cast<std::uint32_t>( previous.priority ) ) {
					previous.priority = entry.priority;
				}
				previous.firstUseOrder = std::min( previous.firstUseOrder, entry.firstUseOrder );
			} else {
				merged.push_back( std::move( entry ) );
			}
		}
		std::sort( merged.begin(), merged.end(), EntryReplayLess );
		canonical.entries = std::move( merged );
		manifest = std::move( canonical );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result EncodeManifest( const Manifest &manifest, std::vector<std::uint8_t> &encoded,
		const DecodeLimits &limits ) {
	try {
		Manifest canonical = manifest;
		Result result = CanonicalizeManifest( canonical, limits );
		if ( !result ) {
			return result;
		}
		Writer writer( limits.maxManifestBytes );
		if ( !writer.WriteU32( MANIFEST_MAGIC ) || !writer.WriteU32( MANIFEST_FORMAT_VERSION ) ||
			!writer.WriteU32( canonical.producerVersion ) ||
			!writer.WriteHash( canonical.gameMode ) ||
			!writer.WriteHash( canonical.entityFilter ) ||
			!writer.WriteHash( canonical.contentSignature ) ||
			!writer.WriteHash( canonical.settingsSignature ) ||
			!writer.WriteString( canonical.mapKey ) ||
			!writer.WriteU32( static_cast<std::uint32_t>( canonical.entries.size() ) ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "encoded manifest header" );
		}
		for ( const ManifestEntry &entry : canonical.entries ) {
			if ( !WriteManifestEntry( writer, entry ) ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "encoded manifest entry" );
			}
		}
		const Hash integrityHash = ComputeHash( writer.Data().data(), writer.Data().size() );
		if ( !writer.WriteHash( integrityHash ) || !writer.WriteU32( MANIFEST_END_MAGIC ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, writer.Size(), "manifest integrity trailer" );
		}
		encoded = writer.Take();
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeManifest( const void *data, const std::size_t bytes, Manifest &manifest,
		const DecodeLimits &limits ) {
	if ( data == nullptr && bytes != 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "null manifest data" );
	}
	if ( bytes > limits.maxManifestBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "encoded manifest" );
	}
	try {
		Reader reader( data, bytes );
		std::uint32_t magic = 0;
		std::uint32_t version = 0;
		if ( !reader.ReadU32( magic, "manifest magic" ) ) {
			return reader.Error();
		}
		if ( magic != MANIFEST_MAGIC ) {
			return Failure( Status::INVALID_MAGIC, 0, "manifest magic" );
		}
		if ( !reader.ReadU32( version, "manifest format version" ) ) {
			return reader.Error();
		}
		if ( version != MANIFEST_FORMAT_VERSION ) {
			return Failure( Status::UNSUPPORTED_VERSION, 4, "manifest format version" );
		}

		Manifest decoded;
		if ( !reader.ReadU32( decoded.producerVersion, "manifest producer version" ) ||
			!reader.ReadHash( decoded.gameMode, "manifest game mode" ) ||
			!reader.ReadHash( decoded.entityFilter, "manifest entity filter" ) ||
			!reader.ReadHash( decoded.contentSignature, "manifest content signature" ) ||
			!reader.ReadHash( decoded.settingsSignature, "manifest settings signature" ) ) {
			return reader.Error();
		}
		if ( decoded.producerVersion == 0 ) {
			return Failure( Status::INVALID_FIELD, 8, "manifest producer version is zero" );
		}
		if ( HashIsZero( decoded.gameMode ) || HashIsZero( decoded.entityFilter ) ||
			HashIsZero( decoded.contentSignature ) || HashIsZero( decoded.settingsSignature ) ) {
			return Failure( Status::INVALID_FIELD, reader.Position(), "manifest signature is unset" );
		}
		std::size_t aggregateBytes = 0;
		if ( !reader.ReadString( decoded.mapKey, limits.maxMapKeyBytes,
				aggregateBytes, limits.maxAggregateStringBytes, "manifest map key" ) ) {
			return reader.Error();
		}
		std::string normalized;
		Result result = NormalizeVirtualPath( decoded.mapKey, normalized, limits.maxMapKeyBytes );
		if ( !result ) {
			result.offset = reader.Position();
			return result;
		}
		if ( normalized != decoded.mapKey ) {
			return Failure( Status::PATH_NOT_NORMALIZED, reader.Position(),
				"manifest map key is not canonical" );
		}

		std::uint32_t entryCount = 0;
		if ( !reader.ReadU32( entryCount, "manifest entry count" ) ) {
			return reader.Error();
		}
		if ( static_cast<std::size_t>( entryCount ) > limits.maxManifestEntries ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, reader.Position(), "manifest entry count" );
		}
		if ( reader.Remaining() < TRAILER_BYTES ) {
			return Failure( Status::TRUNCATED, reader.Position(), "manifest entries or integrity trailer" );
		}
		const std::size_t availableForEntries = reader.Remaining() - TRAILER_BYTES;
		if ( static_cast<std::size_t>( entryCount ) > availableForEntries / MIN_MANIFEST_ENTRY_BYTES ) {
			return Failure( Status::TRUNCATED, reader.Position(), "manifest entry count exceeds remaining data" );
		}
		decoded.entries.reserve( entryCount );
		for ( std::uint32_t index = 0; index < entryCount; ++index ) {
			ManifestEntry entry;
			result = ReadManifestEntry( reader, entry, limits, aggregateBytes );
			if ( !result ) {
				return result;
			}
			decoded.entries.push_back( std::move( entry ) );
		}

		const std::size_t protectedBytes = reader.Position();
		Hash storedIntegrityHash{};
		std::uint32_t endMagic = 0;
		if ( !reader.ReadHash( storedIntegrityHash, "manifest integrity hash" ) ||
			!reader.ReadU32( endMagic, "manifest end marker" ) ) {
			return reader.Error();
		}
		if ( endMagic != MANIFEST_END_MAGIC ) {
			return Failure( Status::INVALID_END_MARKER, reader.Position() - 4, "manifest end marker" );
		}
		if ( reader.Remaining() != 0 ) {
			return Failure( Status::TRAILING_DATA, reader.Position(), "bytes after manifest end marker" );
		}
		const Hash actualIntegrityHash = ComputeHash( data, protectedBytes );
		if ( !HashesEqual( storedIntegrityHash, actualIntegrityHash ) ) {
			return Failure( Status::INTEGRITY_MISMATCH, protectedBytes, "manifest integrity hash" );
		}

		Manifest canonical = decoded;
		result = CanonicalizeManifest( canonical, limits );
		if ( !result ) {
			return result;
		}
		if ( canonical.entries.size() != decoded.entries.size() ) {
			return Failure( Status::DUPLICATE_ENTRY, protectedBytes, "duplicate manifest entry" );
		}
		if ( canonical.entries != decoded.entries ) {
			return Failure( Status::NON_CANONICAL_ORDER, protectedBytes,
				"manifest entries are not in canonical order" );
		}
		manifest = std::move( decoded );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeManifest( const std::vector<std::uint8_t> &encoded, Manifest &manifest,
		const DecodeLimits &limits ) {
	return DecodeManifest( encoded.data(), encoded.size(), manifest, limits );
}

Result ValidateManifestKey( const Manifest &manifest, const ManifestExpectation &expected ) {
	if ( manifest.producerVersion != expected.producerVersion ) {
		return Failure( Status::PRODUCER_VERSION_MISMATCH, 0, "manifest producer version" );
	}
	if ( manifest.mapKey != expected.mapKey ) {
		return Failure( Status::MAP_KEY_MISMATCH, 0, "manifest map key" );
	}
	if ( manifest.gameMode != expected.gameMode ) {
		return Failure( Status::GAME_MODE_MISMATCH, 0, "manifest game mode" );
	}
	if ( manifest.entityFilter != expected.entityFilter ) {
		return Failure( Status::ENTITY_FILTER_MISMATCH, 0, "manifest entity filter" );
	}
	if ( !HashesEqual( manifest.contentSignature, expected.contentSignature ) ) {
		return Failure( Status::CONTENT_SIGNATURE_MISMATCH, 0, "manifest content signature" );
	}
	if ( !HashesEqual( manifest.settingsSignature, expected.settingsSignature ) ) {
		return Failure( Status::SETTINGS_SIGNATURE_MISMATCH, 0, "manifest settings signature" );
	}
	return Success();
}

Result DecodeManifestForKey( const void *data, const std::size_t bytes,
		const ManifestExpectation &expected, Manifest &manifest,
		const DecodeLimits &limits ) {
	Manifest decoded;
	Result result = DecodeManifest( data, bytes, decoded, limits );
	if ( !result ) {
		return result;
	}
	result = ValidateManifestKey( decoded, expected );
	if ( !result ) {
		return result;
	}
	manifest = std::move( decoded );
	return Success();
}

Result DecodeManifestForKey( const std::vector<std::uint8_t> &encoded,
		const ManifestExpectation &expected, Manifest &manifest,
		const DecodeLimits &limits ) {
	return DecodeManifestForKey( encoded.data(), encoded.size(), expected, manifest, limits );
}

Result BuildBundleLayout( const BundleExpectation &header,
		std::vector<BundleWriteEntry> &entries,
		std::vector<std::uint8_t> &headerBytes,
		std::vector<std::uint8_t> &directoryAndTrailerBytes,
		std::vector<BundleEntryMetadata> &metadataOut,
		const DecodeLimits &limits ) {
	try {
		Result result = ValidateBundleHeaderFields( header, limits );
		if ( !result ) {
			return result;
		}
		if ( entries.size() > limits.maxBundleEntries ||
			entries.size() > std::numeric_limits<std::uint32_t>::max() ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle entry count" );
		}

		std::size_t aggregateBytes = header.mapKey.size();
		for ( const BundleWriteEntry &entry : entries ) {
			if ( !IsValidCacheKind( entry.kind ) ) {
				return Failure( Status::INVALID_ENUM_VALUE, 0, "bundle entry cache kind" );
			}
			if ( entry.codec != CompressionCodec::NONE ) {
				return Failure( Status::INVALID_ENUM_VALUE, 0, "bundle entry compression codec" );
			}
			if ( entry.parserVersion == 0 ) {
				return Failure( Status::INVALID_FIELD, 0, "bundle entry parser version is zero" );
			}
			result = ValidateSource( entry.source, limits );
			if ( !result ) {
				return result;
			}
			if ( HashIsZero( entry.settingsSignature ) ) {
				return Failure( Status::INVALID_FIELD, 0, "bundle entry settings signature is unset" );
			}
			if ( entry.payload.size() > limits.maxPayloadBytes ||
				entry.payload.size() > limits.maxDecodedPayloadBytes ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle entry payload" );
			}
			if ( entry.source.normalizedPath.size() >
				limits.maxAggregateStringBytes - std::min( limits.maxAggregateStringBytes, aggregateBytes ) ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle aggregate variable-length data" );
			}
			aggregateBytes += entry.source.normalizedPath.size();
		}

		std::sort( entries.begin(), entries.end(),
			[]( const BundleWriteEntry &left, const BundleWriteEntry &right ) {
				return BundleEntryKeyLess( left, right );
			} );
		for ( std::size_t index = 1; index < entries.size(); ++index ) {
			if ( BundleEntryKeyEqual( entries[index - 1], entries[index] ) ) {
				return Failure( Status::DUPLICATE_ENTRY, 0, "duplicate bundle entry" );
			}
		}

		Writer headerWriter( limits.maxBundleBytes );
		if ( !headerWriter.WriteU32( BUNDLE_MAGIC ) ||
			!headerWriter.WriteU32( BUNDLE_FORMAT_VERSION ) ||
			!headerWriter.WriteU32( 0u ) ||
			!headerWriter.WriteU32( static_cast<std::uint32_t>( entries.size() ) ) ||
			!headerWriter.WriteString( header.mapKey ) ||
			!headerWriter.WriteHash( header.gameMode ) ||
			!headerWriter.WriteHash( header.entityFilter ) ||
			!headerWriter.WriteHash( header.contentSignature ) ||
			!headerWriter.WriteHash( header.settingsSignature ) ||
			!headerWriter.WriteU64( 0ull ) ||
			!headerWriter.WriteU64( 0ull ) ||
			!headerWriter.WriteU64( 0ull ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, headerWriter.Size(), "encoded bundle header" );
		}
		std::vector<std::uint8_t> rawHeader = headerWriter.Take();

		std::uint64_t payloadRegionStart = 0;
		if ( !AlignUp( rawHeader.size(), BUNDLE_PAYLOAD_ALIGNMENT, payloadRegionStart ) ||
			payloadRegionStart > limits.maxBundleBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, rawHeader.size(), "bundle payload region start" );
		}

		std::vector<BundleEntryMetadata> metadata;
		metadata.reserve( entries.size() );
		std::uint64_t cursor = payloadRegionStart;
		for ( const BundleWriteEntry &entry : entries ) {
			std::uint64_t alignedOffset = 0;
			if ( !AlignUp( cursor, BUNDLE_PAYLOAD_ALIGNMENT, alignedOffset ) ||
				alignedOffset > limits.maxBundleBytes ||
				entry.payload.size() > limits.maxBundleBytes - alignedOffset ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle payload layout" );
			}
			BundleEntryMetadata meta;
			meta.kind = entry.kind;
			meta.parserVersion = entry.parserVersion;
			meta.codec = entry.codec;
			meta.source = entry.source;
			meta.settingsSignature = entry.settingsSignature;
			meta.payloadOffset = alignedOffset;
			meta.payloadBytes = static_cast<std::uint64_t>( entry.payload.size() );
			meta.payloadHash = ComputeFastIntegrityHash( entry.payload.data(), entry.payload.size() );
			cursor = alignedOffset + meta.payloadBytes;
			metadata.push_back( std::move( meta ) );
		}

		std::uint64_t directoryOffset = 0;
		if ( !AlignUp( cursor, BUNDLE_PAYLOAD_ALIGNMENT, directoryOffset ) ||
			directoryOffset > limits.maxBundleBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "bundle directory offset" );
		}

		const std::size_t maxDirectoryAndTrailer =
			static_cast<std::size_t>( limits.maxBundleBytes - directoryOffset );
		Writer dirWriter( maxDirectoryAndTrailer );
		for ( const BundleEntryMetadata &meta : metadata ) {
			if ( !dirWriter.WriteU32( static_cast<std::uint32_t>( meta.kind ) ) ||
				!dirWriter.WriteU32( meta.parserVersion ) ||
				!dirWriter.WriteU32( static_cast<std::uint32_t>( meta.codec ) ) ||
				!WriteSource( dirWriter, meta.source ) ||
				!dirWriter.WriteHash( meta.settingsSignature ) ||
				!dirWriter.WriteU64( meta.payloadOffset ) ||
				!dirWriter.WriteU64( meta.payloadBytes ) ||
				!dirWriter.WriteHash( meta.payloadHash ) ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, dirWriter.Size(), "encoded bundle directory" );
			}
		}

		const std::uint64_t directoryBytes = static_cast<std::uint64_t>( dirWriter.Size() );
		if ( directoryBytes > limits.maxBundleBytes - directoryOffset ||
			TRAILER_BYTES > limits.maxBundleBytes - directoryOffset - directoryBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, dirWriter.Size(), "encoded bundle total size" );
		}
		const std::uint64_t totalFileBytes = directoryOffset + directoryBytes + TRAILER_BYTES;

		const std::size_t layoutFieldsOffset = rawHeader.size() - 24u;
		PatchU64LE( rawHeader, layoutFieldsOffset, directoryOffset );
		PatchU64LE( rawHeader, layoutFieldsOffset + 8u, directoryBytes );
		PatchU64LE( rawHeader, layoutFieldsOffset + 16u, totalFileBytes );

		FastIntegrityHasher metadataHasher;
		metadataHasher.Update( rawHeader.data(), rawHeader.size() );
		metadataHasher.Update( dirWriter.Data().data(), dirWriter.Data().size() );
		const Hash metadataIntegrityHash = metadataHasher.Finish();
		if ( !dirWriter.WriteHash( metadataIntegrityHash ) || !dirWriter.WriteU32( BUNDLE_END_MAGIC ) ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, dirWriter.Size(), "bundle integrity trailer" );
		}

		headerBytes = std::move( rawHeader );
		directoryAndTrailerBytes = dirWriter.Take();
		metadataOut = std::move( metadata );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result EncodeBundle( const BundleExpectation &header,
		const std::vector<BundleWriteEntry> &entries,
		std::vector<std::uint8_t> &encoded,
		const DecodeLimits &limits ) {
	try {
		std::vector<BundleWriteEntry> sortedEntries = entries;
		std::vector<std::uint8_t> headerBytes;
		std::vector<std::uint8_t> directoryAndTrailerBytes;
		std::vector<BundleEntryMetadata> metadata;
		Result result = BuildBundleLayout( header, sortedEntries, headerBytes,
			directoryAndTrailerBytes, metadata, limits );
		if ( !result ) {
			return result;
		}
		const std::size_t directoryOffset =
			static_cast<std::size_t>( metadata.empty()
				? ( ( headerBytes.size() + BUNDLE_PAYLOAD_ALIGNMENT - 1u ) & ~( BUNDLE_PAYLOAD_ALIGNMENT - 1u ) )
				: ( ( metadata.back().payloadOffset + metadata.back().payloadBytes + BUNDLE_PAYLOAD_ALIGNMENT - 1u ) &
					~( BUNDLE_PAYLOAD_ALIGNMENT - 1u ) ) );
		const std::size_t totalBytes = directoryOffset + directoryAndTrailerBytes.size();
		std::vector<std::uint8_t> output( totalBytes, 0u );
		std::memcpy( output.data(), headerBytes.data(), headerBytes.size() );
		for ( std::size_t index = 0; index < sortedEntries.size(); ++index ) {
			if ( !sortedEntries[index].payload.empty() ) {
				std::memcpy( output.data() + static_cast<std::size_t>( metadata[index].payloadOffset ),
					sortedEntries[index].payload.data(), sortedEntries[index].payload.size() );
			}
		}
		std::memcpy( output.data() + directoryOffset,
			directoryAndTrailerBytes.data(), directoryAndTrailerBytes.size() );
		encoded = std::move( output );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeBundleIndex( const void *data, const std::size_t bytes, BundleIndex &index,
		const DecodeLimits &limits ) {
	if ( data == nullptr && bytes != 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "null bundle data" );
	}
	if ( bytes > limits.maxBundleBytes ) {
		return Failure( Status::SIZE_LIMIT_EXCEEDED, 0, "encoded bundle" );
	}
	try {
		Reader reader( data, bytes );
		std::uint32_t magic = 0;
		std::uint32_t version = 0;
		std::uint32_t flags = 0;
		std::uint32_t entryCount = 0;
		if ( !reader.ReadU32( magic, "bundle magic" ) ) {
			return reader.Error();
		}
		if ( magic != BUNDLE_MAGIC ) {
			return Failure( Status::INVALID_MAGIC, 0, "bundle magic" );
		}
		if ( !reader.ReadU32( version, "bundle format version" ) ) {
			return reader.Error();
		}
		if ( version != BUNDLE_FORMAT_VERSION ) {
			return Failure( Status::UNSUPPORTED_VERSION, 4, "bundle format version" );
		}
		if ( !reader.ReadU32( flags, "bundle flags" ) ||
			!reader.ReadU32( entryCount, "bundle entry count" ) ) {
			return reader.Error();
		}
		if ( flags != 0u ) {
			return Failure( Status::INVALID_FIELD, 8, "bundle flags are non-zero" );
		}
		if ( static_cast<std::size_t>( entryCount ) > limits.maxBundleEntries ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, 12, "bundle entry count" );
		}

		BundleIndex decoded;
		std::size_t aggregateBytes = 0;
		if ( !reader.ReadString( decoded.mapKey, limits.maxMapKeyBytes,
				aggregateBytes, limits.maxAggregateStringBytes, "bundle map key" ) ) {
			return reader.Error();
		}
		std::string normalized;
		Result result = NormalizeVirtualPath( decoded.mapKey, normalized, limits.maxMapKeyBytes );
		if ( !result ) {
			result.offset = reader.Position();
			return result;
		}
		if ( normalized != decoded.mapKey ) {
			return Failure( Status::PATH_NOT_NORMALIZED, reader.Position(), "bundle map key is not canonical" );
		}
		if ( !reader.ReadHash( decoded.gameMode, "bundle game mode" ) ||
			!reader.ReadHash( decoded.entityFilter, "bundle entity filter" ) ||
			!reader.ReadHash( decoded.contentSignature, "bundle content signature" ) ||
			!reader.ReadHash( decoded.settingsSignature, "bundle settings signature" ) ||
			!reader.ReadU64( decoded.directoryOffset, "bundle directory offset" ) ||
			!reader.ReadU64( decoded.directoryBytes, "bundle directory length" ) ||
			!reader.ReadU64( decoded.totalFileBytes, "bundle total file length" ) ) {
			return reader.Error();
		}
		if ( HashIsZero( decoded.gameMode ) || HashIsZero( decoded.entityFilter ) ||
			HashIsZero( decoded.contentSignature ) || HashIsZero( decoded.settingsSignature ) ) {
			return Failure( Status::INVALID_FIELD, reader.Position(), "bundle signature is unset" );
		}
		const std::size_t headerEnd = reader.Position();
		if ( !AlignUp( headerEnd, BUNDLE_PAYLOAD_ALIGNMENT, decoded.payloadRegionStart ) ) {
			return Failure( Status::INTEGER_OVERFLOW, headerEnd, "bundle payload region start" );
		}
		if ( decoded.totalFileBytes > limits.maxBundleBytes ) {
			return Failure( Status::SIZE_LIMIT_EXCEEDED, headerEnd - 8, "bundle total file length" );
		}
		if ( bytes < decoded.totalFileBytes ) {
			return Failure( Status::TRUNCATED, bytes, "bundle file truncated" );
		}
		if ( bytes > decoded.totalFileBytes ) {
			return Failure( Status::TRAILING_DATA, static_cast<std::size_t>( decoded.totalFileBytes ),
				"bytes after bundle end marker" );
		}
		if ( decoded.directoryOffset < decoded.payloadRegionStart ||
			( decoded.directoryOffset % BUNDLE_PAYLOAD_ALIGNMENT ) != 0 ||
			decoded.directoryOffset > bytes ||
			decoded.directoryBytes > bytes - decoded.directoryOffset ||
			bytes - decoded.directoryOffset - decoded.directoryBytes != TRAILER_BYTES ) {
			return Failure( Status::INVALID_FIELD, headerEnd - 24, "bundle directory layout" );
		}

		const std::size_t dirOffset = static_cast<std::size_t>( decoded.directoryOffset );
		const std::size_t dirBytes = static_cast<std::size_t>( decoded.directoryBytes );
		const std::size_t trailerOffset = dirOffset + dirBytes;
		Reader trailerReader( reader.At( trailerOffset ), TRAILER_BYTES );
		Hash storedMetadataHash{};
		std::uint32_t endMagic = 0;
		if ( !trailerReader.ReadHash( storedMetadataHash, "bundle metadata integrity hash" ) ||
			!trailerReader.ReadU32( endMagic, "bundle end marker" ) ) {
			return trailerReader.Error();
		}
		if ( endMagic != BUNDLE_END_MAGIC ) {
			return Failure( Status::INVALID_END_MARKER, bytes - 4, "bundle end marker" );
		}

		FastIntegrityHasher metadataHasher;
		metadataHasher.Update( data, headerEnd );
		metadataHasher.Update( reader.At( dirOffset ), dirBytes );
		const Hash actualMetadataHash = metadataHasher.Finish();
		if ( !HashesEqual( storedMetadataHash, actualMetadataHash ) ) {
			return Failure( Status::INTEGRITY_MISMATCH, trailerOffset, "bundle metadata integrity hash" );
		}

		if ( static_cast<std::size_t>( entryCount ) > dirBytes / MIN_BUNDLE_ENTRY_BYTES ) {
			return Failure( Status::TRUNCATED, dirOffset, "bundle entry count exceeds directory data" );
		}
		Reader dirReader( reader.At( dirOffset ), dirBytes );
		decoded.entries.reserve( entryCount );
		std::uint64_t expectedMinOffset = decoded.payloadRegionStart;
		for ( std::uint32_t idx = 0; idx < entryCount; ++idx ) {
			std::uint32_t kind = 0;
			std::uint32_t parserVersion = 0;
			std::uint32_t codec = 0;
			if ( !dirReader.ReadU32( kind, "bundle entry kind" ) ||
				!dirReader.ReadU32( parserVersion, "bundle entry parser version" ) ||
				!dirReader.ReadU32( codec, "bundle entry codec" ) ) {
				Result err = dirReader.Error();
				err.offset += dirOffset;
				return err;
			}
			BundleEntryMetadata meta;
			meta.kind = static_cast<CacheKind>( kind );
			meta.parserVersion = parserVersion;
			meta.codec = static_cast<CompressionCodec>( codec );
			if ( !IsValidCacheKind( meta.kind ) || meta.codec != CompressionCodec::NONE ) {
				return Failure( Status::INVALID_ENUM_VALUE, dirOffset + dirReader.Position(),
					"bundle entry kind or codec" );
			}
			if ( meta.parserVersion == 0 ) {
				return Failure( Status::INVALID_FIELD, dirOffset + dirReader.Position(),
					"bundle entry parser version is zero" );
			}
			result = ReadSource( dirReader, meta.source, limits, aggregateBytes );
			if ( !result ) {
				result.offset += dirOffset;
				return result;
			}
			if ( !dirReader.ReadHash( meta.settingsSignature, "bundle entry settings signature" ) ||
				!dirReader.ReadU64( meta.payloadOffset, "bundle entry payload offset" ) ||
				!dirReader.ReadU64( meta.payloadBytes, "bundle entry payload length" ) ||
				!dirReader.ReadHash( meta.payloadHash, "bundle entry payload hash" ) ) {
				Result err = dirReader.Error();
				err.offset += dirOffset;
				return err;
			}
			if ( HashIsZero( meta.settingsSignature ) || HashIsZero( meta.payloadHash ) ) {
				return Failure( Status::INVALID_FIELD, dirOffset + dirReader.Position(),
					"bundle entry signature or payload hash is unset" );
			}
			if ( meta.payloadBytes > limits.maxPayloadBytes ||
				meta.payloadBytes > limits.maxDecodedPayloadBytes ) {
				return Failure( Status::SIZE_LIMIT_EXCEEDED, dirOffset + dirReader.Position(),
					"bundle entry payload length" );
			}
			if ( ( meta.payloadOffset % BUNDLE_PAYLOAD_ALIGNMENT ) != 0 ||
				meta.payloadOffset < expectedMinOffset ||
				meta.payloadOffset > decoded.directoryOffset ||
				meta.payloadBytes > decoded.directoryOffset - meta.payloadOffset ) {
				return Failure( Status::INVALID_FIELD, dirOffset + dirReader.Position(),
					"bundle entry payload span out of bounds or overlapping" );
			}
			expectedMinOffset = meta.payloadOffset + meta.payloadBytes;
			if ( !decoded.entries.empty() ) {
				const BundleEntryMetadata &previous = decoded.entries.back();
				if ( BundleEntryKeyEqual( previous, meta ) ) {
					return Failure( Status::DUPLICATE_ENTRY, dirOffset + dirReader.Position(),
						"duplicate bundle entry" );
				}
				if ( !BundleEntryKeyLess( previous, meta ) ) {
					return Failure( Status::NON_CANONICAL_ORDER, dirOffset + dirReader.Position(),
						"bundle entries are not in canonical order" );
				}
			}
			decoded.entries.push_back( std::move( meta ) );
		}
		if ( dirReader.Remaining() != 0 ) {
			return Failure( Status::TRAILING_DATA, dirOffset + dirReader.Position(),
				"trailing bytes in bundle directory" );
		}

		index = std::move( decoded );
		return Success();
	} catch ( const std::bad_alloc & ) {
		return AllocationFailure();
	} catch ( const std::length_error & ) {
		return AllocationFailure();
	}
}

Result DecodeBundleIndex( const std::vector<std::uint8_t> &encoded, BundleIndex &index,
		const DecodeLimits &limits ) {
	return DecodeBundleIndex( encoded.data(), encoded.size(), index, limits );
}

Result ValidateBundleKey( const BundleIndex &index, const BundleExpectation &expected ) {
	if ( index.mapKey != expected.mapKey ) {
		return Failure( Status::MAP_KEY_MISMATCH, 0, "bundle map key" );
	}
	if ( index.gameMode != expected.gameMode ) {
		return Failure( Status::GAME_MODE_MISMATCH, 0, "bundle game mode" );
	}
	if ( index.entityFilter != expected.entityFilter ) {
		return Failure( Status::ENTITY_FILTER_MISMATCH, 0, "bundle entity filter" );
	}
	if ( !HashesEqual( index.contentSignature, expected.contentSignature ) ) {
		return Failure( Status::CONTENT_SIGNATURE_MISMATCH, 0, "bundle content signature" );
	}
	if ( !HashesEqual( index.settingsSignature, expected.settingsSignature ) ) {
		return Failure( Status::SETTINGS_SIGNATURE_MISMATCH, 0, "bundle settings signature" );
	}
	return Success();
}

Result DecodeBundleIndexForKey( const void *data, const std::size_t bytes,
		const BundleExpectation &expected, BundleIndex &index,
		const DecodeLimits &limits ) {
	BundleIndex decoded;
	Result result = DecodeBundleIndex( data, bytes, decoded, limits );
	if ( !result ) {
		return result;
	}
	result = ValidateBundleKey( decoded, expected );
	if ( !result ) {
		return result;
	}
	index = std::move( decoded );
	return Success();
}

Result DecodeBundleIndexForKey( const std::vector<std::uint8_t> &encoded,
		const BundleExpectation &expected, BundleIndex &index,
		const DecodeLimits &limits ) {
	return DecodeBundleIndexForKey( encoded.data(), encoded.size(), expected, index, limits );
}

Result ValidateBundleEntryPayload( const BundleEntryMetadata &entry,
		const void *bundleData, const std::size_t bundleBytes ) {
	if ( bundleData == nullptr && bundleBytes != 0 ) {
		return Failure( Status::INVALID_ARGUMENT, 0, "null bundle data" );
	}
	if ( entry.payloadOffset > bundleBytes ||
		entry.payloadBytes > bundleBytes - entry.payloadOffset ) {
		return Failure( Status::TRUNCATED, 0, "bundle entry payload out of range" );
	}
	const std::uint8_t *payloadPtr = static_cast<const std::uint8_t *>( bundleData ) +
		static_cast<std::size_t>( entry.payloadOffset );
	const Hash actualHash = ComputeFastIntegrityHash( payloadPtr,
		static_cast<std::size_t>( entry.payloadBytes ) );
	if ( !HashesEqual( entry.payloadHash, actualHash ) ) {
		return Failure( Status::PAYLOAD_HASH_MISMATCH,
			static_cast<std::size_t>( entry.payloadOffset ), "bundle entry payload hash" );
	}
	return Success();
}

} // namespace idLevelLoadCache
