/*
 * openQ4 Awakening prison security shutter sounds. See LICENSES/QUAKE-4-SDK-EULA.rtf.
 * Supplies distinct closing and opening audio for M04's two silent window blast
 * shutters (sec_windowShield_01 and sec_windowShield_02), with no save-format
 * changes and an automatic retail fallback when pak3 declarations are absent.
 */
#ifndef __AWAKENING_PRISON_SHUTTERS_H__
#define __AWAKENING_PRISON_SHUTTERS_H__

static const int AWAKENING_PRISON_SHUTTER_REVISION = 1;

static bool Awakening_RepairPrisonShutter( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ||
		idStr::Icmp( args.GetString( "classname" ), "func_mover" ) ) {
		return false;
	}
	const char *name = args.GetString( "name" );
	const bool shield1 = !idStr::Icmp( name, "sec_windowShield_01" );
	const bool shield2 = !idStr::Icmp( name, "sec_windowShield_02" );
	if ( !shield1 && !shield2 ) {
		return false;
	}
	idStr map = gameLocal.GetMapName();
	map.BackSlashesToSlashes();
	map.StripFileExtension();
	if ( map.Icmp( "maps/game/m04_prison" ) ) {
		return false;
	}
	// Preserve already-repaired shutters and any custom map edit with sound keys.
	if ( args.GetInt( "oq4_prisonShutter" ) >= AWAKENING_PRISON_SHUTTER_REVISION ||
		args.FindKey( "snd_move" ) || args.FindKey( "snd_accel" ) ||
		args.FindKey( "snd_decel" ) || args.FindKey( "snd_stopped" ) ) {
		return false;
	}
	if ( declManager->FindType( DECL_SOUND, "oq4_prison_shutter_close_move", false ) != NULL ) {
		args.Set( "snd_close_accel", "oq4_prison_shutter_close_start" );
		args.Set( "snd_close_move", "oq4_prison_shutter_close_move" );
		args.Set( "snd_close_decel", "oq4_prison_shutter_close_decel" );
		args.Set( "snd_close_stopped", "oq4_prison_shutter_close_stop" );
		args.Set( "snd_open_accel", "oq4_prison_shutter_open_start" );
		args.Set( "snd_open_move", "oq4_prison_shutter_open_move" );
		args.Set( "snd_open_decel", "oq4_prison_shutter_open_decel" );
		args.Set( "snd_open_stopped", "oq4_prison_shutter_open_stop" );
		// Keep the two adjacent shutters on opposite samples of each two-take shader.
		if ( !args.FindKey( "s_diversity" ) ) {
			args.SetFloat( "s_diversity", shield1 ? 0.15f : 0.75f );
		}
	} else if ( declManager->FindType( DECL_SOUND, "storage_firedoor_move", false ) != NULL ) {
		args.Set( "snd_close_accel", "storage_firedoor_open" );
		args.Set( "snd_close_move", "storage_firedoor_move" );
		args.Set( "snd_close_decel", "" );
		args.Set( "snd_close_stopped", "storage_firedoor_close" );
		args.Set( "snd_open_accel", "storage_firedoor_open" );
		args.Set( "snd_open_move", "storage_firedoor_move" );
		args.Set( "snd_open_decel", "" );
		args.Set( "snd_open_stopped", "big_metal_opened" );
	} else {
		return false;
	}
	args.SetInt( "oq4_prisonShutter", AWAKENING_PRISON_SHUTTER_REVISION );
	return true;
}

#endif
