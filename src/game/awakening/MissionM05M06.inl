/* Independent corrections to user-supplied Awakening scripts. No recovered
 * script is bundled. Keep v1/v2 stable: saves recompile these private namespaces.
 */
struct awakeningMissionCorrection_t { const char *before; const char *after; };
static idCVar g_awakeningM05M06( "g_awakeningM05M06", "1", CVAR_GAME | CVAR_BOOL,
	"Apply Awakening M05/M06 mission corrections on fresh map starts" );

static bool Awakening_CorrectSource( idStr &source, const awakeningMissionCorrection_t *rules, int count ) {
	for ( int i = 0; i < count; ++i ) {
		const int first = source.Find( rules[i].before );
		if ( first < 0 || source.Find( rules[i].before, true, first + 1 ) >= 0 ) {
			return false;
		}
		source.Replace( rules[i].before, rules[i].after );
	}
	return true;
}

static bool Awakening_ReadMissionSource( const char *filename, idStr &source ) {
	char *buffer = NULL;
	const int length = fileSystem->ReadFile( filename, reinterpret_cast<void **>( &buffer ), NULL );
	if ( length > 0 ) {
		source = buffer;
		source.Replace( "\r\n", "\n" );
	}
	if ( buffer ) {
		fileSystem->FreeFile( buffer );
	}
	return length > 0;
}

static const awakeningMissionCorrection_t awakeningPainLordV1[] = {
	{ "float PAINLORD_DEAD = 0;", "float PAINLORD_DEAD = 0;\n\tfloat PROCESSING_INTERRUPTED = 0;" },
	{ "void redLightOn()\n\t{", "void redLightOn()\n\t{\n\t\tif ( PAINLORD_DEAD ) { return; }" },
	// Claim the light before yielding: stun and processing must not toggle the
	// spawner twice. A delayed light-on must not survive a victory.
	{ "$spinnyLight.fadeInLight( 1 );", "RED_LIGHT_ON = 1;\n\t\t\t$spinnyLight.fadeInLight( 1 );" },
	{ "sys.wait( 1 );\n\t\t\tsys.trigger( $slimy_spawner_w );\n\t\t\tRED_LIGHT_ON = 1;",
	  "if ( RED_LIGHT_ON && !PAINLORD_DEAD && isValidEntity( $slimy_spawner_w ) ) { sys.trigger( $slimy_spawner_w ); }" },
	{ "else if ( PAINLORD_PROCESSING_REQUESTED )", "else if ( PAINLORD_PROCESSING_REQUESTED && !PAINLORD_DEAD )" },
	{ "sys.trigger( $slimy_spawner_w );\n\t\t\t\t$spinnyLight.fadeOutLight( 1 );",
	  "if ( isValidEntity( $slimy_spawner_w ) ) { sys.trigger( $slimy_spawner_w ); }\n\t\t\t\t$spinnyLight.fadeOutLight( 1 );" },
	// Strauss deserves the same console-animation interrupt window as the two
	// preceding captives; the alpha kills him as soon as the boss arrives.
	{ "PAINLORD_BUSY_WORKING = 1;", "PAINLORD_BUSY_WORKING = 1;\n\t\tPROCESSING_INTERRUPTED = 0;" },
	{ "void processingBroken()\n\t{", "void processingBroken()\n\t{\n\t\tPROCESSING_INTERRUPTED = 1;" },
	{ "$moverpod4.moveTo( $processingloc_down );",
	  "while ( PAINLORD_BUSY_WORKING ) { sys.waitFrame(); }\n"
	  "\t\twhile ( PROCESSING_INTERRUPTED && !PAINLORD_DEAD ) {\n"
	  "\t\t\tsys.wait( 40 );\n\t\t\tPAINLORD_PROCESSING_REQUESTED = 1;\n\t\t\t$theboss.requestProcessing();\n"
	  "\t\t\twhile ( PAINLORD_PROCESSING_REQUESTED || PAINLORD_BUSY_WORKING ) { sys.waitFrame(); }\n\t\t}\n"
	  "\t\t$moverpod4.moveTo( $processingloc_down );" },
	{ "PAINLORD_DEAD = 1;",
	  "PAINLORD_DEAD = 1;\n\t\tPAINLORD_PROCESSING_REQUESTED = 0;\n\t\tPAINLORD_BUSY_WORKING = 0;\n"
	  "\t\tsys.killthread( \"painlord::moveToProcessingStation\" );" },
};

static const awakeningMissionCorrection_t awakeningBioV1[] = {
	// The alpha comments out obj1 and has deleted both entities. Recreate the
	// intended rescue objective with localized text and the existing UI.
	{ "void main()\n\t{", "void main()\n\t{\n"
	  "\t\tsys.setSpawnArg( \"name\", \"oq4_m05_rescue_complete\" );\n"
	  "\t\tsys.setSpawnArg( \"objectivetitle\", \"#str_231680\" );\n"
	  "\t\tsys.setSpawnArg( \"inv_objective\", \"1\" );\n"
	  "\t\tentity completion = sys.spawn( \"item_objectivecomplete\" );\n"
	  "\t\tsys.setSpawnArg( \"name\", \"oq4_m05_rescue\" );\n"
	  "\t\tsys.setSpawnArg( \"objectivetitle\", \"#str_231680\" );\n"
	  "\t\tsys.setSpawnArg( \"objectivetext\", \"#str_231681\" );\n"
	  "\t\tsys.setSpawnArg( \"inv_objective\", \"1\" );\n"
	  "\t\tsys.setSpawnArg( \"no_touch\", \"1\" );\n"
	  "\t\tsys.setSpawnArg( \"nodrop\", \"1\" );\n"
	  "\t\tsys.setSpawnArg( \"screenshot\", \"gfx/objectives/bio_findstrauss\" );\n"
	  "\t\tentity rescue = sys.spawn( \"item_objective\" );\n" },
	{ "//sys.trigger( $obj1 );", "sys.trigger( $oq4_m05_rescue );" },
	{ "//sys.trigger( $obj1_complete );", "sys.trigger( $oq4_m05_rescue_complete );" },
};

static const awakeningMissionCorrection_t awakeningMccV1[] = {
	// Mitchell dies explicitly in M05. Remove the stale landing double.
	{ "$mitchell_intro.setMoveSpeed( AIMOVESPEED_WALK );", "$mitchell_intro.remove();" },
	{ "aiScriptedMove( $mitchell_intro, $introwalk_1, 32, 0 );", "" },
	{ "$mitchell_intro.remove();\n\t\t$navajas_intro.remove();", "$navajas_intro.remove();" },
};

static const awakeningMissionCorrection_t awakeningInvasionV1[] = {
	// Spawner callbacks return through shared globals. Serialize that short
	// handshake so two flight lanes cannot steal each other's vehicle/driver.
	{ "entity spawnedFighter;", "float fighterSpawnBusy = 0;\n\tentity spawnedFighter;" },
	{ "sys.trigger( currVehicleSpawner );",
	  "while ( fighterSpawnBusy ) { sys.waitFrame(); }\n\t\t\tif ( !spawnTurret1Fighters ) { return; }\n"
	  "\t\t\tfighterSpawnBusy = 1;\n\t\t\tspawnedFighter = $null_entity;\n\t\t\tsys.trigger( currVehicleSpawner );" },
	{ "currVehicle.bind( currMoverPitch );",
	  "if ( !isValidEntity( currVehicle ) ) { fighterSpawnBusy = 0; return; }\n\t\t\tcurrVehicle.bind( currMoverPitch );" },
	{ "sys.trigger( currVehicleDriverSpawner );", "spawnedFighterDriver = $null_entity;\n\t\t\tsys.trigger( currVehicleDriverSpawner );" },
	{ "currDriver.enterVehicle( currVehicle );",
	  "fighterSpawnBusy = 0;\n\t\t\tif ( !isValidEntity( currDriver ) || !isValidEntity( currVehicle ) ) {\n"
	  "\t\t\t\tif ( isValidEntity( currDriver ) ) { currDriver.remove(); }\n"
	  "\t\t\t\tif ( isValidEntity( currVehicle ) ) { currVehicle.remove(); }\n\t\t\t\treturn;\n\t\t\t}\n"
	  "\t\t\tcurrDriver.enterVehicle( currVehicle );" },
	// Vehicle removal ejects drivers; it does not delete them. Leaving one
	// alive blocks its max_active=1 spawner on every subsequent pass.
	{ "currMover.stopSpline();", "if ( isValidEntity( currDriver ) ) { currDriver.remove(); }\n\t\t\tcurrMover.stopSpline();" },
	{ "float TURRET_DEAD = 0;", "float defenseStarted = 0;\n\tfloat defenseActive = 0;" },
	// The installed model's frame callback retains the original namespace.
	{ "while ( !TURRET_DEAD )", "while ( !m06b::TURRET_DEAD )" },
	{ "TURRET_DEAD = 1;", "m06b::TURRET_DEAD = 1;" },
	{ "void shipDamaged()\n\t{",
	  "void shipDamaged()\n\t{\n\t\tif ( !defenseActive ) { return; }\n\t\tdefenseActive = 0;\n"
	  "\t\tspawnTurret1Fighters = 0;\n\t\tsys.killthread( \"m06b::turretSequence\" );\n"
	  "\t\tsys.killthread( \"m06b::startTurretSpawners\" );\n\t\tsys.killthread( \"m06b::skyboxDroppods\" );\n"
	  "\t\tsys.killthread( \"m06b::fighterGroup1\" );" },
	{ "$player1.enterVehicle( $turret );  //test", "" },
	{ "thread shipDamaged();", "shipDamaged();" },
	{ "while( 1 ) \n\t\t{\n\t\t\th = $mcc_2.getHealth();",
	  "while( defenseActive )\n\t\t{\n\t\t\th = $mcc_2.getHealth();" },
	{ "void turretSequence()\n\t{",
	  "void turretSequence()\n\t{\n\t\tif ( defenseStarted ) { return; }\n\t\tdefenseStarted = 1;\n\t\tdefenseActive = 1;" },
	{ "//$turret.lock( 1 ); // uncomment for release", "$turret.lock( 1 );" },
	// Allow all three authored flyer spawners to enter before escalation.
	{ "sys.println( \"NOT YET IMPLEMENTED\" );\n\t\tsys.wait( 2 );", "sys.wait( 20 );" },
	{ "// stop spawning plz", "defenseActive = 0;\n\t\tsys.killthread( \"m06b::startTurretSpawners\" );\n"
	  "\t\tsys.killthread( \"m06b::skyboxDroppods\" );\n\t\tsys.killthread( \"m06b::fighterGroup1\" );\n\t\t// stop spawning" },
	{ "void exitTurretSequence()\n\t{", "void exitTurretSequence()\n\t{\n\t\tdefenseActive = 0;" },
	// Save after the player has left the seat and arrived inside the MCC.
	{ "thread setupRouteToHangar();\n\n\t\t$turret.lock( 0 );", "$turret.lock( 0 );" },
	{ "sys.trigger( $player_post_turret ); // info_player_teleport",
	  "sys.trigger( $player_post_turret );\n\t\tsys.waitFrame();\n\t\tthread setupRouteToHangar();" },
};

// Apply additions after the frozen v1 rules. Old saves must still compile the
// exact v1 program, including its suspended statement offsets.
static const awakeningMissionCorrection_t awakeningPainLordV2[] = {
	{ "void moveToProcessingStation()\n\t{",
	  "void moveToProcessingStation()\n\t{\n\t\tif ( PAINLORD_DEAD || PAINLORD_BUSY_WORKING ) { return; }\n"
	  "\t\tsys.threadname( \"painlord::moveToProcessingStation\" );" },
	{ "aiScriptedFaceWait( $theboss, $painlord_working_face, 1 );",
	  "if ( PAINLORD_DEAD ) { return; }\n\t\taiScriptedFaceWait( $theboss, $painlord_working_face, 1 );\n"
	  "\t\tif ( PAINLORD_DEAD ) { return; }" },
};

static const awakeningMissionCorrection_t awakeningInvasionV2[] = {
	// Entity callbacks use rvScriptFuncUtility's anonymous thread constructor.
	// Give the live vehicle callback the same cancellable name as script calls.
	{ "defenseStarted = 1;\n\t\tdefenseActive = 1;",
	  "defenseStarted = 1;\n\t\tdefenseActive = 1;\n\t\tsys.threadname( \"m06b::turretSequence\" );" },
};

static const awakeningMissionCorrection_t awakeningBioV2[] = {
	// Script remove is deferred. Retire the cinematic double before the player
	// teleports into his position, while the existing fade is still black.
	{ "$dekard_boss_cinematic.remove();\n\t\tsys.trigger( $teleport_postboss );",
	  "$dekard_boss_cinematic.remove();\n\t\tsys.waitFrame();\n\t\tsys.trigger( $teleport_postboss );" },
};

// Revision 3 (28 November 2026). Fresh starts only; v1/v2 saves keep theirs.
static const awakeningMissionCorrection_t awakeningBioV3[] = {
	// The developer's grunt stinger, commented out as "WHY DON'T YOU WORK".
	// Its speaker is waiting for this trigger and its retail sound exists.
	{ "//sys.trigger( $gruntintro_speaker ); // WHY DON'T YOU WORK", "sys.trigger( $gruntintro_speaker );" },
	// Mitchell followed the player only if he rode the lift down. When he
	// misses it, gotob1 teleports him to the bottom and he was left behind.
	{ "\t\t\taiSpeakWait( $redshirt2, \"lipsync_mitch_whatdonestrg\" );\n\t\t\t$redshirt2.setLeader( $player1 );\n\t\t}",
	  "\t\t\taiSpeakWait( $redshirt2, \"lipsync_mitch_whatdonestrg\" );\n\t\t}\n\t\t$redshirt2.setLeader( $player1 );" },
	// radioBattle1 runs from the service lift to the Pain Lord, as radioBattle2
	// runs through the fight, but its body was commented out: it named retail
	// lines. Tak's recorded tracking lines for this stretch were never played.
	// Keep the developer's timing; wait for the radios and nearby speakers.
	{ "\tvoid radioBattle1() // elevator -> strauss\n\t{",
	  "\tvoid openq4_takTracksStrauss( string line )\n\t{\n"
	  "\t\twhile ( $func_radiochatter_cin_1.isActive() || $func_radiochatter_ancillary.isActive() ||\n"
	  "\t\t\t$redshirt2.isSpeaking() || $squadx1.isSpeaking() || $squadx2.isSpeaking() ) {\n"
	  "\t\t\tsys.wait( 0.5 );\n\t\t}\n"
	  "\t\tradioChatterPlayWait( $func_radiochatter_ancillary, line );\n\t}\n\n"
	  "\tvoid radioBattle1() // elevator -> strauss\n\t{\n"
	  "\t\tfloat openq4_t;\n"
	  "\t\topenq4_t = randomRoundFloat( 1, 30 ) + 20;\n\t\tsys.wait( openq4_t );\n"
	  "\t\topenq4_takTracksStrauss( \"vo_tak_gotalok\" );\n"
	  "\t\topenq4_t = randomRoundFloat( 1, 30 ) + 60;\n\t\tsys.wait( openq4_t );\n"
	  "\t\topenq4_takTracksStrauss( \"vo_tak_keepmvcls\" );\n"
	  "\t\topenq4_t = randomRoundFloat( 1, 30 ) + 60;\n\t\tsys.wait( openq4_t );\n"
	  "\t\topenq4_takTracksStrauss( \"vo_tak_closingin\" );\n"
	  "\t\topenq4_t = randomRoundFloat( 1, 30 ) + 60;\n\t\tsys.wait( openq4_t );\n"
	  "\t\topenq4_takTracksStrauss( \"vo_tak_straussdsnt\" );" },
};

// Revision 4 (30 November 2026), applied over revision 3. Fresh starts only;
// v1 to v3 saves keep theirs. Two of Mitchell's recorded lines that nothing
// played, at the moments the writers' list and the level give them.
static const awakeningMissionCorrection_t awakeningBioV4[] = {
	// The writers' list follows "What have they done? How can the Strogg do
	// this?" off the service lift with "Nothing good happens to humans in this
	// place." He says it as he sets off after the player.
	{ "\t\t\taiSpeakWait( $redshirt2, \"lipsync_mitch_whatdonestrg\" );\n\t\t}",
	  "\t\t\taiSpeakWait( $redshirt2, \"lipsync_mitch_whatdonestrg\" );\n"
	  "\t\t\taiSpeak( $redshirt2, \"lipsync_mitch_nothinggd\" );\n\t\t}" },
	// The storage room's first wave comes through a door two seconds after its
	// relay. "Check the door." comes before it opens; Burleson's "Die Strogg!"
	// keeps its three seconds.
	{ "\t\tsys.trigger( $relay_alamo_wave_1 );\n\t\t\n\t\tsys.wait( 3 );",
	  "\t\tsys.trigger( $relay_alamo_wave_1 );\n\t\t\n\t\tsys.wait( 1 );\n"
	  "\t\taiSpeak( $redshirt2, \"lipsync_mitch_chkdoor\" );\n\t\tsys.wait( 2 );" },
};

// The writers put Strauss's muffled response between Tak's radio messages
// and the processing screams. Leave the forty-second combat window intact.
static const awakeningMissionCorrection_t awakeningPainLordV5[] = {
	{ "sys.wait( 40 );\n\t\t\t\t\n\t\tprocessGuy1();",
	  "sys.wait( 6 );\n\t\taiSpeak( $pl_tubemarine_4, \"lipsync_strauss_muffled\" );\n"
	  "\t\tsys.wait( 34 );\n\n\t\tprocessGuy1();" },
};

static const awakeningMissionCorrection_t awakeningBioV5[] = {
	// The generator can fall while the two marines are still giving hints.
	// Stop the parallel directions before swapping Toalson for the stunt actor.
	{ "void getUpThere()\n\t{", "void getUpThere()\n\t{\n\t\tif ( $redshirt1.isHidden() ) { return; }" },
	{ "aiSpeak( $redshirt1, \"lipsync_fox5_incom\" );",
	  "sys.killthread( \"map_m05::toalsonIsSmart\" );\n\t\t$redshirt1.scriptedStop();\n"
	  "\t\taiSpeak( $redshirt1, \"lipsync_fox5_incom\" );" },
	// A dead technician used to unlock both doors, work the console and
	// upgrade the player's weapon. Use the same protection as Toalson until
	// the Viper pair hand the bridge back to the player.
	{ "$redshirt1.setUndying( 1 );", "$redshirt1.setUndying( 1 );\n"
	  "\t\t$squadx1.setUndying( 1 );\n\t\t$squadx2.setUndying( 1 );" },
	{ "$bridge_gui_2_real.show();", "$bridge_gui_2_real.show();\n"
	  "\t\t$squadx1.setUndying( 0 );\n\t\t$squadx2.setUndying( 0 );" },
	// bind_2 repeats after 288 frames at 24 fps. Keep this same Strauss
	// actor for Mitchell's two subsequent sightings, offstage between them.
	{ "sys.wait( 22 );\n\t\t$introtubemarine_1.remove();",
	  "sys.wait( 12 );\n\t\tif ( $introtubemarine_1.getBindMaster() == $env_medlabs_registration_2 ) {\n"
	  "\t\t\t$introtubemarine_1.hide();\n\t\t\t$introtubemarine_1.unbind();\n\t\t}" },
	// Both conveyors have two outbound pods and one hidden return. Borrow
	// the incoming visible seat, never a fixed pod number. The normal loop
	// restores its marine at the next entrance. A fast second sighting can
	// take ownership before the first pod has cleared its window.
	{ "void mitchCallout1()", R"script(void openq4_straussPass( entity entry, entity a, entity b, entity c, string line )
	{
		entity rider = a;
		if ( !b.isHidden() && ( rider.isHidden() || b.distanceTo( entry ) < rider.distanceTo( entry ) ) ) { rider = b; }
		if ( !c.isHidden() && ( rider.isHidden() || c.distanceTo( entry ) < rider.distanceTo( entry ) ) ) { rider = c; }
		entity pod = rider.getBindMaster();
		if ( rider.isHidden() || !isValidEntity( pod ) ) { return; }
		rider.hide();
		$introtubemarine_1.unbind();
		$introtubemarine_1.setOrigin( rider.getWorldOrigin() );
		$introtubemarine_1.setAngles( '0 180 0' );
		$introtubemarine_1.bind( pod );
		$introtubemarine_1.show();
		aiScriptedAnimLoop( $introtubemarine_1, "floating_tube", 4 );
		aiSpeak( $redshirt2, line );
		while ( !pod.isHidden() ) {
			sys.waitFrame();
			if ( $introtubemarine_1.getBindMaster() != pod ) {
				if ( !pod.isHidden() ) { rider.show(); }
				return;
			}
		}
		$introtubemarine_1.hide();
		$introtubemarine_1.unbind();
	}

	void mitchCallout1())script" },
	{ "aiSpeak( $redshirt2, \"lipsync_mitch_thereheis\" );",
	  "openq4_straussPass( $transport_target_4, $tubemarine4, $tubemarine5, $tubemarine6, \"lipsync_mitch_thereheis\" );" },
	{ "aiSpeak( $redshirt2, \"lipsync_mitch_iseehim\" );",
	  "openq4_straussPass( $transport_target_3, $tubemarine1, $tubemarine2, $tubemarine3, \"lipsync_mitch_iseehim\" );" },
	// Victory can cancel processGuy1/2/3 between bind and unbind.
	{ "void setupProcessingLineDeath()\n\t{", R"script(void setupProcessingLineDeath()
	{
		$moverpod1.unbind();
		$moverpod2.unbind();
		$moverpod3.unbind();
		$moverpod4.unbind();)script" },
	// The recorded boarding order follows Tak thanking Strauss for the
	// bypass. Cue the player when all four squadmates are aboard.
	{ "sys.trigger( $trig_lastelevator );",
	  "aiSpeak( $darnell, \"lipsync_darn_evlift\" );\n\t\tsys.trigger( $trig_lastelevator );" },
};

static bool Awakening_CorrectTeleporterV2( idStr &source, const char *flag, const char *monitor,
	const char *spin, const char *core, const char *broken, const char *spawner ) {
	const idStr entry = va( "void %s()\n\t{", monitor );
	const idStr guarded = va( "float %sStarted = 0;\n\t%s\n"
		"\t\tif ( %sStarted || %s || !isValidEntity( $%s ) ) { return; }\n\t\t%sStarted = 1;",
		monitor, entry.c_str(), monitor, flag, core, monitor );
	const idStr reset = va( "%s = false;", flag );
	const idStr oldEnd = va( "%s = true;\n\t\t\t\t$%s.remove();", flag, spawner );
	const idStr show = va( "$%s.show();", broken );
	const idStr shutdown = va( "%s = true;\n\t\t\t\t$%s.stopRotating();\n\t\t\t\tsys.killthread( \"m06b::%s\" );\n"
		"\t\t\t\t$%s.remove();\n\t\t\t\t%s", flag, core, spin, spawner, show.c_str() );
	const awakeningMissionCorrection_t rules[] = {
		{ entry.c_str(), guarded.c_str() }, { reset.c_str(), "" },
		{ oldEnd.c_str(), "" }, { show.c_str(), shutdown.c_str() },
	};
	// stopRotating wakes waitFor so the cancelled thread can retire. Killing a
	// mover waiter alone leaves it suspended forever after the mover is removed.
	// Stop spawning and the mover waiter before deleting the core or yielding
	// for the authored break effects. Re-entry must not reset a destroyed core.
	return Awakening_CorrectSource( source, rules, sizeof( rules ) / sizeof( rules[0] ) );
}

static const awakeningMissionCorrection_t awakeningInvasionV3[] = {
	// The core can be destroyed during the crash sequence's three-second wait.
	// Its monitor removes the spawner immediately; never activate it afterward.
	{ "sys.trigger( $func_spawner_command_dropin );",
	  "if ( !commTeleporterDestroyed && isValidEntity( $comm_tele_ball ) && isValidEntity( $func_spawner_command_dropin ) ) {\n"
	  "\t\t\tif ( $comm_tele_ball.getHealth() > 1 ) { sys.trigger( $func_spawner_command_dropin ); }\n\t\t}" },
};

// MCC v3 starts from the recovered landing, before v1 removed the fifth
// walker. CampaignRepairs changes the corresponding map slot before defaults.
static const awakeningMissionCorrection_t awakeningMccV3[] = {
	{ "$mitchell_intro.setMoveSpeed( AIMOVESPEED_WALK );", "$strauss_intro.setMoveSpeed( AIMOVESPEED_WALK );" },
	{ "aiScriptedMove( $mitchell_intro, $introwalk_1, 32, 0 );", "aiScriptedMove( $strauss_intro, $introwalk_1, 32, 0 );" },
	{ "$mitchell_intro.remove();", "$strauss_intro.remove();" },
	// Keep the body and swivel chair on the same take until the cut. The
	// recorded lines run longer than either of the two motion clips.
	{ "void mcc2Briefing()\n\t{", R"script(void openq4_straussTalk( string take )
	{
		if ( take == "" ) {
			aiScriptedAnimLoop( $cin_mcc2_strauss, "mcc2_cin_idle_strauss", 0 );
			$mcc2StraussChair.playCycle( ANIMCHANNEL_ALL, "mcc2_idle5" );
		} else {
			aiScriptedAnimLoop( $cin_mcc2_strauss, "mcc2_cin_strauss_talks" + take, 0 );
			$mcc2StraussChair.playCycle( ANIMCHANNEL_ALL, "mcc2_strauss_talks" + take );
		}
	}

	void mcc2Briefing()
	{)script" },
	{ "sys.setCamera( $introcam_strauss_1 );", "sys.setCamera( $introcam_strauss_1 );\n\t\t\topenq4_straussTalk( \"1\" );" },
	{ "sys.setCamera( $introcam_strauss_2 );", "sys.setCamera( $introcam_strauss_2 );\n\t\t\topenq4_straussTalk( \"2\" );" },
	{ "aiSpeakWait( $cin_mcc2_strauss, \"lipsync_strauss_thatsaid\" );",
	  "aiSpeakWait( $cin_mcc2_strauss, \"lipsync_strauss_thatsaid\" );\n\t\t\topenq4_straussTalk( \"\" );" },
	{ "aiSpeakWait( $cin_mcc2_strauss, \"lipsync_strauss_leftdecrypt\" );",
	  "aiSpeakWait( $cin_mcc2_strauss, \"lipsync_strauss_leftdecrypt\" );\n\t\t\topenq4_straussTalk( \"\" );" },
	// The briefing furniture stops Morris 37 units short of the marker.
	{ "aiScriptedMoveWait( $MORRIS2, $tar_morris_spot, 4, 0 );", "aiScriptedMoveWait( $MORRIS2, $tar_morris_spot, 40, 0 );" },
	{ "$player1.setOrigin( $dekardStop.getOrigin() );\n\t\t$dekard_kane_cine.remove();",
	  "$dekard_kane_cine.remove();\n\t\tsys.waitFrame();\n\t\t$player1.setOrigin( $dekardStop.getOrigin() );" },
	// Two starts before a one-shot volume retires would count each runner
	// twice but remove him only once, permanently sealing the passage.
	{ "void runningMarines()\n\t{", "boolean runnersStarted;\n\tvoid runningMarines()\n\t{\n"
	  "\t\tif ( runnersStarted ) { return; }\n\t\trunnersStarted = true;" },
};

static const awakeningMissionCorrection_t awakeningInvasionV4[] = {
	// Re-entry during a pending trigger removal used to run two copies of
	// the PA, checkpoints, music teardown and every subsequent radio cue.
	{ "void sciTechMeeting()\n\t{", "boolean meetingStarted;\n\tvoid sciTechMeeting()\n\t{\n"
	  "\t\tif ( meetingStarted ) { return; }\n\t\tmeetingStarted = true;" },
	// The earlier corridor and explosion triggers normally wake these actors.
	// A player can reach the scene volume without crossing its staging volume.
	{ "void hatchGuy1()\n\t{", R"script(void openq4_wakeCrew( entity crew )
	{
		if ( isValidEntity( crew ) && crew.isHidden() ) { sys.trigger( crew ); }
	}

	boolean guardClimbing;
	void hatchGuy1()
	{
		if ( guardClimbing ) { return; }
		guardClimbing = true;
		openq4_wakeCrew( $randomGuard1 );
		openq4_wakeCrew( $RED_SHIRT_6 );)script" },
	{ "void hatchGuy0()\n\t{", "boolean millsClimbing;\n\tvoid hatchGuy0()\n\t{\n"
	  "\t\tif ( millsClimbing ) { return; }\n\t\tmillsClimbing = true;" },
	{ "void hatchGuy2()\n\t{", "boolean darnellClimbing;\n\tvoid hatchGuy2()\n\t{\n"
	  "\t\tif ( darnellClimbing ) { return; }\n\t\tdarnellClimbing = true;" },
	{ "void enterSpeederHangar()\n\t{", R"script(boolean briefingStarted;
	void enterSpeederHangar()
	{
		if ( briefingStarted ) { return; }
		briefingStarted = true;
		openq4_wakeCrew( $markswell );
		openq4_wakeCrew( $tak_outro );
		openq4_wakeCrew( $morgan );
		openq4_wakeCrew( $naymushin );)script" },
	{ "$dekard.remove();\n\t\tsys.firstPerson();", "$dekard.remove();\n\t\tsys.waitFrame();\n\t\tsys.firstPerson();" },
};

static bool Awakening_LoadM05M06Script( const char *filename, idStr &source ) {
	idStr file = filename;
	file.BackSlashesToSlashes();
	const bool bioVersion5 = file.Icmp( "maps/game/m05_bio.openq4-v5.script" ) == 0;
	const bool bioVersion4 = bioVersion5 || file.Icmp( "maps/game/m05_bio.openq4-v4.script" ) == 0;
	const bool bioVersion3 = bioVersion4 || file.Icmp( "maps/game/m05_bio.openq4-v3.script" ) == 0;
	const bool mccVersion3 = file.Icmp( "maps/game/m06_mcc.openq4-v3.script" ) == 0;
	const bool invasionVersion4 = file.Icmp( "maps/game/m06_mcc_invasion.openq4-v4.script" ) == 0;
	const bool version3 = bioVersion3 || mccVersion3 || invasionVersion4 || file.Icmp( "maps/game/m06_mcc_invasion.openq4-v3.script" ) == 0;
	const bool version2 = version3 || file.Find( ".openq4-v2.script", false ) >= 0;
	if ( bioVersion5 ) {
		file.Replace( ".openq4-v5.script", ".openq4-v1.script" );
	} else if ( bioVersion4 || invasionVersion4 ) {
		file.Replace( ".openq4-v4.script", ".openq4-v1.script" );
	} else if ( version3 ) {
		file.Replace( ".openq4-v3.script", ".openq4-v1.script" );
	} else if ( version2 ) {
		file.Replace( ".openq4-v2.script", ".openq4-v1.script" );
	}
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return false;
	}
	if ( file.Icmp( "maps/game/m05_bio.openq4-v1.script" ) == 0 ) {
		idStr boss, level;
		if ( !Awakening_ReadMissionSource( "scripts/maps/m05_painlord.script", boss ) ||
			 !Awakening_ReadMissionSource( "scripts/maps/m05_bio.script", level ) ||
			 !Awakening_CorrectSource( boss, awakeningPainLordV1, sizeof( awakeningPainLordV1 ) / sizeof( awakeningPainLordV1[0] ) ) ||
			 !Awakening_CorrectSource( level, awakeningBioV1, sizeof( awakeningBioV1 ) / sizeof( awakeningBioV1[0] ) ) ) {
			return false;
		}
		if ( version2 && ( !Awakening_CorrectSource( boss, awakeningPainLordV2,
				sizeof( awakeningPainLordV2 ) / sizeof( awakeningPainLordV2[0] ) ) ||
			!Awakening_CorrectSource( level, awakeningBioV2,
				sizeof( awakeningBioV2 ) / sizeof( awakeningBioV2[0] ) ) ) ) {
			return false;
		}
		if ( bioVersion3 && !Awakening_CorrectSource( level, awakeningBioV3,
				sizeof( awakeningBioV3 ) / sizeof( awakeningBioV3[0] ) ) ) {
			return false;
		}
		if ( bioVersion4 && !Awakening_CorrectSource( level, awakeningBioV4,
				sizeof( awakeningBioV4 ) / sizeof( awakeningBioV4[0] ) ) ) {
			return false;
		}
		if ( bioVersion5 && ( !Awakening_CorrectSource( boss, awakeningPainLordV5,
				sizeof( awakeningPainLordV5 ) / sizeof( awakeningPainLordV5[0] ) ) ||
			!Awakening_CorrectSource( level, awakeningBioV5, sizeof( awakeningBioV5 ) / sizeof( awakeningBioV5[0] ) ) ) ) {
			return false;
		}
		source = boss + "\n" + level;
		source.Replace( "namespace painlord", "namespace oq4_m05_painlord" );
		source.Replace( "namespace map_m05", "namespace oq4_m05" );
		source.Replace( "painlord::", "oq4_m05_painlord::" );
		source.Replace( "map_m05::", "oq4_m05::" );
		return true;
	}
	if ( file.Icmp( "maps/game/m06_mcc.openq4-v1.script" ) == 0 ) {
		if ( !Awakening_ReadMissionSource( "scripts/maps/m06_mcc.script", source ) ) {
			return false;
		}
		if ( mccVersion3 ) {
			if ( !Awakening_CorrectSource( source, awakeningMccV3, sizeof( awakeningMccV3 ) / sizeof( awakeningMccV3[0] ) ) ) {
				return false;
			}
		} else if ( !Awakening_CorrectSource( source, awakeningMccV1, sizeof( awakeningMccV1 ) / sizeof( awakeningMccV1[0] ) ) ) {
			return false;
		}
		source.Replace( "namespace m06", "namespace oq4_m06" );
		source.Replace( "m06::", "oq4_m06::" );
		return true;
	}
	if ( file.Icmp( "maps/game/m06_mcc_invasion.openq4-v1.script" ) == 0 ) {
		if ( !Awakening_ReadMissionSource( "scripts/maps/m06_mcc_invasion.script", source ) ||
			 !Awakening_CorrectSource( source, awakeningInvasionV1, sizeof( awakeningInvasionV1 ) / sizeof( awakeningInvasionV1[0] ) ) ) {
			return false;
		}
		if ( version2 && ( !Awakening_CorrectSource( source, awakeningInvasionV2,
				sizeof( awakeningInvasionV2 ) / sizeof( awakeningInvasionV2[0] ) ) ||
			!Awakening_CorrectTeleporterV2( source, "hallTeleporterDestroyed", "monitorHallTeleHealth",
				"spinHallTeleBall", "rear_tele_ball_1", "rear_tele_broken_1", "func_spawner_enemy_light_4" ) ||
			!Awakening_CorrectTeleporterV2( source, "commTeleporterDestroyed", "monitorCommTeleHealth",
				"spinCommTeleBall", "comm_tele_ball", "comm_tele_broken", "func_spawner_command_dropin" ) ||
			!Awakening_CorrectTeleporterV2( source, "teleporterDestroyed", "monitorTeleHealth",
				"spinTeleBall", "rear_tele_ball", "rear_tele_broken", "func_spawner_enemy_light_3" ) ) ) {
			return false;
		}
		if ( version3 && !Awakening_CorrectSource( source, awakeningInvasionV3,
			sizeof( awakeningInvasionV3 ) / sizeof( awakeningInvasionV3[0] ) ) ) {
			return false;
		}
		if ( invasionVersion4 && !Awakening_CorrectSource( source, awakeningInvasionV4,
			sizeof( awakeningInvasionV4 ) / sizeof( awakeningInvasionV4[0] ) ) ) {
			return false;
		}
		source.Replace( "namespace m06b", "namespace oq4_m06b" );
		source.Replace( "\"m06b::", "\"oq4_m06b::" ); // thread names, not model flag
		return true;
	}
	return false;
}

void Awakening_PrepareM05M06( idDict &worldArgs ) {
	idStr map = gameLocal.GetMapName();
	map.BackSlashesToSlashes();
	map.StripFileExtension();
	const char *call = worldArgs.GetString( "call" );
	if ( !g_awakeningM05M06.GetBool() || gameLocal.isMultiplayer || !FS_AwakeningActive() ||
		!( ( map.Icmp( "maps/game/m05_bio" ) == 0 && idStr::Cmp( call, "map_m05::main" ) == 0 ) ||
		   ( map.Icmp( "maps/game/m06_mcc" ) == 0 && idStr::Cmp( call, "m06::main" ) == 0 ) ||
		   ( map.Icmp( "maps/game/m06_mcc_invasion" ) == 0 && idStr::Cmp( call, "m06b::main" ) == 0 ) ) ) {
		return;
	}
	// A mapper's sidecar owns its mission.
	if ( fileSystem->ReadFile( map + ".script", NULL, NULL ) > 0 ) {
		return;
	}
	int versionNumber = map.Icmp( "maps/game/m05_bio" ) == 0 ? 5 : map.Icmp( "maps/game/m06_mcc_invasion" ) == 0 ? 4 : 3;
	idStr version = map + va( ".openq4-v%d.script", versionNumber );
	idStr source;
	if ( !Awakening_LoadM05M06Script( version, source ) ) {
		--versionNumber;
		version = map + va( ".openq4-v%d.script", versionNumber );
		if ( !Awakening_LoadM05M06Script( version, source ) ) {
			gameLocal.Warning( "Awakening mission corrections unavailable for %s; keeping installed scripts", map.c_str() );
			return;
		}
	}
	gameLocal.program.CompileFile( version );
	Awakening_CorrectM05M06Entity( worldArgs );
	gameLocal.Printf( "Awakening mission corrections v%d: %s\n", versionNumber, map.c_str() );
}

// Restore the relay's deleted third target after map slots have been assigned,
// before FindTargets runs. Stage him on the lower walk beside the retch.
void Awakening_StartBioProcessing() {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ||
		!gameLocal.program.FindFunction( "oq4_m05::openq4_straussPass" ) ) {
		return;
	}
	const char *name = "monster_strogg_marine_15";
	const idEntity *relay = gameLocal.FindEntity( "trigger_once_120" );
	const idEntity *retch = gameLocal.FindEntity( "monster_q4x_retch_2" );
	if ( !relay || !retch || gameLocal.FindEntity( name ) ||
		idStr::Icmp( relay->spawnArgs.GetString( "classname" ), "trigger_relay" ) ||
		idStr::Icmp( relay->spawnArgs.GetString( "target" ), name ) ||
		idStr::Icmp( relay->spawnArgs.GetString( "target1" ), retch->GetName() ) ||
		idStr::Icmp( relay->spawnArgs.GetString( "target2" ), "monster_slimy_transfer_3" ) ) {
		return;
	}
	idDict args;
	args.Set( "classname", "monster_strogg_marine" );
	args.Set( "name", name );
	args.SetVector( "origin", retch->GetPhysics()->GetOrigin() + idVec3( 0, 360, 0 ) );
	args.SetFloat( "angle", 45 );
	args.SetInt( "hide", 2 );
	gameLocal.SpawnEntityDef( args );
}

void Awakening_CorrectM05M06Entity( idDict &args ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return;
	}
	// The seated talks lean forward from the idle pose the close-ups aimed at.
	if ( gameLocal.program.FindFunction( "oq4_m06::openq4_straussTalk" ) &&
		!idStr::Icmp( args.GetString( "classname" ), "target_null" ) ) {
		if ( !idStr::Icmp( args.GetString( "name" ), "target_null_33" ) && !idStr::Cmp( args.GetString( "origin" ), "-3624 -208 52" ) ) {
			args.Set( "origin", "-3602 -203 49" );
		} else if ( !idStr::Icmp( args.GetString( "name" ), "target_null_34" ) && !idStr::Cmp( args.GetString( "origin" ), "-3600 -224 48" ) ) {
			args.Set( "origin", "-3600 -198 49" );
		}
	}
	// The Sci-Tech console seats and moving displays still name their old
	// parents. The two opposed lights under the speeder lift belong together.
	if ( args.FindKey( "bind" ) && gameLocal.program.FindFunction( "oq4_m06b::openq4_wakeCrew" ) ) {
		static const struct { const char *name, *oldParent, *parent; } bindings[] = {
			{ "func_static_54958", "poisson_1", "poisson" },
			{ "decomp_chair_45", "dakin_1", "dakin" },
			{ "light_8475", "horz_mon02", "horz_mon_2" },
			{ "light_8476", "horz_mon01", "horz_mon_1" },
			{ "light_8477", "vert_mon01", "vert_mon_1" },
			{ "light_8478", "vert_mon02", "vert_mon_2" },
			{ "hangar_floor_light_1", "hangar_floor_1", "speeder_hangar_floor" },
		};
		for ( const auto &binding : bindings ) {
			if ( !idStr::Icmp( args.GetString( "name" ), binding.name ) && !idStr::Icmp( args.GetString( "bind" ), binding.oldParent ) ) {
				args.Set( "bind", binding.parent );
				break;
			}
		}
	}
	if ( gameLocal.program.FindFunction( "oq4_m05::openq4_straussPass" ) ) {
		const char *name = args.GetString( "name" );
		// A trigger_anim plays only once. These two must stay on their
		// tables until catscanGetup releases them two seconds apart.
		if ( ( !idStr::Icmp( name, "catscan_tactical_1" ) || !idStr::Icmp( name, "catscan_tactical_2" ) ) &&
			!idStr::Icmp( args.GetString( "classname" ), "monster_q4x_tactical_mgun" ) &&
			!idStr::Icmp( args.GetString( "trigger_anim" ), "bio_catscan_loop" ) && args.GetBool( "passive" ) ) {
			args.Delete( "trigger_anim" );
			args.Set( "oq4_activatePose", "bio_catscan_loop" );
		} else if ( !idStr::Icmp( name, "squadx1" ) && !idStr::Icmp( args.GetString( "classname" ), "char_marine_bioproc" ) &&
			!idStr::Icmp( args.GetString( "enemy" ), "monster_q4x_strogg_marine_1" ) ) {
			// The tactical on the same trigger already names Burleson.
			args.Set( "enemy", "monster_q4x_tactical_3" );
		} else if ( !idStr::Icmp( name, "glassMarine" ) &&
			!idStr::Icmp( args.GetString( "npc_description" ), "Hades Squad" ) &&
			!idStr::Icmp( args.GetString( "anim" ), "prison_glass" ) ) {
			args.Set( "npc_description", "Fox Squad" );
			args.SetBool( "noDamage", true );
		} else if ( !idStr::Icmp( name, "tar_painlord_intro_cam_3" ) &&
			!idStr::Icmp( args.GetString( "classname" ), "target_null" ) &&
			!idStr::Cmp( args.GetString( "origin" ), "1400 2336 -360" ) ) {
			// Frame Mitchell at painlordmitchellspot, 60 units above the deck.
			args.Set( "origin", "1392 2288 -388" );
		} else if ( ( !idStr::Icmp( name, "painlordRotatingArm" ) || !idStr::Icmp( name, "painlordMachinePushingDown" ) ) &&
			!idStr::Icmp( args.GetString( "classname" ), "func_mover" ) && !idStr::Icmp( args.GetString( "model" ), name ) &&
			!args.FindKey( "shader" ) && !args.FindKey( "skin" ) ) {
			// Both brushes still have the pink 128-unit editor grid. Use
			// the adjacent pod clamps' trim only on the unfinished brushes.
			idRenderModel *model = renderModelManager->CheckModel( name );
			const modelSurface_t *surface = model && model->NumSurfaces() == 1 ? model->Surface( 0 ) : NULL;
			if ( surface && surface->shader && !idStr::Icmp( surface->shader->GetName(), "textures/common/128_128" ) &&
				declManager->FindMaterial( "textures/medlabs/steptrim", false ) ) {
				args.Set( "shader", "textures/medlabs/steptrim" );
			}
		}
	}
	// The service lift was renamed in the map; its lamp retained the deleted
	// name and stayed downstairs. Preserve mapper overrides of either key.
	if ( gameLocal.program.FindFunction( "oq4_m05::main" ) != NULL &&
		idStr::Cmp( args.GetString( "name" ), "light_8861" ) == 0 &&
		idStr::Cmp( args.GetString( "classname" ), "light" ) == 0 &&
		idStr::Cmp( args.GetString( "bind" ), "func_elevator_31" ) == 0 ) {
		args.Set( "bind", "elevator2" );
	}
	// This one-way freight ride is controlled by the squad script, not a
	// func_elevator. Match its other locked panels and discard the stale target.
	if ( gameLocal.program.FindFunction( "oq4_m05::main" ) != NULL &&
		idStr::Cmp( args.GetString( "name" ), "elevACall_2" ) == 0 &&
		idStr::Cmp( args.GetString( "classname" ), "func_static" ) == 0 &&
		idStr::Cmp( args.GetString( "gui" ), "guis/movers/strogg/call_lift.gui" ) == 0 &&
		idStr::Cmp( args.GetString( "target" ), "func_elevator_1" ) == 0 ) {
		args.Delete( "target" );
		args.SetBool( "gui_noninteractive", true );
	}
	// Toalson names a helmeted tech persona the content never declares; only
	// marines 1 and 3 have one. Give him marine 5's helmeted voice set, which
	// the name asks for, and keep the tech helmet his class already wears.
	if ( gameLocal.program.FindFunction( "oq4_m05::main" ) != NULL &&
		idStr::Cmp( args.GetString( "name" ), "redshirt1" ) == 0 &&
		idStr::Cmp( args.GetString( "def_persona" ), "persona_marine_5_helmet_tech" ) == 0 &&
		args.GetString( "override_head", NULL ) == NULL && args.GetString( "def_head", NULL ) != NULL &&
		gameLocal.FindEntityDefDict( "persona_marine_5_helmet_tech", false ) == NULL &&
		gameLocal.FindEntityDefDict( "persona_marine_5_helmet", false ) != NULL ) {
		args.Set( "override_head", args.GetString( "def_head" ) );
		args.Set( "def_persona", "persona_marine_5_helmet" );
	}
	if ( gameLocal.program.FindFunction( "oq4_m05::main" ) != NULL &&
		idStr::Cmp( args.GetString( "classname" ), "light" ) == 0 &&
		idStr::Cmp( args.GetString( "texture" ), "lights/p_light1b" ) == 0 &&
		declManager->FindMaterial( "lights/p_light1b", false ) == NULL &&
		declManager->FindMaterial( "lights/p_light1xb", false ) != NULL ) {
		args.Set( "texture", "lights/p_light1xb" );
	}
	if ( gameLocal.program.FindFunction( "oq4_m06b::main" ) != NULL &&
		idStr::Cmp( args.GetString( "classname" ), "func_static" ) == 0 &&
		idStr::Cmp( args.GetString( "model" ), "models/mapobjects/marine/equipment/monitors/mcc_monitor02_sm.lwo" ) == 0 &&
		idStr::Cmp( args.GetString( "gui" ), "guis/monitors/marine/mcc1.gui" ) == 0 &&
		fileSystem->ReadFile( "guis/monitors/marine/mcc1.gui", NULL, NULL ) < 0 &&
		fileSystem->ReadFile( "guis/monitors/marine/mcc/q4x_ambient_mcc1.gui", NULL, NULL ) > 0 ) {
		args.Set( "gui", "guis/monitors/marine/mcc/q4x_ambient_mcc1.gui" );
	}
	const char *prefixes[] = { "map_m05::", "painlord::", "m06::", "m06b::" };
	const char *corrected[] = { "oq4_m05::", "oq4_m05_painlord::", "oq4_m06::", "oq4_m06b::" };
	for ( int p = 0; p < 4; ++p ) {
		if ( gameLocal.program.FindFunction( va( "%smain", corrected[p] ) ) == NULL ) {
			continue;
		}
		for ( int i = 0; i < args.GetNumKeyVals(); ++i ) {
			const idKeyValue *kv = args.GetKeyVal( i );
			if ( idStr::Cmpn( kv->GetValue(), prefixes[p], (int)strlen( prefixes[p] ) ) == 0 ) {
				idStr value = corrected[p];
				value += kv->GetValue().c_str() + strlen( prefixes[p] );
				args.Set( kv->GetKey(), value );
			}
		}
	}
}
