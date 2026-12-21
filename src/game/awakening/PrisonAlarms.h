/*
 * openQ4 Awakening sound pacing. See LICENSES/QUAKE-4-SDK-EULA.rtf.
 * Uses the installed recordings; no replacement sound declarations or save fields.
 */
#ifndef __AWAKENING_PRISON_ALARMS_H__
#define __AWAKENING_PRISON_ALARMS_H__

// Revision 1 (4 November 2026) made the alarms sparse and quiet; revision 2
// restored a 5-6 s rhythm at -6 dB but remained occluded inside the sealed
// security booth and faint across the corridor and lower bypass tunnel.
// Revision 3 gives the wing klaxon unoccluded coverage across the full security
// encounter and a prominent, steady lockdown cadence. The revision lives in the
// speaker's spawn args, so saves made under an older revision are re-paced on load.
static const int AWAKENING_PRISON_ALARM_REVISION = 3;

static bool Awakening_RepairPrisonAlarm( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ||
		idStr::Icmp( args.GetString( "classname" ), "speaker" ) ) {
		return false;
	}
	// An unrevised speaker with its own wait is custom pacing: leave it alone.
	const int revision = args.GetInt( "oq4_prisonAlarm" );
	if ( revision >= AWAKENING_PRISON_ALARM_REVISION ||
		( revision == 0 && args.GetFloat( "wait" ) != 0.0f ) ) {
		return false;
	}
	idStr map = gameLocal.GetMapName();
	map.BackSlashesToSlashes();
	map.StripFileExtension();
	if ( map.Icmp( "maps/game/m04_prison" ) ||
		!gameLocal.program.FindFunction( "unlockSecRoomDoors" ) ) {
		return false;
	}
	const char *name = args.GetString( "name" );
	const char *shader = args.GetString( "s_shader" );
	// Earlier revisions already swapped the computers to their one-shot decls.
	const bool security = !idStr::Icmp( name, "security_alarm_1" ) &&
		!idStr::Icmp( shader, "sound/ambience/alarms_buzzers/1shot_alarm01_q4xdm7.wav" );
	const bool computer3 = ( !idStr::Icmp( name, "compy_alarm1" ) || !idStr::Icmp( name, "compy_alarm2" ) ) &&
		( !idStr::Icmp( shader, "q4x_computer_alarm3" ) ||
		( revision > 0 && !idStr::Icmp( shader, "sound/ambience/m05/computer_alarm3.ogg" ) ) );
	const bool computer1 = !idStr::Icmp( name, "alarm_compy2" ) &&
		( !idStr::Icmp( shader, "q4x_computer_alarm1" ) ||
		( revision > 0 && !idStr::Icmp( shader, "sound/ambience/m05/computer_alarm1.ogg" ) ) );
	if ( !security && !computer3 && !computer1 ) {
		return false;
	}
	// These computer declarations contain their own LOOPING flag. A false
	// s_looping cannot clear it: use the same recording's implicit one-shot decl.
	if ( !security ) {
		args.Set( "s_shader", computer3 ? "sound/ambience/m05/computer_alarm3.ogg" :
			"sound/ambience/m05/computer_alarm1.ogg" );
	}
	args.SetInt( "oq4_prisonAlarm", AWAKENING_PRISON_ALARM_REVISION );
	args.SetBool( "s_looping", false );
	args.SetBool( "s_global", false );
	// s_occlusion 1 sets SSF_NO_OCCLUSION: the security klaxon carries cleanly
	// out of the sealed booth into the lobby, hall, and lower fire tunnel without
	// portal-detour dropoff or EAX -15 dB door muffling, while staying silent
	// beyond the security wing (maxDistance 2800). +2 dB offsets s_speakerFraction
	// (0.65) to an effective -1.7 dB mixer gain, and a steady 3.2 s cadence gives
	// an urgent 1.5 s horn pulse with 1.7 s between pulses for dialogue.
	// The four-second computer alarms stay occluded and quiet as local machinery.
	args.SetBool( "s_occlusion", security );
	args.SetFloat( "s_volume", security ? 2.0f : -12.0f );
	args.SetFloat( "s_mindistance", security ? 900.0f : 96.0f );
	args.SetFloat( "s_maxdistance", security ? 2800.0f : 560.0f );
	args.SetFloat( "wait", security ? 3.2f : 12.0f );
	args.SetFloat( "random", security ? 0.0f : 3.0f );
	// idSound's timer owns the on/off state even during a quiet interval.
	// Preserve waitfortrigger so the authored security callbacks still toggle it.
	return true;
}

#endif
