// openQ4: the command lexer does not interpret C-style escapes in config values.
#pragma once

namespace oq4config {
inline bool ValidValue( const char *text ) {
	if ( !text ) return false;
	for ( const unsigned char *p = reinterpret_cast<const unsigned char *>( text ); *p; ++p ) {
		if ( *p < 32 || *p == 127 || *p == '"' ) return false;
	}
	return true;
}

inline bool ValidName( const char *name ) {
	if ( !name || !*name ) return false;
	for ( const char *p = name; *p; ++p ) {
		if ( !( ( *p >= 'a' && *p <= 'z' ) || ( *p >= 'A' && *p <= 'Z' ) ||
				( *p >= '0' && *p <= '9' ) || *p == '_' || *p == '.' || *p == '-' ) ) return false;
	}
	return true;
}

// Omit a setting that cannot round-trip as one assignment. Never reinterpret
// backslashes in a path or silently truncate a multi-byte character.
template< typename File >
inline void WriteSetting( File *file, const char *command, const char *name, const char *value ) {
	if ( ValidName( command ) && ValidName( name ) && ValidValue( value ) ) {
		file->Printf( "%s %s \"%s\"\n", command, name, value );
	}
}
}
