// openQ4 additions to the SDK game sources; see src/game/LICENSE.
//
// Enhanced rigid bodies (PHYS-02, g_enhancedPhysics 1). Included at the end of
// both game trees' physics/Physics_RigidBody.cpp, so the file-local helpers and
// constants there are in scope. The solver kernels live in EnhancedSolver.h.
//
// One step, for a body that is awake, free and passive debris:
//   1. semi-implicit integration of gravity, external forces, liquid drag and
//      buoyancy and the authored linear/angular friction
//   2. one translation sweep along the motion (idClip::Contacts with a
//      speculative depth), which is both the collision test and the contact
//      query, plus persistent contacts kept from earlier steps
//   3. warm-started sequential impulses with Coulomb, rolling and spinning
//      friction, restitution above a threshold, speculative gaps and
//      pseudo-velocity penetration recovery; a contact with another moving
//      body is a two-body row whose reaction that body receives
//   4. the position step limited to the time of impact, and a rotation sweep
//      only when the body turns far enough in one step to swing into a surface
//   5. quiet-frame sleeping with a correct wake on any impulse, force, push or
//      script move (Activate), and an energy guard
// Everything enhanced-only is transient: nothing new is saved or networked.

#include "EnhancedContacts.h"

// A contact kept from an earlier step may be this far from where a sweep last
// reported it before it is dropped.
static const float ENHANCED_KEPT_CONTACT_REACH = 3.0f;

/*
================
idPhysics_RigidBody::UsesEnhancedPhysics

  Enhanced mode applies to passive bodies only: moveables, moveable items,
  brittle-fracture shards and client-side debris. Projectiles (grenade bounces
  are gameplay), vehicles, AI that fly on rigid-body physics and bound bodies
  keep the legacy simulation in both modes.
================
*/
bool idPhysics_RigidBody::UsesEnhancedPhysics( void ) const {
	if ( !gameLocal.enhancedPhysics || hasMaster || noContact ) {
		return false;
	}
	if ( enhancedEligibility < 0 ) {
		// projectiles derive from idEntity directly, so they never match
		bool eligible = false;
		if ( self ) {
			eligible = self->entityNumber == ENTITYNUM_CLIENT ||
						self->IsType( idMoveable::GetClassType() ) ||
						self->IsType( idItem::GetClassType() ) ||
						self->IsType( idBrittleFracture::GetClassType() );
		}
		enhancedEligibility = eligible ? 1 : 0;
	}
	return enhancedEligibility == 1;
}

/*
================
idPhysics_RigidBody::ResetEnhancedState

  Drops the transient enhanced state. Called whenever something other than the
  step moves the body or replaces what it is (a teleport, a script move, a new
  clip model, a bind, a snapshot, a restored state): the manifold describes
  surfaces around a pose the body no longer has, and the quiet steps it counted
  were counted there. The next step rebuilds both.
================
*/
void idPhysics_RigidBody::ResetEnhancedState( void ) {
	enhancedQuietFrames = 0;
	enhancedNumCached = 0;
	enhancedEarlyRestBlocked = false;
	parallelStateGeneration++;
}

/*
================
idPhysics_RigidBody::EnhancedSolvesContactWith

  True when this body's last step solved a contact with the entity. Of two
  awake enhanced bodies one owns each contact between them, and the other
  leaves it alone only while the owner really has it: the owner's contact
  query is a sweep along its own motion and does not report a body it moves
  away from or alongside.
================
*/
bool idPhysics_RigidBody::EnhancedSolvesContactWith( int entityNum ) const {
	for ( int i = 0; i < enhancedNumCached; i++ ) {
		if ( enhancedCache[i].entityNum == entityNum && ( enhancedCache[i].age <= 1 || enhancedCache[i].impulse[0] > 0.0f ) ) {
			return true;
		}
	}
	return false;
}

/*
================
idPhysics_RigidBody::EnhancedBackedAlong

  True when this body cannot give way to a push against the normal (the normal
  points from this body toward the one that asks): its last step ended with a
  loaded contact of its own facing that way, and it is not moving off that
  support toward the body that asks. The crate below in a stack is backed by
  the floor; a crate struck from the side on an open floor is not.
================
*/
bool idPhysics_RigidBody::EnhancedBackedAlong( const idVec3 &normal, const idVec3 &pointVelocity ) const {
	if ( pointVelocity * normal > STOP_SPEED ) {
		return false;
	}
	for ( int i = 0; i < enhancedNumCached; i++ ) {
		const OpenQ4Physics::cachedContact_t &cached = enhancedCache[i];
		if ( cached.impulse[0] > 0.0f && cached.normal.x * normal.x + cached.normal.y * normal.y + cached.normal.z * normal.z > 0.5f ) {
			return true;
		}
	}
	return false;
}

/*
================
StoreEnhancedContactFrame

  Records a cached contact in the frame of the body it touches (identity for the
  world), so the persistent manifold can follow that body, and which entity
  that was: an entity number is reused after its entity is removed.
================
*/
static void StoreEnhancedContactFrame( OpenQ4Physics::cachedContact_t &cached ) {
	cached.localPoint = cached.point;
	cached.localNormal = cached.normal;
	cached.anchor = cached.point;
	cached.serial = ( cached.entityNum >= 0 && cached.entityNum < MAX_GENTITIES ) ? gameLocal.spawnIds[cached.entityNum] : 0;
	idEntity *other = ( cached.entityNum >= 0 && cached.entityNum < MAX_GENTITIES ) ? gameLocal.entities[cached.entityNum] : NULL;
	if ( !other || other == gameLocal.world || !other->GetPhysics() ) {
		return;
	}
	const idPhysics *physics = other->GetPhysics();
	const int id = ( cached.id >= 0 && cached.id < physics->GetNumClipModels() ) ? cached.id : 0;
	const idVec3 &origin = physics->GetOrigin( id );
	const idMat3 &axis = physics->GetAxis( id );
	const idVec3 point( cached.point.x, cached.point.y, cached.point.z );
	const idVec3 normal( cached.normal.x, cached.normal.y, cached.normal.z );
	const idVec3 localPoint = ( point - origin ) * axis.Transpose();
	const idVec3 localNormal = normal * axis.Transpose();
	cached.localPoint = OpenQ4Physics::Vec3( localPoint.ToFloatPtr() );
	cached.anchor = cached.localPoint;
	cached.localNormal = OpenQ4Physics::Vec3( localNormal.ToFloatPtr() );
}

/*
================
EnhancedDebugMatches

  rb_enhancedDebug names one body, or every body whose name starts with the
  text before a trailing '*'.
================
*/
static bool EnhancedDebugMatches( const char *name, const char *pattern ) {
	const int length = idStr::Length( pattern );
	if ( length > 0 && pattern[length - 1] == '*' ) {
		return idStr::Icmpn( name, pattern, length - 1 ) == 0;
	}
	return idStr::Icmp( name, pattern ) == 0;
}

/*
================
EnhancedIsFinite
================
*/
static bool EnhancedIsFinite( const idVec3 &v ) {
	return OpenQ4Physics::IsFinite( v.x ) && OpenQ4Physics::IsFinite( v.y ) && OpenQ4Physics::IsFinite( v.z );
}

static bool EnhancedIsFinite( const idMat3 &m ) {
	return EnhancedIsFinite( m[0] ) && EnhancedIsFinite( m[1] ) && EnhancedIsFinite( m[2] );
}

struct rbEnhancedParallelResult_s {
	float							timeStep;
	rigidBodyIState_t				startState;
	idMat3							invInertiaWorld;
	idVec3							centerOfMassWorld;
	idVec3							forceWorkVelocity;
	idVec3							preSolveAngularVelocity;
	idVec3							linearVelocity;
	idVec3							angularVelocity;
	float							fraction;
	float							spinSpeed;
	idVec3							newCenter;
	idMat3							newOrientation;
	trace_t							rotationCollision;
	bool							rotationCollided;
	bool							neighbourSettling;
	bool							finite;
	int								numSwept;
	int								count;
	int								allCount;
	int								energyClamps;
	int								sweptCounter;
	OpenQ4Physics::rigidContact_t	solve[RB_CONTACTS_MAX];
	contactInfo_t					infos[RB_CONTACTS_MAX];
	int								ages[RB_CONTACTS_MAX];
	int								types[RB_CONTACTS_MAX];
	int								features[RB_CONTACTS_MAX];
	idVec3							anchors[RB_CONTACTS_MAX];
	OpenQ4Physics::rigidContact_t	all[RB_CONTACTS_MAX];
	contactInfo_t					allInfos[RB_CONTACTS_MAX];
};

void idPhysics_RigidBody::DeleteParallelResult( rbEnhancedParallelResult_s *ptr ) {
	delete ptr;
}

bool idPhysics_RigidBody::CanRunEnhancedParallel( int timeStepMSec ) const {
	return UsesEnhancedPhysics() &&
		current.atRest < 0 &&
		timeStepMSec > 0 &&
		!dropToFloor &&
		clipModel != NULL &&
		self != NULL &&
		( RigidBodyClipMask( clipMask ) & CONTENTS_RENDERMODEL ) == 0;
}

void idPhysics_RigidBody::PrepareEnhancedStepParallel( void ) {
	// Match serial EvaluateEnhanced(): prune stale cached contacts before parallel compute.
	int keptCached = 0;
	for ( int c = 0; c < enhancedNumCached; c++ ) {
		const OpenQ4Physics::cachedContact_t &cached = enhancedCache[c];
		if ( cached.entityNum >= 0 && cached.entityNum < MAX_GENTITIES ) {
			idEntity *other = gameLocal.entities[cached.entityNum];
			if ( other && other != gameLocal.world && gameLocal.spawnIds[cached.entityNum] == cached.serial ) {
				const idPhysics *otherPhysics = other->GetPhysics();
				if ( !otherPhysics || cached.id < 0 || cached.id >= Max( 1, otherPhysics->GetNumClipModels() ) ||
					 otherPhysics->GetContents( cached.id ) == 0 ) {
					continue;
				}
			}
		}
		if ( keptCached != c ) {
			enhancedCache[keptCached] = cached;
		}
		keptCached++;
	}
	enhancedNumCached = keptCached;
}

void idPhysics_RigidBody::GatherIslandDesc( openq4::physics::IslandBodyDesc &out, int timeStepMSec, int overrideEntityNum ) const {
	out = openq4::physics::IslandBodyDesc();
	out.entityNum = ( overrideEntityNum >= 0 ) ? overrideEntityNum : ( self ? self->entityNumber : -1 );
	out.instanceId = self ? self->GetClipWorld() : 0;

	const float timeStep = MS2SEC( Max( 1, timeStepMSec ) );
	const idVec3 vel = inverseMass * current.i.linearMomentum + current.pushVelocity.SubVec3( 0 ) + timeStep * ( gravityVector + inverseMass * current.externalForce );
	const idVec3 delta = vel * timeStep;
	idBounds swept = clipModel ? clipModel->GetAbsBounds() : idBounds( current.i.position );
	for ( int axis = 0; axis < 3; ++axis ) {
		if ( delta[axis] < 0.0f ) {
			swept[0][axis] += delta[axis];
		} else {
			swept[1][axis] += delta[axis];
		}
	}
	const float radius = clipModel ? clipModel->GetBounds().GetRadius() : 0.0f;
	const float omniPad = rb_enhancedOmniContacts.GetBool() ? ( vel.Length() * timeStep ) : 0.0f;
	const float pad = Max( 8.0f, rb_enhancedMargin.GetFloat() + 4.0f ) + radius + omniPad;
	swept.ExpandSelf( pad );
	out.boundsMin[0] = swept[0].x;
	out.boundsMin[1] = swept[0].y;
	out.boundsMin[2] = swept[0].z;
	out.boundsMax[0] = swept[1].x;
	out.boundsMax[1] = swept[1].y;
	out.boundsMax[2] = swept[1].z;

	auto addDynamicNeighbor = [&]( int entNum ) {
		if ( entNum < 0 || entNum >= ENTITYNUM_WORLD || ( self && entNum == self->entityNumber ) ) {
			return;
		}
		const idEntity *other = gameLocal.entities[entNum];
		if ( !other ) {
			return;
		}
		const idPhysics *otherPhys = other->GetPhysics();
		if ( !otherPhys || otherPhys->IsType( idPhysics_Static::Type ) || otherPhys->IsType( idPhysics_StaticMulti::Type ) ) {
			return;
		}
		out.AddNeighbor( entNum );
	};

	for ( int c = 0; c < enhancedNumCached; ++c ) {
		addDynamicNeighbor( enhancedCache[c].entityNum );
	}
	for ( int c = 0; c < contacts.Num(); ++c ) {
		addDynamicNeighbor( contacts[c].entityNum );
	}
}

void idPhysics_RigidBody::ComputeEnhancedStepParallel( int timeStepMSec, int endTimeMSec ) {
	(void)endTimeMSec;
	if ( parallelResult == NULL ) {
		parallelResult = new rbEnhancedParallelResult_s();
	}
	ComputeEnhancedStep( timeStepMSec, *parallelResult );
	parallelPreparedFrame = gameLocal.framenum;
	parallelPreparedTimeStepMSec = timeStepMSec;
	parallelPreparedGeneration = parallelStateGeneration;
}

/*
================
idPhysics_RigidBody::ComputeEnhancedStep

  Pure read-only compute phase for enhanced rigid bodies (shared between serial
  and CORE-19 parallel island execution for bit-exact parity).
================
*/
void idPhysics_RigidBody::ComputeEnhancedStep( int timeStepMSec, rbEnhancedParallelResult_s &out ) const {
	const float timeStep = MS2SEC( timeStepMSec );
	out.timeStep = timeStep;
	out.startState = current.i;
	out.energyClamps = 0;
	out.sweptCounter = 0;

	// ---- 1. integrate forces into velocities (semi-implicit) ----
	const idMat3 invInertiaWorld = RigidBodyInverseWorldInertiaTensor( current.i.orientation, inverseInertiaTensor );
	out.invInertiaWorld = invInertiaWorld;
	const OpenQ4Physics::Mat3 solverInvInertia( invInertiaWorld.ToFloatPtr() );
	idVec3 linearVelocity = inverseMass * current.i.linearMomentum;
	idVec3 angularVelocity = invInertiaWorld * current.i.angularMomentum;
	const float energyBefore = 0.5f * mass * linearVelocity.LengthSqr() + 0.5f * ( angularVelocity * current.i.angularMomentum );

	idVec3 force = current.externalForce;
	idVec3 torque = current.externalTorque;
	if ( IsInWater() ) {
		force -= ( RB_WATER_FRICTION_SCALE - 1.0f ) * linearFriction * current.i.linearMomentum;
		torque -= ( RB_WATER_FRICTION_SCALE - 1.0f ) * angularFriction * current.i.angularMomentum;
		force -= RB_LIQUID_BUOYANCY * mass * gravityVector;
	}
	linearVelocity += timeStep * ( gravityVector + inverseMass * force );
	angularVelocity += timeStep * ( invInertiaWorld * torque );
	linearVelocity *= 1.0f / ( 1.0f + linearFriction * timeStep );
	angularVelocity *= 1.0f / ( 1.0f + angularFriction * timeStep );
	out.forceWorkVelocity = linearVelocity;
	out.preSolveAngularVelocity = angularVelocity;

	// ---- 2. contacts: one sweep along the motion (or opt-in omni-contacts), plus persistent manifold ----
	enhancedShape_t shape;
	shape.Set( clipModel, current.i.position, current.i.orientation );
	const int numVertices = shape.numVertices;

	const float speed = linearVelocity.Length();
	idVec6 dir;
	dir.SubVec3( 0 ) = linearVelocity;
	if ( dir.SubVec3( 0 ).Normalize() < 1e-3f ) {
		dir.SubVec3( 0 ) = gravityNormal;
	}
	dir.SubVec3( 1 ).Zero();
	const float depth = Max( CONTACT_EPSILON, speed * timeStep + rb_enhancedMargin.GetFloat() );

	contactInfo_t swept[RB_CONTACTS_MAX];
	int numSwept = 0;
	idClip *clipWorld = gameLocal.GetEntityClipWorld( self );
	const idEntity *clientOwnerPass = ( self != NULL && self->entityNumber == ENTITYNUM_CLIENT && clipModel != NULL ) ? clipModel->GetOwner() : NULL;
	if ( rb_enhancedOmniContacts.GetBool() ) {
		if ( clipWorld != NULL ) {
			numSwept = clipWorld->OmniContacts( swept, RB_CONTACTS_MAX, current.i.position, dir.SubVec3( 0 ), depth,
				clipModel, current.i.orientation, RigidBodyClipMask( clipMask ), self, clientOwnerPass,
				rb_enhancedManifoldReduction.GetBool(), 3 );
		}
	} else if ( clientOwnerPass != NULL && clipWorld != NULL ) {
		numSwept = clipWorld->Contacts( swept, RB_CONTACTS_MAX, current.i.position, dir, depth, clipModel,
									current.i.orientation, RigidBodyClipMask( clipMask ), self, clientOwnerPass );
	} else {
		numSwept = gameLocal.Contacts( self, swept, RB_CONTACTS_MAX, current.i.position, dir, depth, clipModel,
									current.i.orientation, RigidBodyClipMask( clipMask ), self );
	}
	out.numSwept = numSwept;

	OpenQ4Physics::rigidContact_t *solve = out.solve;
	contactInfo_t *infos = out.infos;
	int *ages = out.ages;
	int *types = out.types;
	int *features = out.features;
	idVec3 *anchors = out.anchors;
	float gaps[RB_CONTACTS_MAX];
	int count = 0;

	for ( int i = 0; i < numSwept && count < RB_CONTACTS_MAX; i++ ) {
		contactInfo_t info = swept[i];
		float gap = 0.0f;
		int feature = -1;
		if ( numVertices ) {
			idVec3 pointNow;
			gap = EnhancedContactGap( self, info, shape, dir.SubVec3( 0 ), rb_enhancedFeatureGaps.GetBool(), pointNow, feature );
			info.point = pointNow;
			info.dist = info.normal * info.point;
		}
		bool merged = false;
		for ( int j = 0; j < count; j++ ) {
			if ( infos[j].entityNum == info.entityNum && infos[j].id == info.id &&
				 ( infos[j].point - info.point ).LengthSqr() < Square( RB_CONTACT_MERGE_EPSILON ) &&
				 infos[j].normal * info.normal > 0.9f ) {
				merged = true;
				if ( gap < gaps[j] ) {
					infos[j] = info;
					types[j] = swept[i].type;
					features[j] = feature;
					gaps[j] = gap;
				}
				break;
			}
		}
		if ( merged ) {
			continue;
		}
		infos[count] = info;
		ages[count] = 0;
		anchors[count].Zero();
		types[count] = swept[i].type;
		features[count] = feature;
		gaps[count] = gap;
		count++;
	}

	// Optional normal-clustered max-area contact manifold reduction (CORE-16, opt-in).
	if ( rb_enhancedManifoldReduction.GetBool() && count > 3 ) {
		int keptIdx[RB_CONTACTS_MAX];
		openq4::cm::ManifoldReductionConfig mCfg;
		mCfg.maxContactsPerCluster = 3;
		const int reduced = openq4::cm::ReduceContactManifold( infos, count, keptIdx, RB_CONTACTS_MAX, mCfg, gaps );
		if ( reduced > 0 && reduced < count ) {
			contactInfo_t tmpInfos[RB_CONTACTS_MAX];
			int tmpAges[RB_CONTACTS_MAX];
			int tmpTypes[RB_CONTACTS_MAX];
			int tmpFeatures[RB_CONTACTS_MAX];
			float tmpGaps[RB_CONTACTS_MAX];
			idVec3 tmpAnchors[RB_CONTACTS_MAX];
			for ( int k = 0; k < reduced; ++k ) {
				const int src = keptIdx[k];
				tmpInfos[k] = infos[src];
				tmpAges[k] = ages[src];
				tmpTypes[k] = types[src];
				tmpFeatures[k] = features[src];
				tmpGaps[k] = gaps[src];
				tmpAnchors[k] = anchors[src];
			}
			for ( int k = 0; k < reduced; ++k ) {
				infos[k] = tmpInfos[k];
				ages[k] = tmpAges[k];
				types[k] = tmpTypes[k];
				features[k] = tmpFeatures[k];
				gaps[k] = tmpGaps[k];
				anchors[k] = tmpAnchors[k];
			}
			count = reduced;
		}
	}

	const int persistFrames = rb_enhancedPersistFrames.GetInteger();
	for ( int c = 0; c < enhancedNumCached && count < RB_CONTACTS_MAX; c++ ) {
		const OpenQ4Physics::cachedContact_t &cached = enhancedCache[c];
		const bool loaded = cached.impulse[0] > 0.0f;
		if ( ( cached.age >= persistFrames && !loaded ) || cached.entityNum < 0 || cached.entityNum >= MAX_GENTITIES ) {
			continue;
		}
		idEntity *other = gameLocal.entities[cached.entityNum];
		if ( !other || gameLocal.spawnIds[cached.entityNum] != cached.serial ) {
			continue;
		}
		idVec3 cachedPoint( cached.point.x, cached.point.y, cached.point.z );
		idVec3 cachedNormal( cached.normal.x, cached.normal.y, cached.normal.z );
		idVec3 anchorWorld( cached.anchor.x, cached.anchor.y, cached.anchor.z );
		if ( other != gameLocal.world ) {
			const idPhysics *otherPhysics = other->GetPhysics();
			if ( !otherPhysics || cached.id < 0 || cached.id >= Max( 1, otherPhysics->GetNumClipModels() ) ||
				 otherPhysics->GetContents( cached.id ) == 0 ) {
				continue;
			}
			const idVec3 &otherOrigin = otherPhysics->GetOrigin( cached.id );
			const idMat3 &otherAxis = otherPhysics->GetAxis( cached.id );
			cachedPoint = otherOrigin + idVec3( cached.localPoint.x, cached.localPoint.y, cached.localPoint.z ) * otherAxis;
			cachedNormal = idVec3( cached.localNormal.x, cached.localNormal.y, cached.localNormal.z ) * otherAxis;
			anchorWorld = otherOrigin + anchorWorld * otherAxis;
		}
		bool reported = false;
		for ( int j = 0; j < count && !reported; j++ ) {
			reported = infos[j].entityNum == cached.entityNum && infos[j].id == cached.id &&
						infos[j].normal * cachedNormal > 0.9f && ( infos[j].point - cachedPoint ).LengthSqr() < Square( RB_CONTACT_MERGE_EPSILON );
		}
		if ( reported ) {
			continue;
		}
		idVec3 point;
		float separation;
		if ( !EnhancedRenewContact( shape, cached.type, cached.feature, cachedPoint, cachedNormal, rb_enhancedMargin.GetFloat(), 8.0f,
				point, separation ) ) {
			continue;
		}
		if ( ( point - anchorWorld ).LengthSqr() > Square( ENHANCED_KEPT_CONTACT_REACH ) ) {
			continue;
		}
		contactInfo_t &info = infos[count];
		memset( &info, 0, sizeof( info ) );
		info.type = CONTACT_TRMVERTEX;
		info.point = point;
		info.normal = cachedNormal;
		info.dist = info.normal * info.point;
		info.entityNum = cached.entityNum;
		info.id = cached.id;
		info.material = NULL;
		ages[count] = loaded ? 1 : cached.age + 1;
		anchors[count] = idVec3( cached.anchor.x, cached.anchor.y, cached.anchor.z );
		types[count] = cached.type;
		features[count] = cached.feature;
		gaps[count] = separation;
		count++;
	}

	struct otherBodyCache_t {
		int							entityNum;
		bool						isStatic;
		const idPhysics_RigidBody *	rigid;
		idMat3						invInertiaWorld;
		idVec3						comWorld;
		idVec3						linearVelocity;
		idVec3						angularVelocity;
		bool						sleeping;
		bool						enhanced;
		bool						solvesUs;
	};
	otherBodyCache_t otherCache[8];
	int numOtherCache = 0;

	const idVec3 centerOfMassWorld = current.i.position + centerOfMass * current.i.orientation;
	out.centerOfMassWorld = centerOfMassWorld;
	const int islandRestFrames = rb_enhancedIslandRestFrames.GetInteger();
	bool neighbourSettling = false;
	bool touchesMoving = false;
	bool owned[RB_CONTACTS_MAX];
	for ( int i = 0; i < count; i++ ) {
		owned[i] = true;
		OpenQ4Physics::rigidContact_t &c = solve[i];
		memset( &c, 0, sizeof( c ) );
		c.point = OpenQ4Physics::Vec3( infos[i].point.ToFloatPtr() );
		c.normal = OpenQ4Physics::Vec3( infos[i].normal.ToFloatPtr() );
		c.separation = numVertices ? gaps[i] : 0.0f;
		c.otherKey = ( infos[i].entityNum << 10 ) | ( infos[i].id & 1023 );
		idEntity *other = ( infos[i].entityNum >= 0 && infos[i].entityNum < MAX_GENTITIES ) ? gameLocal.entities[infos[i].entityNum] : NULL;
		if ( other && other != gameLocal.world ) {
			otherBodyCache_t *cachedOther = NULL;
			for ( int k = 0; k < numOtherCache; k++ ) {
				if ( otherCache[k].entityNum == infos[i].entityNum ) {
					cachedOther = &otherCache[k];
					break;
				}
			}
			if ( !cachedOther ) {
				const idPhysics *otherPhysics = other->GetPhysics();
				const bool isStatic = !otherPhysics || otherPhysics->IsType( idPhysics_Static::Type ) || otherPhysics->IsType( idPhysics_StaticMulti::Type );
				const idPhysics_RigidBody *otherRigid = ( !isStatic && otherPhysics->IsType( idPhysics_RigidBody::GetClassType() ) )
					? static_cast<const idPhysics_RigidBody *>( otherPhysics ) : NULL;
				if ( ( isStatic || otherRigid ) && numOtherCache < 8 ) {
					cachedOther = &otherCache[numOtherCache++];
					cachedOther->entityNum = infos[i].entityNum;
					cachedOther->isStatic = isStatic;
					cachedOther->rigid = otherRigid;
					if ( otherRigid ) {
						cachedOther->invInertiaWorld = RigidBodyInverseWorldInertiaTensor( otherRigid->current.i.orientation, otherRigid->inverseInertiaTensor );
						cachedOther->comWorld = otherRigid->current.i.position + otherRigid->centerOfMass * otherRigid->current.i.orientation;
						cachedOther->linearVelocity = otherRigid->inverseMass * otherRigid->current.i.linearMomentum;
						cachedOther->angularVelocity = cachedOther->invInertiaWorld * otherRigid->current.i.angularMomentum;
						cachedOther->sleeping = otherRigid->inverseMass > 0.0f && other->IsAtRest();
						cachedOther->enhanced = otherRigid->UsesEnhancedPhysics();
						cachedOther->solvesUs = ( cachedOther->enhanced && !cachedOther->sleeping )
							? otherRigid->EnhancedSolvesContactWith( self->entityNumber ) : false;
					}
				}
			}
			if ( cachedOther && cachedOther->isStatic ) {
				continue;
			}
			impactInfo_t impact;
			const idPhysics_RigidBody *otherBody = NULL;
			bool otherSolvesUs = false;
			if ( cachedOther && cachedOther->rigid ) {
				const idPhysics_RigidBody *otherRigid = cachedOther->rigid;
				impact.invMass = otherRigid->inverseMass;
				impact.invInertiaTensor = cachedOther->invInertiaWorld;
				impact.position = infos[i].point - cachedOther->comWorld;
				impact.velocity = cachedOther->linearVelocity + cachedOther->angularVelocity.Cross( impact.position );
				c.otherSleeping = cachedOther->sleeping;
				if ( cachedOther->enhanced ) {
					otherBody = otherRigid;
					otherSolvesUs = cachedOther->solvesUs;
				}
			} else {
				memset( &impact, 0, sizeof( impact ) );
				other->GetImpactInfo( self, infos[i].id, infos[i].point, &impact );
				c.otherSleeping = impact.invMass > 0.0f && other->IsAtRest();
				const idPhysics *otherPhysics = impact.invMass > 0.0f ? other->GetPhysics() : NULL;
				if ( otherPhysics && otherPhysics->IsType( idPhysics_RigidBody::GetClassType() ) &&
					 static_cast<const idPhysics_RigidBody *>( otherPhysics )->UsesEnhancedPhysics() ) {
					otherBody = static_cast<const idPhysics_RigidBody *>( otherPhysics );
					otherSolvesUs = !c.otherSleeping && otherBody->EnhancedSolvesContactWith( self->entityNumber );
				}
			}
			c.otherInvMass = impact.invMass;
			c.otherInvInertia = OpenQ4Physics::Mat3( impact.invInertiaTensor.ToFloatPtr() );
			c.otherR = OpenQ4Physics::Vec3( impact.position.ToFloatPtr() );
			c.otherVelocity = OpenQ4Physics::Vec3( impact.velocity.ToFloatPtr() );
			touchesMoving |= impact.invMass > 0.0f;
			if ( otherBody ) {
				c.otherBacked = otherBody->EnhancedBackedAlong( infos[i].normal, impact.velocity );
			}
			if ( impact.invMass > 0.0f && !c.otherSleeping ) {
				if ( otherBody ) {
					const float up = -( infos[i].normal * gravityNormal );
					if ( ( up < -0.3f || ( up <= 0.3f && self->entityNumber > other->entityNumber ) ) && otherSolvesUs ) {
						owned[i] = false;
					}
					if ( otherBody->enhancedQuietFrames < islandRestFrames ) {
						neighbourSettling = true;
					}
				} else {
					neighbourSettling = true;
				}
			}
		}
	}
	out.neighbourSettling = neighbourSettling;

	out.allCount = count;
	memcpy( out.all, solve, sizeof( solve[0] ) * count );
	memcpy( out.allInfos, infos, sizeof( infos[0] ) * count );
	{
		bool keep[RB_CONTACTS_MAX];
		OpenQ4Physics::MarkLeadingContacts( solve, count, 1.0f, [infos]( int a, int b ) {
			return infos[a].entityNum == infos[b].entityNum && infos[a].id == infos[b].id;
		}, keep );
		int kept = 0;
		for ( int i = 0; i < count; i++ ) {
			if ( keep[i] && owned[i] ) {
				solve[kept] = solve[i];
				infos[kept] = infos[i];
				ages[kept] = ages[i];
				anchors[kept] = anchors[i];
				types[kept] = types[i];
				features[kept] = features[i];
				kept++;
			}
		}
		count = kept;
	}
	out.count = count;

	{
		bool taken[ENHANCED_CACHE_SIZE];
		memset( taken, 0, sizeof( taken ) );
		for ( int i = 0; i < count; i++ ) {
			OpenQ4Physics::contactKey_t key;
			key.point = solve[i].point;
			key.normal = solve[i].normal;
			key.entityNum = infos[i].entityNum;
			key.id = infos[i].id;
			key.body = 0;
			const int match = OpenQ4Physics::MatchCachedContact( key, enhancedCache, enhancedNumCached, RB_CONTACT_MERGE_EPSILON );
			if ( match >= 0 && !taken[match] ) {
				taken[match] = true;
				memcpy( solve[i].impulse, enhancedCache[match].impulse, sizeof( solve[i].impulse ) );
			}
			solve[i].newContact = match < 0 && ages[i] == 0;
		}
	}

	// ---- 3. solve ----
	OpenQ4Physics::rigidSolverSettings_t settings;
	settings.timeStep = timeStep;
	settings.iterations = idMath::ClampInt( 1, 64, rb_enhancedIterations.GetInteger() );
	settings.friction = idMath::ClampFloat( 0.05f, 1.2f, contactFriction * rb_enhancedFrictionScale.GetFloat() );
	settings.rollingFriction = rb_enhancedRollingFriction.GetFloat();
	settings.spinningFriction = rb_enhancedSpinningFriction.GetFloat();
	settings.restitution = idMath::ClampFloat( 0.0f, 1.0f, bouncyness );
	settings.bounceThreshold = Max( 2.0f * STOP_SPEED, 2.0f * gravityVector.Length() * timeStep );
	settings.slop = 0.1f;
	settings.recoveryRate = 0.4f;
	settings.maxRecoverySpeed = 40.0f;
	settings.deepPenetration = 4.0f;
	settings.warmStart = 0.85f;
	settings.restGap = 0.5f * settings.slop;
	settings.impactFriction = idMath::ClampFloat( 0.0f, 1.0f, rb_enhancedImpactFrictionScale.GetFloat() );
	settings.bounceResting = rb_enhancedBounceResting.GetBool() && !touchesMoving;

	OpenQ4Physics::rigidBody_t body;
	body.invMass = inverseMass;
	body.invInertia = solverInvInertia;
	body.centerOfMass = OpenQ4Physics::Vec3( centerOfMassWorld.ToFloatPtr() );
	body.linearVelocity = OpenQ4Physics::Vec3( linearVelocity.ToFloatPtr() );
	body.angularVelocity = OpenQ4Physics::Vec3( angularVelocity.ToFloatPtr() );
	OpenQ4Physics::SolveRigidContacts( body, solve, count, settings );

	{
		const float work = Max( 0.0f, timeStep * ( ( mass * gravityVector + force ) * out.forceWorkVelocity + torque * out.preSolveAngularVelocity ) );
		const OpenQ4Physics::Vec3 momentum = OpenQ4Physics::AngularMomentumFor( solverInvInertia, body.angularVelocity );
		const float energyAfter = 0.5f * mass * body.linearVelocity.LengthSqr() + 0.5f * body.angularVelocity.Dot( momentum );
		const float given = OpenQ4Physics::OtherBodiesEnergyChange( solve, count );
		const float scale = OpenQ4Physics::EnergyScale( energyAfter, energyBefore + work - given + 1e-3f * ( energyBefore + 1.0f ) );
		if ( scale < 1.0f ) {
			body.linearVelocity *= scale;
			body.angularVelocity *= scale;
			out.energyClamps++;
		}
	}
	linearVelocity.Set( body.linearVelocity.x, body.linearVelocity.y, body.linearVelocity.z );
	angularVelocity.Set( body.angularVelocity.x, body.angularVelocity.y, body.angularVelocity.z );
	out.linearVelocity = linearVelocity;
	out.angularVelocity = angularVelocity;

	// ---- 4. move: translate up to the time of impact, sweep large rotations ----
	float fraction = OpenQ4Physics::MotionFraction( body, out.all, out.allCount, timeStep, settings.slop );
	const idVec3 pseudoLinear( body.pseudoLinear.x, body.pseudoLinear.y, body.pseudoLinear.z );
	const idVec3 pseudoAngular( body.pseudoAngular.x, body.pseudoAngular.y, body.pseudoAngular.z );
	idVec3 translation = ( timeStep * fraction ) * ( linearVelocity + pseudoLinear );
	if ( numSwept >= RB_CONTACTS_MAX && translation.LengthSqr() > Square( 0.01f ) ) {
		trace_t path;
		out.sweptCounter++;
		if ( clientOwnerPass != NULL && clipWorld != NULL ) {
			clipWorld->Translation( path, current.i.position, current.i.position + translation, clipModel, current.i.orientation,
									RigidBodyClipMask( clipMask ), self, clientOwnerPass );
		} else {
			gameLocal.Translation( self, path, current.i.position, current.i.position + translation, clipModel, current.i.orientation,
									RigidBodyClipMask( clipMask ), self );
		}
		if ( path.fraction < 1.0f ) {
			translation *= path.fraction;
			fraction *= path.fraction;
		}
	}
	idVec3 newCenter = centerOfMassWorld + translation;

	idVec3 spin = angularVelocity + pseudoAngular;
	const float spinSpeed = spin.Normalize();
	idMat3 newOrientation = current.i.orientation;
	trace_t rotationCollision;
	memset( &rotationCollision, 0, sizeof( rotationCollision ) );
	bool rotationCollided = false;
	if ( spinSpeed > 1e-6f ) {
		idRotation turn( vec3_origin, spin, -RAD2DEG( spinSpeed * timeStep * fraction ) );
		turn.Normalize180();
		newOrientation = current.i.orientation * turn.ToMat3();
		newOrientation.OrthoNormalizeSelf();
		const float radius = clipModel->GetBounds().GetRadius();
		if ( spinSpeed * timeStep * fraction * radius > rb_enhancedRotationSweep.GetFloat() ) {
			const idVec3 turnedPos = newCenter - centerOfMass * newOrientation;
			const int mask = RigidBodyClipMask( clipMask );
			idClip *clip = gameLocal.GetEntityClipWorld( self );
			if ( clip ) {
				idCollisionModel *worldModel = clip->GetWorldCollisionModel();
				const bool worldBlocked = worldModel != NULL &&
					( !self || self->entityNumber != ENTITYNUM_WORLD ) &&
					clip->ContentsModel( turnedPos, clipModel, newOrientation, mask, worldModel, vec3_origin, mat3_identity ) != 0;

				idClipModel *touching[64];
				idClipModel *blockedModels[64];
				int numBlocked = 0;
				idBounds turnedBounds;
				turnedBounds.FromTransformedBounds( clipModel->GetBounds(), turnedPos, newOrientation );
				const int numTouching = clip->ClipModelsTouchingBounds( turnedBounds, mask, touching, 64 );
				const bool overflowed = numTouching >= 64;
				if ( !overflowed ) {
					idEntity *passOwner = clipModel->GetOwner();
					for ( int t = 0; t < numTouching; t++ ) {
						idClipModel *touch = touching[t];
						if ( !touch || touch->IsRenderModel() || !touch->HasCollisionModel() || ( touch->GetContents() & mask ) == 0 ) {
							continue;
						}
						idEntity *touchEnt = touch->GetEntity();
						if ( !touchEnt || touchEnt == self || ( passOwner && touchEnt == passOwner ) ) {
							continue;
						}
						if ( idEntity *touchOwner = touch->GetOwner() ) {
							if ( touchOwner == self || ( passOwner && touchOwner == passOwner ) ) {
								continue;
							}
						}
						idCollisionModel *touchModel = touch->GetCollisionModel();
						if ( touchModel && clip->ContentsModel( turnedPos, clipModel, newOrientation, mask, touchModel, touch->GetOrigin(), touch->GetAxis() ) != 0 ) {
							blockedModels[numBlocked++] = touch;
						}
					}
				}

				if ( overflowed || worldBlocked || numBlocked > 0 ) {
					idMat3 axis;
					TransposeMultiply( current.i.orientation, newOrientation, axis );
					idRotation rotation = axis.ToRotation();
					rotation.SetOrigin( newCenter );
					const idVec3 start = newCenter - centerOfMass * current.i.orientation;
					out.sweptCounter++;
					if ( overflowed ) {
						const bool rotHit = ( clientOwnerPass != NULL )
							? clip->Rotation( rotationCollision, start, rotation, clipModel, current.i.orientation, mask, self, clientOwnerPass )
							: gameLocal.Rotation( self, rotationCollision, start, rotation, clipModel, current.i.orientation, mask, self );
						if ( rotHit ) {
							rotationCollided = true;
							newOrientation = rotationCollision.endAxis;
							newCenter = rotationCollision.endpos + centerOfMass * newOrientation;
						}
					} else {
						memset( &rotationCollision, 0, sizeof( rotationCollision ) );
						rotationCollision.fraction = 1.0f;
						rotationCollision.endpos = turnedPos;
						rotationCollision.endAxis = newOrientation;
						if ( worldBlocked ) {
							clip->RotationModel( rotationCollision, start, rotation, clipModel, current.i.orientation, mask, worldModel, vec3_origin, mat3_identity );
							rotationCollision.c.entityNum = rotationCollision.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
						}
						idClipModel *sweepList[64];
						idBounds rotBounds;
						rotBounds.FromBoundsRotation( clipModel->GetBounds(), start, current.i.orientation, rotation );
						const int numSweep = clip->ClipModelsTouchingBounds( rotBounds, mask, sweepList, 64 );
						if ( numSweep >= 64 ) {
							const bool rotHit = ( clientOwnerPass != NULL )
								? clip->Rotation( rotationCollision, start, rotation, clipModel, current.i.orientation, mask, self, clientOwnerPass )
								: gameLocal.Rotation( self, rotationCollision, start, rotation, clipModel, current.i.orientation, mask, self );
							if ( rotHit ) {
								rotationCollided = true;
								newOrientation = rotationCollision.endAxis;
								newCenter = rotationCollision.endpos + centerOfMass * newOrientation;
							}
						} else {
							idEntity *passOwner = clipModel->GetOwner();
							for ( int s = 0; s < numSweep && rotationCollision.fraction > 0.0f; s++ ) {
								idClipModel *touch = sweepList[s];
								if ( !touch || touch->IsRenderModel() || !touch->HasCollisionModel() || ( touch->GetContents() & mask ) == 0 ) {
									continue;
								}
								idEntity *touchEnt = touch->GetEntity();
								if ( !touchEnt || touchEnt == self || ( passOwner && touchEnt == passOwner ) ) {
									continue;
								}
								if ( idEntity *touchOwner = touch->GetOwner() ) {
									if ( touchOwner == self || ( passOwner && touchOwner == passOwner ) ) {
										continue;
									}
								}
								if ( !touch->IsTraceModel() ) {
									bool isBlockedStatic = false;
									for ( int b = 0; b < numBlocked; b++ ) {
										if ( blockedModels[b] == touch ) {
											isBlockedStatic = true;
											break;
										}
									}
									if ( !isBlockedStatic ) {
										continue;
									}
								}
								idCollisionModel *touchModel = touch->GetCollisionModel();
								if ( !touchModel ) {
									continue;
								}
								trace_t trace;
								clip->RotationModel( trace, start, rotation, clipModel, current.i.orientation, mask, touchModel, touch->GetOrigin(), touch->GetAxis() );
								if ( trace.fraction < rotationCollision.fraction ) {
									rotationCollision = trace;
									rotationCollision.c.entityNum = touchEnt->entityNumber;
									rotationCollision.c.id = touch->GetId();
								}
							}
							if ( rotationCollision.fraction < 1.0f ) {
								rotationCollided = true;
								newOrientation = rotationCollision.endAxis;
								newCenter = rotationCollision.endpos + centerOfMass * newOrientation;
							}
						}
					}
				}
			}
		}
	}

	out.fraction = fraction;
	out.spinSpeed = spinSpeed;
	out.newCenter = newCenter;
	out.newOrientation = newOrientation;
	out.rotationCollision = rotationCollision;
	out.rotationCollided = rotationCollided;
	out.finite = EnhancedIsFinite( newCenter ) && EnhancedIsFinite( newOrientation ) &&
				 EnhancedIsFinite( linearVelocity ) && EnhancedIsFinite( angularVelocity );
}

/*
================
idPhysics_RigidBody::CommitEnhancedStep

  Deterministic main-thread commit: flushes telemetry, updates clip links,
  delivers impulses/callbacks, updates persistent manifold and sleep state.
================
*/
bool idPhysics_RigidBody::CommitEnhancedStep( int timeStepMSec, int endTimeMSec, const rbEnhancedParallelResult_s &res ) {
	(void)timeStepMSec;
	(void)endTimeMSec;
	const float timeStep = res.timeStep;
	current.lastTimeStep = timeStep;

	OpenQ4Physics::Telemetry &telemetry = OpenQ4Physics::GetTelemetry();
	if ( res.energyClamps > 0 ) {
		telemetry.NoteCounter( OpenQ4Physics::COUNTER_ENERGY_CLAMPS, res.energyClamps );
	}
	if ( res.sweptCounter > 0 ) {
		telemetry.NoteCounter( OpenQ4Physics::COUNTER_SWEPT, res.sweptCounter );
	}

	if ( !res.finite ) {
		current.i = res.startState;
		clipModel->Link( self, clipModel->GetId(), current.i.position, current.i.orientation );
		gameLocal.Warning( "enhanced rigid body step was not finite for entity '%s' type '%s' at (%s); put to rest",
					self->name.c_str(), self->GetType()->classname, current.i.position.ToString( 0 ) );
		ResetEnhancedState();
		current.pushVelocity.Zero();
		current.externalForce.Zero();
		current.externalTorque.Zero();
		Rest();
		return false;
	}

	const idVec3 oldPosition = current.i.position;
	const idMat3 oldOrientation = current.i.orientation;
	const idVec3 &linearVelocity = res.linearVelocity;
	const idVec3 &angularVelocity = res.angularVelocity;
	const idVec3 &newCenter = res.newCenter;
	const idMat3 &newOrientation = res.newOrientation;
	const idVec3 &centerOfMassWorld = res.centerOfMassWorld;
	const float movedSpeed = ( newCenter - centerOfMassWorld ).Length() / timeStep;
	const float turnedSpeed = res.spinSpeed * res.fraction;

	current.i.orientation = newOrientation;
	current.i.position = newCenter - centerOfMass * newOrientation;
	current.i.linearMomentum = mass * linearVelocity;
	if ( angularVelocity.LengthSqr() == 0.0f ) {
		current.i.angularMomentum.Zero();
	} else {
		const idMat3 newInvInertiaWorld = ( newOrientation == oldOrientation )
			? res.invInertiaWorld
			: RigidBodyInverseWorldInertiaTensor( newOrientation, inverseInertiaTensor );
		const OpenQ4Physics::Vec3 momentum = OpenQ4Physics::AngularMomentumFor( OpenQ4Physics::Mat3( newInvInertiaWorld.ToFloatPtr() ),
																			OpenQ4Physics::Vec3( angularVelocity.ToFloatPtr() ) );
		current.i.angularMomentum.Set( momentum.x, momentum.y, momentum.z );
	}

	clipModel->Link( self, clipModel->GetId(), current.i.position, current.i.orientation );

	DebugDraw();

	// ---- reactions, impact callbacks, contact bookkeeping ----
	const int count = res.count;
	const OpenQ4Physics::rigidContact_t *solve = res.solve;
	const contactInfo_t *infos = res.infos;
	bool supported = false;
	float supportImpulse = 0.0f;
	float strongestImpact = 0.0f;
	int strongest = -1;
	for ( int i = 0; i < count; i++ ) {
		const OpenQ4Physics::rigidContact_t &c = solve[i];
		const float up = -( infos[i].normal * gravityNormal );
		if ( c.impulse[0] > 0.0f && up > 0.7f ) {
			supported = true;
		}
		if ( up > 0.0f ) {
			supportImpulse += c.impulse[0] * up;
		}
		if ( c.impactSpeed < strongestImpact ) {
			strongestImpact = c.impactSpeed;
			strongest = i;
		}
		idEntity *other = ( infos[i].entityNum >= 0 && infos[i].entityNum < MAX_GENTITIES ) ? gameLocal.entities[infos[i].entityNum] : NULL;
		if ( !other || other == gameLocal.world || !c.reacts ) {
			continue;
		}
		const OpenQ4Physics::Vec3 J = OpenQ4Physics::ContactImpulse( c );
		const idVec3 impulse( -J.x, -J.y, -J.z );
		other->ApplyImpulse( self, infos[i].id, infos[i].point, impulse );
	}
	if ( supportImpulse > 0.5f * mass * gravityVector.Length() * timeStep ) {
		supported = true;
	}

	bool stoppedByCallback = false;
	if ( strongest >= 0 && strongestImpact < -STOP_SPEED ) {
		trace_t collision;
		memset( &collision, 0, sizeof( collision ) );
		collision.fraction = 0.0f;
		collision.endpos = current.i.position;
		collision.endAxis = current.i.orientation;
		collision.c = infos[strongest];
		const idVec3 r = infos[strongest].point - centerOfMassWorld;
		const idVec3 otherVelocity( solve[strongest].otherVelocity.x, solve[strongest].otherVelocity.y, solve[strongest].otherVelocity.z );
		const idVec3 impactVelocity = res.forceWorkVelocity + res.preSolveAngularVelocity.Cross( r ) - otherVelocity;
		stoppedByCallback = self->Collide( collision, impactVelocity );
	}
	if ( res.rotationCollided && !stoppedByCallback ) {
		idEntity *other = ( res.rotationCollision.c.entityNum >= 0 && res.rotationCollision.c.entityNum < MAX_GENTITIES ) ? gameLocal.entities[res.rotationCollision.c.entityNum] : NULL;
		if ( other && other != gameLocal.world && !other->IsAtRest() ) {
			other->ApplyImpulse( self, res.rotationCollision.c.id, res.rotationCollision.c.point, vec3_origin );
		}
	}

	enhancedNumCached = 0;
	for ( int pass = 0; pass < 2; pass++ ) {
		for ( int i = 0; i < count && enhancedNumCached < ENHANCED_CACHE_SIZE; i++ ) {
			if ( ( solve[i].impulse[0] > 0.0f ) != ( pass == 0 ) ) {
				continue;
			}
			OpenQ4Physics::cachedContact_t &cached = enhancedCache[enhancedNumCached++];
			cached.point = solve[i].point;
			cached.normal = solve[i].normal;
			cached.entityNum = infos[i].entityNum;
			cached.id = infos[i].id;
			cached.body = 0;
			cached.age = res.ages[i];
			cached.type = res.features[i] >= 0 ? res.types[i] : 0;
			cached.feature = res.features[i];
			memcpy( cached.impulse, solve[i].impulse, sizeof( cached.impulse ) );
			StoreEnhancedContactFrame( cached );
			if ( res.ages[i] > 0 ) {
				cached.anchor = OpenQ4Physics::Vec3( res.anchors[i].ToFloatPtr() );
			}
		}
	}
	if ( res.rotationCollided && enhancedNumCached < ENHANCED_CACHE_SIZE ) {
		OpenQ4Physics::cachedContact_t &cached = enhancedCache[enhancedNumCached++];
		memset( &cached, 0, sizeof( cached ) );
		cached.point = OpenQ4Physics::Vec3( res.rotationCollision.c.point.ToFloatPtr() );
		cached.normal = OpenQ4Physics::Vec3( res.rotationCollision.c.normal.ToFloatPtr() );
		cached.entityNum = res.rotationCollision.c.entityNum;
		cached.id = res.rotationCollision.c.id;
		cached.feature = -1;
		StoreEnhancedContactFrame( cached );
	}

	ClearContacts();
	if ( res.allCount > 0 ) {
		enhancedShape_t postShape;
		postShape.Set( clipModel, current.i.position, current.i.orientation );
		for ( int i = 0; i < res.allCount; i++ ) {
			const float gap = postShape.numVertices
				? OpenQ4Physics::PlaneSeparation( postShape.vertices, postShape.numVertices, res.all[i].normal, res.all[i].point )
				: 0.0f;
			if ( gap <= CONTACT_EPSILON * 4.0f ) {
				contacts.Append( res.allInfos[i] );
			}
		}
	}
	AddContactEntitiesForContacts();

	// ---- 5. sleep ----
	OpenQ4Physics::sleepSettings_t sleep;
	sleep.linearSpeed = rb_enhancedSleepSpeed.GetFloat();
	sleep.angularSpeed = rb_enhancedSleepAngularSpeed.GetFloat();
	sleep.quietFrames = Max( 1, rb_enhancedSleepFrames.GetInteger() );
	const float quietLinear = Max( linearVelocity.Length(), movedSpeed );
	const float quietAngular = Max( angularVelocity.Length(), turnedSpeed );
	const int islandRestFrames = rb_enhancedIslandRestFrames.GetInteger();
	bool cameToRest = false;
	if ( quietLinear > sleep.linearSpeed || quietAngular > sleep.angularSpeed ) {
		enhancedUndisturbed = false;
	}
	if ( rb_enhancedDebug.GetString()[0] && self && EnhancedDebugMatches( self->name.c_str(), rb_enhancedDebug.GetString() ) ) {
		gameLocal.Printf( "RB_ENHANCED %s t=%d swept=%d contacts=%d supported=%d v=%.3f w=%.3f quiet=%d undisturbed=%d settling=%d blocked=%d fraction=%.3f pos=%s\n",
			self->name.c_str(), gameLocal.time, res.numSwept, count, supported ? 1 : 0, linearVelocity.Length(), angularVelocity.Length(),
			enhancedQuietFrames, enhancedUndisturbed ? 1 : 0, res.neighbourSettling ? 1 : 0, enhancedEarlyRestBlocked ? 1 : 0, res.fraction, current.i.position.ToString( 2 ) );
		for ( int i = 0; i < count; i++ ) {
			gameLocal.Printf( "  c%d ent=%d n=%s sep=%.3f appr=%.2f impact=%.2f imp=%.3f age=%d type=%d feature=%d shared=%d\n", i, infos[i].entityNum, infos[i].normal.ToString( 2 ),
				solve[i].separation, solve[i].approachSpeed, solve[i].impactSpeed, solve[i].impulse[0], res.ages[i], res.types[i], res.features[i], solve[i].sharesMass ? 2 : ( solve[i].reacts ? 1 : 0 ) );
		}
	}
	if ( stoppedByCallback ) {
		Rest();
		cameToRest = true;
	} else if ( OpenQ4Physics::UpdateSleep( enhancedQuietFrames, quietLinear, quietAngular, supported, sleep ) ) {
		Rest();
		cameToRest = true;
	} else if ( enhancedUndisturbed && rb_enhancedRestTest.GetBool() && supported && TestIfAtRest() ) {
		Rest();
		cameToRest = true;
	} else if ( islandRestFrames > 0 && !enhancedEarlyRestBlocked && enhancedQuietFrames >= islandRestFrames && supported &&
				!res.neighbourSettling && TestIfAtRest() ) {
		Rest();
		cameToRest = true;
	}
	if ( !cameToRest && current.atRest < 0 && enhancedQuietFrames == 0 ) {
		ActivateContactEntities();
	}

	current.pushVelocity.Zero();
	current.lastTimeStep = timeStep;
	current.externalForce.Zero();
	current.externalTorque.Zero();

	if ( IsOutsideWorld() ) {
		gameLocal.Warning( "rigid body moved outside world bounds for entity '%s' type '%s' at (%s)",
					self->name.c_str(), self->GetType()->classname, current.i.position.ToString(0) );
		Rest();
	}

	return current.i.position != oldPosition || current.i.orientation != oldOrientation || !cameToRest;
}

/*
================
idPhysics_RigidBody::EvaluateEnhanced
================
*/
bool idPhysics_RigidBody::EvaluateEnhanced( int timeStepMSec, int endTimeMSec ) {
	parallelLastStepConsumed = false;
	// rest, drop-to-floor placement and zero steps behave exactly as legacy
	if ( current.atRest >= 0 || timeStepMSec <= 0 || dropToFloor ) {
		return EvaluateLegacy( timeStepMSec, endTimeMSec );
	}

	if ( parallelResult != NULL &&
		 parallelPreparedFrame == gameLocal.framenum &&
		 parallelPreparedTimeStepMSec == timeStepMSec &&
		 parallelPreparedGeneration == parallelStateGeneration ) {
		parallelPreparedFrame = -1;
		parallelLastStepConsumed = true;
		return CommitEnhancedStep( timeStepMSec, endTimeMSec, *parallelResult );
	}

	// Prune stale cached contacts against entities whose clip models disappeared or changed
	// (keeping id 0 valid on spline movers that report 0 clip models).
	int keptCached = 0;
	for ( int c = 0; c < enhancedNumCached; c++ ) {
		const OpenQ4Physics::cachedContact_t &cached = enhancedCache[c];
		if ( cached.entityNum >= 0 && cached.entityNum < MAX_GENTITIES ) {
			idEntity *other = gameLocal.entities[cached.entityNum];
			if ( other && other != gameLocal.world && gameLocal.spawnIds[cached.entityNum] == cached.serial ) {
				const idPhysics *otherPhysics = other->GetPhysics();
				if ( !otherPhysics || cached.id < 0 || cached.id >= Max( 1, otherPhysics->GetNumClipModels() ) ||
					 otherPhysics->GetContents( cached.id ) == 0 ) {
					continue;
				}
			}
		}
		if ( keptCached != c ) {
			enhancedCache[keptCached] = cached;
		}
		keptCached++;
	}
	enhancedNumCached = keptCached;

	rbEnhancedParallelResult_s localRes;
	ComputeEnhancedStep( timeStepMSec, localRes );
	return CommitEnhancedStep( timeStepMSec, endTimeMSec, localRes );
}
