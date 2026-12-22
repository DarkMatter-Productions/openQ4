// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

// For memory-backed files and PK4 members. These readers use a positive END
// offset to seek backwards. Their lengths and cursors fit the int idFile API,
// but a caller's long offset can span the entire 32- or 64-bit range.
// Clamp before adding or subtracting to avoid overflowing either type.
template< typename Position >
inline int FS_SeekBounded( Position &position, int length, long offset, fsOrigin_t origin ) {
	int base = 0;
	switch ( origin ) {
		case FS_SEEK_SET:
		case FS_SEEK_END:
			break;
		case FS_SEEK_CUR:
			base = static_cast<int>( position );
			break;
		default:
			return -1;
	}
	if ( offset < -base ) {
		position = origin == FS_SEEK_END ? length : 0;
		return -1;
	}
	if ( offset > length - base ) {
		position = origin == FS_SEEK_END ? 0 : length;
		return -1;
	}
	position = origin == FS_SEEK_END ? length - static_cast<int>( offset ) : base + static_cast<int>( offset );
	return 0;
}
