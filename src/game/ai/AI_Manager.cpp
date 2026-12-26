
#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "AI.h"
#include "AI_Manager.h"

// openQ4 MP-26: the campaign lets one monster a frame think in full (see, choose
// a tactic, decide on an attack) and the rest coast; tuned for a handful of
// monsters, that left each of Horde's two dozen with a full think about every
// 0.4 s. A multiplayer server lets this many think in full each frame.
static idCVar ai_mpComplexThinks( "ai_mpComplexThinks", "6", CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT,
	"monsters that think in full each frame on a multiplayer server (Horde); the campaign keeps one", 1, 64 );

static int AI_ComplexThinksPerFrame( void ) {
	return gameLocal.isMultiplayer ? ai_mpComplexThinks.GetInteger() : 1;
}

// Keep serialized collection limits stable instead of coupling the save format
// to container growth or a future entity-number expansion.
static const int MAX_SAVEGAME_AI_TEAM_MEMBERS = 4096;
static const int MAX_SAVEGAME_AI_AVOIDS = 4096;
static_assert( MAX_GENTITIES <= MAX_SAVEGAME_AI_TEAM_MEMBERS, "AI team savegame limit must cover every entity slot" );

idVec4 aiTeamColor[AITEAM_NUM] = { idVec4 ( 0.0f, 1.0f, 0.0f, 1.0f ),
								   idVec4 ( 1.0f, 0.0f, 0.0f, 1.0f ) };

rvAIManager aiManager;

/*
================
rvAIManager::rvAIManager
================
*/
rvAIManager::rvAIManager ( void ) {
	Clear();
}

/*
================
rvAIManager::IsActive
================
*/
bool rvAIManager::IsActive( void ){
	// openQ4 MP-26: a multiplayer server runs monsters now (Horde). Retail
	// switched the manager off in multiplayer, so its frame never ran: the
	// first monsters in its think rotation kept the full thinks for good and
	// every other one only ever coasted (never looking, choosing a tactic or
	// deciding to attack), and a reach it marked blocked stayed blocked. A
	// client's monsters are replicas that do not think.
	if( gameLocal.isMultiplayer && gameLocal.isClient ){
		return false;
	}

	return true;
}

/*
================
rvAIManager::RunFrame 
================
*/
void rvAIManager::RunFrame ( void ){
	if ( !IsActive() ) {
		return;
	}

	// Rotate the next K active AIs to the back and stamp them for a complex think this frame
	// so every active monster gets exact round-robin fairness regardless of entityNumber or count.
	// Prune corpses, hidden, dormant, stopped, frozen, or noSimpleThink AIs without spending slots.
	idAI *firstRotated = NULL;
	int pop = AI_ComplexThinksPerFrame();
	while ( pop > 0 && !simpleThink.IsListEmpty() ) {
		idAI *nextAI = simpleThink.Next();
		if ( nextAI == firstRotated ) {
			break;
		}
		if ( nextAI->aifl.dead || nextAI->IsHidden() || nextAI->fl.isDormant ||
			!( nextAI->thinkFlags & TH_THINK ) || nextAI->IsFrozenSolid() || nextAI->noSimpleThinkArg ) {
			nextAI->simpleThinkNode.Remove();
			continue;
		}
		if ( !firstRotated ) {
			firstRotated = nextAI;
		}
		nextAI->complexThinkFrame = gameLocal.framenum;
		nextAI->simpleThinkNode.AddToEnd ( simpleThink );
		pop--;
	}

	// Display current ai speeds
	if ( ai_speeds.GetBool ( ) && thinkCount > 0 ) {		
		gameLocal.Printf ( "ai:%6i  n:%2i s:%2i all:%5.2f t:%5.2f e:%5.2f m:%5.f\n", 
			gameLocal.framenum, thinkCount, simpleThinkCount, 
			timerThink.Milliseconds(),
			timerTactical.Milliseconds(),
			timerFindEnemy.Milliseconds(),
			timerMove.Milliseconds() );
	}

	// RAVEN BEGIN
	// cdr: Alternate Routes Bug
	int i;
	int j;
	// look for reaches that are no longer blocked
	for ( i=0; i<blockedReaches.Num(); i++ ) {
		aiBlocked_t& b = blockedReaches[i];

		// check all blockers for changes in position
		for ( j=0; j<b.blockers.Num(); j++ ) {
			if (gameLocal.GetTime()>b.time) {
				break;
			}

			idEntityPtr<idEntity> blockent = b.blockers[j];
			if (!blockent.IsValid() || (blockent->GetPhysics()->GetOrigin() - b.positions[j]).LengthSqr()>100.0f) {
				break;
			}
			if (blockent->IsType(idAI::GetClassType())) {
				idAI* blockentAI = static_cast<idAI*>(blockent.GetEntity());
				if (blockentAI->move.fl.moving && blockentAI->move.moveDest.Dist2XY(b.positions[j])>100.0f) {
					break;
				}
			}
		}

		// if any one of the blockers moved or no longer exists, re-enable this reach
		if ( !b.blockers.Num() || j<b.blockers.Num() ) {
			if ( b.aas && b.reach ) {
				b.aas->SetReachabilityState(b.reach, true);
			}
			blockedReaches.RemoveIndex(i);
			i--;
			continue;
		}

		// DEBUG GRAPHICS
		if ( ai_debugMove.GetBool() && b.reach ) {
			gameRenderWorld->DebugLine( colorRed, b.reach->start, b.reach->start + idVec3(0,0,40.0f), gameLocal.msec );
			for ( j=0; j<b.blockers.Num(); j++ ) {
				if (b.blockers[j].IsValid()) {
					gameRenderWorld->DebugArrow( colorRed, b.blockers[j]->GetPhysics()->GetOrigin(), b.reach->start, 8, gameLocal.msec );
				}
			}
		}
	}
	// RAVEN END

	if ( gameDebug.IsHudActive( DBGHUD_AI_PERFORM ) ) {
		const idTimer *timers[] = { &timerThink, &timerTactical, &timerFindEnemy, &timerMove };
		const char	  *names[]	= { "timerThink (ms)", "timerTactical (ms)", "timerFindEnemy (ms)", "timerMove (ms)" };
		for ( int i = 0; i < 4; ++i ) {
			gameDebug.SetString( va( "timerKey_item_%d", i ), names[ i ] );
			gameDebug.SetString( va( "timerValue_item_%d", i ), va( "%.3f", timers[ i ]->Milliseconds( ) ) );
		}
		gameDebug.SetString( "timerKey_item_4", "thinkCount" );
		gameDebug.SetInt( "timerValue_item_4", thinkCount );
		gameDebug.SetString( "timerKey_item_5", "simpleThinkCount" );
		gameDebug.SetInt( "timerValue_item_5", simpleThinkCount );
	}
	timerThink.Clear ( );
	timerTactical.Clear ( );
	timerFindEnemy.Clear ( );
	timerMove.Clear ( );
	
	gameDebug.SetStatInt( "ai_thinkCount", thinkCount );

	thinkCount	= 0;
	simpleThinkCount = 0;
	
	// Draw any debugging information
	DebugDraw ( );
}

/*
================
rvAIManager::Clear
================
*/
void rvAIManager::Clear( void ) {
	thinkCount = 0;
	simpleThinkCount = 0;
	timerThink.Clear ( );
	timerFindEnemy.Clear ( );
	timerTactical.Clear ( );
	timerMove.Clear ( );

	UnMarkAllReachBlocked();
	blockedReaches.Clear ( );
	helpers.Clear ( );
	simpleThink.Clear ( );
	avoids.Clear ( );
	for ( int i = 0; i < AITEAM_NUM; i++ ) {
		teams[i].Clear ( );
	}
	
	memset ( &teamTimers, 0, sizeof(teamTimers) );
	aasStateGeneration++;
	visCache.Clear();
	visGridPool.Clear();
	lastPerceptionWaveMs = 0.0;
	perceptionWavesRun = 0;
	perceptionRaysBatched = 0;
}

/*
================
rvAIManager::UnMarkAllReachBlocked
================
*/
void rvAIManager::UnMarkAllReachBlocked( void )
{
	for ( int i=0; i<blockedReaches.Num(); i++ ) {
		if ( blockedReaches[i].aas && blockedReaches[i].reach ) {
			blockedReaches[i].aas->SetReachabilityState(blockedReaches[i].reach, true);
		}
	}
}

/*
================
rvAIManager::ReMarkAllReachBlocked
================
*/
void rvAIManager::ReMarkAllReachBlocked( void )
{
	for ( int i=0; i<blockedReaches.Num(); i++ ) {
		if ( blockedReaches[i].aas && blockedReaches[i].reach ) {
			blockedReaches[i].aas->SetReachabilityState(blockedReaches[i].reach, false);
		}
	}
}

/*
================
rvAIManager::MarkReachBlocked
================
*/
void rvAIManager::MarkReachBlocked(idAAS* aas, idReachability* reach, idEntity *const *blockers, int numBlockers) {
	if ( !aas || !reach || !blockers || numBlockers <= 0 ) {
		return;
	}

	// only if not already blocked
	if (!(reach->travelType&TFL_INVALID)) {
		aiBlocked_t blocked;
		blocked.aas = aas;
		blocked.reach = reach;
		blocked.time = gameLocal.GetTime() + 5000.0f;
		
		for (int i=0; i<numBlockers; i++) {
			if (blockers[i] && blockers[i]->GetPhysics() && (blockers[i]->GetPhysics()->IsAtRest() || blockers[i]->GetPhysics()->GetLinearVelocity().LengthSqr()<2500.0f)) {
				blocked.blockers.Append(blockers[i]);
				blocked.positions.Append(blockers[i]->GetPhysics()->GetOrigin());
			}
		}
		if (blocked.blockers.Num()) {
			aas->SetReachabilityState(reach, false);
			blockedReaches.Append(blocked);
		}
	}

}

/*
================
rvAIManager::ReactToPlayerAttack
================
*/
void rvAIManager::ReactToPlayerAttack ( idPlayer* player, const idVec3 &origin, const idVec3 &dir ){
	idActor* actor;
	float expandSize;

	if ( !player || player->fl.notarget ) {
		return;
	}

	idVec3 shotDir = dir;
	if ( shotDir.Normalize() < 1e-4f ) {
		return;
	}
	
	// Check all enemies and see if they need to react
	for ( actor = GetEnemyTeam ( (aiTeam_t)player->team ); actor; actor = actor->teamNode.Next() ) {
		// Skip non ai entities
		if ( !actor->IsType ( idAI::Type ) ) {
			continue;
		}			

		idAI *curAI = static_cast<idAI*>(actor);
		if ( curAI->IsHidden() || curAI->aifl.dead || curAI->fl.isDormant || curAI->combat.fl.ignoreEnemies ) {
			continue;
		}

		// Cheap projection & perpendicular distance reject before LineIntersection / TracePoint.
		// The reject sphere must contain the expanded box, corners included.
		const idBounds &absBounds = curAI->GetPhysics()->GetAbsBounds();
		const idVec3 toAI = absBounds.GetCenter() - origin;
		expandSize = curAI->GetShotAtReactionRange();
		const idBounds expandedBounds = absBounds.Expand( expandSize );
		const float hitRadius = expandedBounds.GetRadius( absBounds.GetCenter() );
		const float shotDist = toAI * shotDir;
		if ( shotDist < -hitRadius || shotDist > curAI->combat.visRange + hitRadius ) {
			continue;
		}
		const float perpDistSqr = toAI.LengthSqr() - shotDist * shotDist;
		if ( perpDistSqr > hitRadius * hitRadius ) {
			continue;
		}

		// See if it will pass through an expanded bounding box
		if ( !expandedBounds.LineIntersection ( origin, origin + shotDir * curAI->combat.visRange ) ) {
			 continue;
		}

		// Ignore shots blocked by solid geometry before reaching the AI
		if ( shotDist > 0.0f ) {
			trace_t tr;
			idEntity *passEnt = ( player->IsInVehicle() && player->GetVehicleController().GetVehicle() )
				? static_cast<idEntity *>( player->GetVehicleController().GetVehicle() )
				: static_cast<idEntity *>( player );
			gameLocal.TracePoint( player, tr, origin, origin + shotDir * shotDist, MASK_OPAQUE, passEnt );
			if ( tr.fraction < 1.0f && gameLocal.GetTraceEntity( tr ) != curAI ) {
				continue;
			}
		}
		 
		curAI->ReactToShotAt ( player, origin, shotDir );
	}
}

/*
================
rvAIManager::Save
================
*/
void rvAIManager::Save( idSaveGame *savefile ) const {
	int i;
	int j;

	// Write out team list
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		idActor* actor;
		const int memberCount = teams[i].Num();
		if ( memberCount > MAX_SAVEGAME_AI_TEAM_MEMBERS ) {
			gameLocal.Error( "rvAIManager::Save: invalid member count %d for team %d", memberCount, i );
		}
		savefile->WriteInt( memberCount );
		for( actor = teams[i].Next(); actor != NULL; actor = actor->teamNode.Next() ) {
			savefile->WriteObject( actor );
		}
	}

	// Write out team timers
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		for ( j = 0; j < AITEAMTIMER_MAX; j ++ ) {
			savefile->WriteInt ( teamTimers[i][j] );
		}
	}

	// Write out avoidance volumes
	if ( avoids.Num() > MAX_SAVEGAME_AI_AVOIDS ) {
		gameLocal.Error( "rvAIManager::Save: invalid avoid count %d", avoids.Num() );
	}
	savefile->WriteInt ( avoids.Num ( ) );
	for ( i = 0; i < avoids.Num ( ); i ++ ) {
		savefile->WriteVec3 ( avoids[i].origin );
		savefile->WriteFloat ( avoids[i].radius );
		savefile->WriteInt ( avoids[i].team );
	}
}

/*
================
rvAIManager::Restore
================
*/
void rvAIManager::Restore( idRestoreGame *savefile ){
	int i;
	int j;

	Clear ( );

	// Write out team list
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		idActor* actor;
		savefile->ReadInt( j );
		if ( j < 0 || j > MAX_SAVEGAME_AI_TEAM_MEMBERS ) {
			savefile->Error( "rvAIManager::Restore: invalid member count %d for team %d", j, i );
		}
		for ( ; j > 0; j -- ) {
			savefile->ReadObject ( actor );
			if ( actor ) {
				actor->teamNode.AddToEnd ( teams[i] );
			}
		}
	}
	
	// Read team timers
	memset ( teamTimers, 0, sizeof(teamTimers) );
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		for ( j = 0; j < AITEAMTIMER_MAX; j ++ ) {
			savefile->ReadInt ( teamTimers[i][j] );
		}
	}

	// Read in team timers
	savefile->ReadInt ( j );
	if ( j < 0 || j > MAX_SAVEGAME_AI_AVOIDS ) {
		savefile->Error( "rvAIManager::Restore: invalid avoid count %d", j );
	}
	avoids.SetNum ( j );
	for ( i = 0; i < j; i ++ ) {
		savefile->ReadVec3 ( avoids[i].origin );
		savefile->ReadFloat ( avoids[i].radius );
		savefile->ReadInt ( avoids[i].team );
	}
}

/*
=====================
rvAIManager::AddTeammate
=====================
*/
void rvAIManager::AddTeammate ( idActor* actor ) {
	if ( !actor || actor->team < 0 || actor->team >= AITEAM_NUM ) {
		return;
	}
	// If its already in a team least then ignore the call.
	// NOTE: You have to call removeteammate before addteammate to switch the
	//       actor from one team to another
	if ( actor->teamNode.InList ( ) ) {
		return;
	}
	actor->teamNode.AddToEnd ( teams[actor->team] );
}

/*
=====================
rvAIManager::RemoveTeammate
=====================
*/
void rvAIManager::RemoveTeammate ( idActor* actor ) {
	actor->teamNode.Remove ( );
}

/*
=====================
rvAIManager::IsSimpleThink

Determines whether or not the given AI entity should be simple thinking this frame
=====================
*/
bool rvAIManager::IsSimpleThink ( idAI* ai ) {	

	// no simple think if simple thinking is disabled or we are the head node 
	if ( ai_disableSimpleThink.GetBool() ) {
		return false;
	}

	// openQ4: an actor scripted to follow a moving goal needs its path every
	// frame; a simple think keeps steering at where the goal used to be.
	// Also exclude dead, hidden, dormant, stopped, or frozen AIs so they never
	// enter simpleThink and starve living AIs of complex-think slots.
	if ( ai->noSimpleThinkArg || ai->aifl.dead || ai->IsHidden() || ai->fl.isDormant ||
		!( ai->thinkFlags & TH_THINK ) || ai->IsFrozenSolid() ) {
		ai->simpleThinkNode.Remove();
		return false;
	}

	// Add to simple think list on first active think
	if ( !ai->simpleThinkNode.InList ( ) ) {
		ai->simpleThinkNode.AddToEnd ( simpleThink );
		if ( ai->complexThinkFrame == gameLocal.framenum ) {
			return false;
		}
		const int complexThinks = AI_ComplexThinksPerFrame();
		int count = 0;
		for ( idAI *node = simpleThink.Next(); node != NULL && count <= complexThinks; node = node->simpleThinkNode.Next() ) {
			count++;
		}
		if ( count <= complexThinks ) {
			ai->complexThinkFrame = gameLocal.framenum;
			return false;
		}
		simpleThinkCount++;
		return true;
	}
	
	// O(1) check against the fair round-robin frame stamp set in RunFrame()
	if ( ai->complexThinkFrame == gameLocal.framenum ) {
		return false;
	}
	
	simpleThinkCount++;
	return true;
}

/*
================
rvAIManager::GetEnemyTeam
================
*/
idActor* rvAIManager::GetEnemyTeam ( aiTeam_t team ) {
	switch ( team ) {
		case AITEAM_MARINE:
			return teams[AITEAM_STROGG].Next();
		case AITEAM_STROGG:
			return teams[AITEAM_MARINE].Next();
	}
	return NULL;		
}

/*
================
rvAIManager::GetAllyTeam
================
*/
idActor* rvAIManager::GetAllyTeam ( aiTeam_t team ) {
	switch ( team ) {
		case AITEAM_MARINE:
			return teams[AITEAM_MARINE].Next();
		case AITEAM_STROGG:
			return teams[AITEAM_STROGG].Next();
	}
	return NULL;		
}

/*
================
rvAIManager::ValidateDestination

Validate whether or not the destinations is a destination
================
*/
bool rvAIManager::ValidateDestination ( idAI* ai, const idVec3& dest, bool skipCurrent, idActor* skipActor ) const {
	int			i;
	idBounds	bounds;
	idAI*		ignore;

	if ( !ai ) {
		return false;
	}

	// Check avoidance volumes first (usually empty or small and purely spherical)
	for ( i = avoids.Num() - 1; i >= 0; i -- ) {
		const aiAvoid_t& avoid = avoids[i];
		// Skip all avoids that arent meant for this team
		if ( avoid.team != -1 && ai->team != avoid.team ) {
			continue;
		}
		// Skip if within range of the avoid
		if ( (avoid.origin - dest).LengthSqr ( ) < Square ( avoid.radius ) ) {
			if ( ai_debugMove.GetBool() || ai_debugTactical.GetBool() ) {
				gameRenderWorld->DebugCircle( colorRed, avoid.origin, idVec3(0,0,1), avoid.radius, 25 );
			}
			return false;
		}
	}
	
	ignore = (!skipCurrent && !ai->SkipCurrentDestination ( )) ? ai : NULL;

	bounds = ai->GetPhysics()->GetBounds ( );
	bounds.TranslateSelf ( dest );
	bounds.ExpandSelf ( 16.0f );

	// All teams and all actors on those teams		
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		idActor* actor;
		for ( actor = teams[i].Next(); actor; actor = actor->teamNode.Next() ) {
			// Ignored or dead?
			if ( actor == ignore || actor == skipActor || actor->IsHidden ( ) || actor->health <= 0 ) {
				continue;
			}
			
			// If the actor is AI that is moving we should check their destination rather than where they are now
			if ( actor->IsType ( idAI::Type ) ) {
				idAI* aiactor = static_cast<idAI*>(actor);
				if ( aiactor->move.moveCommand >= NUM_NONMOVING_COMMANDS ) {
					const idBounds &otherLocal = aiactor->GetPhysics()->GetBounds();
					const idVec3 &otherDest = aiactor->move.moveDest;
					if ( bounds[1][0] >= otherLocal[0][0] + otherDest.x && bounds[0][0] <= otherLocal[1][0] + otherDest.x &&
						 bounds[1][1] >= otherLocal[0][1] + otherDest.y && bounds[0][1] <= otherLocal[1][1] + otherDest.y &&
						 bounds[1][2] >= otherLocal[0][2] + otherDest.z && bounds[0][2] <= otherLocal[1][2] + otherDest.z ) {
						return false;
					}
					continue;
				}
			}

			// Does the destination overlap this actor?
			if ( bounds.IntersectsBounds ( actor->GetPhysics()->GetAbsBounds ( ) ) ) {
				return false;
			}
		}
	}
	
	return true;
}

/*
================
rvAIManager::NearestTeammateToPoint

Returns the teammate closest to the given point with the given parameters
================
*/
idActor* rvAIManager::NearestTeammateToPoint ( idActor* from, idVec3 point, bool nonPlayer, float maxRange, bool checkFOV, bool checkLOS ) {
	idActor* actor = NULL;
	idActor* closestActor = NULL;
	float	distSqr;
	float	bestDistSqr;

	closestActor = 0x0;
	bestDistSqr  = Square ( maxRange );

	// Iterate through all teammates
	for( actor = aiManager.GetAllyTeam ( (aiTeam_t)from->team ); actor; actor = actor->teamNode.Next() ) {
		//Hidden?
		if ( actor->fl.hidden )	{
			continue;
		}
		//Self?
		if ( actor == from ) {
			continue;
		}
		//Player?
		if ( nonPlayer && actor->IsType( idPlayer::GetClassType() ) ) {
			continue;
		}
		//Dead?
		if ( actor->health <= 0 ) {
			continue;
		}

		//Calc Range and check to see if closer before doing any complicated checks
		distSqr = (point - actor->GetPhysics()->GetOrigin()).LengthSqr();
		if ( distSqr >= bestDistSqr ) {
			continue;
		}

		//point in actor's in FOV?
		if ( checkFOV && !actor->CheckFOV( point ) ) {
			continue;
		}
		//actor has clear LOS to point?
		if ( checkLOS && !actor->CanSeeFrom ( actor->GetEyePosition ( ), point, false ) ) {
			continue;
		}
		// New best actor
		bestDistSqr = distSqr;
		closestActor = actor;
	}
	return closestActor;
}

/*
================
rvAIManager::NearestTeammateEnemy

Returns the closest enemy of an ally. 
================
*/
idEntity* rvAIManager::NearestTeammateEnemy( idActor* from, float maxRange, bool checkFOV, bool checkLOS, idActor** closestAllyWithEnemy ) {
	idActor*	actor;
	idAI*		allyAI;
	idEntity*	allyEnemy;
	idEntity*	closestAllyEnemy;
	float		distSqr;
	float		bestDistSqr;

	bestDistSqr			= Square ( maxRange );
	closestAllyEnemy	= NULL;

	// Optionally return the ally whos enemy it is
	if ( closestAllyWithEnemy ) {
		*closestAllyWithEnemy = NULL;
	}
	
	idAI* fromAI = ( from && from->IsType( idAI::Type ) ) ? static_cast<idAI*>(from) : NULL;
	for( actor = aiManager.GetAllyTeam ( (aiTeam_t)from->team ); actor; actor = actor->teamNode.Next() ) 	{
		//Hidden?
		if ( actor->fl.hidden )	{
			continue;
		}
		//Self?
		if ( actor == from ) {
			continue;
		}
		//Dead?
		if ( actor->health <= 0 ) {
			continue;
		}

		allyAI = actor->IsType( idAI::Type ) ? static_cast<idAI*>(actor) : NULL;
		if ( !allyAI ) {
			//player?
			allyEnemy = actor->EnemyWithMostHealth();
		} else {
			allyEnemy = allyAI->GetEnemy();
			if ( allyAI->enemy.fl.dead ) {
				continue;
			}
		}
		const bool enemyHidden = allyEnemy && allyEnemy->IsHidden() &&
			!( allyEnemy->IsType( idActor::GetClassType() ) && static_cast<idActor *>( allyEnemy )->IsInVehicle() );
		if ( !allyEnemy || allyEnemy->health <= 0 || allyEnemy->fl.notarget || enemyHidden ) {
			continue;
		}
		if ( fromAI && !fromAI->IsAllowedTarget( allyEnemy ) ) {
			continue;
		}

		//Calc Range and check to see if closer before doing any complicated checks
		distSqr = (actor->GetPhysics()->GetOrigin() - from->GetPhysics()->GetOrigin()).LengthSqr ( );
		if ( distSqr >= bestDistSqr ) {
			continue;
		}

		//point in actor's in FOV?
		if ( checkFOV ) {
			if ( !from->CheckFOV( actor->GetPhysics()->GetOrigin() ) ) {
				continue;
			}
		}
		//actor has clear LOS to point?
		if ( checkLOS ) {
			if ( !from->CanSee( actor, false ) ) {
				continue;
			}
		}

		bestDistSqr = distSqr;
		closestAllyEnemy = allyEnemy;
		
		if ( closestAllyWithEnemy ) {
			*closestAllyWithEnemy = actor;
		}
	}
	return closestAllyEnemy;
}

/*
================
rvAIManager::LocalTeamHasEnemies

Returns true if nearby members of my team have any enemies or if any nearby enemies have enemies that are nearby members of my team
================
*/
bool rvAIManager::LocalTeamHasEnemies ( idAI* self, float maxBuddyRange, float maxEnemyRange, bool checkPVS ) {
	idActor* actor = NULL;

	if ( !self ) {
		return false;
	}

	const idVec3 selfOrigin = self->GetPhysics()->GetOrigin();
	const float maxBuddyRangeSqr = Square( maxBuddyRange );
	const float maxEnemyRangeSqr = Square( maxEnemyRange );

	// Iterate through all teammates
	for( actor = aiManager.GetAllyTeam ( (aiTeam_t)self->team ); actor; actor = actor->teamNode.Next() ) {
		//Hidden?
		if ( actor->fl.hidden )	{
			continue;
		}
		//Dead?
		if ( actor->health <= 0 ) {
			continue;
		}
		const idVec3 actorOrigin = actor->GetPhysics()->GetOrigin();
		//close enough?
		if ( actor != self && ( selfOrigin - actorOrigin ).LengthSqr() > maxBuddyRangeSqr ) {
			continue;
		}
		pvsHandle_t pvs;
		pvs.i = -1;
		pvs.h = 0;
		bool pvsSetUp = false;
		if ( actor->IsType( idAI::GetClassType() ) ) {
			idAI *allyAI = static_cast<idAI *>( actor );
			idEntity *allyEnemy = allyAI->GetEnemy();
			const bool enemyHidden = allyEnemy && allyEnemy->IsHidden() &&
				!( allyEnemy->IsType( idActor::GetClassType() ) && static_cast<idActor *>( allyEnemy )->IsInVehicle() );
			if ( allyEnemy && allyEnemy->health > 0 && !enemyHidden
				&& ( actorOrigin - allyEnemy->GetPhysics()->GetOrigin() ).LengthSqr() <= maxEnemyRangeSqr ) {
				if ( !checkPVS ) {
					return true;
				}
				pvs = gameLocal.pvs.SetupCurrentPVS( actor->GetPVSAreas(), actor->GetNumPVSAreas() );
				pvsSetUp = true;
				const bool inPVS = ( pvs.i >= 0 && pvs.i < MAX_CURRENT_PVS
					&& gameLocal.pvs.InCurrentPVS( pvs, allyEnemy->GetPVSAreas(), allyEnemy->GetNumPVSAreas() ) );
				if ( inPVS ) {
					gameLocal.pvs.FreeCurrentPVS( pvs );
					return true;
				}
			}
			// Skip checking self's own ClosestEnemyToPoint here so callers like
			// rvAIMedic::SituationAllowsPatient can distinguish squad combat from self.
			if ( actor == self ) {
				if ( pvsSetUp ) {
					gameLocal.pvs.FreeCurrentPVS( pvs );
				}
				continue;
			}
		}
		if ( pvsSetUp ) {
			gameLocal.pvs.FreeCurrentPVS( pvs );
		}
		//Anyone mad at him?
		if ( actor->ClosestEnemyToPoint( actorOrigin, maxEnemyRange, true, checkPVS ) ) {
			return true;
		}
	}
	return false;
}

/*
================
rvAIManager::ActorIsBehindActor

Returns true if the given 'ambuser' is behind the given 'victim'
================
*/
bool rvAIManager::ActorIsBehindActor( idActor* ambusher, idActor* victim ) {
	idVec3 dir2Ambusher = ambusher->GetPhysics()->GetOrigin() - victim->GetPhysics()->GetOrigin();
	float dist = dir2Ambusher.Normalize();
	if ( DotProduct(dir2Ambusher, victim->viewAxis[0] ) < 0  && dist < 200.0f ) {
		return true;
	}
	return false;
}

/*
===============================================================================

	rvAIManager - Helpers

===============================================================================
*/

/*
=====================
rvAIManager::RegisterHelper
=====================
*/
void rvAIManager::RegisterHelper ( rvAIHelper* helper ) {
	helper->helperNode.AddToEnd ( helpers );
	UpdateHelpers ( );
}

/*
=====================
rvAIManager::UnregisterHelper
=====================
*/
void rvAIManager::UnregisterHelper ( rvAIHelper* helper ) {
	helper->helperNode.Remove ( );
	UpdateHelpers ( );
}

/*
=====================
rvAIManager::FindClosestHelper
=====================
*/
rvAIHelper* rvAIManager::FindClosestHelper ( const idVec3& origin ) {
	rvAIHelper* helper;
	rvAIHelper*	bestHelper;
	float		bestDistSqr;
	float		distSqr;
	
	bestDistSqr = idMath::INFINITY;
	bestHelper  = NULL;
	for ( helper = helpers.Next(); helper; helper = helper->helperNode.Next( ) ) {
		distSqr = (origin - helper->GetPhysics()->GetOrigin()).LengthSqr ( );
		if ( distSqr < bestDistSqr ) {
			bestDistSqr = distSqr;
			bestHelper = helper;
		}
	}	
	return bestHelper;
}

/*
================
rvAIManager::UpdateHelpers
================
*/
void rvAIManager::UpdateHelpers ( void ) {
	int	i;
	
	for ( i = 0; i < AITEAM_NUM; i ++ ) {
		idActor* actor;
		for ( actor = teams[i].Next(); actor; actor = actor->teamNode.Next() ) {
			if ( actor->IsHidden ( ) || !actor->IsType ( idAI::Type ) ) {
				continue;
			}
			static_cast<idAI*>(actor)->UpdateHelper ( );
		}
	}
}

/*
===============================================================================

	rvAIManager - Debugging

===============================================================================
*/

/*
================
rvAIManager::DebugDraw
================
*/
void rvAIManager::DebugDraw ( void ) {
	// Draw helpers?
	if ( ai_debugHelpers.GetBool ( ) ) {
		DebugDrawHelpers ( );
		
		int i;
		for ( i = 0; i < avoids.Num(); i ++ ) {
			const aiAvoid_t& avoid = avoids[i];
			gameRenderWorld->DebugCircle ( colorOrange, avoid.origin, idVec3(0,0,1), avoid.radius, 10, 0 );
		}
	}
	
	
}

/*
================
rvAIManager::DebugDrawHelpers
================
*/
void rvAIManager::DebugDrawHelpers ( void ) {
	rvAIHelper* helper;
	for ( helper = helpers.Next(); helper; helper = helper->helperNode.Next( ) ) {		
		helper->DrawDebugEntityInfo ( );
	}
}

/*
===============================================================================

	CORE-16 / CORE-19: Quantized LRU Deferred LOS Cache, AAS-Masked 8x8 Grid,
	and Batched Parallel Perception Wave

===============================================================================
*/

void rvAIManager::SyncVisibilityCacheConfig( void ) {
	openq4::ai::VisCacheConfig cfg;
	cfg.capacity = ai_visCacheCapacity.GetInteger();
	cfg.cellSize = ai_visCacheCellSize.GetFloat();
	cfg.ttlFrames = ai_visCacheTTLFrames.GetInteger();
	cfg.budgetPerFrame = ai_visCacheBudgetPerFrame.GetInteger();
	visCache.Configure( cfg );
}

namespace {

struct aiParallelVisBatch_t {
	const openq4::ai::VisCacheRequest *	rayReqs;
	openq4::ai::VisCacheResult *		rayRes;
	int									numRays;
	const openq4::ai::VisGridCellJob *	gridJobs;
	const idClip *const *				gridClips;
	uint8_t *							gridVisible;
	int									numGridJobs;
};

static void AI_ParallelVisRayJob( const idFrameJobContext &ctx ) {
	const aiParallelVisBatch_t *batch = static_cast<const aiParallelVisBatch_t *>( ctx.data );
	for ( int idx = ctx.rangeStart; idx < ctx.rangeEnd; ++idx ) {
		if ( idx < batch->numRays ) {
			const openq4::ai::VisCacheRequest &req = batch->rayReqs[ idx ];
			openq4::ai::VisCacheResult &res = batch->rayRes[ idx ];
			res.fraction = 0.0f;
			res.hitEntityNum = ENTITYNUM_NONE;
			res.visible = 0;

			const int clipIdx = ( req.passEntityKey < 0 ) ? ( -req.passEntityKey - 1 ) : 0;
			idClip *clipWorld = ( clipIdx >= 0 && clipIdx < gameLocal.clip.Num() ) ? gameLocal.clip[ clipIdx ] : NULL;
			if ( clipWorld == NULL ) {
				continue;
			}
			const idEntity *passEnt = ( req.passEntityKey >= 0 && req.passEntityKey < MAX_GENTITIES )
				? gameLocal.entities[ req.passEntityKey ] : NULL;
			const idEntity *passEnt2 = ( req.passEntity2Key >= 0 && req.passEntity2Key < MAX_GENTITIES )
				? gameLocal.entities[ req.passEntity2Key ] : NULL;

			trace_t tr;
			const idVec3 from( req.from.x, req.from.y, req.from.z );
			const idVec3 to( req.to.x, req.to.y, req.to.z );
			clipWorld->Translation( tr, from, to, NULL, mat3_identity, req.contentMask, passEnt, passEnt2 );
			res.fraction = tr.fraction;
			res.hitEntityNum = tr.c.entityNum;
			res.visible = ( tr.fraction >= 1.0f ) ? 1u : 0u;
		} else {
			const int gIdx = idx - batch->numRays;
			const openq4::ai::VisGridCellJob &job = batch->gridJobs[ gIdx ];
			idClip *clipWorld = const_cast<idClip *>( batch->gridClips[ gIdx ] );
			if ( clipWorld == NULL ) {
				batch->gridVisible[ gIdx ] = 0u;
				continue;
			}
			trace_t tr;
			const idVec3 from( job.from.x, job.from.y, job.from.z );
			const idVec3 to( job.to.x, job.to.y, job.to.z );
			clipWorld->Translation( tr, from, to, NULL, mat3_identity, MASK_OPAQUE, NULL, NULL );
			batch->gridVisible[ gIdx ] = ( tr.fraction >= 1.0f ) ? 1u : 0u;
		}
	}
}

} // namespace

void rvAIManager::RunParallelPerceptionWave( void ) {
	if ( !IsActive() || gameLocal.clip.Num() <= 0 || gameLocal.clip[ 0 ] == NULL ) {
		return;
	}
	if ( !ai_visCache.GetBool() && !ai_visGrid.GetBool() ) {
		return;
	}

	const double startTicks = idLib::sys->GetClockTicks();
	SyncVisibilityCacheConfig();
	visCache.BeginFrame( gameLocal.framenum );

	const int ttlFrames = Max( 1, ai_visCacheTTLFrames.GetInteger() );

	// 1. Gather AAS-masked 8x8 target visibility grid refresh jobs for active players.
	std::vector<openq4::ai::VisGridCellJob> gridJobs;
	std::vector<const idClip *> gridClips;
	struct pendingGridCommit_t {
		int32_t		slot;
		int32_t		targetEntityNum;
		float		stride;
		openq4::ai::VisVec3 center;
		uint64_t	aasValidMask;
		size_t		firstJob;
		size_t		jobCount;
	};
	std::vector<pendingGridCommit_t> gridCommits;

	if ( ai_visGrid.GetBool() ) {
		idAAS *gridAAS = gameLocal.GetAAS( "aas32" );
		if ( gridAAS == NULL ) {
			gridAAS = gameLocal.GetAAS( "aas48" );
		}
		if ( gridAAS == NULL ) {
			gridAAS = gameLocal.GetAAS( 0 );
		}
		const float stride = idMath::ClampFloat( 16.0f, 256.0f, ai_visGridStride.GetFloat() );
		const idBounds aasSearchBounds( idVec3( -stride * 0.45f, -stride * 0.45f, -64.0f ),
										idVec3(  stride * 0.45f,  stride * 0.45f,  64.0f ) );

		// Only build target grids when at least one active living AI exists.
		bool anyActiveAI = false;
		for ( int t = 0; t < AITEAM_NUM && !anyActiveAI; ++t ) {
			for ( idActor *actor = teams[ t ].Next(); actor != NULL; actor = actor->teamNode.Next() ) {
				if ( actor->IsHidden() || !actor->IsType( idAI::GetClassType() ) ||
					 !( actor->thinkFlags & TH_THINK ) ) {
					continue;
				}
				const idAI *ai = static_cast<const idAI *>( actor );
				if ( !ai->aifl.dead ) {
					anyActiveAI = true;
					break;
				}
			}
		}

		if ( anyActiveAI ) {
			const int maxPlayers = gameLocal.isMultiplayer ? Min( gameLocal.numClients, MAX_CLIENTS ) : 1;
			for ( int c = 0; c < maxPlayers; ++c ) {
				idEntity *ent = gameLocal.entities[ c ];
				if ( ent == NULL || !ent->IsType( idPlayer::GetClassType() ) ) {
					continue;
				}
				idPlayer *player = static_cast<idPlayer *>( ent );
				if ( player->IsHidden() || player->health <= 0 || player->spectating ) {
					continue;
				}
				const idClip *clipWorld = gameLocal.GetEntityClipWorld( player );
				if ( clipWorld == NULL ) {
					continue;
				}
				const idVec3 eye = player->GetEyePosition();
				const openq4::ai::VisVec3 center( eye.x, eye.y, eye.z );
				const int32_t slot = visGridPool.AcquireOrFindGrid( player->entityNumber, gameLocal.framenum );
				openq4::ai::VisibilityGrid8x8 *grid = visGridPool.GetGridBySlot( slot );
				if ( grid == NULL || !grid->NeedsRefresh( center, stride, gameLocal.framenum, ttlFrames ) ) {
					continue;
				}

				openq4::ai::VisibilityGrid8x8 tempGrid;
				tempGrid.targetEntityNum = player->entityNumber;
				tempGrid.stride = stride;
				tempGrid.center = center;

				uint64_t aasMask = 0ULL;
				uint64_t skipped = 0ULL;
				const size_t firstJob = gridJobs.size();
				for ( int cell = 0; cell < openq4::ai::VisibilityGrid8x8::GRID_CELLS; ++cell ) {
					const openq4::ai::VisVec3 cellEye = tempGrid.CellWorldPos( cell, 0.0f );
					bool validCell = true;
					if ( gridAAS != NULL && gridAAS->IsValid() ) {
						const idVec3 probePos( cellEye.x, cellEye.y, player->GetPhysics()->GetOrigin().z + 16.0f );
						const int areaNum = gridAAS->PointReachableAreaNum( probePos, aasSearchBounds, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY );
						validCell = ( areaNum > 0 );
					}
					if ( !validCell ) {
						++skipped;
						continue;
					}
					aasMask |= ( 1ULL << static_cast<unsigned int>( cell ) );
					openq4::ai::VisGridCellJob job;
					job.gridSlot = slot;
					job.cellIndex = cell;
					job.targetEntityNum = player->entityNumber;
					job.from = cellEye;
					job.to = center;
					gridJobs.push_back( job );
					gridClips.push_back( clipWorld );
				}
				visGridPool.AddGridEvalCounts( static_cast<uint64_t>( gridJobs.size() - firstJob ), skipped );

				pendingGridCommit_t commit;
				commit.slot = slot;
				commit.targetEntityNum = player->entityNumber;
				commit.stride = stride;
				commit.center = center;
				commit.aasValidMask = aasMask;
				commit.firstJob = firstJob;
				commit.jobCount = gridJobs.size() - firstJob;
				gridCommits.push_back( commit );
			}
		}
	}

	// 2. Gather active AI enemy-LOS queries into the deduplicated per-frame batch.
	if ( ai_visCache.GetBool() && ai_visCacheTTLFrames.GetInteger() > 0 ) {
		for ( int t = 0; t < AITEAM_NUM; ++t ) {
			for ( idActor *actor = teams[ t ].Next(); actor != NULL; actor = actor->teamNode.Next() ) {
				if ( actor->IsHidden() || !( actor->thinkFlags & TH_THINK ) ||
					 !actor->IsType( idAI::GetClassType() ) ) {
					continue;
				}
				idAI *ai = static_cast<idAI *>( actor );
				if ( ai->aifl.dead || ai->fl.isDormant || ai->IsFrozenSolid() ) {
					continue;
				}
				idEntity *enemy = ai->GetEnemy();
				if ( enemy == NULL || enemy->IsHidden() ) {
					continue;
				}
				if ( ai->GetPhysics() != NULL && ( ai->GetPhysics()->GetContents() & MASK_OPAQUE ) != 0 ) {
					continue;
				}
				const idVec3 from = ai->GetEyePosition();
				const idVec3 to = enemy->IsType( idActor::Type )
					? static_cast<idActor *>( enemy )->GetEyePosition()
					: enemy->GetPhysics()->GetAbsBounds().GetCenter();
				const int32_t instanceKey = -( 1 + Max( 0, ai->GetClipWorld() ) );
				visCache.QueueRequest(
					openq4::ai::VisVec3( from.x, from.y, from.z ),
					openq4::ai::VisVec3( to.x, to.y, to.z ),
					MASK_OPAQUE, instanceKey, -1, false );
			}
		}
	}

	std::vector<openq4::ai::VisCacheRequest> rayBatch;
	visCache.TakePendingBatch( rayBatch );

	const int numRays = static_cast<int>( rayBatch.size() );
	const int numGridJobs = static_cast<int>( gridJobs.size() );
	const int totalJobs = numRays + numGridJobs;
	if ( totalJobs <= 0 && gridCommits.empty() ) {
		return;
	}

	std::vector<openq4::ai::VisCacheResult> rayResults( static_cast<size_t>( numRays ) );
	std::vector<uint8_t> gridVisible( static_cast<size_t>( numGridJobs ), 0u );

	// 3. Parallel compute over lock-free idClip + idCollisionModelManager.
	if ( totalJobs > 0 ) {
		idGameScopedParallelClipReadOnly parallelClipScope( gameLocal );
		aiParallelVisBatch_t batchCtx;
		batchCtx.rayReqs = rayBatch.empty() ? NULL : rayBatch.data();
		batchCtx.rayRes = rayResults.empty() ? NULL : rayResults.data();
		batchCtx.numRays = numRays;
		batchCtx.gridJobs = gridJobs.empty() ? NULL : gridJobs.data();
		batchCtx.gridClips = gridClips.empty() ? NULL : gridClips.data();
		batchCtx.gridVisible = gridVisible.empty() ? NULL : gridVisible.data();
		batchCtx.numGridJobs = numGridJobs;

		const bool runParallel = g_parallelPerception.GetBool() &&
			common != NULL &&
			common->GetParallelWorkerCountForLane( JOB_LANE_FOREGROUND ) > 0 &&
			totalJobs >= 8;
		if ( runParallel ) {
			common->RunFrameParallelForNamed( totalJobs, AI_ParallelVisRayJob, &batchCtx, 4, JOB_LANE_FOREGROUND, "AIPercept", JOB_TRACE_CAT_SIM );
		} else {
			idFrameJobContext inlineCtx = { &batchCtx, 0, totalJobs, 0, 0 };
			AI_ParallelVisRayJob( inlineCtx );
		}
	}

	// 4. Deterministic main-thread commit into LRU cache and 8x8 visibility grids.
	if ( numRays > 0 ) {
		visCache.CommitBatch( rayBatch, rayResults, gameLocal.framenum );
	}
	for ( size_t gi = 0; gi < gridCommits.size(); ++gi ) {
		const pendingGridCommit_t &gc = gridCommits[ gi ];
		openq4::ai::VisibilityGrid8x8 *grid = visGridPool.GetGridBySlot( gc.slot );
		if ( grid == NULL ) {
			continue;
		}
		uint64_t visMask = 0ULL;
		uint64_t evalMask = 0ULL;
		for ( size_t k = 0; k < gc.jobCount; ++k ) {
			const size_t jIdx = gc.firstJob + k;
			const uint64_t bit = 1ULL << static_cast<unsigned int>( gridJobs[ jIdx ].cellIndex );
			evalMask |= bit;
			if ( gridVisible[ jIdx ] != 0u ) {
				visMask |= bit;
			}
		}
		grid->targetEntityNum = gc.targetEntityNum;
		grid->stride = gc.stride;
		grid->center = gc.center;
		grid->aasValidMask = gc.aasValidMask;
		grid->visibleMask = visMask;
		grid->evaluatedMask = evalMask;
		grid->validFrame = gameLocal.framenum;
	}

	const double ticksPerMs = idLib::sys->ClockTicksPerSecond() * 0.001;
	lastPerceptionWaveMs = ( ticksPerMs > 0.0 ) ? ( ( idLib::sys->GetClockTicks() - startTicks ) / ticksPerMs ) : 0.0;
	++perceptionWavesRun;
	perceptionRaysBatched += static_cast<uint64_t>( totalJobs );
}

bool rvAIManager::QueryCachedLOS( const idActor *viewer, const idVec3 &from, const idVec3 &to, int contentMask, bool &outVisible ) {
	if ( !ai_visCache.GetBool() || ai_visCacheTTLFrames.GetInteger() <= 0 || viewer == NULL ) {
		return false;
	}
	if ( contentMask != MASK_OPAQUE || !viewer->IsType( idAI::GetClassType() ) ) {
		return false;
	}
	if ( gameLocal.IsAnyClipParallelReadOnly() ) {
		return false;
	}
	if ( viewer->GetPhysics() != NULL && ( viewer->GetPhysics()->GetContents() & MASK_OPAQUE ) != 0 ) {
		return false;
	}
	SyncVisibilityCacheConfig();
	const int32_t instanceKey = -( 1 + Max( 0, viewer->GetClipWorld() ) );
	float fraction = 0.0f;
	const openq4::ai::VisLookupStatus status = visCache.Query(
		openq4::ai::VisVec3( from.x, from.y, from.z ),
		openq4::ai::VisVec3( to.x, to.y, to.z ),
		contentMask, instanceKey, gameLocal.framenum, outVisible, fraction, nullptr, true, -1 );
	return status != openq4::ai::VisLookupStatus::MISS_SYNC_FALLBACK;
}

void rvAIManager::StoreCachedLOS( const idActor *viewer, const idVec3 &from, const idVec3 &to, int contentMask, bool visible, float fraction, int hitEntityNum ) {
	if ( !ai_visCache.GetBool() || ai_visCacheTTLFrames.GetInteger() <= 0 || viewer == NULL ) {
		return;
	}
	if ( contentMask != MASK_OPAQUE || !viewer->IsType( idAI::GetClassType() ) ) {
		return;
	}
	if ( gameLocal.IsAnyClipParallelReadOnly() ) {
		return;
	}
	if ( viewer->GetPhysics() != NULL && ( viewer->GetPhysics()->GetContents() & MASK_OPAQUE ) != 0 ) {
		return;
	}
	const int32_t instanceKey = -( 1 + Max( 0, viewer->GetClipWorld() ) );
	visCache.Store(
		openq4::ai::VisVec3( from.x, from.y, from.z ),
		openq4::ai::VisVec3( to.x, to.y, to.z ),
		contentMask, instanceKey, visible, fraction, hitEntityNum, gameLocal.framenum );
}

bool rvAIManager::QueryVisibilityGrid( const idEntity *target, const idVec3 &viewerPos, bool &outVisible ) {
	if ( !ai_visGrid.GetBool() || target == NULL || gameLocal.IsAnyClipParallelReadOnly() ) {
		return false;
	}
	const int ttlFrames = Max( 1, ai_visCacheTTLFrames.GetInteger() );
	return visGridPool.QueryTargetVisibility(
		target->entityNumber,
		openq4::ai::VisVec3( viewerPos.x, viewerPos.y, viewerPos.z ),
		gameLocal.framenum, ttlFrames, outVisible );
}

openq4::ai::VisCacheStats rvAIManager::GetVisCacheStats( void ) const {
	openq4::ai::VisCacheStats s = visCache.GetStats();
	const int ttlFrames = Max( 1, ai_visCacheTTLFrames.GetInteger() );
	s.gridHits = visGridPool.GetGridHits();
	s.gridMisses = visGridPool.GetGridMisses();
	s.gridCellsEvaluated = visGridPool.GetGridCellsEvaluated();
	s.gridCellsSkippedByAAS = visGridPool.GetGridCellsSkippedByAAS();
	s.activeGrids = visGridPool.GetActiveGridCount( gameLocal.framenum, ttlFrames );
	return s;
}

void rvAIManager::PrintVisCacheStats( void ) const {
	const openq4::ai::VisCacheStats s = GetVisCacheStats();
	const uint64_t totalLookups = s.hits + s.staleHits + s.misses;
	const double hitRate = ( totalLookups > 0 ) ? ( 100.0 * static_cast<double>( s.hits + s.staleHits ) / static_cast<double>( totalLookups ) ) : 0.0;
	gameLocal.Printf(
		"AI_VIS_CACHE entries=%u/%d hits=%llu stale=%llu misses=%llu hitRate=%.1f%% syncFallback=%llu "
		"deferredQueued=%llu committed=%llu dedup=%llu evictions=%llu budgetDrops=%llu "
		"gridActive=%u gridHits=%llu gridMisses=%llu gridEval=%llu gridSkippedAAS=%llu "
		"waves=%llu raysBatched=%llu lastWaveMs=%.3f\n",
		s.activeEntries, visCache.GetConfig().capacity,
		static_cast<unsigned long long>( s.hits ),
		static_cast<unsigned long long>( s.staleHits ),
		static_cast<unsigned long long>( s.misses ),
		hitRate,
		static_cast<unsigned long long>( s.syncFallbacks ),
		static_cast<unsigned long long>( s.deferredQueued ),
		static_cast<unsigned long long>( s.deferredCommitted ),
		static_cast<unsigned long long>( s.deduplicated ),
		static_cast<unsigned long long>( s.evictions ),
		static_cast<unsigned long long>( s.budgetDrops ),
		s.activeGrids,
		static_cast<unsigned long long>( s.gridHits ),
		static_cast<unsigned long long>( s.gridMisses ),
		static_cast<unsigned long long>( s.gridCellsEvaluated ),
		static_cast<unsigned long long>( s.gridCellsSkippedByAAS ),
		static_cast<unsigned long long>( perceptionWavesRun ),
		static_cast<unsigned long long>( perceptionRaysBatched ),
		lastPerceptionWaveMs );
}
