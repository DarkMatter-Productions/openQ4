//----------------------------------------------------------------
// MapCycle.h
//
// openQ4: shared structured multiplayer map cycle playlist.
//
// Used by both the engine (Start Server UI, cycle preset manager) and
// the unified game module (live rotation execution on listen and
// dedicated servers).  Zero engine or game dependencies so it can be
// compiled and verified standalone.
//----------------------------------------------------------------

#ifndef __IDLIB_MAPCYCLE_H__
#define __IDLIB_MAPCYCLE_H__

#include <stddef.h>
#include <stdint.h>

static const int MP_MAPCYCLE_VERSION				= 1;
static const int MP_MAPCYCLE_MAX_ENTRIES			= 64;
static const int MP_MAPCYCLE_MAX_CUSTOM_SETTINGS	= 8;
static const int MP_MAPCYCLE_NAME_BYTES				= 48;
static const int MP_MAPCYCLE_TOKEN_BYTES			= 64;
static const int MP_MAPCYCLE_MODE_BYTES				= 32;
static const int MP_MAPCYCLE_PRESET_BYTES			= 32;
static const int MP_MAPCYCLE_KEY_BYTES				= 64;
static const int MP_MAPCYCLE_VALUE_BYTES			= 64;
static const int MP_MAPCYCLE_ERROR_BYTES			= 160;
static const int MP_MAPCYCLE_MAX_TEXT_BYTES			= 65536;
static const int MP_MAPCYCLE_MAX_PLAYERS			= 64;
static const int MP_MAPCYCLE_MAX_SCORE_LIMIT		= 999;
static const int MP_MAPCYCLE_MAX_TIME_LIMIT			= 60;

static const char *const MP_MAPCYCLE_DIR			= "mapcycles";
static const char *const MP_MAPCYCLE_EXT			= ".cycle";
static const char *const MP_MAPCYCLE_ACTIVE_SLUG	= "_active";

struct mpMapCycleCustomSetting {
	char	key[ MP_MAPCYCLE_KEY_BYTES ];
	char	value[ MP_MAPCYCLE_VALUE_BYTES ];
};

struct mpMapCycleEntry {
	char						map[ MP_MAPCYCLE_TOKEN_BYTES ];
	char						gameType[ MP_MAPCYCLE_MODE_BYTES ];		// empty = inherit server default
	char						preset[ MP_MAPCYCLE_PRESET_BYTES ];		// empty = inherit server default
	int							scoreLimit;								// -1 = inherit; 0..999 = override
	int							timeLimit;								// -1 = inherit; 0..60 = override (minutes)
	int							minPlayers;								// 0 = inherit/unbounded; 1..64
	int							maxPlayers;								// 0 = inherit/unbounded; 1..64
	bool						enabled;
	mpMapCycleCustomSetting		customSettings[ MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ];
	int							customSettingCount;

	void	Clear( void );
	bool	HasOverrides( void ) const;
	bool	SetCustomSetting( const char *key, const char *value );
	void	ClearCustomSettings( void );
};

struct mpMapCycleReport {
	int		line;
	int		entriesLoaded;
	int		settingsDropped;
	char	error[ MP_MAPCYCLE_ERROR_BYTES ];
};

class mpMapCycle {
public:
	mpMapCycle( void );
	mpMapCycle( const mpMapCycle &other );
	mpMapCycle &				operator=( const mpMapCycle &other );
	mpMapCycle( mpMapCycle &&other ) noexcept;
	mpMapCycle &				operator=( mpMapCycle &&other ) noexcept;
	~mpMapCycle( void );

	void						Clear( void );

	static bool					IsSafeToken( const char *token );
	static bool					NormalizeMapToken( const char *path, char out[ MP_MAPCYCLE_TOKEN_BYTES ] );
	static bool					IsSafeSlug( const char *slug );
	static bool					SanitizeSlug( const char *input, char out[ MP_MAPCYCLE_NAME_BYTES ] );
	static bool					IsSafeFieldText( const char *text, int maxBytes );

	const char *				Title( void ) const { return title; }
	void						SetTitle( const char *newTitle );

	bool						RespectPlayerBounds( void ) const { return respectPlayerBounds; }
	void						SetRespectPlayerBounds( bool respect );

	int							Count( void ) const { return entryCount; }
	int							EnabledCount( void ) const;
	uint32_t					Revision( void ) const { return revision; }

	const mpMapCycleEntry *		Entry( int index ) const;
	mpMapCycleEntry *			EntryMutable( int index );

	int							Append( const mpMapCycleEntry &entry );
	int							AppendMap( const char *mapPath, const char *gameType = "", const char *preset = "" );
	bool						Insert( int index, const mpMapCycleEntry &entry );
	bool						Remove( int index );
	bool						Move( int fromIndex, int toIndex );
	int							Duplicate( int index );
	void						Shuffle( uint32_t seed );

	int							CountOccurrences( const char *mapPath, int *firstStepOut = NULL ) const;
	int							FindFirst( const char *mapPath, int startAt = 0 ) const;

	bool						Parse( const char *text, int length, mpMapCycleReport &report );
	int							Serialize( char *out, int outBytes ) const;

	int							ImportLegacyList( const char *list );
	int							ExportLegacyList( char *out, int outBytes ) const;

	bool						ValidateInvariants( void ) const;

private:
	static bool					SanitizeEntry( const mpMapCycleEntry &in, mpMapCycleEntry &out );
	bool						EnsureStorage( void );

	char						title[ MP_MAPCYCLE_NAME_BYTES ];
	bool						respectPlayerBounds;
	mpMapCycleEntry *			entries;
	int							entryCount;
	uint32_t					revision;
};

#endif // __IDLIB_MAPCYCLE_H__
