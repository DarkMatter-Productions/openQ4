/*
 * The Awakening's mannable chaingun turret; see LICENSES/QUAKE-4-SDK-EULA.rtf.
 */

#include "../../Game_local.h"

/*
===============================================================================

	idVehicleTurretGun

	openQ4's weapon for The Awakening's Strogg chaingun turret (m01's trench
	turret and m04's prison turrets). The expansion's gun fired at full rate
	and full accuracy for as long as the trigger was held; this one heats.

	Every round a player fires adds "heatPerShot". Once the trigger has been
	off for "heatCoolDelay" seconds the barrel sheds "heatDissipationPerSecond".
	At "heatTolerance" the gun overheats: it vents ("fx_overheat" at the muzzle,
	"snd_overheat", which loops), sheds "overheatDissipationPerSecond" and will
	not fire ("snd_overheatFire" on each pull of the trigger) until it is back
	at "safeHeatLevel" ("snd_overheatRecover").

	Heat also opens the spread, from "spreadCold" to the def's "spread", and a
	zoomed gunner's rounds spread by "zoomSpreadScale" as much. A gun crewed by
	a script's AI (m04) never heats and keeps the def's spread.

	The vehicle's HUD reads vehicle_heat (0..1 of the tolerance),
	vehicle_overheat, vehicle_heatwarn (the fraction "heatWarnLevel" from which
	the HUD warns) and vehicle_zoom.

===============================================================================
*/

class idVehicleTurretGun : public rvVehicleWeapon {
public:
	CLASS_PROTOTYPE( idVehicleTurretGun );

							idVehicleTurretGun( void );
	virtual					~idVehicleTurretGun( void );

	void					Spawn( void );
	void					Save( idSaveGame *savefile ) const;
	void					Restore( idRestoreGame *savefile );

	virtual void			RunPostPhysics( void );
	virtual void			RunInactivePostPhysics( void );
	virtual void			Activate( bool activate );
	virtual bool			Fire( void );
	virtual void			UpdateHUD( idUserInterface *gui );
	virtual void			GetCrosshairSignals( crosshairSignals_t &signals ) const;

private:
	void					ReadHeatParms( void );
	void					InitBarrels( void );
	void					UpdateBarrels( bool trigger );
	void					UpdateMotorSound( float previous, bool driven );
	void					StopMotorSound( void );
	idPlayer *				GetPlayerDriver( void ) const;
	void					Cool( void );
	void					Overheat( void );
	float					HeatFraction( void ) const;

	// tuning, from the def (not saved)
	float					spreadCold;
	float					spreadHot;
	float					zoomSpreadScale;
	float					heatPerShot;
	float					heatTolerance;
	float					safeHeatLevel;
	int						heatCoolDelay;
	float					heatDissipation;
	float					overheatDissipation;
	float					heatWarnLevel;
	const idSoundShader *	overheatSound;

	// state (saved)
	float					heat;
	bool					overheated;
	int						lastHeatTime;
	int						lastShotTime;

	// presentation (not saved): a loaded overheated gun vents silently
	bool					attackHeld;
	bool					ventSoundOn;

	// Two render-only parts share the muzzle frame. Only the cage rolls.
	struct barrelPart_t {
		renderEntity_t		model;
		int					handle;
		void				Init( const char *name );
		void				Present( const idVec3 &origin, const idMat3 &axis );
		void				Hide( void );
	};
	barrelPart_t			socket;
	barrelPart_t			rotor;
	float					roll;
	float					spin;	// normalised travel along the motor's acceleration curve
	float					peakSpin;
	int						spinTime;
	int						driveUntil;
	bool					motorDriven;
	bool					clearSavedMotor;
	const idSoundShader *	clutchSound;
	const idSoundShader *	driveSound;
	const idSoundShader *	coastSound;
	const idSoundShader *	brakeSound;
};

CLASS_DECLARATION( rvVehicleWeapon, idVehicleTurretGun )
END_CLASS

static idCVar g_debugTurretGun( "g_debugTurretGun", "0", CVAR_GAME | CVAR_BOOL,
	"print the Awakening turret's drive, barrel speed and heat transitions" );

/*
================
idVehicleTurretGun::idVehicleTurretGun
================
*/
idVehicleTurretGun::idVehicleTurretGun( void ) {
	spreadCold = 0.0f;
	spreadHot = 0.0f;
	zoomSpreadScale = 1.0f;
	heatPerShot = 0.0f;
	heatTolerance = 0.0f;
	safeHeatLevel = 0.0f;
	heatCoolDelay = 0;
	heatDissipation = 0.0f;
	overheatDissipation = 0.0f;
	heatWarnLevel = 1.0f;
	overheatSound = NULL;
	heat = 0.0f;
	overheated = false;
	lastHeatTime = 0;
	lastShotTime = 0;
	attackHeld = false;
	ventSoundOn = false;
	socket.handle = rotor.handle = -1;
	socket.model.hModel = rotor.model.hModel = NULL;
	roll = spin = peakSpin = 0.0f;
	spinTime = driveUntil = 0;
	motorDriven = clearSavedMotor = false;
	clutchSound = driveSound = coastSound = brakeSound = NULL;
}

idVehicleTurretGun::~idVehicleTurretGun( void ) {
	if ( spin > 0.0f ) {
		StopMotorSound();
	}
	socket.Hide();
	rotor.Hide();
}

void idVehicleTurretGun::barrelPart_t::Init( const char *name ) {
	memset( &model, 0, sizeof( model ) );
	model.hModel = renderModelManager->CheckModel( name );
	if ( model.hModel ) {
		model.shaderParms[ SHADERPARM_RED ] = model.shaderParms[ SHADERPARM_GREEN ] =
			model.shaderParms[ SHADERPARM_BLUE ] = model.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
		model.bounds = model.hModel->Bounds( &model );
	}
}

void idVehicleTurretGun::barrelPart_t::Present( const idVec3 &origin, const idMat3 &axis ) {
	if ( handle != -1 && model.origin == origin && model.axis == axis ) {
		return;
	}
	model.origin = origin;
	model.axis = axis;
	if ( handle == -1 ) {
		handle = gameRenderWorld->AddEntityDef( &model );
	} else {
		gameRenderWorld->UpdateEntityDef( handle, &model );
	}
}

void idVehicleTurretGun::barrelPart_t::Hide( void ) {
	if ( handle != -1 && gameRenderWorld ) {
		gameRenderWorld->FreeEntityDef( handle );
	}
	handle = -1;
}

void idVehicleTurretGun::InitBarrels( void ) {
	if ( gameLocal.isMultiplayer || !FS_AwakeningActive() ) {
		return;
	}
	socket.Init( "models/openq4/awakening/turret_strogg/socket.lwo" );
	rotor.Init( "models/openq4/awakening/turret_strogg/rotor.lwo" );
	clutchSound = declManager->FindSound( "oq4_turret_clutch", false );
	driveSound = declManager->FindSound( "oq4_turret_drive", false );
	coastSound = declManager->FindSound( "oq4_turret_coast", false );
	brakeSound = declManager->FindSound( "oq4_turret_brake", false );
	spinTime = gameLocal.time;
}

// Keep the continuous gearbox and the clutch/ratchet on separate channels.
// The shot, traverse servos and overheat vent already have their own.
static const s_channelType TURRET_DRIVE = SND_CHANNEL_BODY;
static const s_channelType TURRET_MECHANISM = SND_CHANNEL_ITEM;

void idVehicleTurretGun::StopMotorSound( void ) {
	if ( parent.GetEntity() ) {
		parent->StopSound( TURRET_DRIVE, false );
		parent->StopSound( TURRET_MECHANISM, false );
	}
}

static float TurretAngularSpeed( float t ) {
	return t * t * ( 3.0f - 2.0f * t );
}

void idVehicleTurretGun::UpdateMotorSound( float previous, bool driven ) {
	if ( previous == 0.0f && spin > 0.0f ) {
		parent->StartSoundShader( clutchSound, TURRET_MECHANISM, 0, false, NULL );
		parent->StartSoundShader( driveSound, TURRET_DRIVE, 0, false, NULL );
	}
	idSoundEmitter *emitter = soundSystem->EmitterForIndex( SOUNDWORLD_GAME, parent->GetSoundEmitter() );
	if ( !emitter ) {
		return;
	}
	if ( spin == 0.0f ) {
		emitter->StopSound( TURRET_DRIVE );
		// A switch tap barely moves the rotor. Let its clutch sound finish.
		if ( peakSpin >= 0.30f && brakeSound ) {
			parent->StartSoundShader( brakeSound, TURRET_MECHANISM, 0, false, NULL );
			soundShaderParms_t brake = {};
			brake.volume = brakeSound->GetParms()->volume * peakSpin;
			emitter->ModifySound( TURRET_MECHANISM, &brake );
		}
		return;
	}
	if ( motorDriven && !driven && previous >= 0.65f && coastSound ) {
		// Shorten the decelerating ratchet to the remaining coast time.
		parent->StartSoundShader( coastSound, TURRET_MECHANISM, 0, false, NULL );
		soundShaderParms_t coast = {};
		coast.frequencyShift = 1.0f / previous;
		coast.volume = coastSound->GetParms()->volume * previous;
		emitter->ModifySound( TURRET_MECHANISM, &coast );
	} else if ( !motorDriven && driven && previous > 0.0f ) {
		// Catch a still-turning cage without a second cold-start clunk.
		emitter->FadeSound( TURRET_MECHANISM, -60.0f, 0.035f );
	}
	if ( driveSound && spin != previous ) {
		soundShaderParms_t motor = {};
		motor.frequencyShift = 0.31f + 0.69f * TurretAngularSpeed( spin );
		motor.volume = driveSound->GetParms()->volume * idMath::Sqrt( spin );
		emitter->ModifySound( TURRET_DRIVE, &motor );
	}
}

void idVehicleTurretGun::UpdateBarrels( bool trigger ) {
	const int now = gameLocal.time;
	const int elapsed = idMath::ClampInt( 0, 100, now - spinTime );
	spinTime = now;
	// The sound world restores loops independently of the transient rotor.
	if ( clearSavedMotor && parent ) {
		StopMotorSound();
		if ( overheated ) {
			parent->StopSound( soundChannel, false );
		}
		// The seat still holds its saved command until the next input poll.
		trigger = false;
		clearSavedMotor = false;
	}
	idVec3 origin;
	idMat3 axis;
	if ( !parent || parent->IsHidden() || !joints.Num() || joints[0] == INVALID_JOINT ||
			!parent->GetJointWorldTransform( joints[0], now, origin, axis ) ) {
		if ( spin > 0.0f ) {
			StopMotorSound();
		}
		spin = peakSpin = 0.0f;
		motorDriven = false;
		driveUntil = 0;
		socket.Hide();
		rotor.Hide();
		return;
	}

	// Reverse the same curve at the current speed on a quick re-press.
	// At full speed one of the six tubes passes the firing line every 64 ms.
	const bool driven = !overheated && ( trigger || now < driveUntil );
	const float previous = spin;
	if ( elapsed > 0 && ( driven || spin > 0.0f ) ) {
		spin = idMath::ClampFloat( 0.0f, 1.0f, spin + elapsed / ( driven ? 320.0f : -1120.0f ) );
		peakSpin = Max( peakSpin, spin );
		const float average = 0.5f * ( TurretAngularSpeed( previous ) + TurretAngularSpeed( spin ) );
		roll = idMath::AngleNormalize360( roll + average * MS2SEC( elapsed ) * 937.5f );
		if ( previous != spin || motorDriven != driven ) {
			UpdateMotorSound( previous, driven );
			if ( g_debugTurretGun.GetBool() && ( motorDriven != driven || spin == 0.0f || spin == 1.0f ) ) {
				gameLocal.Printf( "%d TURRET_GUN rotor speed=%.2f angle=%.1f drive=%d\n",
					now, TurretAngularSpeed( spin ), roll, driven );
			}
		}
		motorDriven = driven;
		if ( spin == 0.0f ) {
			peakSpin = 0.0f;
		}
	}

	if ( !rotor.model.hModel || !socket.model.hModel ) {
		return;
	}
	// The visual spindle sits just above the muzzle joint. Offset before
	// rolling so the cage runs true without moving the hitscan or flash.
	origin += axis[1] * 0.04f + axis[2] * 0.17f;
	socket.Present( origin, axis );
	rotor.Present( origin, idAngles( 0.0f, 0.0f, roll ).ToMat3() * axis );
}

void idVehicleTurretGun::RunInactivePostPhysics( void ) {
	UpdateBarrels( false );
}

/*
================
idVehicleTurretGun::ReadHeatParms
================
*/
void idVehicleTurretGun::ReadHeatParms( void ) {
	spreadHot = spawnArgs.GetFloat( "spread" );
	spreadCold = idMath::ClampFloat( 0.0f, spreadHot, spawnArgs.GetFloat( "spreadCold", va( "%f", spreadHot ) ) );
	zoomSpreadScale = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "zoomSpreadScale", "1" ) );
	heatPerShot = Max( 0.0f, spawnArgs.GetFloat( "heatPerShot" ) );
	heatTolerance = Max( 0.0f, spawnArgs.GetFloat( "heatTolerance" ) );
	safeHeatLevel = idMath::ClampFloat( 0.0f, heatTolerance, spawnArgs.GetFloat( "safeHeatLevel" ) );
	heatCoolDelay = SEC2MS( Max( 0.0f, spawnArgs.GetFloat( "heatCoolDelay" ) ) );
	heatDissipation = Max( 0.0f, spawnArgs.GetFloat( "heatDissipationPerSecond" ) );
	overheatDissipation = Max( 0.0f, spawnArgs.GetFloat( "overheatDissipationPerSecond", va( "%f", heatDissipation ) ) );
	heatWarnLevel = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "heatWarnLevel", "1" ) );
	overheatSound = declManager->FindSound( spawnArgs.GetString( "snd_overheat" ), false );
	declManager->FindSound( spawnArgs.GetString( "snd_overheatFire" ), false );
	declManager->FindSound( spawnArgs.GetString( "snd_overheatRecover" ), false );
	gameLocal.GetEffect( spawnArgs, "fx_overheat" );
}

/*
================
idVehicleTurretGun::Spawn
================
*/
void idVehicleTurretGun::Spawn( void ) {
	ReadHeatParms();
	InitBarrels();
	heat = 0.0f;
	overheated = false;
	lastHeatTime = gameLocal.time;
	lastShotTime = 0;
	attackHeld = false;
	ventSoundOn = false;
}

/*
================
idVehicleTurretGun::Save
================
*/
void idVehicleTurretGun::Save( idSaveGame *savefile ) const {
	savefile->WriteFloat( heat );
	savefile->WriteBool( overheated );
	savefile->WriteInt( lastHeatTime );
	savefile->WriteInt( lastShotTime );
}

/*
================
idVehicleTurretGun::Restore
================
*/
void idVehicleTurretGun::Restore( idRestoreGame *savefile ) {
	savefile->ReadFloat( heat );
	savefile->ReadBool( overheated );
	savefile->ReadInt( lastHeatTime );
	savefile->ReadInt( lastShotTime );
	ReadHeatParms();
	InitBarrels();
	clearSavedMotor = true;
	heat = idMath::ClampFloat( 0.0f, heatTolerance, heat );
	attackHeld = false;
	ventSoundOn = false;
}

/*
================
idVehicleTurretGun::GetPlayerDriver
================
*/
idPlayer *idVehicleTurretGun::GetPlayerDriver( void ) const {
	idActor *driver = position ? position->GetDriver() : NULL;
	return ( driver && driver->IsType( idPlayer::GetClassType() ) ) ? static_cast<idPlayer *>( driver ) : NULL;
}

/*
================
idVehicleTurretGun::GetCrosshairSignals

openQ4: the turret's crosshair wears its barrel heat.
================
*/
void idVehicleTurretGun::GetCrosshairSignals( crosshairSignals_t &signals ) const {
	rvVehicleWeapon::GetCrosshairSignals( signals );
	if ( !signals.vehicleDesign[ 0 ] ) {
		signals.vehicleDesign = "turret_chaingun";
	}
	if ( heatTolerance > 0.0f ) {
		signals.heat = HeatFraction();
		signals.overheated = overheated;
	}
}

/*
================
idVehicleTurretGun::HeatFraction
================
*/
float idVehicleTurretGun::HeatFraction( void ) const {
	return heatTolerance > 0.0f ? idMath::ClampFloat( 0.0f, 1.0f, heat / heatTolerance ) : 0.0f;
}

/*
================
idVehicleTurretGun::Cool

Brings the heat up to date. An overheated barrel cools from the moment it
locks; otherwise cooling waits for heatCoolDelay after the last round, and
only the part of the elapsed time after that counts.
================
*/
void idVehicleTurretGun::Cool( void ) {
	const int now = gameLocal.time;
	int from = lastHeatTime;
	lastHeatTime = now;
	if ( now <= from || heat <= 0.0f ) {
		heat = Max( 0.0f, heat );
		return;
	}
	float rate = heatDissipation;
	if ( overheated ) {
		rate = overheatDissipation;
	} else {
		from = Max( from, lastShotTime + heatCoolDelay );
	}
	if ( now > from ) {
		heat = Max( 0.0f, heat - rate * MS2SEC( now - from ) );
	}
	if ( overheated && heat <= safeHeatLevel ) {
		overheated = false;
		if ( ventSoundOn && parent.GetEntity() ) {
			parent->StopSound( soundChannel, false );
		}
		ventSoundOn = false;
		if ( GetPlayerDriver() && parent.GetEntity() ) {
			parent->StartSoundShader( declManager->FindSound( spawnArgs.GetString( "snd_overheatRecover" ), false ), SND_CHANNEL_ANY, 0, false, NULL );
		}
		if ( g_debugTurretGun.GetBool() ) {
			gameLocal.Printf( "%d TURRET_GUN cooled heat=%.1f\n", now, heat );
		}
	}
}

/*
================
idVehicleTurretGun::Overheat
================
*/
void idVehicleTurretGun::Overheat( void ) {
	heat = heatTolerance;
	overheated = true;
	// the venting replaces the smoke a long burst would trail
	burstShots = 0;
	if ( parent.GetEntity() ) {
		if ( overheatSound ) {
			parent->StartSoundShader( overheatSound, soundChannel, 0, false, NULL );
			ventSoundOn = true;
		}
		const jointHandle_t muzzle = joints.Num() ? joints[ ( jointIndex + joints.Num() - 1 ) % joints.Num() ] : INVALID_JOINT;
		if ( muzzle != INVALID_JOINT ) {
			parent->PlayEffect( gameLocal.GetEffect( spawnArgs, "fx_overheat" ), muzzle, vec3_origin, mat3_identity );
		}
	}
	if ( g_debugTurretGun.GetBool() ) {
		gameLocal.Printf( "%d TURRET_GUN overheated\n", gameLocal.time );
	}
}

/*
================
idVehicleTurretGun::Activate
================
*/
void idVehicleTurretGun::Activate( bool activate ) {
	Cool();
	rvVehicleWeapon::Activate( activate );
	if ( !activate ) {
		driveUntil = 0;
		if ( ventSoundOn && parent.GetEntity() ) {
			parent->StopSound( soundChannel, false );
		}
		ventSoundOn = false;
		attackHeld = false;
	}
}

/*
================
idVehicleTurretGun::RunPostPhysics
================
*/
void idVehicleTurretGun::RunPostPhysics( void ) {
	if ( !parent || !position ) {
		return;
	}
	Cool();

	const bool attack = ( position->mInputCmd.buttons & BUTTON_ATTACK ) != 0;
	const bool enabled = IsActive() && parent->IsShootingEnabled();
	UpdateBarrels( enabled && attack && position->IsOccupied() );
	if ( overheated && enabled ) {
		// locked: the trigger only clicks, once a pull
		if ( attack && !attackHeld && GetPlayerDriver() ) {
			parent->StartSoundShader( declManager->FindSound( spawnArgs.GetString( "snd_overheatFire" ), false ), SND_CHANNEL_ANY, 0, false, NULL );
		}
		attackHeld = attack;
		UpdateLock();
		return;
	}
	attackHeld = attack;

	// the spread the next round leaves with
	idPlayer *player = GetPlayerDriver();
	// Let the clutch engage before a player's first shot. Scripted fire
	// keeps its authored timing and does not pass through this input gate.
	if ( player && enabled && attack && spin < 0.9f ) {
		UpdateLock();
		return;
	}
	if ( player && heatTolerance > 0.0f ) {
		spread = spreadCold + ( spreadHot - spreadCold ) * HeatFraction();
		if ( player->IsZoomed() ) {
			spread *= zoomSpreadScale;
		}
	} else {
		spread = spreadHot;
	}

	rvVehicleWeapon::RunPostPhysics();
}

/*
================
idVehicleTurretGun::Fire
================
*/
bool idVehicleTurretGun::Fire( void ) {
	if ( overheated ) {
		return false;
	}
	if ( !rvVehicleWeapon::Fire() ) {
		return false;
	}
	if ( !attackHeld ) {
		// A script can call Fire directly between position updates.
		driveUntil = gameLocal.time + fireDelay + 40;
	}
	if ( GetPlayerDriver() && heatTolerance > 0.0f ) {
		Cool();
		heat += heatPerShot;
		lastShotTime = gameLocal.time;
		if ( g_debugTurretGun.GetBool() ) {
			gameLocal.Printf( "%d TURRET_GUN fire heat=%.1f spread=%.2f\n", gameLocal.time, heat, spread );
		}
		if ( heat >= heatTolerance ) {
			Overheat();
		}
	}
	return true;
}

/*
================
idVehicleTurretGun::UpdateHUD
================
*/
void idVehicleTurretGun::UpdateHUD( idUserInterface *gui ) {
	Cool();
	idPlayer *player = GetPlayerDriver();
	gui->SetStateFloat( "vehicle_heat", HeatFraction() );
	gui->SetStateInt( "vehicle_overheat", overheated ? 1 : 0 );
	gui->SetStateFloat( "vehicle_heatwarn", heatWarnLevel );
	gui->SetStateInt( "vehicle_zoom", ( player && player->IsZoomed() ) ? 1 : 0 );
}
