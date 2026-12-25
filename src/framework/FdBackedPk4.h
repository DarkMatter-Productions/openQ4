// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef __FDBACKEDPK4_H__
#define __FDBACKEDPK4_H__

#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if defined( _WIN32 )
#  include <io.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace openq4::fd_pk4 {

// Environment variable passed by the Android host when mounting verified
// read-only SAF document-tree PK4 archives in place without copying.
// Format: "<name>=<fd>:<offset>:<length>;<name>=<fd>:<offset>:<length>"
inline constexpr const char *kEnvVar = "OPENQ4_ANDROID_SAF_PK4_FDS";
inline constexpr size_t kMaxEntries = 128u;
inline constexpr size_t kMaxNameLength = 128u;
inline constexpr uint64_t kMinZipBytes = 22u;

struct Entry {
	std::string	name;
	int			fd = -1;
	uint64_t	offset = 0;
	uint64_t	length = 0;
};

inline std::string ToLowerAscii( std::string_view value ) {
	std::string out;
	out.reserve( value.size() );
	for ( char ch : value ) {
		const unsigned char uc = static_cast<unsigned char>( ch );
		out.push_back( static_cast<char>( ( uc >= 'A' && uc <= 'Z' ) ? ( uc - 'A' + 'a' ) : uc ) );
	}
	return out;
}

inline bool ValidateArchiveName( std::string_view name ) {
	if ( name.empty() || name.size() > kMaxNameLength ) {
		return false;
	}
	if ( name.front() == '.' || name.front() == ' ' || name.back() == ' ' ) {
		return false;
	}
	for ( char ch : name ) {
		const unsigned char uc = static_cast<unsigned char>( ch );
		if ( uc < 0x20u || uc == 0x7fu || ch == '/' || ch == '\\' || ch == ':' || ch == ';' || ch == '=' ) {
			return false;
		}
	}
	if ( name.find( ".." ) != std::string_view::npos ) {
		return false;
	}
	const std::string lower = ToLowerAscii( name );
	return lower.size() > 4u && lower.compare( lower.size() - 4u, 4u, ".pk4" ) == 0;
}

inline bool ParseUnsignedDecimal( std::string_view token, uint64_t &out ) {
	out = 0;
	if ( token.empty() ) {
		return false;
	}
	uint64_t value = 0;
	for ( char ch : token ) {
		if ( ch < '0' || ch > '9' ) {
			return false;
		}
		const uint64_t digit = static_cast<uint64_t>( ch - '0' );
		if ( value > ( ( std::numeric_limits<uint64_t>::max )() - digit ) / 10u ) {
			return false;
		}
		value = value * 10u + digit;
	}
	out = value;
	return true;
}

inline bool ParseSpec( const char *spec, std::vector<Entry> &out, std::string *errorOut = nullptr ) {
	out.clear();
	if ( errorOut != nullptr ) {
		errorOut->clear();
	}
	if ( spec == nullptr || spec[0] == '\0' ) {
		return true;
	}

	const std::string_view view( spec );
	std::unordered_set<std::string> seenNames;
	std::unordered_set<int> seenFds;
	size_t pos = 0;
	while ( pos < view.size() ) {
		const size_t next = view.find( ';', pos );
		const std::string_view item = ( next == std::string_view::npos )
			? view.substr( pos )
			: view.substr( pos, next - pos );
		if ( item.empty() ) {
			if ( errorOut != nullptr ) {
				*errorOut = "empty FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}
		if ( out.size() >= kMaxEntries ) {
			if ( errorOut != nullptr ) {
				*errorOut = "FD-backed PK4 entry count exceeds limit";
			}
			out.clear();
			return false;
		}

		const size_t eq = item.find( '=' );
		if ( eq == std::string_view::npos ) {
			if ( errorOut != nullptr ) {
				*errorOut = "missing '=' in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}
		const std::string_view name = item.substr( 0, eq );
		if ( !ValidateArchiveName( name ) ) {
			if ( errorOut != nullptr ) {
				*errorOut = "invalid archive name in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}

		const std::string_view coords = item.substr( eq + 1u );
		const size_t colon1 = coords.find( ':' );
		const size_t colon2 = ( colon1 == std::string_view::npos )
			? std::string_view::npos
			: coords.find( ':', colon1 + 1u );
		if ( colon1 == std::string_view::npos || colon2 == std::string_view::npos ||
			 coords.find( ':', colon2 + 1u ) != std::string_view::npos ) {
			if ( errorOut != nullptr ) {
				*errorOut = "invalid fd:offset:length syntax in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}

		uint64_t fdVal = 0;
		uint64_t offset = 0;
		uint64_t length = 0;
		if ( !ParseUnsignedDecimal( coords.substr( 0, colon1 ), fdVal ) ||
			 !ParseUnsignedDecimal( coords.substr( colon1 + 1u, colon2 - colon1 - 1u ), offset ) ||
			 !ParseUnsignedDecimal( coords.substr( colon2 + 1u ), length ) ) {
			if ( errorOut != nullptr ) {
				*errorOut = "invalid numeric field in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}
		if ( fdVal > static_cast<uint64_t>( ( std::numeric_limits<int>::max )() ) ) {
			if ( errorOut != nullptr ) {
				*errorOut = "descriptor out of range in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}
		if ( length < kMinZipBytes ||
			 offset > static_cast<uint64_t>( ( std::numeric_limits<int64_t>::max )() ) ||
			 length > static_cast<uint64_t>( ( std::numeric_limits<int64_t>::max )() ) - offset ) {
			if ( errorOut != nullptr ) {
				*errorOut = "slice offset/length out of range in FD-backed PK4 entry";
			}
			out.clear();
			return false;
		}

		const std::string lower = ToLowerAscii( name );
		if ( !seenNames.insert( lower ).second ) {
			if ( errorOut != nullptr ) {
				*errorOut = "duplicate archive name in FD-backed PK4 spec";
			}
			out.clear();
			return false;
		}
		const int fd = static_cast<int>( fdVal );
		if ( !seenFds.insert( fd ).second ) {
			if ( errorOut != nullptr ) {
				*errorOut = "duplicate file descriptor in FD-backed PK4 spec";
			}
			out.clear();
			return false;
		}

		Entry entry;
		entry.name.assign( name.data(), name.size() );
		entry.fd = fd;
		entry.offset = offset;
		entry.length = length;
		out.push_back( std::move( entry ) );

		if ( next == std::string_view::npos ) {
			break;
		}
		pos = next + 1u;
		if ( pos == view.size() ) {
			if ( errorOut != nullptr ) {
				*errorOut = "trailing separator in FD-backed PK4 spec";
			}
			out.clear();
			return false;
		}
	}
	return true;
}

inline int DupFd( int fd ) {
	if ( fd < 0 ) {
		return -1;
	}
#if defined( _WIN32 )
	return _dup( fd );
#elif defined( F_DUPFD_CLOEXEC )
	return fcntl( fd, F_DUPFD_CLOEXEC, 0 );
#else
	return dup( fd );
#endif
}

inline void CloseFd( int fd ) {
	if ( fd < 0 ) {
		return;
	}
#if defined( _WIN32 )
	_close( fd );
#else
	close( fd );
#endif
}

inline bool ProbeSeekableRegularFd( int fd, uint64_t offset, uint64_t length, uint64_t *actualSizeOut = nullptr ) {
	if ( actualSizeOut != nullptr ) {
		*actualSizeOut = 0;
	}
	if ( fd < 0 || length < kMinZipBytes ||
		 offset > static_cast<uint64_t>( ( std::numeric_limits<int64_t>::max )() ) ||
		 length > static_cast<uint64_t>( ( std::numeric_limits<int64_t>::max )() ) - offset ) {
		return false;
	}
#if defined( _WIN32 )
	struct _stat64 st = {};
	if ( _fstat64( fd, &st ) != 0 ) {
		return false;
	}
	if ( ( st.st_mode & _S_IFREG ) == 0 || st.st_size < 0 ) {
		return false;
	}
	const uint64_t fileSize = static_cast<uint64_t>( st.st_size );
	if ( _lseeki64( fd, 0, SEEK_CUR ) < 0 ) {
		return false;
	}
#else
	struct stat st = {};
	if ( fstat( fd, &st ) != 0 ) {
		return false;
	}
	if ( !S_ISREG( st.st_mode ) || st.st_size < 0 ) {
		return false;
	}
	const uint64_t fileSize = static_cast<uint64_t>( st.st_size );
	if ( lseek( fd, 0, SEEK_CUR ) < 0 ) {
		return false;
	}
#endif
	if ( offset > fileSize || length > fileSize - offset ) {
		return false;
	}
	if ( actualSizeOut != nullptr ) {
		*actualSizeOut = fileSize;
	}
	return true;
}

} // namespace openq4::fd_pk4

#endif /* !__FDBACKEDPK4_H__ */
