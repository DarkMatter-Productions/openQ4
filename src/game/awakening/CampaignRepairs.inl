/*
 * openQ4 campaign repairs. See LICENSES/QUAKE-4-SDK-EULA.rtf.
 * Only redirects identified alpha callbacks; installed maps remain untouched.
 */

#include "PrisonAlarms.h"

static int Awakening_PrepareCampaignRepairs( idMapFile *map ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return 0;
	}
	idStr name = map->GetName();
	name.BackSlashesToSlashes();
	name.StripFileExtension();
	const int chapter = !name.Icmp( "maps/game/m03_airassault" ) ? 3 :
		!name.Icmp( "maps/game/m04_prison" ) ? 4 : 0;
	if ( !chapter ) {
		return 0;
	}
	// Same-name replacement maps own their scripts. Require the recovered
	// entry points and authored destinations before compiling dependent helpers.
	const bool originalFunctions = chapter == 3 ?
		gameLocal.program.FindFunction( "map_m03aa::engineFireOut" ) != NULL &&
		gameLocal.program.FindFunction( "map_m03aa::dropshiphealthcheck" ) != NULL :
		gameLocal.program.FindFunction( "cellblock1UpperSpawnMove" ) != NULL &&
		gameLocal.program.FindFunction( "unlockSecRoomDoors" ) != NULL &&
		gameLocal.program.FindFunction( "squadTopLoop7Pos" ) != NULL &&
		gameLocal.program.FindFunction( "cellblock3_prisoners" ) != NULL;
	bool anchorA = false, anchorB = false;
	for ( int i = 1; i < map->GetNumEntities(); ++i ) {
		const idDict &args = map->GetEntity( i )->epairs;
		if ( chapter == 3 ) {
			anchorA |= !idStr::Icmp( args.GetString( "name" ), "forwardgui" ) &&
				!idStr::Icmp( args.GetString( "gui_Parm3" ), "map_m03aa::engineFireOut" );
			anchorB |= !idStr::Icmp( args.GetString( "name" ), "drop_ship" );
		} else {
			anchorA |= !idStr::Icmp( args.GetString( "name" ), "CB1_upr_cvr_pos_1" );
			anchorB |= !idStr::Icmp( args.GetString( "name" ), "CB1_lwr_cvr_pos_1" );
		}
	}
	if ( !originalFunctions || !anchorA || !anchorB ) {
		return 0;
	}
	const char *script = chapter == 3 ? "scripts/openq4/awakening/m03_airassault.script" :
		"scripts/openq4/awakening/m04_prison_v4.script";
	if ( fileSystem->ReadFile( script, NULL, NULL ) <= 0 ) {
		gameLocal.Warning( "Awakening m%02d repairs unavailable: missing %s", chapter, script );
		return 0;
	}
	// Map script files participate in ordinary save recompilation. Never rewrite
	// the installed alpha program or its statement layout underneath old saves.
	gameLocal.program.CompileFile( script );
	return chapter;
}

// Cast by placement, not spawn order. Only the cell interiors use these
// bodies. Keep the corridor casualties, Hoff, the drag scene and Strauss.
static bool Awakening_CastPrisoner( idDict &args ) {
	const char *name = args.GetString( "name" );
	const bool dead = !idStr::Icmpn( name, "env_ragdoll_corpse_standard_", sizeof( "env_ragdoll_corpse_standard_" ) - 1 );
	if ( idStr::Icmp( args.GetString( "classname" ), dead ? "env_ragdoll_corpse_standard" : "char_marine_unarmed" ) ||
		args.FindKey( "model" ) || args.FindKey( "skin" ) || args.FindKey( "def_head" ) ||
		args.FindKey( "oq4_activatePose" ) ) {
		return false;
	}
	static const struct { const char *name; int variant; } cast[] = {
		{ "cellblock0_prisoner_1", 3 }, { "cellblock0_prisoner_2", 4 }, { "cellblock0_prisoner_3", 1 },
		{ "cellblock0_prisoner_4", 2 }, { "cellblock0_prisoner_5", 5 },
		{ "cellblock1_prisoner_01", 1 }, { "cellblock1_prisoner_02", 5 }, { "cellblock1_prisoner_03", 4 },
		{ "cellblock1_prisoner_05", 3 }, { "cellblock1_prisoner_07", 2 }, { "cellblock1_prisoner_08", 1 },
		{ "cellblock2_prisoner_1", 3 }, { "cellblock2_prisoner_2", 2 }, { "cellblock2_prisoner_3", 5 },
		{ "cellblock2_prisoner_4", 4 }, { "cellblock2_prisoner_5", 1 }, { "cellblock2_prisoner_6", 3 },
		{ "cellblock2_prisoner_7", 2 },
		{ "cellblock3_prisoner_1", 4 }, { "cellblock3_prisoner_2", 1 }, { "cellblock3_prisoner_3", 5 },
		{ "cellblock3_prisoner_4", 3 }, { "cellblock3_prisoner_5", 2 }, { "cellblock3_prisoner_6", 4 },
		{ "cellblock3_prisoner_7", 1 },
		{ "env_ragdoll_corpse_standard_16", 1 }, { "env_ragdoll_corpse_standard_17", 3 },
		{ "env_ragdoll_corpse_standard_18", 2 }, { "env_ragdoll_corpse_standard_19", 5 },
		{ "env_ragdoll_corpse_standard_22", 2 }, { "env_ragdoll_corpse_standard_23", 4 },
		{ "env_ragdoll_corpse_standard_30", 3 }, { "env_ragdoll_corpse_standard_24", 1 },
		{ "env_ragdoll_corpse_standard_25", 5 }, { "env_ragdoll_corpse_standard_26", 4 },
		{ "env_ragdoll_corpse_standard_27", 2 }, { "env_ragdoll_corpse_standard_28", 3 },
		{ "env_ragdoll_corpse_standard_29", 5 }
	};
	int occurrences[5] = {};
	for ( const auto &slot : cast ) {
		if ( idStr::Icmp( name, slot.name ) ) {
			occurrences[slot.variant - 1]++;
			continue;
		}
		const idStr classname = va( "%s_oq4_prisoner_%d", dead ? "env" : "char", slot.variant );
		const idDeclEntityDef *def = gameLocal.FindEntityDef( classname, false );
		if ( !def ) {
			return false;
		}
		const idDeclModelDef *model = static_cast<const idDeclModelDef *>(
			declManager->FindType( DECL_MODELDEF, def->dict.GetString( "model" ), false ) );
		if ( !model || !model->ModelHandle() || model->ModelHandle()->IsDefaultModel() ) {
			return false;
		}
		if ( dead ) {
			// Stacked cells reuse exactly the same drop. Roll each body
			// around its long axis, preserving the authored position and
			// direction of fall. Let the marine AF settle against the cell.
			static const float roll[] = { 68.0f, 160.0f, 0.0f, -85.0f, 112.0f };
			idMat3 axis;
			if ( args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) ) {
				args.SetMatrix( "rotation", idAngles( 0, roll[slot.variant - 1], 0 ).ToMat3() * axis );
			}
		} else {
			const char *pose = args.GetString( "on_activate" );
			if ( !*pose || !model->GetAnim( pose ) ) {
				return false;
			}
			args.Set( "oq4_activatePose", pose );
			// TALK_BUSY walks numbered replies once per actor. Give the
			// next man with this voice a different opening response.
			const int offset = occurrences[slot.variant - 1] % 3;
			if ( offset && def->dict.FindKey( "lipsync_busy_3" ) ) {
				for ( int i = 0; i < 3; ++i ) {
					const char *line = def->dict.GetString( va( "lipsync_busy_%d", 1 + ( offset + i ) % 3 ) );
					args.Set( va( "lipsync_busy_%d", 1 + i ), line );
				}
			}
		}
		args.Set( "classname", classname );
		return true;
	}
	return false;
}

// Fallback for installations without the new actors. The prisoners and
// the conveyor's tube marines name the pose they hold once
// triggered in on_activate, a Doom 3 key no Quake 4 code reads; the script's
// matching aiScriptedAnimLoop calls are commented out. They were placed as
// retail unarmed marines, whose model lacks the poses. The expansion's own
// unarmed marine (char_q4x_marine_unarmed) is that class with the same mesh
// and a model that has the kneeling and waving poses; a pose it lacks keeps
// the authored idle. The conveyor's marines float in their pods as retail's
// naked marine, the only model with the floating pose. (Retail's non-AI
// env_tube_marines cannot be used: its model names an anim that never shipped.)
static void Awakening_RepairPrisonerPose( idDict &args ) {
	if ( Awakening_CastPrisoner( args ) ) {
		return;
	}
	const char *pose = args.GetString( "on_activate" );
	if ( !*pose || idStr::Icmp( args.GetString( "classname" ), "char_marine_unarmed" ) ||
		args.FindKey( "model" ) || args.FindKey( "oq4_activatePose" ) ) {
		return;
	}
	const bool tube = !idStr::Icmp( pose, "med_tube_float" ) &&
		!idStr::Icmpn( args.GetString( "bind" ), "transport_pod_", 14 );
	const char *modelName = tube ? "model_char_marine_naked" : "model_char_q4x_marine";
	const idDeclModelDef *model = static_cast<const idDeclModelDef *>(
		declManager->FindType( DECL_MODELDEF, modelName, false ) );
	if ( model == NULL || !model->GetAnim( pose ) ||
		( tube && gameLocal.FindEntityDef( "char_marine_naked", false ) == NULL ) ) {
		return;
	}
	if ( tube ) {
		// Its definition names a placeholder talker; these marines are unconscious.
		args.Set( "classname", "char_marine_naked" );
		args.Set( "npc_name", "" );
	} else {
		args.Set( "model", modelName );
	}
	args.Set( "oq4_activatePose", pose );
}

static void Awakening_RepairPrisonScenes( idDict &args ) {
	const char *name = args.GetString( "name" );
	const char *type = args.GetString( "classname" );
	if ( !idStr::Icmp( type, "monster_scientist" ) &&
		( !idStr::Icmp( name, "monster_scientist_8" ) || !idStr::Icmp( name, "monster_scientist_1" ) ) ) {
		args.Set( "oq4_flyDirectTo", "scientist_moveTo_2" );
	} else if ( !idStr::Icmp( name, "scientist_moveTo_2" ) && !idStr::Icmp( type, "target_null" ) &&
		!idStr::Icmp( args.GetString( "origin" ), "1088 -1280 502" ) ) {
		// The floor marker is six units above the deck. The scientist's
		// origin is at hover height, 48 units above it.
		args.Set( "origin", "1088 -1280 544" );
	} else if ( ( !idStr::Icmp( name, "grunt_dragger_1" ) || !idStr::Icmp( name, "grunt_dragee" ) ) &&
		!idStr::Icmp( args.GetString( "anim" ), "pr_drag_marine" ) && args.GetBool( "undying" ) ) {
		// The two synchronized takes share a fixed origin at the *end* of
		// the drag, right across the scientist's flight. Their stationary
		// bodies block both the partner's wake-up and the scientist's exit.
		args.SetBool( "big_monster", true );
		args.SetBool( "noDamage", true );
	} else if ( !idStr::Icmp( name, "cinematic_strauss_dekard" ) &&
		!idStr::Icmp( type, "char_marine_npc_dekard_prison1" ) && !args.FindKey( "hidesurface5" ) ) {
		// Both hands strike the glass. Use the unarmed marine's rifle mask.
		args.Set( "hidesurface5", "models/weapons/mp_guns/w_mg_lo" );
	} else if ( !idStr::Icmp( name, "cinematic_endLevel_dekard" ) &&
		!idStr::Icmp( type, "char_marine_npc_dekard_prison1" ) && args.GetBool( "cinematic" ) ) {
		// The invisible player remains above the actors as the lift descends.
		args.SetBool( "lookAtPlayer", false );
	} else if ( !idStr::Icmp( name, "trigger_hurt_2" ) && !idStr::Icmp( type, "trigger_hurt" ) &&
		!idStr::Icmp( args.GetString( "def_damage" ), "damage_crush" ) &&
		!idStr::Icmp( args.GetString( "origin" ), "96 2576 -992" ) ) {
		// The entire lift crosses this pit trigger. Its 9999 damage used
		// to kill the tank underground and fire enableExitLift mid-ascent.
		args.SetBool( "playerOnly", true );
	} else if ( !idStr::Icmp( name, "trigger_relay_38" ) && !idStr::Icmp( type, "trigger_relay" ) &&
		!idStr::Icmp( args.GetString( "target" ), "target_endlevel_1" ) && !args.FindKey( "call" ) &&
		gameLocal.program.FindFunction( "openq4PrisonExit" ) ) {
		args.Delete( "target" );
		args.Set( "call", "openq4PrisonExit" );
	} else if ( !idStr::Icmp( type, "func_fx" ) ) {
		// The damaged gallery names development files. Prefer them if
		// supplied, otherwise use their installed Quake 4 counterparts.
		static const struct { const char *original; const char *replacement; } effects[] = {
			{ "effects/test/mvainio/scorchsmoke.fx", "effects/smoke/scorchsmoke_32.fx" },
			{ "effects/ambient/sparks_generic.fx", "effects/sparks/generic.fx" },
			{ "effects/ambient/sparks_generic4.fx", "effects/sparks/generic4.fx" },
			{ "effects/fire/medium_id.fx", "effects/fire/spot_32.fx" },
			{ "effects/fire/medium.fx", "effects/fire/spot_32.fx" }
		};
		for ( int i = 0; i < (int)( sizeof( effects ) / sizeof( effects[0] ) ); i++ ) {
			if ( !idStr::Icmp( args.GetString( "fx" ), effects[i].original ) &&
				fileSystem->ReadFile( effects[i].original, NULL, NULL ) <= 0 &&
				fileSystem->ReadFile( effects[i].replacement, NULL, NULL ) > 0 ) {
				args.Set( "fx", effects[i].replacement );
				break;
			}
		}
	} else if ( !idStr::Icmp( type, "func_static" ) ) {
		if ( !idStr::Icmp( args.GetString( "gui2" ), "guis/common/strogg/security.gui" ) &&
			fileSystem->ReadFile( "guis/common/strogg/security.gui", NULL, NULL ) <= 0 ) {
			args.Set( "gui2", "guis/monitors/strogg/common6.gui" );
		}
		if ( !idStr::Icmp( args.GetString( "gui" ), "guis/common/strogg/warn_donotenter.gui" ) &&
			fileSystem->ReadFile( "guis/common/strogg/warn_donotenter.gui", NULL, NULL ) <= 0 ) {
			args.Set( "gui", "guis/common/strogg/wsign.gui" );
		}
	}
}

// Keep the Bio-Processing actor and script hooks. Only the unnamed men
// in the original pods need a different body and head.
static void Awakening_CastBioPrisoner( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() || !gameLocal.program.FindFunction( "oq4_m05::main" ) ||
		idStr::Icmp( args.GetString( "anim" ), "floating_tube" ) || !args.GetBool( "passive" ) ||
		!args.GetBool( "notarget" ) || !args.GetBool( "no_idle_chatter" ) || args.FindKey( "model" ) ||
		args.FindKey( "skin" ) || args.FindKey( "def_head" ) || args.FindKey( "override_head" ) || args.FindKey( "def_persona" ) ) {
		return;
	}
	static const struct { const char *name, *pod; int variant; } cast[] = {
		{ "tubemarine1", "transport_pod_1", 1 }, { "tubemarine2", "transport_pod_2", 2 },
		{ "tubemarine3", "transport_pod_3", 3 }, { "tubemarine4", "transport_pod_4", 4 },
		{ "tubemarine5", "transport_pod_5", 5 }, { "tubemarine6", "transport_pod_6", 2 },
		{ "pl_tubemarine_0", "painlord_pod_0", 5 }, { "pl_tubemarine_1", "painlord_pod_1", 1 },
		{ "pl_tubemarine_2", "painlord_pod_2", 3 }, { "pl_tubemarine_3", "painlord_pod_3", 4 }
	};
	for ( const auto &slot : cast ) {
		if ( idStr::Icmp( args.GetString( "name" ), slot.name ) || idStr::Icmp( args.GetString( "bind" ), slot.pod ) ) {
			continue;
		}
		const idDeclEntityDef *def = gameLocal.FindEntityDef( va( "char_oq4_prisoner_%d", slot.variant ), false );
		const idDeclModelDef *model = static_cast<const idDeclModelDef *>(
			declManager->FindType( DECL_MODELDEF, "model_oq4_bio_prisoner", false ) );
		if ( !def || !model || !model->ModelHandle() || model->ModelHandle()->IsDefaultModel() || !model->GetAnim( "floating_tube" ) ) {
			return;
		}
		args.Set( "model", "model_oq4_bio_prisoner" );
		args.Set( "skin", def->dict.GetString( "skin" ) );
		args.Set( "def_head", def->dict.GetString( "def_head" ) );
		args.Set( "override_head", def->dict.GetString( "def_head" ) );
		args.Set( "def_persona", "" );
		args.Set( "npc_name", "" );
		args.Set( "chatter_rate_idle", "0" );
		return;
	}
}

static void Awakening_RepairMapArgs( int chapter, idDict &args ) {
	if ( !idStr::Icmp( args.GetString( "classname" ), "char_marine_bioproc_unarmed" ) ) {
		Awakening_CastBioPrisoner( args );
	}
	const char *name = args.GetString( "name" );
	// The first bay floor and balcony have no walk areas. Keep the placed
	// tethers and use local steering on just the approaches across the gap.
	if ( ( !idStr::Icmp( name, "monster_gunner_2" ) || !idStr::Icmp( name, "ai_tether_radius_8" ) ||
			!idStr::Icmp( name, "ai_tether_radius_10" ) || !idStr::Icmp( name, "ai_tether_radius_11" ) ||
			!idStr::Icmp( name, "ai_tether_radius_12" ) ) &&
			!gameLocal.isMultiplayer && FS_AwakeningActive() && gameLocal.program.FindFunction( "oq4_linkBayEncounters" ) ) {
		if ( !idStr::Icmp( args.GetString( "classname" ), "ai_tether_radius" ) ) {
			args.SetBool( "oq4_bayApproach", true );
		} else if ( !idStr::Icmp( args.GetString( "classname" ), "monster_gunner_long_distance" ) ) {
			// aas48 contains only area zero. The gunner needs an AAS to
			// accept a tether and fits the convoy's larger ground hull.
			if ( !args.FindKey( "hide" ) ) { args.Set( "hide", "1" ); }
			if ( !args.FindKey( "use_aas" ) && !gameLocal.GetAAS( "aas48" ) && gameLocal.GetAAS( "aas96" ) ) {
				args.Set( "use_aas", "aas96" );
			}
		}
		return;
	}
	// Before merging defaults, put the rescued technician in the fifth
	// landing slot. The medic died in Bio-Processing. Only MCC v3 moves
	// this actor and removes him with the other four landing doubles.
	if ( !idStr::Icmp( name, "mitchell_intro" ) && !gameLocal.isMultiplayer && FS_AwakeningActive() &&
		gameLocal.program.FindFunction( "oq4_m06::openq4_straussTalk" ) &&
		!idStr::Icmp( args.GetString( "classname" ), "char_q4x_mcc_marine_medic" ) &&
		!idStr::Icmp( args.GetString( "def_persona" ), "persona_q4x_mitchell_pvt" ) ) {
		args.Set( "classname", "char_q4x_mcc_marine_tech_unarmed" );
		args.Set( "def_persona", "persona_q4x_strauss_pvt" );
		args.Set( "name", "strauss_intro" );
		return;
	}
	if ( chapter == 3 && !idStr::Icmp( name, "forwardgui" ) &&
		!idStr::Icmp( args.GetString( "gui_Parm3" ), "map_m03aa::engineFireOut" ) ) {
		args.Set( "gui_Parm3", "oq4_m03::restartEngine" );
	} else if ( chapter == 3 && !idStr::Icmp( args.GetString( "classname" ), "func_spawner" ) &&
		!idStr::Icmpn( args.GetString( "call_spawned" ), "map_m03aa::", 11 ) && !args.FindKey( "call" ) ) {
		// the gunship battle's ships: Tak calls each launch (oq4_m03::shipLaunching).
		// "call" runs before the alpha's own call_spawned, which the spawner keeps.
		args.Set( "call", "oq4_m03::shipLaunching" );
	} else if ( chapter == 4 ) {
		Awakening_RepairPrisonAlarm( args );
		Awakening_RepairPrisonScenes( args );
		if ( !idStr::Icmp( name, "trigger_relay_15" ) &&
			!idStr::Icmp( args.GetString( "call" ), "unlockSecRoomDoors" ) ) {
			args.Set( "call", "oq4_m04_v3::unlockSecurity" );
		}
		if ( !idStr::Icmp( name, "trigger_once_155" ) &&
			!idStr::Icmp( args.GetString( "call" ), "gruntAndGunnerAttack" ) ) {
			args.Set( "call", "oq4_m04_v3::turretApproach" );
		}
		if ( !idStr::Icmp( name, "tunnel_bot" ) &&
			!idStr::Icmp( args.GetString( "script_init" ), "tunnelReparBotWorking" ) ) {
			args.Set( "script_init", "oq4_m04::tunnelRepair" );
		}
		// rvMonsterTurret owns its idle/scan animation. playCycle is a mover
		// event and the alpha's initializer only produces unsupported-event warnings.
		if ( !idStr::Icmp( args.GetString( "classname" ), "env_q4x_prison_camera" ) &&
			!idStr::Icmp( args.GetString( "script_init" ), "secCamStart" ) ) {
			args.Delete( "script_init" );
			if ( !args.FindKey( "mins" ) && !args.FindKey( "maxs" ) && !args.FindKey( "size" ) ) {
				// The def's upright actor box reaches into the upper cell doors,
				// keeping camera 8 in Wait_Activated. The hanging camera's idle/scan
				// bounds span z=-35.16..3.80 and a horizontal radius below 31 units.
				// Cover its complete sweep at any map yaw without changing its pose.
				args.Set( "mins", "-32 -32 -36" );
				args.Set( "maxs", "32 32 4" );
			}
		}
		const bool upper = !idStr::Icmp( name, "target_null_41" ) || !idStr::Icmp( name, "target_null_42" );
		const bool lower = !idStr::Icmp( name, "target_null_47" ) || !idStr::Icmp( name, "target_null_48" );
		if ( ( upper || lower ) && !idStr::Icmp( args.GetString( "classname" ), "target_null" ) &&
			!idStr::Icmp( args.GetString( "spawn_script_init" ), "cellblock1UpperSpawnMove" ) ) {
			args.Set( "spawn_script_init", lower ? "oq4_m04_v2::lowerReinforcement" : "oq4_m04_v2::upperReinforcement" );
		}
		// Burst is the base weapon's attack, not a shipped upgrade. Do not invent
		// an upgrade or grant the later flamethrower in its place.
		if ( !idStr::Icmp( name, "target_give_1" ) &&
			!idStr::Icmp( args.GetString( "item13" ), "weaponmod_goobgun_burst" ) &&
			gameLocal.FindEntityDef( "weaponmod_goobgun_burst", false ) == NULL ) {
			args.Delete( "item13" );
		}
		Awakening_RepairPrisonerPose( args );
	}
}

// The alpha's cellblock2_prisoners ends with the same procedure as
// candidCamScientist1, but only the camera's scientist was placed. Spawn
// the missing actor after the map entities so their indices stay intact.
// Its name binds the existing script global, including across save/load.
static void Awakening_RestoreCellblockScientist() {
	const char *name = "monster_scientist_7";
	const char *work = "work_on_human3_loop";
	const idEntity *trigger = gameLocal.FindEntity( "turretWaveOverTrig" );
	const idEntity *patient = gameLocal.FindEntity( "func_static_54173" );
	const idEntity *reference = gameLocal.FindEntity( "monster_scientist_5" );
	if ( gameLocal.FindEntity( name ) || !gameLocal.program.FindFunction( "cellblock2_prisoners" ) ||
		!trigger || idStr::Icmp( trigger->spawnArgs.GetString( "call2" ), "cellblock2_prisoners" ) ||
		!patient || idStr::Icmp( patient->spawnArgs.GetString( "model" ), "models/characters/bodies_parts/autopsy.lwo" ) ||
		!reference || idStr::Icmp( reference->spawnArgs.GetString( "classname" ), "monster_scientist" ) ||
		idStr::Icmp( reference->spawnArgs.GetString( "anim" ), work ) ) {
		return;
	}

	// Match the camera scene's reach across the patient. This gurney is
	// tilted under a scanner, so work a little farther down the torso.
	const idMat3 &axis = patient->GetPhysics()->GetAxis();
	idDict args;
	args.Set( "classname", "monster_scientist" );
	args.Set( "name", name );
	args.SetVector( "origin", patient->GetPhysics()->GetOrigin() + idVec3( -36, 16, 46 ) * axis );
	args.SetFloat( "angle", axis[0].ToYaw() );
	args.Set( "anim", work );
	args.SetBool( "hide", true );
	args.SetBool( "passive", true );
	args.SetBool( "notarget", true );
	args.SetBool( "ignore_obstacles", true );
	args.SetBool( "neverDormant", true );
	// The script calls becomeNonSolid before WakeUp calls Show. Keep its
	// zero body contents and damage immunity through that deferred show.
	args.SetBool( "big_monster", true );
	args.SetBool( "noDamage", true );
	gameLocal.SpawnEntityDef( args );
}

// The first transfer-room ambush still explicitly wakes a second scientist.
// Mirror the surviving flyer across the double doors, above the shotgunner.
// Only the two original gate guards feed the map's two-death counter.
static void Awakening_RestoreTransferScientist() {
	const idEntity *entry = gameLocal.FindEntity( "trigger_once_83" );
	const idEntity *guard = gameLocal.FindEntity( "monster_scientist_2" );
	const idEntity *frame = gameLocal.FindEntity( "strauss_transfer_frame" );
	const char *name = "monster_scientist_3";
	if ( !entry || !guard || !frame || gameLocal.FindEntity( name ) ||
		idStr::Icmp( entry->spawnArgs.GetString( "target3" ), name ) ||
		idStr::Icmp( entry->spawnArgs.GetString( "target1" ), guard->GetName() ) ||
		idStr::Icmp( guard->spawnArgs.GetString( "classname" ), "monster_scientist" ) ||
		idStr::Icmp( guard->spawnArgs.GetString( "target" ), "transfer_room_counter" ) ) {
		return;
	}
	idVec3 origin = guard->GetPhysics()->GetOrigin();
	origin.x = 2.0f * frame->GetPhysics()->GetOrigin().x - origin.x;
	origin.z += 32.0f;
	idDict args;
	args.Set( "classname", "monster_scientist" );
	args.Set( "name", name );
	args.SetVector( "origin", origin );
	args.Set( "angle", "180" );
	args.Set( "anim", "idle" );
	args.SetBool( "hide", true );
	gameLocal.SpawnEntityDef( args );
}

// Restore the missing stand-ins after all map actors. The surviving camera
// and Dekard face the lift from opposite ends of the bridge. The two live
// boarding positions are under the camera, so stage the takes farther forward.
static void Awakening_RestorePrisonExit() {
	idEntity *lift = gameLocal.FindEntity( "exit_lift" );
	const idEntity *relay = gameLocal.FindEntity( "trigger_relay_38" );
	const idEntity *camera = gameLocal.FindEntity( "camera_cine_levelEnd_1" );
	idEntity *aim = gameLocal.FindEntity( "camTarget_cine_levelEnd_1" );
	const idEntity *dekard = gameLocal.FindEntity( "cinematic_endLevel_dekard" );
	if ( !lift || !relay || !camera || !aim || !dekard ||
		idStr::Icmp( relay->spawnArgs.GetString( "call" ), "openq4PrisonExit" ) ||
		idStr::Icmp( lift->spawnArgs.GetString( "target" ), relay->GetName() ) ||
		idStr::Icmp( lift->spawnArgs.GetString( "gui" ), "guis/movers/strogg/activate_lift.gui" ) ||
		idStr::Icmp( camera->spawnArgs.GetString( "bind" ), lift->GetName() ) ||
		idStr::Icmp( camera->spawnArgs.GetString( "target" ), aim->GetName() ) ||
		idStr::Icmp( aim->spawnArgs.GetString( "bind" ), lift->GetName() ) ||
		!gameLocal.FindEntity( "tolson_cine_endLevel_face" ) || !gameLocal.FindEntity( "target_endlevel_1" ) ) {
		return;
	}
	static const struct {
		const char *actor, *standIn, *destination, *mark;
		int side;
	} squad[] = {
		{ "mitchell_RS", "cinematic_endLevel_mitchell", "mitchell_cine_endLevel_pos_1", "mitchell_exitPos_3", 32 },
		{ "tolson_RS", "cinematic_endLevel_tolson", "tolson_cine_endLevel_pos_1", "tolson_exitPos_3", -32 }
	};
	for ( int i = 0; i < 2; i++ ) {
		if ( !gameLocal.FindEntity( squad[i].actor ) || !gameLocal.FindEntity( squad[i].mark ) ||
			gameLocal.FindEntity( squad[i].standIn ) || gameLocal.FindEntity( squad[i].destination ) ) {
			return;
		}
	}
	const char *destination = "deckard_cine_endLevel_pos_1";
	if ( gameLocal.FindEntity( destination ) ) {
		return;
	}
	const idVec3 top = lift->spawnArgs.GetVector( "floorPos_2" );
	idDict args;
	args.Set( "classname", "target_null" );
	args.Set( "name", destination );
	args.SetVector( "origin", top + idVec3( -64, -24, -50 ) );
	if ( !gameLocal.SpawnEntityDef( args ) ) {
		return;
	}
	for ( int i = 0; i < 2; i++ ) {
		const idDict &original = gameLocal.FindEntity( squad[i].actor )->spawnArgs;
		args.Clear();
		args.Set( "classname", original.GetString( "classname" ) );
		args.Set( "name", squad[i].standIn );
		args.SetVector( "origin", dekard->GetPhysics()->GetOrigin() + idVec3( squad[i].side, -64, 0 ) );
		args.Set( "angle", "90" );
		args.Set( "anim", "idle" );
		args.SetBool( "hide", true );
		args.SetBool( "noDamage", true );
		args.SetBool( "passive", true );
		args.SetBool( "notarget", true );
		args.SetBool( "cinematic", true );
		args.SetBool( "forceWalk", true );
		args.SetBool( "lookAtPlayer", false );
		if ( original.FindKey( "def_head" ) ) {
			args.Set( "def_head", original.GetString( "def_head" ) );
		}
		if ( !gameLocal.SpawnEntityDef( args ) ) {
			return;
		}
		idVec3 mark = gameLocal.FindEntity( squad[i].mark )->GetPhysics()->GetOrigin();
		mark.y = top.y - 64;
		args.Clear();
		args.Set( "classname", "target_null" );
		args.Set( "name", squad[i].destination );
		args.SetVector( "origin", mark );
		if ( !gameLocal.SpawnEntityDef( args ) ) {
			return;
		}
	}
	aim->SetOrigin( top + idVec3( -132, -52, 0 ) );
	lift->spawnArgs.SetBool( "oq4_scriptedDescent", true );
}

static void Awakening_StartCampaignRepairs( int chapter ) {
	if ( chapter == 3 ) {
		// The alpha misspells one reference at the start of the first attack wave.
		// Bind its existing script slot without renaming the real actor or changing
		// bytecode. Script globals then preserve the reference across saves.
		if ( !gameLocal.FindEntity( "navjas" ) ) {
			gameLocal.program.SetEntity( "navjas", gameLocal.FindEntity( "navajas" ) );
		}
		// openQ4's own cargo-fire reminder (oq4_m03::remindCargoFire) is named by no
		// map key, so the precache never sees it: load it, and its caption, with the
		// level. With the alpha's voices it is undeclared and the radio stays silent.
		const char *reminder = Awakening_RecordedLine( "vo_marks_dekusecoldcan" );
		if ( declManager->FindType( DECL_SOUND, reminder, false ) != NULL ) {
			declManager->FindType( DECL_LIPSYNC, reminder, false );
		}
		const function_t *monitor = gameLocal.program.FindFunction( "oq4_m03::monitorRepairs" );
		if ( monitor ) {
			( new idThread( monitor ) )->DelayedStart( 0 );
		}
	} else if ( chapter == 4 ) {
		Awakening_RestoreCellblockScientist();
		Awakening_RestoreTransferScientist();
		Awakening_RestorePrisonExit();
		// Lieutenant Rose is only a voice on the prison's radio, so no placed
		// entity's keys name his lines and the precache never sees them or their
		// captions: load them with the level. Besides the seven the alpha plays,
		// oq4_m04_v4::roseRadio plays his four lines the alpha recorded and never
		// played, and openQ4's own lines in his voice. With the alpha's voices the
		// originals are undeclared and the radio stays silent for them.
		static const char * const roseLines[] = {
			"vo_fox1_thisisrose", "vo_fox1_rogfalcsplit", "vo_fox1_pointdir", "vo_fox1_copymovein",
			"vo_fox1_extractcomp", "vo_fox1_thanksfalc", "vo_fox1_roggetout",
			"vo_fox1_whereareyou", "vo_fox1_falcdouble", "vo_fox1_keepsquiboffa", "vo_fox1_damcover",
			"vo_fox1_conveyors", "vo_fox1_holding", "vo_fox1_behindyou", "vo_fox1_firstcell",
			"vo_fox1_lowerteam", "vo_fox1_bestman",
		};
		for ( int i = 0; i < (int)( sizeof( roseLines ) / sizeof( roseLines[ 0 ] ) ); i++ ) {
			// he speaks no lines face to face, so his captions are subtitle/<line>
			const char *line = Awakening_RecordedLine( roseLines[ i ] );
			if ( declManager->FindType( DECL_SOUND, line, false ) != NULL ) {
				declManager->FindType( DECL_LIPSYNC, va( "subtitle/%s", line ), false );
			}
		}
		const function_t *rose = gameLocal.program.FindFunction( "oq4_m04_v4::roseRadio" );
		if ( rose ) {
			( new idThread( rose ) )->DelayedStart( 0 );
		}
	}
	if ( chapter == 4 && !gameLocal.FindEntity( "gunner_3_toBridge" ) ) {
		idEntity *ambush = gameLocal.FindEntity( "trigger_once_130" );
		idEntity *bridge = gameLocal.FindEntity( "strogg_ctrlRm_jumper_1_pos_1" );
		if ( ambush && bridge && !idStr::Icmp( ambush->spawnArgs.GetString( "call" ), "bridgeGunnerGo" ) &&
			!idStr::Icmp( bridge->spawnArgs.GetString( "classname" ), "target_null" ) ) {
			// Its missing destination leaves the delayed gunner outside the fight.
			// Use the authored enemy staging point at the upper bridge approach.
			// The entrance trigger lies
			// below the catwalk, outside this gunner's connected walking AAS areas;
			// it cannot follow the marines' scripted drop to the lower platform.
			// Stay before the scripted drop; the farther marine marker is beyond
			// the platform edge. Retain this marker's authored height. Its slot is
			// serialized normally, just like the Navajas reference above.
			gameLocal.program.SetEntity( "gunner_3_toBridge", bridge );
		}
	}
	if ( chapter ) {
		gameLocal.Printf( "Awakening m%02d: campaign repairs enabled\n", chapter );
	}
}
