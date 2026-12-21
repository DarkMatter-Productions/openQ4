/* openQ4 corrections to names the Awakening's content mistypes; see LICENSES/QUAKE-4-SDK-EULA.rtf. */
#ifndef __AWAKENING_CONTENTREPAIRS_H__
#define __AWAKENING_CONTENTREPAIRS_H__

// The alpha's scripts and definitions name some dialogue keys, sounds and
// joints that do not exist, beside ones that do and plainly are what was meant.
// The engine fails all of these quietly: the line is not spoken, the effect not
// shown, the eyes left at the feet. Each function here maps one such name to
// the surviving one, only in The Awakening's single player, only while the
// written name is still missing, and never by guessing from spelling at run
// time: every pair is listed with its evidence in ContentRepairs.inl and
// docs/dev/awakening-missions.md.

// Adds the dialogue keys a map's script speaks but its speaker lacks.
// Call with the map entity's arguments after its definition's defaults.
void Awakening_RestoreDialogueKeys( idDict &args );

// Gives a vehicle rider the seated pose its on_activate names. Call with the
// map entity's arguments after its definition's defaults.
void Awakening_RestoreActivationPose( idDict &args );

// Replaces a map entity's sound key that names nothing, or a line left over
// from the retail map it was built from. Call wherever the entity's media is
// gathered: its spawn arguments and both precache passes.
void Awakening_CorrectEntitySounds( idDict &args );

// The M04 speakers also need the new samples when restoring an alpha save.
bool Awakening_RepairPrisonAmbience( idDict &args );
bool Awakening_DelayPrisonAmbience( void );
bool Awakening_PrisonEvacuated( const idDict &args );
float Awakening_PrisonCryDiversity( idDict &args, int count, float draw );

// Only the talk cursor can see through a cell's force field.
bool Awakening_PrisonerBehindGrid( const idPlayer *player, const idEntity *prisoner, const trace_t &hit, const idVec3 &end );

// For a line whose sound declaration cannot reach its recording: the lip-sync
// declaration to start it under and the recording to play. False, with both
// left alone, for every other line.
bool Awakening_SpeechNames( const char *speech, const char *&lipSync, const char *&sound );

// The recorded line a stale radio sound name refers to, or the name itself.
const char *Awakening_RecordedLine( const char *sound );

// Extra sound shader flags for Awakening speech (e.g. retail helmet voice
// filtering on helmeted marines whose alpha lines were recorded dry).
int Awakening_SpeechFlags( const idEntity *speaker, const char *speech );

// Extra sound shader flags for Awakening radio chatter (retail radio filtering
// on dry alpha radio lines that were never processed).
int Awakening_RadioFlags( const char *sound );

// What a dialogue key's value speaks: the line itself, or, when the value names
// another of the speaker's dialogue keys (m01's talk replies), that key's line.
const char *Awakening_DialogueValue( const idDict &args, const char *value );

// Chatter for the m01 squad and m04 prisoners, or NULL while the radio
// or a nearby ally is speaking. Every other speaker keeps its chatter.
class idAI;
const char *Awakening_SquadChatter( const idAI *speaker, const char *chatter );

// Characters sharing a prisoner voice share its playback history.
const char *Awakening_PrisonerLine( const idDict &args, const char *prefix );

// The persona keys to copy over an entity's spawn arguments: the persona's
// own, or, for Darnell's and Markswell's while their new voices speak, edited
// holds the speaker's own combat barks in place of retail marine 2's (and
// keeps his own busy replies).
// Call before idEntity::Spawn copies def_persona's keys.
const idDict *Awakening_PersonaArgs( const idDict &args, const idDict &persona, idDict &edited );

// True for a radio line named by a script but declared nowhere. The radio then
// stays silent instead of sounding the engine's missing-sample tone.
bool Awakening_UnwrittenLine( const char *sound );

// The joint a missing joint name plainly meant, or INVALID_JOINT.
jointHandle_t Awakening_IntendedJoint( const idAnimator *animator, const char *name );

// The effect a frame command's fx_ key was written for, when no definition
// using that model supplies the key; otherwise NULL.
const idDecl *Awakening_IntendedEffect( idEntity *ent, const char *key );

// A broken Valkaryne launcher sparks on its muzzle-flash frame.
const idDecl *Awakening_MisfireEffect( idEntity *ent, const char *key, jointHandle_t joint );

// Loads those effects with the map; call while the map's media is precached.
void Awakening_PrecacheContentRepairs( void );

// As above for a frame command's effect. A joint the mesh has no counterpart
// for can be placed from the model's symmetry: jointOffset is then the offset
// from the returned joint, in that joint's space.
jointHandle_t Awakening_IntendedEffectJoint( idEntity *ent, const char *name, idVec3 &jointOffset );

// Clips a model's source exports that its definition never declares, to be
// added after its own. commands is the body of the anim block.
struct awakeningAuthoredAnim_t {
	const char *name;
	const char *file;
	const char *commands;
};
const awakeningAuthoredAnim_t *Awakening_AuthoredAnims( const char *modelDef, int &count );

#endif /* !__AWAKENING_CONTENTREPAIRS_H__ */
