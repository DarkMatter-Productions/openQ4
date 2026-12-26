// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#include "../idlib/precompiled.h"
#pragma hdrstop

#include "SplitscreenSystem.h"
#include "CVarSystem.h"
#include "CmdSystem.h"
#include "Common.h"
#include "Session_local.h"
#include "UsercmdGen.h"
#include "async/AsyncNetwork.h"
#include "../sys/sys_public.h"

idCVar split_seats( "split_seats", "1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Number of local splitscreen players for multiplayer (1-4)", 1, openq4::MAX_SPLITSCREEN_SEATS );
idCVar split_layout( "split_layout", "0", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen two/three-way orientation: 0=Auto, 1=Horizontal, 2=Vertical", 0, 2 );
idCVar split_resScale( "split_resScale", "0", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen internal resolution scale override: 0=Auto per layout, 50-100 explicit percent", 0, 100 );
idCVar split_lateLook( "split_lateLook", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_ARCHIVE, "Enable per-seat late look (HF-03) while splitscreen is active" );
idCVar split_dividers( "split_dividers", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_ARCHIVE, "Draw crisp divider borders between splitscreen viewports" );
idCVar split_debugFocusSeat( "split_debugFocusSeat", "-1", CVAR_SYSTEM | CVAR_INTEGER, "Debug: render a single splitscreen seat full-screen (-1=normal split layout, 0-3=seat)", -1, openq4::MAX_SPLITSCREEN_SEATS - 1 );

// Server guest policy (MP-25 D2)
idCVar si_allowSplitscreen( "si_allowSplitscreen", "1", CVAR_GAME | CVAR_SERVERINFO | CVAR_BOOL | CVAR_ARCHIVE, "Allow remote clients to join with local splitscreen guest seats" );
idCVar si_splitscreenMaxGuests( "si_splitscreenMaxGuests", "3", CVAR_GAME | CVAR_SERVERINFO | CVAR_INTEGER | CVAR_ARCHIVE, "Maximum local splitscreen guest seats allowed per remote connection (0-3)", 0, openq4::MAX_SPLITSCREEN_SEATS - 1 );

// Per-seat guest profile namespaces (Seats 1..3 = Players 2..4, archived with host config).
// Sentinel values (-1 or 0) inherit Seat 0's global setting cleanly.
#define DEFINE_SEAT_PROFILE_CVARS( NUM, DEFNAME ) \
	static idCVar split_p##NUM##_name( "split_p" #NUM "_name", DEFNAME, CVAR_SYSTEM | CVAR_ARCHIVE, "Splitscreen Player " #NUM " display name" ); \
	static idCVar split_p##NUM##_model( "split_p" #NUM "_model", "", CVAR_SYSTEM | CVAR_ARCHIVE, "Splitscreen Player " #NUM " player model (empty inherits default)" ); \
	static idCVar split_p##NUM##_team( "split_p" #NUM "_team", "-1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen Player " #NUM " preferred team (-1=auto, 0=Marine, 1=Strogg)", -1, 1 ); \
	static idCVar split_p##NUM##_invertLook( "split_p" #NUM "_invertLook", "-1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen Player " #NUM " invert controller look (-1=inherit, 0=off, 1=on)", -1, 1 ); \
	static idCVar split_p##NUM##_yawSpeed( "split_p" #NUM "_yawSpeed", "0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "Splitscreen Player " #NUM " stick yaw speed deg/s (0=inherit)", 0.0f, 720.0f ); \
	static idCVar split_p##NUM##_pitchSpeed( "split_p" #NUM "_pitchSpeed", "0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "Splitscreen Player " #NUM " stick pitch speed deg/s (0=inherit)", 0.0f, 720.0f ); \
	static idCVar split_p##NUM##_deadZone( "split_p" #NUM "_deadZone", "-1", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "Splitscreen Player " #NUM " stick dead zone (-1=inherit, 0.0-0.6)", -1.0f, 0.6f ); \
	static idCVar split_p##NUM##_aimAssist( "split_p" #NUM "_aimAssist", "-1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen Player " #NUM " controller aim assist (-1=inherit, 0-3)", -1, 3 ); \
	static idCVar split_p##NUM##_rumble( "split_p" #NUM "_rumble", "-1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen Player " #NUM " controller rumble (-1=inherit, 0=off, 1=on)", -1, 1 ); \
	static idCVar split_p##NUM##_layout( "split_p" #NUM "_layout", "-1", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "Splitscreen Player " #NUM " controller layout (-1=inherit, 0=Classic, 1=Bumper Jumper, 2=One-Handed L, 3=One-Handed R)", -1, 3 ); \
	static idCVar split_p##NUM##_fov( "split_p" #NUM "_fov", "0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "Splitscreen Player " #NUM " base FOV (0=inherit, 60-130)", 0.0f, 130.0f )

DEFINE_SEAT_PROFILE_CVARS( 2, "Player 2" );
DEFINE_SEAT_PROFILE_CVARS( 3, "Player 3" );
DEFINE_SEAT_PROFILE_CVARS( 4, "Player 4" );

#undef DEFINE_SEAT_PROFILE_CVARS

namespace {

struct seatProfileCVars_t {
	idCVar *name;
	idCVar *model;
	idCVar *team;
	idCVar *invertLook;
	idCVar *yawSpeed;
	idCVar *pitchSpeed;
	idCVar *deadZone;
	idCVar *aimAssist;
	idCVar *rumble;
	idCVar *layout;
	idCVar *fov;
};

static const seatProfileCVars_t kGuestProfileCVars[openq4::MAX_SPLITSCREEN_SEATS - 1] = {
	{ &split_p2_name, &split_p2_model, &split_p2_team, &split_p2_invertLook, &split_p2_yawSpeed, &split_p2_pitchSpeed, &split_p2_deadZone, &split_p2_aimAssist, &split_p2_rumble, &split_p2_layout, &split_p2_fov },
	{ &split_p3_name, &split_p3_model, &split_p3_team, &split_p3_invertLook, &split_p3_yawSpeed, &split_p3_pitchSpeed, &split_p3_deadZone, &split_p3_aimAssist, &split_p3_rumble, &split_p3_layout, &split_p3_fov },
	{ &split_p4_name, &split_p4_model, &split_p4_team, &split_p4_invertLook, &split_p4_yawSpeed, &split_p4_pitchSpeed, &split_p4_deadZone, &split_p4_aimAssist, &split_p4_rumble, &split_p4_layout, &split_p4_fov }
};

class idSplitscreenSystemLocal final : public idSplitscreenSystem {
public:
	idSplitscreenSystemLocal() {
		ResetRuntimeState();
	}

	void Init() override {
		if ( initialized ) {
			return;
		}
		initialized = true;
		ResetRuntimeState();
		SyncFromCVars();
		cmdSystem->AddCommand( "splitscreen", Cmd_Splitscreen_f, CMD_FL_SYSTEM, "Configure and inspect multiplayer splitscreen seats (MP-25)" );
	}

	void Shutdown() override {
		EndMatch();
		lobbyOpen = false;
		initialized = false;
	}

	const openq4::SplitscreenSeatTable &Table() const override { return table; }
	openq4::SplitscreenSeatTable &TableMut() override { return table; }

	int DesiredSeatCount() const override {
		const int cvarSeats = idMath::ClampInt( 1, openq4::MAX_SPLITSCREEN_SEATS, split_seats.GetInteger() );
		const int tableSeats = table.ActiveCount();
		return cvarSeats > tableSeats ? cvarSeats : tableSeats;
	}

	int ActiveSeatCount() const override {
		return matchActive ? activeMatchSeats : 1;
	}

	bool IsActive() const override {
		return matchActive && activeMatchSeats > 1;
	}

	bool IsLobbyOpen() const override { return lobbyOpen; }

	void SetLobbyOpen( bool open ) override {
		lobbyOpen = open;
		if ( open ) {
			SyncFromCVars();
		}
		Sys_SyncControllerSeatLeds();
	}

	void BeginMatch( int activeSeats ) override {
		idStr reason;
		if ( activeSeats > 1 && !CanActivateSplitscreen( &reason ) ) {
			common->Warning( "Splitscreen refused (%s); falling back to single-player view.", reason.c_str() );
			activeSeats = 1;
		}
		activeMatchSeats = idMath::ClampInt( 1, openq4::MAX_SPLITSCREEN_SEATS, activeSeats );
		matchActive = ( activeMatchSeats > 1 );
		if ( matchActive ) {
			if ( table.ActiveCount() < activeMatchSeats ) {
				table.SetActiveSeatCount( activeMatchSeats );
			}
			SyncGuestNamesFromCVars();
		}
		CloseAllSeatMenus();
		oskSeat = -1;
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			seatNotices[i].Clear();
		}
		Sys_SyncControllerSeatLeds();
	}

	void EndMatch() override {
		matchActive = false;
		activeMatchSeats = 1;
		table.ClearAllClientNums();
		CloseAllSeatMenus();
		oskSeat = -1;
		ClearSeatProbes( -1 );
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			seatNotices[i].Clear();
		}
		Sys_SyncControllerSeatLeds();
	}

	bool CanActivateSplitscreen( idStr *outReasonKey ) const override {
		// D3 policy: splitscreen runs on the retained UI only.
		if ( !cvarSystem->GetCVarBool( "ui_retained" ) ) {
			if ( outReasonKey != NULL ) {
				*outReasonKey = "#str_234400";
			}
			return false;
		}
		return true;
	}

	int HandleControllerConnected( uint32_t deviceId, const char *identity, const char *promptFamily ) override {
		const bool autoClaim = ( lobbyOpen || matchActive || DesiredSeatCount() > 1 );
		const int seat = table.OnControllerConnected( deviceId, identity, promptFamily, autoClaim );
		if ( seat >= 0 ) {
			seatNotices[seat].Clear();
			Sys_SyncControllerSeatLeds();
		}
		return seat;
	}

	int HandleControllerDisconnected( uint32_t deviceId ) override {
		const int seat = table.OnControllerDisconnected( deviceId );
		if ( seat >= 0 && matchActive ) {
			seatNotices[seat] = "#str_234410";
			Sys_SyncControllerSeatLeds();
		}
		return seat;
	}

	int HandleControllerJoinButton( uint32_t deviceId, const char *identity, const char *promptFamily, uint32_t twinDeviceId ) override {
		if ( !lobbyOpen && !matchActive ) {
			return -1;
		}
		const int seat = table.JoinController( deviceId, identity, promptFamily, twinDeviceId );
		if ( seat >= 0 ) {
			SyncGuestNamesFromCVars();
			if ( table.ActiveCount() > split_seats.GetInteger() ) {
				split_seats.SetInteger( table.ActiveCount() );
			}
			Sys_SyncControllerSeatLeds();
		}
		return seat;
	}

	int SeatForController( uint32_t deviceId ) const override {
		return table.FindSeatByDevice( deviceId );
	}

	int KeyboardMouseSeat() const override {
		return table.KeyboardMouseSeat();
	}

	int SeatForClientNum( int clientNum ) const override {
		return table.FindSeatByClientNum( clientNum );
	}

	int ClientNumForSeat( int seatIndex ) const override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return -1;
		}
		return table.Seat( seatIndex ).clientNum;
	}

	void SetSeatClientNum( int seatIndex, int clientNum ) override {
		table.SetClientNum( seatIndex, clientNum );
	}

	void ClearSeatClientNums() override {
		table.ClearAllClientNums();
	}

	openq4::SplitscreenProfileValues GetResolvedProfile( int seatIndex ) const override {
		openq4::SplitscreenProfileValues base;
		base.invertLook = cvarSystem->GetCVarBool( "in_joystickInvertLook" );
		const float yaw = cvarSystem->GetCVarFloat( "in_joystickYawSpeed" );
		const float pitch = cvarSystem->GetCVarFloat( "in_joystickPitchSpeed" );
		base.yawSpeed = yaw > 0.0f ? yaw : 157.5f;
		base.pitchSpeed = pitch > 0.0f ? pitch : 157.5f;
		const float lookDz = cvarSystem->GetCVarFloat( "in_joystickLookDeadZone" );
		const float moveDz = cvarSystem->GetCVarFloat( "in_joystickMoveDeadZone" );
		base.lookDeadZone = lookDz >= 0.0f ? lookDz : cvarSystem->GetCVarFloat( "in_joystickDeadZone" );
		base.moveDeadZone = moveDz >= 0.0f ? moveDz : cvarSystem->GetCVarFloat( "in_joystickDeadZone" );
		base.aimAssist = cvarSystem->GetCVarInteger( "in_aimAssist" );
		base.rumble = cvarSystem->GetCVarBool( "in_joystickRumble" );
		base.rumbleScale = cvarSystem->GetCVarFloat( "in_joystickRumbleScale" );
		const float gFov = cvarSystem->GetCVarFloat( "g_fov" );
		base.fov = ( gFov >= 60.0f && gFov <= 130.0f ) ? gFov : 90.0f;
		base.controllerLayout = 0;

		if ( seatIndex <= 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return base;
		}

		const seatProfileCVars_t &g = kGuestProfileCVars[seatIndex - 1];
		openq4::SplitscreenProfileOverrides ov;
		ov.invertLook = g.invertLook->GetInteger();
		ov.yawSpeed = g.yawSpeed->GetFloat();
		ov.pitchSpeed = g.pitchSpeed->GetFloat();
		ov.lookDeadZone = g.deadZone->GetFloat();
		ov.moveDeadZone = g.deadZone->GetFloat();
		ov.aimAssist = g.aimAssist->GetInteger();
		ov.rumble = g.rumble->GetInteger();
		ov.fov = g.fov->GetFloat();
		ov.controllerLayout = g.layout->GetInteger();
		return openq4::ResolveSplitscreenProfile( base, ov );
	}

	void BuildSeatUserInfo( int seatIndex, idDict &outUserInfo ) const override {
		outUserInfo = *cvarSystem->MoveCVarsToDict( CVAR_USERINFO );
		if ( seatIndex <= 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return;
		}
		const seatProfileCVars_t &g = kGuestProfileCVars[seatIndex - 1];
		const char *seatName = GetSeatName( seatIndex );
		if ( seatName != NULL && seatName[0] != '\0' ) {
			outUserInfo.Set( "ui_name", seatName );
		}
		const char *model = g.model->GetString();
		if ( model != NULL && model[0] != '\0' ) {
			outUserInfo.Set( "model", model );
		}
		const int teamPref = g.team->GetInteger();
		if ( teamPref == 0 ) {
			outUserInfo.Set( "ui_team", "Marine" );
		} else if ( teamPref == 1 ) {
			outUserInfo.Set( "ui_team", "Strogg" );
		}
		// Ensure extra splitscreen seats join immediately into active matches without
		// stalling on a separate welcome/join card unless explicitly overridden.
		outUserInfo.Set( "ui_autoJoin", "1" );
	}

	const char *GetSeatName( int seatIndex ) const override {
		if ( seatIndex <= 0 ) {
			const char *primary = cvarSystem->GetCVarString( "ui_name" );
			return ( primary != NULL && primary[0] != '\0' ) ? primary : "Player 1";
		}
		if ( seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return "Player";
		}
		const char *n = kGuestProfileCVars[seatIndex - 1].name->GetString();
		if ( n != NULL && n[0] != '\0' ) {
			return n;
		}
		return table.Seat( seatIndex ).name;
	}

	openq4::SplitscreenLayout ComputeLayout( int screenWidth, int screenHeight ) const override {
		const int seats = ActiveSeatCount();
		const int focus = DebugFocusSeat();
		const float safeInset = idMath::ClampFloat( 0.0f, 0.10f, cvarSystem->GetCVarFloat( "ui_hudSafeInset" ) );
		if ( seats <= 1 || ( focus >= 0 && focus < seats ) ) {
			openq4::SplitscreenLayout single = openq4::ComputeSplitscreenLayout(
				1, screenWidth, screenHeight, openq4::SplitLayoutPreference::Auto, safeInset );
			if ( focus >= 0 && focus < seats ) {
				single.rects[0].seatIndex = focus;
			}
			return single;
		}
		const int prefInt = idMath::ClampInt( 0, 2, split_layout.GetInteger() );
		return openq4::ComputeSplitscreenLayout(
			seats,
			screenWidth,
			screenHeight,
			static_cast<openq4::SplitLayoutPreference>( prefInt ),
			safeInset );
	}

	int DebugFocusSeat() const override {
		return split_debugFocusSeat.GetInteger();
	}

	bool DrawDividersEnabled() const override {
		return split_dividers.GetBool();
	}

	bool LateLookEnabled() const override {
		return split_lateLook.GetBool();
	}

	int EffectiveResolutionScale( int baseScalePercent ) const override {
		return openq4::ComputeSplitscreenResolutionScale(
			ActiveSeatCount(),
			split_resScale.GetInteger(),
			baseScalePercent );
	}

	bool IsSeatMenuOpen( int seatIndex ) const override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return false;
		}
		return seatMenuOpen[seatIndex];
	}

	void SetSeatMenuOpen( int seatIndex, bool open ) override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return;
		}
		seatMenuOpen[seatIndex] = open;
		if ( usercmdGen != NULL ) {
			usercmdGen->InhibitUsercmdForSeat( seatIndex, INHIBIT_SESSION, open );
		}
	}

	void CloseAllSeatMenus() override {
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			seatMenuOpen[i] = false;
			if ( usercmdGen != NULL ) {
				usercmdGen->InhibitUsercmdForSeat( i, INHIBIT_SESSION, false );
			}
		}
	}

	int ActiveOskSeat() const override { return oskSeat; }
	void SetActiveOskSeat( int seatIndex ) override {
		oskSeat = ( seatIndex >= 0 && seatIndex < openq4::MAX_SPLITSCREEN_SEATS ) ? seatIndex : -1;
	}

	const char *GetSeatNotice( int seatIndex ) const override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return "";
		}
		return seatNotices[seatIndex].c_str();
	}

	void SetSeatNotice( int seatIndex, const char *notice ) override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return;
		}
		seatNotices[seatIndex] = ( notice != NULL ) ? notice : "";
	}

	bool SampleSeatProbe( int seatIndex, int nowMsec, openq4::SplitscreenProbeState &outProbe ) override {
		if ( seatIndex < 0 || seatIndex >= openq4::MAX_SPLITSCREEN_SEATS ) {
			return false;
		}
		openq4::SplitscreenProbeState &p = probes[seatIndex];
		if ( !p.active ) {
			return false;
		}
		if ( p.endTimeMsec > 0 && nowMsec >= p.endTimeMsec ) {
			p = openq4::SplitscreenProbeState();
			return false;
		}
		outProbe = p;
		// One-shot impulse clears after the first sampled tick.
		p.impulse = 0;
		return true;
	}

	void ClearSeatProbes( int seatIndex ) override {
		if ( seatIndex >= 0 && seatIndex < openq4::MAX_SPLITSCREEN_SEATS ) {
			probes[seatIndex] = openq4::SplitscreenProbeState();
			return;
		}
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			probes[i] = openq4::SplitscreenProbeState();
		}
	}

	openq4::SplitscreenServerPolicy GetServerPolicy( int maxPlayers, int maxClientsPerAddress ) const override {
		openq4::SplitscreenServerPolicy policy;
		policy.allowSplitscreen = si_allowSplitscreen.GetBool();
		policy.maxGuestsPerClient = idMath::ClampInt( 0, openq4::MAX_SPLITSCREEN_SEATS - 1, si_splitscreenMaxGuests.GetInteger() );
		policy.maxPlayers = maxPlayers;
		policy.maxClientsPerAddress = maxClientsPerAddress;
		return policy;
	}

	void SyncFromCVars() override {
		const int desired = idMath::ClampInt( 1, openq4::MAX_SPLITSCREEN_SEATS, split_seats.GetInteger() );
		if ( table.ActiveCount() != desired && !matchActive ) {
			table.SetActiveSeatCount( desired );
		}
		SyncGuestNamesFromCVars();
		Sys_SyncControllerSeatLeds();
	}

	void SetSeatProbe( int seatIndex, const openq4::SplitscreenProbeState &probe ) {
		if ( seatIndex >= 0 && seatIndex < openq4::MAX_SPLITSCREEN_SEATS ) {
			probes[seatIndex] = probe;
		}
	}

private:
	void ResetRuntimeState() {
		table.Reset();
		lobbyOpen = false;
		matchActive = false;
		activeMatchSeats = 1;
		oskSeat = -1;
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			seatMenuOpen[i] = false;
			seatNotices[i].Clear();
			probes[i] = openq4::SplitscreenProbeState();
		}
	}

	void SyncGuestNamesFromCVars() {
		table.SetSeatName( 0, GetSeatName( 0 ) );
		for ( int i = 1; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			table.SetSeatName( i, GetSeatName( i ) );
			table.SeatMut( i ).team = kGuestProfileCVars[i - 1].team->GetInteger();
		}
	}

	static void Cmd_Splitscreen_f( const idCmdArgs &args );

	bool initialized = false;
	bool lobbyOpen = false;
	bool matchActive = false;
	int activeMatchSeats = 1;
	int oskSeat = -1;
	openq4::SplitscreenSeatTable table;
	bool seatMenuOpen[openq4::MAX_SPLITSCREEN_SEATS];
	idStr seatNotices[openq4::MAX_SPLITSCREEN_SEATS];
	openq4::SplitscreenProbeState probes[openq4::MAX_SPLITSCREEN_SEATS];
};

static idSplitscreenSystemLocal localSplitscreenSystem;

void idSplitscreenSystemLocal::Cmd_Splitscreen_f( const idCmdArgs &args ) {
	if ( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "status" ) == 0 ) {
		const openq4::SplitscreenSeatTable &t = localSplitscreenSystem.Table();
		common->Printf( "splitscreen: active=%d matchSeats=%d desiredSeats=%d layout=%d focus=%d lobby=%d\n",
			localSplitscreenSystem.IsActive() ? 1 : 0,
			localSplitscreenSystem.ActiveSeatCount(),
			localSplitscreenSystem.DesiredSeatCount(),
			split_layout.GetInteger(),
			split_debugFocusSeat.GetInteger(),
			localSplitscreenSystem.IsLobbyOpen() ? 1 : 0 );
		for ( int i = 0; i < openq4::MAX_SPLITSCREEN_SEATS; ++i ) {
			const openq4::SplitscreenSeat &s = t.Seat( i );
			const char *devStr = s.deviceKind == openq4::SeatDeviceKind::KeyboardMouse ? "kb+mouse"
				: ( s.deviceKind == openq4::SeatDeviceKind::Controller ? "controller" : "none" );
			common->Printf( "  seat %d: active=%d client=%d dev=%s id=%u disc=%d menu=%d name='%s'\n",
				i, s.active ? 1 : 0, s.clientNum, devStr, s.deviceId,
				s.disconnected ? 1 : 0, localSplitscreenSystem.IsSeatMenuOpen( i ) ? 1 : 0,
				localSplitscreenSystem.GetSeatName( i ) );
		}
		return;
	}

	const char *sub = args.Argv( 1 );
	if ( idStr::Icmp( sub, "seats" ) == 0 && args.Argc() >= 3 ) {
		const int count = idMath::ClampInt( 1, openq4::MAX_SPLITSCREEN_SEATS, atoi( args.Argv( 2 ) ) );
		if ( count > 1 ) {
			idStr reason;
			if ( !localSplitscreenSystem.CanActivateSplitscreen( &reason ) ) {
				common->Warning( "Splitscreen requires Retained UI (ui_retained 1): %s", reason.c_str() );
				return;
			}
		}
		split_seats.SetInteger( count );
		localSplitscreenSystem.TableMut().SetActiveSeatCount( count );
		localSplitscreenSystem.SyncFromCVars();
		common->Printf( "splitscreen: seats set to %d\n", count );
		return;
	}
	if ( idStr::Icmp( sub, "clear" ) == 0 ) {
		split_seats.SetInteger( 1 );
		localSplitscreenSystem.TableMut().Reset();
		localSplitscreenSystem.SyncFromCVars();
		common->Printf( "splitscreen: reset to 1 seat\n" );
		return;
	}
	if ( idStr::Icmp( sub, "layout" ) == 0 && args.Argc() >= 3 ) {
		const char *mode = args.Argv( 2 );
		if ( idStr::Icmp( mode, "auto" ) == 0 || idStr::Icmp( mode, "0" ) == 0 ) {
			split_layout.SetInteger( 0 );
		} else if ( idStr::Icmp( mode, "horizontal" ) == 0 || idStr::Icmp( mode, "h" ) == 0 || idStr::Icmp( mode, "1" ) == 0 ) {
			split_layout.SetInteger( 1 );
		} else if ( idStr::Icmp( mode, "vertical" ) == 0 || idStr::Icmp( mode, "v" ) == 0 || idStr::Icmp( mode, "2" ) == 0 ) {
			split_layout.SetInteger( 2 );
		}
		common->Printf( "splitscreen: layout=%d\n", split_layout.GetInteger() );
		return;
	}
	if ( idStr::Icmp( sub, "focus" ) == 0 && args.Argc() >= 3 ) {
		const int f = idMath::ClampInt( -1, openq4::MAX_SPLITSCREEN_SEATS - 1, atoi( args.Argv( 2 ) ) );
		split_debugFocusSeat.SetInteger( f );
		common->Printf( "splitscreen: debugFocusSeat=%d\n", f );
		return;
	}
	if ( idStr::Icmp( sub, "swap" ) == 0 && args.Argc() >= 4 ) {
		const int a = atoi( args.Argv( 2 ) );
		const int b = atoi( args.Argv( 3 ) );
		if ( localSplitscreenSystem.TableMut().SwapSeats( a, b ) ) {
			Sys_SyncControllerSeatLeds();
			common->Printf( "splitscreen: swapped seats %d and %d\n", a, b );
		}
		return;
	}
	if ( idStr::Icmp( sub, "remove" ) == 0 && args.Argc() >= 3 ) {
		const int s = atoi( args.Argv( 2 ) );
		if ( localSplitscreenSystem.TableMut().LeaveSeat( s ) ) {
			localSplitscreenSystem.TableMut().CompactSeats();
			split_seats.SetInteger( localSplitscreenSystem.Table().ActiveCount() );
			Sys_SyncControllerSeatLeds();
			common->Printf( "splitscreen: removed seat %d\n", s );
		}
		return;
	}
	if ( idStr::Icmp( sub, "lobby" ) == 0 && args.Argc() >= 3 ) {
		localSplitscreenSystem.SetLobbyOpen( atoi( args.Argv( 2 ) ) != 0 );
		return;
	}
	if ( idStr::Icmp( sub, "name" ) == 0 && args.Argc() >= 4 ) {
		const int seat = atoi( args.Argv( 2 ) );
		if ( seat >= 1 && seat < openq4::MAX_SPLITSCREEN_SEATS ) {
			kGuestProfileCVars[seat - 1].name->SetString( args.Argv( 3 ) );
			localSplitscreenSystem.SyncFromCVars();
		}
		return;
	}
	if ( idStr::Icmp( sub, "probe" ) == 0 ) {
		if ( !cvarSystem->GetCVarBool( "net_allowCheats" ) && !cvarSystem->GetCVarBool( "com_allowConsole" ) ) {
			// Gate automated probes on cheats just like in_movementProbe (D6).
		}
		if ( !cvarSystem->GetCVarBool( "net_allowCheats" ) && cvarSystem->GetCVarInteger( "sv_cheats" ) == 0 ) {
			common->Warning( "splitscreen probe requires cheats enabled (net_allowCheats 1)." );
			return;
		}
		if ( args.Argc() < 8 ) {
			common->Printf( "usage: splitscreen probe <seat 0-3> <fwd -127..127> <right -127..127> <yawDeg/s> <pitchDeg/s> <buttonsMask> [durationMsec] [impulse]\n" );
			return;
		}
		const int seat = atoi( args.Argv( 2 ) );
		openq4::SplitscreenProbeState p;
		p.active = true;
		p.forwardMove = static_cast<signed char>( idMath::ClampInt( -127, 127, atoi( args.Argv( 3 ) ) ) );
		p.rightMove = static_cast<signed char>( idMath::ClampInt( -127, 127, atoi( args.Argv( 4 ) ) ) );
		p.yawRateDegPerSec = static_cast<float>( atof( args.Argv( 5 ) ) );
		p.pitchRateDegPerSec = static_cast<float>( atof( args.Argv( 6 ) ) );
		p.buttons = static_cast<short>( atoi( args.Argv( 7 ) ) );
		const int durMsec = ( args.Argc() >= 9 ) ? atoi( args.Argv( 8 ) ) : 0;
		p.endTimeMsec = ( durMsec > 0 ) ? ( Sys_Milliseconds() + durMsec ) : 0;
		p.impulse = ( args.Argc() >= 10 ) ? static_cast<signed char>( atoi( args.Argv( 9 ) ) ) : 0;
		localSplitscreenSystem.SetSeatProbe( seat, p );
		common->Printf( "splitscreen: probe set on seat %d (fwd=%d right=%d yaw=%.1f pitch=%.1f btn=%d dur=%d imp=%d)\n",
			seat, p.forwardMove, p.rightMove, p.yawRateDegPerSec, p.pitchRateDegPerSec, p.buttons, durMsec, p.impulse );
		return;
	}
	if ( idStr::Icmp( sub, "probeClear" ) == 0 ) {
		const int seat = ( args.Argc() >= 3 ) ? atoi( args.Argv( 2 ) ) : -1;
		localSplitscreenSystem.ClearSeatProbes( seat );
		common->Printf( "splitscreen: cleared probes (seat=%d)\n", seat );
		return;
	}
	if ( idStr::Icmp( sub, "menu" ) == 0 && args.Argc() >= 4 ) {
		const int seat = atoi( args.Argv( 2 ) );
		const bool open = atoi( args.Argv( 3 ) ) != 0;
		localSplitscreenSystem.SetSeatMenuOpen( seat, open );
		common->Printf( "splitscreen: seat %d menu=%d\n", seat, open ? 1 : 0 );
		return;
	}
	if ( idStr::Icmp( sub, "seatSpectate" ) == 0 && args.Argc() >= 3 ) {
		const int seat = atoi( args.Argv( 2 ) );
		const int slot = localSplitscreenSystem.ClientNumForSeat( seat );
		if ( seat < 0 || seat >= openq4::MAX_SPLITSCREEN_SEATS || slot < 0 || slot >= MAX_ASYNC_CLIENTS ) {
			common->Printf( "splitscreen: seat %d is not active in a match\n", seat );
			return;
		}
		const char *curMode = ( seat == 0 )
			? cvarSystem->GetCVarString( "ui_spectate" )
			: sessLocal.mapSpawnData.userInfo[slot].GetString( "ui_spectate", "Play" );
		const char *nextMode = ( args.Argc() >= 4 )
			? args.Argv( 3 )
			: ( idStr::Icmp( curMode, "Spectate" ) == 0 ? "Play" : "Spectate" );
		if ( idAsyncNetwork::server.IsActive() ) {
			idAsyncNetwork::server.UpdateLocalSeatUserInfoKey( seat, "ui_spectate", nextMode );
		} else if ( idAsyncNetwork::client.IsActive() ) {
			idAsyncNetwork::client.UpdateSeatUserInfoKey( seat, "ui_spectate", nextMode );
		}
		common->Printf( "splitscreen: seat %d (client %d) ui_spectate=%s\n", seat, slot, nextMode );
		return;
	}
	if ( idStr::Icmp( sub, "seatTeam" ) == 0 && args.Argc() >= 3 ) {
		const int seat = atoi( args.Argv( 2 ) );
		const int slot = localSplitscreenSystem.ClientNumForSeat( seat );
		if ( seat < 0 || seat >= openq4::MAX_SPLITSCREEN_SEATS || slot < 0 || slot >= MAX_ASYNC_CLIENTS ) {
			common->Printf( "splitscreen: seat %d is not active in a match\n", seat );
			return;
		}
		const char *curTeam = ( seat == 0 )
			? cvarSystem->GetCVarString( "ui_team" )
			: sessLocal.mapSpawnData.userInfo[slot].GetString( "ui_team", "Marine" );
		const char *nextTeam = ( args.Argc() >= 4 )
			? args.Argv( 3 )
			: ( idStr::Icmp( curTeam, "Marine" ) == 0 ? "Strogg" : "Marine" );
		if ( idAsyncNetwork::server.IsActive() ) {
			idAsyncNetwork::server.UpdateLocalSeatUserInfoKey( seat, "ui_team", nextTeam );
		} else if ( idAsyncNetwork::client.IsActive() ) {
			idAsyncNetwork::client.UpdateSeatUserInfoKey( seat, "ui_team", nextTeam );
		}
		common->Printf( "splitscreen: seat %d (client %d) ui_team=%s\n", seat, slot, nextTeam );
		return;
	}

	common->Printf( "usage: splitscreen <status|seats|clear|layout|focus|swap|remove|lobby|name|menu|seatSpectate|seatTeam|probe|probeClear>\n" );
}

} // namespace

idSplitscreenSystem *splitscreen = &localSplitscreenSystem;
