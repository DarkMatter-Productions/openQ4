/*
 * openQ4: squad patches for The Awakening's marines.
 * See LICENSES/QUAKE-4-SDK-EULA.rtf and SquadPatches.h.
 *
 * The armoured marine wears its squad on two decal surfaces, and a squad skin
 * swaps them; without one it wears Rhino, Kane's squad in Quake 4. The
 * expansion names each marine's squad in npc_description but dresses few of
 * them to match: its own squad was renamed from Viper to Falcon late on, yet
 * persona_viper still hands every Falcon marine Viper's patch, and most of the
 * marines it borrows from other squads keep Rhino's. Quake 4 draws nine squads;
 * openQ4 draws Falcon, Fox, Atlas, Hades and Razor (pak3,
 * skins/openq4_awakening_squads.skin).
 *
 * Only a marine with no skin or a squad skin is changed, so a fatigues, burnt
 * or otherwise dressed body keeps its look; the tech, medic, doctor and
 * fatigues meshes have no squad decal, so a squad skin leaves them as they were.
 */

#include "SquadPatches.h"

struct awakeningSquadPatch_t {
	const char *squad;		// the English description the content writes
	const char *stringId;	// the language-table entry some maps write instead
	const char *skin;		// empty: Quake 4's default, Rhino
};

static const awakeningSquadPatch_t awakeningSquadPatches[] = {
	{ "Falcon Squad",	NULL,			"skins/openq4/awakening/marine/falcon" },
	{ "Fox Squad",		NULL,			"skins/openq4/awakening/marine/fox" },
	{ "Atlas Squad",	NULL,			"skins/openq4/awakening/marine/atlas" },
	{ "Hades Squad",	NULL,			"skins/openq4/awakening/marine/hades" },
	{ "Razor Squad",	NULL,			"skins/openq4/awakening/marine/razor" },
	{ "Rhino Squad",	"#str_400214",	"" },
	{ "Viper Squad",	"#str_400233",	"skins/models/characters/marine/viper" },
	{ "Eagle Squad",	"#str_400266",	"skins/models/characters/marine/eagle" },
	{ "Raven Squad",	"#str_400230",	"skins/models/characters/marine/raven" },
	{ "Wolf Squad",		"#str_400260",	"skins/models/characters/marine/wolf" },
	{ "Badger Squad",	"#str_400207",	"skins/models/characters/marine/badger" },
	{ "Cobra Squad",	"#str_400290",	"skins/models/characters/marine/cobra" },
	{ "Warthog Squad",	"#str_400294",	"skins/models/characters/marine/warthog" },
	{ "Kodiak Squad",	"#str_400212",	"skins/models/characters/marine/kodiak" },
};

static const int awakeningSquadPatchCount = (int)( sizeof( awakeningSquadPatches ) / sizeof( awakeningSquadPatches[0] ) );

// Falcon's sergeant, placed in m03 and m09 by his own class with no description.
static const char *const awakeningFalconClasses[] = {
	"char_q4x_marine_dekard",
};

static const awakeningSquadPatch_t *Awakening_SquadNamed( const char *description ) {
	for ( int i = 0; i < awakeningSquadPatchCount; ++i ) {
		const awakeningSquadPatch_t &patch = awakeningSquadPatches[i];
		if ( idStr::Icmp( description, patch.squad ) == 0 ||
			( patch.stringId != NULL && idStr::Icmp( description, patch.stringId ) == 0 ) ) {
			return &patch;
		}
	}
	return NULL;
}

// A skin that only chooses the patch: no skin, or one of the squads'.
static bool Awakening_IsSquadSkin( const char *skin ) {
	if ( skin[0] == '\0' ) {
		return true;
	}
	for ( int i = 0; i < awakeningSquadPatchCount; ++i ) {
		if ( idStr::Icmp( skin, awakeningSquadPatches[i].skin ) == 0 ) {
			return true;
		}
	}
	return false;
}

void Awakening_ApplySquadPatch( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return;
	}
	const awakeningSquadPatch_t *patch = NULL;
	const char *description = args.GetString( "npc_description" );
	if ( description[0] != '\0' ) {
		patch = Awakening_SquadNamed( description );
	} else {
		const char *classname = args.GetString( "classname" );
		for ( int i = 0; i < (int)( sizeof( awakeningFalconClasses ) / sizeof( awakeningFalconClasses[0] ) ); ++i ) {
			if ( idStr::Icmp( classname, awakeningFalconClasses[i] ) == 0 ) {
				patch = &awakeningSquadPatches[0];
				break;
			}
		}
	}
	if ( patch == NULL ) {
		return;
	}
	const char *skin = args.GetString( "skin" );
	if ( idStr::Icmp( skin, patch->skin ) == 0 || !Awakening_IsSquadSkin( skin ) ) {
		return;
	}
	if ( patch->skin[0] != '\0' && declManager->FindSkin( patch->skin, false ) == NULL ) {
		return;
	}
	args.Set( "skin", patch->skin );
}

// m01's Navajas classes name Darnell's persona, copied from the Darnell classes
// above them in m01_stranarus_trench.def. The persona brings the name the
// crosshair shows and the head, so the whole mission called Navajas "PFC
// Darnell" and gave him Darnell's face. Every later mission names his own.
static const char *const awakeningNavajasM01Classes[] = {
	"m01_navajas",
	"m01_navajas_unarmed",
};

void Awakening_RepairPersona( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ||
		idStr::Icmp( args.GetString( "def_persona" ), "persona_q4x_darnell_pfc" ) != 0 ) {
		return;
	}
	const char *classname = args.GetString( "classname" );
	for ( int i = 0; i < (int)( sizeof( awakeningNavajasM01Classes ) / sizeof( awakeningNavajasM01Classes[0] ) ); ++i ) {
		if ( idStr::Icmp( classname, awakeningNavajasM01Classes[i] ) == 0 ) {
			if ( gameLocal.FindEntityDefDict( "persona_q4x_navajas_pvt", false ) != NULL ) {
				args.Set( "def_persona", "persona_q4x_navajas_pvt" );
			}
			return;
		}
	}
}

// Razor Squad continuity across m02_trianfac and m03_airassault:
// - m02's razor3 lies wounded beside Garrett as a plain char_q4x_marine with no
//   name, squad description or head, so he falls back to "Unnamed", Rhino's
//   patch and Kane's default face. The next level (m03_airassault) evacuates
//   Razor's wounded survivor on the Falcon gunship as "PFC Ridge"
//   (char_marine_npc_woundedmarine_m03), giving him Garrett's head
//   (char_marinehead_gen_white_4). Give razor3 PFC Ridge's identity and Razor
//   Squad description (so Awakening_ApplySquadPatch dresses him in Razor's
//   patch), and give PFC Ridge a distinct face (char_marinehead_gen_white_3) in
//   both m02 and m03 so he is neither Kane nor Garrett's twin.
// - m02's razor2 is introduced by Corporal Gray as "Sergeant Garrett"
//   (vo_razor1_damnglad), while persona_q4x_Garrett_pfc names him "PFC Garrett".
//   Promote his nameplate and subtitle speaker label to "SGT Garrett" unless
//   content already overrides it.
static const char *const awakeningRidgeHead = "char_marinehead_gen_white_3";

static bool Awakening_IsMap( const char *expectedMap ) {
	idStr map = gameLocal.GetMapName();
	map.BackSlashesToSlashes();
	map.StripFileExtension();
	return map.Icmp( expectedMap ) == 0;
}

void Awakening_RepairMarineIdentity( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return;
	}
	const char *classname = args.GetString( "classname" );
	if ( !idStr::Icmp( args.GetString( "def_persona" ), "persona_q4x_Garrett_pfc" ) &&
		!idStr::Icmp( args.GetString( "npc_name" ), "PFC Garrett" ) ) {
		args.Set( "npc_name", "SGT Garrett" );
		return;
	}
	if ( !idStr::Icmp( classname, "char_marine_npc_woundedmarine_m03" ) ) {
		if ( !idStr::Icmp( args.GetString( "npc_name" ), "PFC Ridge" ) &&
			!idStr::Icmp( args.GetString( "def_head" ), "char_marinehead_gen_white_4" ) &&
			!args.GetString( "override_head" )[0] &&
			gameLocal.FindEntityDef( awakeningRidgeHead, false ) != NULL ) {
			args.Set( "def_head", awakeningRidgeHead );
		}
		return;
	}
	if ( !idStr::Icmp( args.GetString( "name" ), "razor3" ) &&
		!idStr::Icmp( classname, "char_q4x_marine" ) &&
		!args.GetString( "def_persona" )[0] &&
		Awakening_IsMap( "maps/game/m02_trianfac" ) ) {
		const char *npcName = args.GetString( "npc_name" );
		if ( !npcName[0] || !idStr::Icmp( npcName, "#str_107521" ) ) {
			args.Set( "npc_name", "PFC Ridge" );
		}
		if ( !args.GetString( "npc_description" )[0] ) {
			args.Set( "npc_description", "Razor Squad" );
		}
		const char *head = args.GetString( "def_head" );
		if ( ( !head[0] || !idStr::Icmp( head, "char_marinehead_default" ) ) &&
			!args.GetString( "override_head" )[0] &&
			gameLocal.FindEntityDef( awakeningRidgeHead, false ) != NULL ) {
			args.Set( "def_head", awakeningRidgeHead );
		}
	}
}

void Awakening_PrecacheMarineIdentity( void ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return;
	}
	if ( Awakening_IsMap( "maps/game/m02_trianfac" ) || Awakening_IsMap( "maps/game/m03_airassault" ) ) {
		gameLocal.FindEntityDef( awakeningRidgeHead, false );
	}
}
