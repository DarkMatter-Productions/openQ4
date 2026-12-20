//----------------------------------------------------------------
// MapCycle.cpp
//
// openQ4: shared structured multiplayer map cycle playlist.
//----------------------------------------------------------------

#if defined( MP_MAP_CYCLE_STANDALONE_TEST )
	#include "MapCycle.h"
	#include <stdio.h>
	#include <string.h>
#else
	#include "precompiled.h"
	#pragma hdrstop
	#include "MapCycle.h"
#endif

namespace {

static int CycleLower( int value ) {
	if ( value >= 'A' && value <= 'Z' ) {
		return value + ( 'a' - 'A' );
	}
	return value;
}

static bool CycleEquals( const char *lhs, const char *rhs ) {
	if ( lhs == NULL || rhs == NULL ) {
		return false;
	}
	while ( *lhs != '\0' && *rhs != '\0' ) {
		if ( CycleLower( static_cast<unsigned char>( *lhs ) ) !=
			CycleLower( static_cast<unsigned char>( *rhs ) ) ) {
			return false;
		}
		++lhs;
		++rhs;
	}
	return *lhs == *rhs;
}

static void CycleCopy( char *destination, int bytes, const char *source ) {
	int length = 0;
	if ( source != NULL ) {
		while ( length < bytes - 1 && source[ length ] != '\0' ) {
			destination[ length ] = source[ length ];
			++length;
		}
	}
	for ( int index = length; index < bytes; ++index ) {
		destination[ index ] = '\0';
	}
}

static uint32_t CycleNextRandom( uint32_t &state ) {
	if ( state == 0 ) {
		state = 0x9e3779b9u;
	}
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

static bool CycleIsReservedDeviceName( const char *slug ) {
	static const char *const reserved[] = {
		"con", "prn", "aux", "nul",
		"com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
		"lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
	};
	const int count = static_cast<int>( sizeof( reserved ) / sizeof( reserved[ 0 ] ) );
	for ( int i = 0; i < count; ++i ) {
		if ( CycleEquals( slug, reserved[ i ] ) ) {
			return true;
		}
	}
	return false;
}

static const int CYCLE_WORD_BYTES = 256;

class cycleReader {
public:
	cycleReader( const char *sourceText, int sourceLength ) :
		text( sourceText ), length( sourceLength ), cursor( 0 ), line( 1 ), failed( false ) {
		// Skip UTF-8 BOM if present.
		if ( length >= 3 &&
			static_cast<unsigned char>( text[ 0 ] ) == 0xEF &&
			static_cast<unsigned char>( text[ 1 ] ) == 0xBB &&
			static_cast<unsigned char>( text[ 2 ] ) == 0xBF ) {
			cursor = 3;
		}
	}

	bool Read( char word[ CYCLE_WORD_BYTES ], bool &quoted ) {
		quoted = false;
		word[ 0 ] = '\0';
		if ( failed || !SkipSpace() ) {
			return false;
		}
		const char first = text[ cursor ];
		if ( first == '{' || first == '}' ) {
			word[ 0 ] = first;
			word[ 1 ] = '\0';
			++cursor;
			return true;
		}
		int written = 0;
		if ( first == '"' ) {
			quoted = true;
			++cursor;
			while ( cursor < length && text[ cursor ] != '"' ) {
				if ( text[ cursor ] == '\n' || text[ cursor ] == '\r' || text[ cursor ] == '\0' ||
					written >= CYCLE_WORD_BYTES - 1 ) {
					failed = true;
					return false;
				}
				word[ written++ ] = text[ cursor++ ];
			}
			if ( cursor >= length ) {
				failed = true;
				return false;
			}
			++cursor;
			word[ written ] = '\0';
			return true;
		}
		while ( cursor < length ) {
			const char value = text[ cursor ];
			if ( value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\0' ||
				value == '{' || value == '}' || value == '"' ) {
				break;
			}
			if ( value == '/' && cursor + 1 < length &&
				( text[ cursor + 1 ] == '/' || text[ cursor + 1 ] == '*' ) ) {
				break;
			}
			if ( written >= CYCLE_WORD_BYTES - 1 ) {
				failed = true;
				return false;
			}
			word[ written++ ] = value;
			++cursor;
		}
		word[ written ] = '\0';
		return written > 0;
	}

	int Line( void ) const { return line; }
	bool Failed( void ) const { return failed; }

private:
	bool SkipSpace( void ) {
		while ( cursor < length ) {
			const char value = text[ cursor ];
			if ( value == '\n' ) {
				++line;
				++cursor;
			} else if ( value == ' ' || value == '\t' || value == '\r' ) {
				++cursor;
			} else if ( value == '\0' ) {
				cursor = length;
			} else if ( value == '/' && cursor + 1 < length && text[ cursor + 1 ] == '/' ) {
				while ( cursor < length && text[ cursor ] != '\n' ) {
					++cursor;
				}
			} else if ( value == '/' && cursor + 1 < length && text[ cursor + 1 ] == '*' ) {
				cursor += 2;
				const int openedAt = line;
				bool closed = false;
				while ( cursor < length ) {
					if ( text[ cursor ] == '\n' ) {
						++line;
					} else if ( text[ cursor ] == '*' && cursor + 1 < length && text[ cursor + 1 ] == '/' ) {
						cursor += 2;
						closed = true;
						break;
					}
					++cursor;
				}
				if ( !closed ) {
					line = openedAt;
					failed = true;
					return false;
				}
			} else {
				return true;
			}
		}
		return false;
	}

	const char *	text;
	int				length;
	int				cursor;
	int				line;
	bool			failed;
};

static bool CycleParseSignedInt( const char *word, int minimum, int maximum, int &value ) {
	if ( word == NULL || word[ 0 ] == '\0' ) {
		return false;
	}
	bool negative = false;
	const char *cursor = word;
	if ( *cursor == '-' ) {
		negative = true;
		++cursor;
		if ( *cursor == '\0' ) {
			return false;
		}
	}
	int result = 0;
	int digits = 0;
	for ( ; *cursor != '\0'; ++cursor ) {
		if ( *cursor < '0' || *cursor > '9' || ++digits > 6 ) {
			return false;
		}
		result = result * 10 + ( *cursor - '0' );
	}
	if ( negative ) {
		result = -result;
	}
	if ( result < minimum || result > maximum ) {
		return false;
	}
	value = result;
	return true;
}

static bool CycleFail( mpMapCycleReport &report, int line, const char *message, const char *detail = NULL ) {
	report.line = line;
	int written = 0;
	for ( const char *cursor = message; *cursor != '\0' && written < MP_MAPCYCLE_ERROR_BYTES - 1; ++cursor ) {
		report.error[ written++ ] = *cursor;
	}
	if ( detail != NULL ) {
		const char *const prefix = ": ";
		for ( const char *cursor = prefix; *cursor != '\0' && written < MP_MAPCYCLE_ERROR_BYTES - 1; ++cursor ) {
			report.error[ written++ ] = *cursor;
		}
		for ( const char *cursor = detail; *cursor != '\0' && written < MP_MAPCYCLE_ERROR_BYTES - 1; ++cursor ) {
			const unsigned char value = static_cast<unsigned char>( *cursor );
			report.error[ written++ ] = ( value >= 0x20 && value < 0x7f && value != '%' ) ? *cursor : '?';
		}
	}
	report.error[ written ] = '\0';
	return false;
}

class cycleWriter {
public:
	cycleWriter( char *buffer, int capacity ) : out( buffer ), cap( capacity ), pos( 0 ), overflowed( false ) {
		if ( out != NULL && cap > 0 ) {
			out[ 0 ] = '\0';
		} else {
			overflowed = true;
		}
	}

	void PutStr( const char *text ) {
		if ( overflowed || text == NULL ) {
			return;
		}
		for ( const char *cursor = text; *cursor != '\0'; ++cursor ) {
			if ( pos >= cap - 1 ) {
				overflowed = true;
				return;
			}
			out[ pos++ ] = *cursor;
		}
		out[ pos ] = '\0';
	}

	void PutQuoted( const char *text ) {
		PutStr( "\"" );
		if ( !overflowed && text != NULL ) {
			for ( const char *cursor = text; *cursor != '\0'; ++cursor ) {
				const unsigned char c = static_cast<unsigned char>( *cursor );
				if ( c < 0x20 || c == '"' || c == '\x7f' ) {
					continue;
				}
				if ( pos >= cap - 1 ) {
					overflowed = true;
					return;
				}
				out[ pos++ ] = *cursor;
			}
			out[ pos ] = '\0';
		}
		PutStr( "\"" );
	}

	void PutInt( int value ) {
		char num[ 24 ];
		int n = 0;
		unsigned int mag = 0;
		if ( value < 0 ) {
			PutStr( "-" );
			mag = static_cast<unsigned int>( -( value + 1 ) ) + 1u;
		} else {
			mag = static_cast<unsigned int>( value );
		}
		do {
			num[ n++ ] = static_cast<char>( '0' + ( mag % 10u ) );
			mag /= 10u;
		} while ( mag > 0u && n < static_cast<int>( sizeof( num ) ) - 1 );
		for ( int i = 0; i < n / 2; ++i ) {
			const char tmp = num[ i ];
			num[ i ] = num[ n - 1 - i ];
			num[ n - 1 - i ] = tmp;
		}
		num[ n ] = '\0';
		PutStr( num );
	}

	int Finish( void ) const {
		return overflowed ? -1 : pos;
	}

private:
	char *	out;
	int		cap;
	int		pos;
	bool	overflowed;
};

} // namespace

/*
===============================================================================

	mpMapCycleEntry

===============================================================================
*/

void mpMapCycleEntry::Clear( void ) {
	memset( this, 0, sizeof( *this ) );
	scoreLimit = -1;
	timeLimit = -1;
	minPlayers = 0;
	maxPlayers = 0;
	enabled = true;
	customSettingCount = 0;
}

bool mpMapCycleEntry::HasOverrides( void ) const {
	return gameType[ 0 ] != '\0' || preset[ 0 ] != '\0' ||
		scoreLimit >= 0 || timeLimit >= 0 ||
		minPlayers > 0 || maxPlayers > 0 ||
		customSettingCount > 0;
}

bool mpMapCycleEntry::SetCustomSetting( const char *key, const char *value ) {
	if ( key == NULL || value == NULL || key[ 0 ] == '\0' ||
		!mpMapCycle::IsSafeFieldText( key, MP_MAPCYCLE_KEY_BYTES ) ||
		!mpMapCycle::IsSafeFieldText( value, MP_MAPCYCLE_VALUE_BYTES ) ) {
		return false;
	}
	for ( int i = 0; i < customSettingCount; ++i ) {
		if ( CycleEquals( customSettings[ i ].key, key ) ) {
			CycleCopy( customSettings[ i ].value, MP_MAPCYCLE_VALUE_BYTES, value );
			return true;
		}
	}
	if ( customSettingCount >= MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ) {
		return false;
	}
	CycleCopy( customSettings[ customSettingCount ].key, MP_MAPCYCLE_KEY_BYTES, key );
	CycleCopy( customSettings[ customSettingCount ].value, MP_MAPCYCLE_VALUE_BYTES, value );
	++customSettingCount;
	return true;
}

void mpMapCycleEntry::ClearCustomSettings( void ) {
	memset( customSettings, 0, sizeof( customSettings ) );
	customSettingCount = 0;
}

/*
===============================================================================

	mpMapCycle

===============================================================================
*/

mpMapCycle::mpMapCycle( void ) :
	respectPlayerBounds( true ),
	entries( NULL ),
	entryCount( 0 ),
	revision( 0 ) {
	memset( title, 0, sizeof( title ) );
	Clear();
}

mpMapCycle::mpMapCycle( const mpMapCycle &other ) :
	respectPlayerBounds( other.respectPlayerBounds ),
	entries( NULL ),
	entryCount( 0 ),
	revision( other.revision ) {
	memcpy( title, other.title, sizeof( title ) );
	if ( other.entryCount > 0 && other.entries != NULL && EnsureStorage() ) {
		entryCount = other.entryCount;
		for ( int i = 0; i < entryCount; ++i ) {
			entries[ i ] = other.entries[ i ];
		}
	}
}

mpMapCycle &mpMapCycle::operator=( const mpMapCycle &other ) {
	if ( this == &other ) {
		return *this;
	}
	memcpy( title, other.title, sizeof( title ) );
	respectPlayerBounds = other.respectPlayerBounds;
	revision = other.revision;
	if ( other.entryCount > 0 && other.entries != NULL && EnsureStorage() ) {
		entryCount = other.entryCount;
		for ( int i = 0; i < entryCount; ++i ) {
			entries[ i ] = other.entries[ i ];
		}
		for ( int i = entryCount; i < MP_MAPCYCLE_MAX_ENTRIES; ++i ) {
			entries[ i ].Clear();
		}
	} else {
		entryCount = 0;
		if ( entries != NULL ) {
			for ( int i = 0; i < MP_MAPCYCLE_MAX_ENTRIES; ++i ) {
				entries[ i ].Clear();
			}
		}
	}
	return *this;
}

mpMapCycle::mpMapCycle( mpMapCycle &&other ) noexcept :
	respectPlayerBounds( other.respectPlayerBounds ),
	entries( other.entries ),
	entryCount( other.entryCount ),
	revision( other.revision ) {
	memcpy( title, other.title, sizeof( title ) );
	other.entries = NULL;
	other.entryCount = 0;
}

mpMapCycle &mpMapCycle::operator=( mpMapCycle &&other ) noexcept {
	if ( this == &other ) {
		return *this;
	}
	delete[] entries;
	memcpy( title, other.title, sizeof( title ) );
	respectPlayerBounds = other.respectPlayerBounds;
	entries = other.entries;
	entryCount = other.entryCount;
	revision = other.revision;
	other.entries = NULL;
	other.entryCount = 0;
	return *this;
}

mpMapCycle::~mpMapCycle( void ) {
	delete[] entries;
	entries = NULL;
	entryCount = 0;
}

bool mpMapCycle::EnsureStorage( void ) {
	if ( entries != NULL ) {
		return true;
	}
	entries = new mpMapCycleEntry[ MP_MAPCYCLE_MAX_ENTRIES ];
	for ( int i = 0; i < MP_MAPCYCLE_MAX_ENTRIES; ++i ) {
		entries[ i ].Clear();
	}
	return true;
}

void mpMapCycle::Clear( void ) {
	memset( title, 0, sizeof( title ) );
	respectPlayerBounds = true;
	if ( entries != NULL ) {
		for ( int i = 0; i < MP_MAPCYCLE_MAX_ENTRIES; ++i ) {
			entries[ i ].Clear();
		}
	}
	entryCount = 0;
	++revision;
}

bool mpMapCycle::IsSafeToken( const char *token ) {
	if ( token == NULL || token[ 0 ] == '\0' ) {
		return false;
	}
	int length = 0;
	char previous = '\0';
	for ( const char *cursor = token; *cursor != '\0'; ++cursor ) {
		const unsigned char value = static_cast<unsigned char>( *cursor );
		if ( ++length >= MP_MAPCYCLE_TOKEN_BYTES ) {
			return false;
		}
		if ( !( ( value >= 'a' && value <= 'z' ) || ( value >= 'A' && value <= 'Z' ) ||
			( value >= '0' && value <= '9' ) || value == '_' || value == '-' || value == '/' ) ) {
			return false;
		}
		if ( value == '/' && ( previous == '\0' || previous == '/' ) ) {
			return false;
		}
		previous = static_cast<char>( value );
	}
	return previous != '/';
}

bool mpMapCycle::NormalizeMapToken( const char *path, char out[ MP_MAPCYCLE_TOKEN_BYTES ] ) {
	memset( out, 0, MP_MAPCYCLE_TOKEN_BYTES );
	if ( path == NULL ) {
		return false;
	}
	char buffer[ MP_MAPCYCLE_TOKEN_BYTES + 16 ];
	int length = 0;
	for ( const char *cursor = path; *cursor != '\0'; ++cursor ) {
		if ( length >= static_cast<int>( sizeof( buffer ) ) - 1 ) {
			return false;
		}
		buffer[ length++ ] = ( *cursor == '\\' ) ? '/' : *cursor;
	}
	buffer[ length ] = '\0';

	for ( int index = length - 1; index >= 0 && buffer[ index ] != '/'; --index ) {
		if ( buffer[ index ] == '.' ) {
			buffer[ index ] = '\0';
			length = index;
			break;
		}
	}

	const char *start = buffer;
	if ( length >= 5 && CycleLower( buffer[ 0 ] ) == 'm' && CycleLower( buffer[ 1 ] ) == 'a' &&
		CycleLower( buffer[ 2 ] ) == 'p' && CycleLower( buffer[ 3 ] ) == 's' && buffer[ 4 ] == '/' ) {
		start = buffer + 5;
	}
	if ( !IsSafeToken( start ) ) {
		return false;
	}
	CycleCopy( out, MP_MAPCYCLE_TOKEN_BYTES, start );
	return true;
}

bool mpMapCycle::IsSafeSlug( const char *slug ) {
	if ( slug == NULL || slug[ 0 ] == '\0' ) {
		return false;
	}
	int length = 0;
	for ( const char *cursor = slug; *cursor != '\0'; ++cursor ) {
		const unsigned char value = static_cast<unsigned char>( *cursor );
		if ( ++length >= MP_MAPCYCLE_NAME_BYTES - 7 ) {
			return false;
		}
		if ( !( ( value >= 'a' && value <= 'z' ) || ( value >= 'A' && value <= 'Z' ) ||
			( value >= '0' && value <= '9' ) || value == '_' || value == '-' ) ) {
			return false;
		}
	}
	if ( CycleIsReservedDeviceName( slug ) ) {
		return false;
	}
	return length > 0;
}

bool mpMapCycle::SanitizeSlug( const char *input, char out[ MP_MAPCYCLE_NAME_BYTES ] ) {
	memset( out, 0, MP_MAPCYCLE_NAME_BYTES );
	if ( input == NULL ) {
		return false;
	}
	int written = 0;
	const int maxLen = MP_MAPCYCLE_NAME_BYTES - 8;
	bool lastSep = true;
	for ( const char *cursor = input; *cursor != '\0' && written < maxLen; ++cursor ) {
		const unsigned char value = static_cast<unsigned char>( *cursor );
		if ( ( value >= 'a' && value <= 'z' ) || ( value >= '0' && value <= '9' ) ) {
			out[ written++ ] = static_cast<char>( value );
			lastSep = false;
		} else if ( value >= 'A' && value <= 'Z' ) {
			out[ written++ ] = static_cast<char>( value + ( 'a' - 'A' ) );
			lastSep = false;
		} else if ( ( value == '_' || value == '-' || value == ' ' ) && !lastSep ) {
			out[ written++ ] = ( value == '-' ) ? '-' : '_';
			lastSep = true;
		}
	}
	while ( written > 0 && ( out[ written - 1 ] == '_' || out[ written - 1 ] == '-' ) ) {
		out[ --written ] = '\0';
	}
	if ( written == 0 || !IsSafeSlug( out ) ) {
		memset( out, 0, MP_MAPCYCLE_NAME_BYTES );
		return false;
	}
	return true;
}

bool mpMapCycle::IsSafeFieldText( const char *text, int maxBytes ) {
	if ( text == NULL ) {
		return false;
	}
	int length = 0;
	for ( const char *cursor = text; *cursor != '\0'; ++cursor ) {
		const unsigned char value = static_cast<unsigned char>( *cursor );
		if ( ++length >= maxBytes ) {
			return false;
		}
		if ( value < 0x20 || value == '"' || value == ';' || value == '\x7f' ) {
			return false;
		}
	}
	return true;
}

void mpMapCycle::SetTitle( const char *newTitle ) {
	memset( title, 0, sizeof( title ) );
	if ( newTitle != NULL ) {
		int written = 0;
		for ( const char *cursor = newTitle; *cursor != '\0' && written < MP_MAPCYCLE_NAME_BYTES - 1; ++cursor ) {
			const unsigned char value = static_cast<unsigned char>( *cursor );
			if ( value < 0x20 || value == '"' || value == '\x7f' ) {
				continue;
			}
			title[ written++ ] = *cursor;
		}
		title[ written ] = '\0';
	}
	++revision;
}

void mpMapCycle::SetRespectPlayerBounds( bool respect ) {
	if ( respectPlayerBounds != respect ) {
		respectPlayerBounds = respect;
		++revision;
	}
}

int mpMapCycle::EnabledCount( void ) const {
	int enabled = 0;
	for ( int i = 0; i < entryCount; ++i ) {
		if ( entries[ i ].enabled ) {
			++enabled;
		}
	}
	return enabled;
}

const mpMapCycleEntry *mpMapCycle::Entry( int index ) const {
	return ( index >= 0 && index < entryCount ) ? &entries[ index ] : NULL;
}

mpMapCycleEntry *mpMapCycle::EntryMutable( int index ) {
	if ( index < 0 || index >= entryCount ) {
		return NULL;
	}
	++revision;
	return &entries[ index ];
}

bool mpMapCycle::SanitizeEntry( const mpMapCycleEntry &in, mpMapCycleEntry &out ) {
	out.Clear();
	if ( !NormalizeMapToken( in.map, out.map ) ) {
		return false;
	}
	if ( in.gameType[ 0 ] != '\0' ) {
		if ( !IsSafeFieldText( in.gameType, MP_MAPCYCLE_MODE_BYTES ) ) {
			return false;
		}
		CycleCopy( out.gameType, MP_MAPCYCLE_MODE_BYTES, in.gameType );
	}
	if ( in.preset[ 0 ] != '\0' ) {
		if ( !IsSafeFieldText( in.preset, MP_MAPCYCLE_PRESET_BYTES ) ) {
			return false;
		}
		CycleCopy( out.preset, MP_MAPCYCLE_PRESET_BYTES, in.preset );
	}
	if ( in.scoreLimit < -1 || in.scoreLimit > MP_MAPCYCLE_MAX_SCORE_LIMIT ) {
		return false;
	}
	if ( in.timeLimit < -1 || in.timeLimit > MP_MAPCYCLE_MAX_TIME_LIMIT ) {
		return false;
	}
	if ( in.minPlayers < 0 || in.minPlayers > MP_MAPCYCLE_MAX_PLAYERS ||
		in.maxPlayers < 0 || in.maxPlayers > MP_MAPCYCLE_MAX_PLAYERS ||
		( in.maxPlayers > 0 && in.minPlayers > in.maxPlayers ) ) {
		return false;
	}
	out.scoreLimit = in.scoreLimit;
	out.timeLimit = in.timeLimit;
	out.minPlayers = in.minPlayers;
	out.maxPlayers = in.maxPlayers;
	out.enabled = in.enabled;
	const int settings = in.customSettingCount < MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ?
		in.customSettingCount : MP_MAPCYCLE_MAX_CUSTOM_SETTINGS;
	for ( int i = 0; i < settings; ++i ) {
		out.SetCustomSetting( in.customSettings[ i ].key, in.customSettings[ i ].value );
	}
	return true;
}

int mpMapCycle::Append( const mpMapCycleEntry &entry ) {
	if ( entryCount >= MP_MAPCYCLE_MAX_ENTRIES || !EnsureStorage() ) {
		return -1;
	}
	mpMapCycleEntry clean;
	if ( !SanitizeEntry( entry, clean ) ) {
		return -1;
	}
	entries[ entryCount ] = clean;
	++revision;
	return entryCount++;
}

int mpMapCycle::AppendMap( const char *mapPath, const char *gameType, const char *preset ) {
	mpMapCycleEntry entry;
	entry.Clear();
	if ( mapPath == NULL || !NormalizeMapToken( mapPath, entry.map ) ) {
		return -1;
	}
	if ( gameType != NULL && gameType[ 0 ] != '\0' ) {
		CycleCopy( entry.gameType, MP_MAPCYCLE_MODE_BYTES, gameType );
	}
	if ( preset != NULL && preset[ 0 ] != '\0' ) {
		CycleCopy( entry.preset, MP_MAPCYCLE_PRESET_BYTES, preset );
	}
	return Append( entry );
}

bool mpMapCycle::Insert( int index, const mpMapCycleEntry &entry ) {
	if ( entryCount >= MP_MAPCYCLE_MAX_ENTRIES || index < 0 || index > entryCount || !EnsureStorage() ) {
		return false;
	}
	mpMapCycleEntry clean;
	if ( !SanitizeEntry( entry, clean ) ) {
		return false;
	}
	for ( int i = entryCount; i > index; --i ) {
		entries[ i ] = entries[ i - 1 ];
	}
	entries[ index ] = clean;
	++entryCount;
	++revision;
	return true;
}

bool mpMapCycle::Remove( int index ) {
	if ( index < 0 || index >= entryCount ) {
		return false;
	}
	for ( int i = index + 1; i < entryCount; ++i ) {
		entries[ i - 1 ] = entries[ i ];
	}
	--entryCount;
	entries[ entryCount ].Clear();
	++revision;
	return true;
}

bool mpMapCycle::Move( int fromIndex, int toIndex ) {
	if ( fromIndex < 0 || fromIndex >= entryCount || toIndex < 0 || toIndex >= entryCount ) {
		return false;
	}
	if ( fromIndex == toIndex ) {
		return true;
	}
	mpMapCycleEntry moved = entries[ fromIndex ];
	if ( fromIndex < toIndex ) {
		for ( int i = fromIndex; i < toIndex; ++i ) {
			entries[ i ] = entries[ i + 1 ];
		}
	} else {
		for ( int i = fromIndex; i > toIndex; --i ) {
			entries[ i ] = entries[ i - 1 ];
		}
	}
	entries[ toIndex ] = moved;
	++revision;
	return true;
}

int mpMapCycle::Duplicate( int index ) {
	if ( index < 0 || index >= entryCount || entryCount >= MP_MAPCYCLE_MAX_ENTRIES ) {
		return -1;
	}
	const mpMapCycleEntry copy = entries[ index ];
	return Insert( index + 1, copy ) ? ( index + 1 ) : -1;
}

void mpMapCycle::Shuffle( uint32_t seed ) {
	if ( entryCount < 2 ) {
		return;
	}
	uint32_t state = seed;
	for ( int i = entryCount - 1; i > 0; --i ) {
		const int j = static_cast<int>( CycleNextRandom( state ) % static_cast<uint32_t>( i + 1 ) );
		if ( i != j ) {
			mpMapCycleEntry tmp = entries[ i ];
			entries[ i ] = entries[ j ];
			entries[ j ] = tmp;
		}
	}
	++revision;
}

int mpMapCycle::CountOccurrences( const char *mapPath, int *firstStepOut ) const {
	if ( firstStepOut != NULL ) {
		*firstStepOut = -1;
	}
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !NormalizeMapToken( mapPath, token ) ) {
		return 0;
	}
	int found = 0;
	for ( int i = 0; i < entryCount; ++i ) {
		if ( CycleEquals( entries[ i ].map, token ) ) {
			if ( found == 0 && firstStepOut != NULL ) {
				*firstStepOut = i;
			}
			++found;
		}
	}
	return found;
}

int mpMapCycle::FindFirst( const char *mapPath, int startAt ) const {
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !NormalizeMapToken( mapPath, token ) ) {
		return -1;
	}
	const int begin = startAt > 0 ? startAt : 0;
	for ( int i = begin; i < entryCount; ++i ) {
		if ( CycleEquals( entries[ i ].map, token ) ) {
			return i;
		}
	}
	return -1;
}

bool mpMapCycle::Parse( const char *text, int length, mpMapCycleReport &report ) {
	memset( &report, 0, sizeof( report ) );
	if ( text == NULL || length < 0 || length > MP_MAPCYCLE_MAX_TEXT_BYTES ) {
		return CycleFail( report, 1, "the cycle text is missing or too large" );
	}

	mpMapCycle *draft = new mpMapCycle();
	cycleReader reader( text, length );
	char word[ CYCLE_WORD_BYTES ];
	char argument[ CYCLE_WORD_BYTES ];
	char second[ CYCLE_WORD_BYTES ];
	bool quoted = false;
	bool ok = true;

	while ( ok && reader.Read( word, quoted ) ) {
		if ( quoted ) {
			ok = CycleFail( report, reader.Line(), "unexpected string at top level", word );
			break;
		}
		if ( CycleEquals( word, "version" ) ) {
			int ver = 0;
			if ( !reader.Read( argument, quoted ) || !CycleParseSignedInt( argument, 1, MP_MAPCYCLE_VERSION, ver ) ) {
				ok = CycleFail( report, reader.Line(), "unsupported map cycle version", argument );
				break;
			}
		} else if ( CycleEquals( word, "title" ) ) {
			if ( !reader.Read( argument, quoted ) ) {
				ok = CycleFail( report, reader.Line(), "title needs a value" );
				break;
			}
			draft->SetTitle( argument );
		} else if ( CycleEquals( word, "bounds" ) ) {
			int enabled = 1;
			if ( !reader.Read( argument, quoted ) || !CycleParseSignedInt( argument, 0, 1, enabled ) ) {
				ok = CycleFail( report, reader.Line(), "bounds must be 0 or 1", argument );
				break;
			}
			draft->SetRespectPlayerBounds( enabled != 0 );
		} else if ( CycleEquals( word, "entry" ) ) {
			if ( !reader.Read( word, quoted ) || quoted || word[ 0 ] != '{' ) {
				ok = CycleFail( report, reader.Line(), "expected { after entry" );
				break;
			}
			mpMapCycleEntry entry;
			entry.Clear();
			bool hasMap = false;
			for ( ;; ) {
				if ( !reader.Read( word, quoted ) ) {
					ok = CycleFail( report, reader.Line(), "entry block is not closed" );
					break;
				}
				if ( !quoted && word[ 0 ] == '}' ) {
					break;
				}
				if ( quoted || word[ 0 ] == '{' ) {
					ok = CycleFail( report, reader.Line(), "expected a statement inside entry", word );
					break;
				}
				const int stmtLine = reader.Line();
				bool argQuoted = false;
				if ( !reader.Read( argument, argQuoted ) ||
					( !argQuoted && ( argument[ 0 ] == '{' || argument[ 0 ] == '}' ) ) ) {
					ok = CycleFail( report, stmtLine, "statement needs a value", word );
					break;
				}
				if ( CycleEquals( word, "map" ) ) {
					if ( !NormalizeMapToken( argument, entry.map ) ) {
						ok = CycleFail( report, stmtLine, "invalid map path", argument );
						break;
					}
					hasMap = true;
				} else if ( CycleEquals( word, "gametype" ) ) {
					if ( !IsSafeFieldText( argument, MP_MAPCYCLE_MODE_BYTES ) ) {
						ok = CycleFail( report, stmtLine, "invalid gametype", argument );
						break;
					}
					CycleCopy( entry.gameType, MP_MAPCYCLE_MODE_BYTES, argument );
				} else if ( CycleEquals( word, "preset" ) ) {
					if ( !IsSafeFieldText( argument, MP_MAPCYCLE_PRESET_BYTES ) ) {
						ok = CycleFail( report, stmtLine, "invalid preset", argument );
						break;
					}
					CycleCopy( entry.preset, MP_MAPCYCLE_PRESET_BYTES, argument );
				} else if ( CycleEquals( word, "scorelimit" ) ) {
					if ( !CycleParseSignedInt( argument, -1, MP_MAPCYCLE_MAX_SCORE_LIMIT, entry.scoreLimit ) ) {
						ok = CycleFail( report, stmtLine, "scorelimit must be -1 to 999", argument );
						break;
					}
				} else if ( CycleEquals( word, "timelimit" ) ) {
					if ( !CycleParseSignedInt( argument, -1, MP_MAPCYCLE_MAX_TIME_LIMIT, entry.timeLimit ) ) {
						ok = CycleFail( report, stmtLine, "timelimit must be -1 to 60", argument );
						break;
					}
				} else if ( CycleEquals( word, "players" ) ) {
					bool secQuoted = false;
					int lo = 0, hi = 0;
					if ( !reader.Read( second, secQuoted ) ||
						!CycleParseSignedInt( argument, 0, MP_MAPCYCLE_MAX_PLAYERS, lo ) ||
						!CycleParseSignedInt( second, 0, MP_MAPCYCLE_MAX_PLAYERS, hi ) ||
						( hi > 0 && lo > hi ) ) {
						ok = CycleFail( report, stmtLine, "players needs min and max from 0 to 64" );
						break;
					}
					entry.minPlayers = lo;
					entry.maxPlayers = hi;
				} else if ( CycleEquals( word, "enabled" ) ) {
					int on = 1;
					if ( !CycleParseSignedInt( argument, 0, 1, on ) ) {
						ok = CycleFail( report, stmtLine, "enabled must be 0 or 1", argument );
						break;
					}
					entry.enabled = ( on != 0 );
				} else if ( CycleEquals( word, "set" ) ) {
					bool secQuoted = false;
					if ( !reader.Read( second, secQuoted ) ||
						( !secQuoted && ( second[ 0 ] == '{' || second[ 0 ] == '}' ) ) ) {
						ok = CycleFail( report, stmtLine, "set needs a setting and a value" );
						break;
					}
					if ( !IsSafeFieldText( argument, MP_MAPCYCLE_KEY_BYTES ) ||
						!IsSafeFieldText( second, MP_MAPCYCLE_VALUE_BYTES ) ) {
						ok = CycleFail( report, stmtLine, "setting key or value is invalid", argument );
						break;
					}
					if ( !entry.SetCustomSetting( argument, second ) ) {
						++report.settingsDropped;
					}
				} else {
					ok = CycleFail( report, stmtLine, "unknown entry statement", word );
					break;
				}
			}
			if ( !ok ) {
				break;
			}
			if ( !hasMap ) {
				ok = CycleFail( report, reader.Line(), "entry is missing a map" );
				break;
			}
			if ( draft->Append( entry ) >= 0 ) {
				++report.entriesLoaded;
			}
		} else {
			ok = CycleFail( report, reader.Line(), "expected version, title, bounds or entry", word );
			break;
		}
	}

	if ( ok && reader.Failed() ) {
		ok = CycleFail( report, reader.Line(), "unterminated string, comment or overlong word" );
	}
	if ( ok ) {
		const uint32_t nextRev = revision + 1;
		*this = *draft;
		revision = nextRev;
	} else {
		report.entriesLoaded = 0;
	}
	delete draft;
	return ok;
}

int mpMapCycle::Serialize( char *out, int outBytes ) const {
	cycleWriter w( out, outBytes );
	w.PutStr( "// openQ4 map cycle\n" );
	w.PutStr( "version " );
	w.PutInt( MP_MAPCYCLE_VERSION );
	w.PutStr( "\n" );
	if ( title[ 0 ] != '\0' ) {
		w.PutStr( "title " );
		w.PutQuoted( title );
		w.PutStr( "\n" );
	}
	w.PutStr( "bounds " );
	w.PutInt( respectPlayerBounds ? 1 : 0 );
	w.PutStr( "\n" );
	for ( int i = 0; i < entryCount; ++i ) {
		const mpMapCycleEntry &entry = entries[ i ];
		w.PutStr( "\nentry {\n" );
		w.PutStr( "\tmap " );
		w.PutStr( entry.map );
		w.PutStr( "\n" );
		if ( entry.gameType[ 0 ] != '\0' ) {
			w.PutStr( "\tgametype " );
			w.PutQuoted( entry.gameType );
			w.PutStr( "\n" );
		}
		if ( entry.preset[ 0 ] != '\0' ) {
			w.PutStr( "\tpreset " );
			w.PutQuoted( entry.preset );
			w.PutStr( "\n" );
		}
		if ( entry.scoreLimit >= 0 ) {
			w.PutStr( "\tscorelimit " );
			w.PutInt( entry.scoreLimit );
			w.PutStr( "\n" );
		}
		if ( entry.timeLimit >= 0 ) {
			w.PutStr( "\ttimelimit " );
			w.PutInt( entry.timeLimit );
			w.PutStr( "\n" );
		}
		if ( entry.minPlayers > 0 || entry.maxPlayers > 0 ) {
			w.PutStr( "\tplayers " );
			w.PutInt( entry.minPlayers );
			w.PutStr( " " );
			w.PutInt( entry.maxPlayers );
			w.PutStr( "\n" );
		}
		if ( !entry.enabled ) {
			w.PutStr( "\tenabled 0\n" );
		}
		for ( int s = 0; s < entry.customSettingCount; ++s ) {
			w.PutStr( "\tset " );
			w.PutStr( entry.customSettings[ s ].key );
			w.PutStr( " " );
			w.PutQuoted( entry.customSettings[ s ].value );
			w.PutStr( "\n" );
		}
		w.PutStr( "}\n" );
	}
	return w.Finish();
}

int mpMapCycle::ImportLegacyList( const char *list ) {
	Clear();
	if ( list == NULL ) {
		return 0;
	}
	int added = 0;
	char word[ MP_MAPCYCLE_TOKEN_BYTES + 16 ];
	int written = 0;
	bool overlong = false;
	for ( const char *cursor = list; ; ++cursor ) {
		const char value = *cursor;
		const bool sep = value == ';' || value == ' ' || value == '\t' || value == '\r' ||
			value == '\n' || value == '"' || value == '\0';
		if ( !sep ) {
			if ( written < static_cast<int>( sizeof( word ) ) - 1 ) {
				word[ written++ ] = value;
			} else {
				overlong = true;
			}
		} else {
			if ( written > 0 && !overlong ) {
				word[ written ] = '\0';
				if ( AppendMap( word ) >= 0 ) {
					++added;
				}
			}
			written = 0;
			overlong = false;
		}
		if ( value == '\0' ) {
			break;
		}
	}
	return added;
}

int mpMapCycle::ExportLegacyList( char *out, int outBytes ) const {
	cycleWriter w( out, outBytes );
	bool first = true;
	for ( int i = 0; i < entryCount; ++i ) {
		if ( !entries[ i ].enabled ) {
			continue;
		}
		if ( !first ) {
			w.PutStr( ";" );
		}
		w.PutStr( entries[ i ].map );
		first = false;
	}
	return w.Finish();
}

bool mpMapCycle::ValidateInvariants( void ) const {
	if ( entryCount < 0 || entryCount > MP_MAPCYCLE_MAX_ENTRIES ) {
		return false;
	}
	if ( entryCount > 0 && entries == NULL ) {
		return false;
	}
	if ( title[ MP_MAPCYCLE_NAME_BYTES - 1 ] != '\0' ) {
		return false;
	}
	for ( int i = 0; i < entryCount; ++i ) {
		const mpMapCycleEntry &entry = entries[ i ];
		if ( !IsSafeToken( entry.map ) ||
			entry.map[ MP_MAPCYCLE_TOKEN_BYTES - 1 ] != '\0' ||
			entry.gameType[ MP_MAPCYCLE_MODE_BYTES - 1 ] != '\0' ||
			entry.preset[ MP_MAPCYCLE_PRESET_BYTES - 1 ] != '\0' ) {
			return false;
		}
		if ( entry.scoreLimit < -1 || entry.scoreLimit > MP_MAPCYCLE_MAX_SCORE_LIMIT ||
			entry.timeLimit < -1 || entry.timeLimit > MP_MAPCYCLE_MAX_TIME_LIMIT ) {
			return false;
		}
		if ( entry.minPlayers < 0 || entry.minPlayers > MP_MAPCYCLE_MAX_PLAYERS ||
			entry.maxPlayers < 0 || entry.maxPlayers > MP_MAPCYCLE_MAX_PLAYERS ||
			( entry.maxPlayers > 0 && entry.minPlayers > entry.maxPlayers ) ) {
			return false;
		}
		if ( entry.customSettingCount < 0 || entry.customSettingCount > MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ) {
			return false;
		}
		for ( int s = 0; s < entry.customSettingCount; ++s ) {
			if ( entry.customSettings[ s ].key[ 0 ] == '\0' ||
				!IsSafeFieldText( entry.customSettings[ s ].key, MP_MAPCYCLE_KEY_BYTES ) ||
				!IsSafeFieldText( entry.customSettings[ s ].value, MP_MAPCYCLE_VALUE_BYTES ) ) {
				return false;
			}
		}
	}
	return true;
}
