# Awakening M05 and M06 mission audit

Supporting evidence for **Q4-04** in the [roadmap](roadmap.md). The initial
review was on 4 November 2026. The latest scene review was on 19 December 2026.

## Intent and evidence

| Map | Intent inferred from installed scripts and entities |
| --- | --- |
| `m05_bio` | Descend into the processing facility, lose the escort, reach Strauss before the processing line kills him, defeat the Pain Lord, then escort the rescue party to extraction. The boss combines body-health stun thresholds, two captive weak points, processing requests and a timed rescue. |
| `m06_mcc` | Give the rescue consequences: Strauss deciphers the stolen data, the command briefing explains the next offensive, and the player walks through a functioning MCC to Sci-Tech. This quiet interval establishes the spaces that the invasion revisits. |
| `m06_mcc_invasion` | Interrupt the briefing with an attack, defend the MCC from its cannon, escalate from fighters to harvesters and a convoy departure, then retreat through the damaged interior to the speeder launch. Protecting the MCC is a bounded combat objective, not a hidden timer that follows the player into the hangar. |

The references are the user's installed `m05_bio.map`, `m06_mcc.map`,
`m06_mcc_invasion.map`, their `scripts/maps/` files, the Pain Lord and harvester
definitions, and the current vehicle/spawner implementations. Design credit
remains with Raven Software and Ritual Entertainment; Justin Marshall recovered
the alpha. See [upstream credits](../../AGENTS.md#upstream-credits) and
[licensing](../../LICENSING.md). No recovered script, map or artwork is added.

## Corrections

- **Pain Lord phases:** a single heavy hit could cross both thresholds, launch
  two stun callbacks, or kill the boss while entering stun. Damage now stops just
  below the next threshold and fires one callback. A previous weak-point break
  cannot immediately cancel a later stun. Undying actors do not emit stuns for
  damage they rejected.
- **Captive weak points:** an invisible detached captive's collision joints
  could continue draining the surviving captive's shared health, then act as
  invisible body hitboxes after enrage. Those hits now do no damage. A hit that exhausts the whole pool removes both models, once.
  Attachment uses the existing saved surface mask; no save fields are added.
  The last captive's removal uses the authored `stunned_end_rage` recovery.
- **Final processing attempt:** the original third cycle killed Strauss as soon
  as the boss arrived at the console, omitting the first two cycles' wait for the
  work to finish. The final cycle now waits. Interrupting it buys another
  40-second interval before a new attempt, using the line's existing cadence.
  This retry is a deliberate fairness refinement: interruption must not be
  treated as successful processing.
- **Boss encounter cleanup:** light/spawner toggles no longer race across a
  one-second script yield. Death cancels the station approach and processing
  requests, and pending light callbacks cannot restart the combat spawner or
  leave the arena in its warning state.
- **Rescue objective:** the alpha's commented objective calls referred to
  deleted entities. A localized rescue objective now starts with the boss
  fight and completes with victory, before the existing escort objective.
  It uses the existing objective UI and installed Strauss image.
- **MCC continuity.** The original correction removed Mitchell after his
  explicit M05 death. Arrival revision 3 gives his walk to Strauss.
- **Cannon encounter:** the release-intended exit lock is active, entry is
  guarded against repetition, and hull monitoring ends with the defense.
  Hull destruction fails immediately instead of queueing a failure that can
  race victory. It no longer tries to seat the player again on failure.
  Pending wave toggles end before their spawners are removed. The hangar-route
  autosave happens after seat exit and teleport, rather than during transfer.
- **Fighter runs:** the first flyer phase gets 20 seconds instead of the
  explicit two-second unfinished placeholder, allowing its three spawners to
  participate before the harvester escalation. This is a pacing choice, not a
  claim to reproduce a finished alpha encounter. Shared spawn-return variables
  are protected during the short vehicle/driver handshake. Drivers are removed
  when their run finishes, freeing their `max_active=1` spawners for later runs.
  Missing spawn results cannot bind another flight lane's vehicle.
- **Normal callback cancellation (second review):** vehicle and AI callbacks
  start unnamed threads, unlike the diagnostic function-call command used in
  the first encounter probes. The station approach and cannon sequence now
  explicitly name their threads so death/failure can cancel them. The station
  approach also rejects duplicate and post-death calls and checks death after
  each movement wait. This closes a gap in the first cleanup correction.
- **Escape teleporters (second review):** each of the three core monitors claims
  its encounter once. Destroying a core marks it destroyed, stops its rotation
  waiter and removes its enemy spawner before deleting the core or yielding for
  break effects. Repeated callbacks cannot reset a destroyed teleporter or start
  duplicate rotation/health threads.
- **Service-lift lamp (second review):** M05's lamp follows `elevator2`; its
  original binding named a deleted lift and left the light downstairs. The
  correction requires the original lamp name, class and binding.
- **Rescue teleport (second review):** script removal is deferred. The outro
  teleported the player into Dekard's cinematic stand-in in the same frame,
  causing a telefrag before removal. A one-frame wait under the existing black
  fade lets removal finish before the teleport.
- **Flyby projectile ownership (second review):** a surviving fighter bullet
  retained a raw collision-owner pointer after its aircraft was removed. An
  early cannon resave reproduced the missing-object diagnostic. Clip owners now
  track the entity's spawn generation, so removal or reuse of its slot/address
  cannot keep an obsolete collision exemption. SP and MP share this fix; saves
  still write the original object-reference field, and restore reconstructs the
  generation from the already loaded entity table.

### Third review: escort support and incomplete references

The upper freight panel targeted a deleted `func_elevator_1`; the actual
`elevA` is a script-controlled mover. Its gates, squad boarding waits and
50-second ascent establish a one-way escape. The unused panel now matches the
other noninteractive freight panels and has no obsolete target. No return trip
or replacement elevator controller is introduced.

Tak's post-rescue armor-repair stall reproduces from a v2 save. The player stays
at `(1016, 2304, -511.75)`, while Tak turns around `(1149, 2360, -511.75)` and
hits Strauss. Removing Strauss in a disposable diagnostic permits the approach
and armor repair. Idle followers can now use the existing move-aside tactic
when their medic leader physically encounters them. The request preserves
scripted actions, existing movement, combat, tethers and disabled movement.
The move-aside search also lacked its target-distance check: it reported success
with Strauss's current origin as its destination. Candidate goals now require
the requested separation from the avoided entity as well as a valid destination.
The 15-second unreachable-patient watchdog remains in place. SP and MP share
the AI correction; no actor is teleported, made nonsolid or healed remotely.

Four M05 lights now select the installed `lights/p_light1xb` material when the
old misspelling has no declaration. Four small MCC monitors select the existing
Awakening ambient display when their old GUI is absent. Map media precaching
uses the same corrections as spawning. Installation-provided replacements win.
The tactical trooper's misspelled `a4x_tactical` specular texture uses its existing
`q4x_tactical` counterpart; `downsize()` now reports a missing child correctly.
The missing particle-fire image uses the corresponding retail `fire2a` image.
Both image fallbacks retain separate generated cache identities and prefer an
authored replacement. The machinegun Strogg skin uses the matching retail arm
variant when its expansion-only material is absent.

The command-room crash exposes its teleporter before a three-second activation
delay. A fast core kill removed the spawner while the crash thread still planned
to trigger it, terminating that thread with a missing-entity warning. Invasion
v3 checks the destruction flag, surviving core/health and spawner before the late
activation. The regression now treats missing script-event entities as failures.

## M05 revision 3 — 28 November 2026

The user asked for M05 to be scrutinised for bugs and for gaps in what its
developers meant. The three earlier reviews covered the Pain Lord, the rescue,
the medic and the freight lift. This pass cross-checked the rest of the level
in the same way as [M09 revision 5](awakening-missions.md#m09-revision-5--28-november-2026):

- every entity the level and Pain Lord scripts name, against the map;
- every `call`, `script_death`, `script_onclick`, target and door key;
- every entity that waits to be triggered, against whatever can fire it;
- all 71 scripted animations, against the actors' model declarations;
- the writers' line list (`m05_bio_vo.script`), against what the level plays.

It then ran the first half of the level (the descent to the service lift) and
the Viper squad's half (the lift to the bridge) as hidden, input-free scene
probes.

### Fixed

Fresh M05 starts compile `maps/game/m05_bio.openq4-v3.script`. Revisions 1 and
2 are unchanged, and a save keeps the revision it was made with. Each edit must
match the installed script exactly once, or the level keeps its installed
behaviour.

| Defect | Evidence | Repair |
| --- | --- | --- |
| Mitchell can be left behind at the service lift. | He follows the player again only if he rode the lift down. If he misses it, `gotob1` teleports him to the bottom (`REDSHIRT2_NEED_TELEPORT`), but nothing gives him back his leader. In the probe he stood at the foot of the lift for 12 seconds while the player walked away. He did not move again until the Viper meeting moved him by script. | `getGuysOffEl2` gives him the player as leader on both paths; only the line he says after the ride still needs the ride. In the same probe he walked from (-584 1344) to the player at (-320 792). |
| The grunt's entrance has no music. | `throwGuy` comments out `sys.trigger( $gruntintro_speaker )` with the note "WHY DON'T YOU WORK". The speaker waits for that trigger, and its retail stinger (`airdefense_grunt_through_pipes`, `stinger02`) is installed. | The trigger is restored. A sound-enabled probe on OpenAL's null device logs the stinger starting as the grunt appears. |
| Tak's radio guidance to Strauss is silent. | `radioBattle1` starts as the player leaves the service lift and stops at the pre-boss checkpoint. That is the same pattern as `radioBattle2`, Tak's radio lines through the fight. Its body is commented out, because it named retail battle chatter (`vo_6_2_*`). The writers' list holds seven recorded, declared Tak lines for this stretch, and nothing plays them. | `radioBattle1` plays four of them, in their written order and on the developer's timing: 21 to 50 seconds after the lift, then 61 to 90 seconds apart. The lines are "I've got a lock on Strauss", "Keep moving, Dekard. You're getting closer", "You're closing in on him, Dekard" and "Strauss doesn't have much time". Each waits until neither radio is busy and Mitchell and the Viper pair are not speaking. "Straight ahead", "Check the right" and "He's to the left" are left out, because a timer cannot make them true. The choice of lines and the waits are openQ4's. |
| Toalson's persona does not exist. | `redshirt1` names `persona_marine_5_helmet_tech`. Neither the expansion nor retail declares it: only marines 1 and 3 have a helmeted tech persona. He therefore lost marine 5's voice set (pain, death and squad chatter). | A fresh start gives him `persona_marine_5_helmet` and keeps his class's tech helmet through `override_head`. `listSpawnArgs` shows marine 5's chatter keys, and his head entity is still `char_marinehead_helmet_tech`. |

`awakening_content_repairs.py` pins the four repairs. With the content present,
it also checks each one against the installed map and script:

- every anchor matches once;
- `radioBattle1` still has no body, and its start, its stop and Mitchell's
  teleport are still there;
- the stinger speaker still waits for a trigger, has its recording, and nothing
  else plays it;
- each Tak line is Tak's in the writers' list, is recorded, and is unplayed;
- the persona is still missing, and its marine 5 counterpart is present.

Five negative controls were each rejected: the stinger already uncommented, a
body in `radioBattle1`, a Tak line already played, the persona already
corrected, and the persona declared.

### Checked and left alone

- **The Viper tech's death does not block the level.** Stark (`squadx2`) is
  the only one who can unlock the bridge, and nothing makes him undying or
  fails the mission when he dies. Killed before the defence, his body stays.
  The three waves, the debrief trigger, the flamethrower mod, the bridge panel
  and the bridge all still complete. His lines and animations are simply
  skipped.
- **Broken links nothing relies on.** These names are missing from the map:
  - the Viper marine's `enemy` (`monster_q4x_strogg_marine_1`);
  - the first room's third spawn (`monster_strogg_marine_15`; the relay's
    other two spawns still come);
  - the clamp door's `discToggleTrigger_3`, so its disc does not spin;
  - three light targets.

  None of them is on the route, and the content holds nothing to restore.
- **Music.** The Pain Lord's track plays after his death, through the outro.
  Two unused speakers at the room entrance repeat that track and an unused
  "Strauss is taken" cue from an earlier draft. These are the map's choices.
- **Toalson's stand-in** for the shot through the glass says "Hades Squad"
  where Toalson says "Fox Squad". The label can show only in that cut, so it
  is left alone.
- **Items in solid.** Thirty-three pickups sit partly in the floor. They are
  placed that way in the map and can still be collected.
- Locked prison doors that nothing opens are scenery. The debug variables
  (`CUT_THE_CRAP`, `DISABLE_QUICKSAVES`) are off. The `development`
  give-all (`target_give_1`) fires only under `developer`.

### Not placed

Of the 40 recorded lines nothing played, 36 stay unplaced. There is no scene,
speaker or trigger for them, so nothing was invented for them:

- earlier drafts of the Strauss scenes (`mitch_therestrss`, `_dektrystop`,
  `_budge`, `_gethim`, `_needfollw`, `_therestrss2`, `_gotletout`);
- Mitchell's ten combat callouts;
- screaming marines 2 to 6, whose cells have no speakers;
- Strauss's muffled line;
- Darnell's `roomclr`, `evlift` and `ahwhthell`, Tak's `givsec`, Viper 1's
  `incstrgg` and Mitchell's `nothinggd`;
- Tak's three directional lines.

### Validation

The tests ran on Windows x64 OpenGL with the user-supplied alpha content, as
hidden, input-free clients with `developer 1` and `fs_awakeningpath` pointing
at the content. The runtime is `.tmp/runtime/awakening-m05`: hard links of
`.install`'s client, renderers and packs of 28 November 11:12. The baseline
module is the shared Awakening runtime's game module (SHA-256 `654a73ae…`).
The candidate is `builddir` at 14:09 (SHA-256 `1689a9bc…`). Logs are in
`.tmp/awk-m05/runs/<probe>`.

| Probe | Result |
| --- | --- |
| `half1`, `half1b` (baseline) | From the descent through the slimes, the generator, the throw, the scanner, the slow door and the lift setup, with enemies killed by name: no script-event errors, and Toalson and Mitchell reach their marks. In `half1` the probe stood the player in the doorway the two marines path through. Their scripted moves failed, and `half1b` repeated the run with the player clear of it. |
| `half2a_base`, `half2b` | The lift fallback, the Viper meeting, the storage room, the three waves, the debrief and the bridge. Baseline: Mitchell stays at the lift. Candidate: "mission corrections v3", he follows, and the radio fires at 33, 125 and 198 seconds after the lift, between the Viper call at 18 seconds and the defence. The bridge panel shows and the bridge extends. |
| `half2kb_base` | The same run with Stark killed before the defence: the level completes it as described above. |
| `stinger` (sound on the null device) | The stinger starts at the throw, `vo_tak_gotalok` plays on the radio channel, and Toalson's persona and head are as described. |
| `save_v2`, `load_v2`, `save_v3`, `load_v3` | A save made with the baseline module restores with the candidate in a fresh process, recompiles `m05_bio.openq4-v2.script` and resaves. A save made with the candidate restores, recompiles `m05_bio.openq4-v3.script` and resaves. Both restores bring back the level's eleven light threads and Mitchell unchanged. |

Limits. Console triggers and kills stood in for walking and fighting, and the
probe placed the player near each scene. No route was played with player
movement. The radio waits were checked only against the scenes the probes
staged, and the lines have not been heard.

## M05 revision 4 — 30 November 2026

The user asked for Mitchell's unused bio-processing barks to play in his
fighting, in his new voice. Eleven of revision 3's
[unplaced lines](#not-placed) now play; the others stay unplaced for the
reasons given there.

- **His callouts and fight chatter** are spawn keys, not script:
  `awakeningDialogueKeys` gives `$redshirt2` retail's new-enemy keys
  (`lipsync_enemy_default1`, `_left1`, `_right1`, `_back1`, `_back2`) and
  combat chatter (`lipsync_chatter_combat1` to `4`, with a 25-second
  `chatter_rate_combat`), each set from one of his own recorded keys. The nine
  lines and the keys are listed in
  [Mitchell's combat callouts](voice-generation-breakdown.md#mitchells-combat-callouts-m05).
  They apply to existing saves only from a fresh map start, since a save
  keeps its spawn keys.
- **Two lines at their scenes.** Fresh M05 starts compile
  `maps/game/m05_bio.openq4-v4.script`: revision 3 and two edits
  (`awakeningBioV4`). Off the service lift, Mitchell follows "What have they
  done? How can the Strogg do this?" with "Nothing good happens to humans in
  this place.", next in the writers' list, as he sets off after the player.
  In the storage room he says "Check the door." a second before the first
  wave's door opens; Burleson's "Die Strogg!" keeps its three seconds. A v1
  to v3 save keeps its revision.

`awakening_content_repairs.py` pins the rows, the rate, the readers in
`AI_Announcements.cpp` and `AI.cpp`, and both edits. With the content present
it checks that each combat row's line is one the script never speaks, that
the wave anchor matches once and Mitchell is still left in the storage room,
and that both scene lines are his in the writers' list, in its order,
recorded, keyed on him and unplayed.

Validation used the same hidden, soundless runtime as the callouts
([evidence](voice-generation-breakdown.md#mitchells-combat-callouts-m05)):

| Probe | Result |
| --- | --- |
| `v4` | "Mission corrections v4". The lift and storage functions, called from the console: "Nothing good happens to humans in this place." follows "What have they done?" by 2.9 s; "Check the door." plays 1 s into the first wave, and "Die Strogg!" 2.1 s after it. |
| `storage` | Walked by console from the lift to the storage room, its defenders left alive: once they fell, the level started the first wave itself and Mitchell said "Check the door." |
| `save_v3`, `load_v3` | A save made with the game module before this change (revision 3) restores with the candidate in a fresh process, recompiles `m05_bio.openq4-v3.script` with its eleven light threads, and resaves. |
| `save_v4`, `load_v4` | A fresh revision 4 save restores, recompiles `m05_bio.openq4-v4.script`, keeps Mitchell's callout keys and their rate, and resaves. |

## Bio-Processing prisoners

Six conveyor passengers and four Pain Lord captives use the five living
prisoner looks. They keep their Bio-Processing class, pod bindings and
`floating_tube` animation. Both Strauss actors keep their own models. The
map has no separate dead marine props. The three crucified figures belong
to animated machines.

Five speakers now draw from different sets of six calls, with a quieter
mix and pauses between cries. The elevator keeps both scripted recordings.
The [voice register](awakening-missing-voice-lines.md) lists the three
substitutes for the Pain Lord's missing screams.

A Windows x64 Vulkan run on 21 December 2026 checked the ten bindings,
two instances of each living skin, the floating poses and Strauss in pod 4.
The sound log showed playback from all five banks and three distinct
procedure takes. The original missing filenames still warn during precache.
A separate client restored the save and resumed the speaker timers with
game time running. The test used OpenAL's null driver, so it verified
playback events and left the final mix for listening in game.

## M05 revision 5

The 19 December 2026 review covered the recovered `m05_bio.map`, both mission
scripts (`m05_bio` and `m05_painlord`), the writers' `m05_bio_vo.script` and
the installed actor, animation and sound declarations. The map has 3,230
named entities, including 92 marine and monster placements. The scripts
define 104 functions. All 56 map callbacks, counting the world entry and
the Pain Lord's six AI hooks, resolve in their respective namespaces.
The only script references outside the map are the player and null entity.
The audit also checked 64 scripted AI animation calls and 81 speech calls.

### Scene changes

| Scene | Recovered evidence and repair |
| --- | --- |
| First ambush | The two slimy transfers feed a two-death counter. Its delayed relay names three reinforcements but lacks `monster_strogg_marine_15`. Spawn that class and name hidden before the relay resolves its targets. The exact position is lost. The lower walk 360 units along the corridor from the retch is an openQ4 staging choice. |
| Glass corridor | On a fast approach Toalson could keep directing the player from behind the glass after falling through it. Stop his parallel directions at the handoff and keep the double in Fox Squad. The prone double no longer takes a second death. |
| Viper Squad | Burleson now targets the tactical on his own trigger, which already targets him. The map had kept an obsolete opponent name. The earlier death probe showed that a dead tech could silently unlock the bridge and upgrade the weapon. Give the pair Toalson's temporary survival protection through the handoff, then release it. |
| Registration and both conveyors | Mitchell's two name triggers coincide with the transport windows. Both lines refer to Strauss but all six passengers were generic marines. The registration animation repeats after 288 frame intervals at 24 fps, replaying Strauss's entrance before his old 22-second removal. Use one pass, then put the same actor in the incoming visible pod at each callout. The original passenger returns on the next circuit. This staging is inferred from the sightlines, callouts and the writers' order. |
| CAT scanners | A one-shot trigger animation ran out after 2.375 seconds. Both tacticals then stood inside their tables. Hold the installed loop until the separate get-up trigger releases them two seconds apart. |
| Pain Lord | Aim the close-up at Mitchell's speaking mark. The two machine brushes still wearing the pink editor grid use the adjacent pod trim. Play Strauss's recorded muffled call six seconds into the first 40-second interval. Release any pod still attached to the rotating arm when victory cancels the line. |
| Evacuation | The writers place Darnell's boarding order after Tak thanks Strauss. Play it when all four marines finish boarding, without delaying the player trigger. |

The service-lift scientist and retch initially look unconnected because
neither has a map activation target. Their scripted loops wake both actors.
The second scientist, stream protector, rising sentries, storage-room plate
drop, three defence waves, freight pursuers and evacuation marine retain
their original triggers. Two stale light links and the locked scenery door's
missing disc relay have no surviving scene to reconnect. No new route or
unplaced combat or rescue dialogue was added for those links.

### Verification

Windows x64 SP tests used the staged Vulkan client, the installed retail
archives and the recovered expansion. These were directed gameplay probes
with console positioning, trigger calls and controlled damage. They do not
constitute a continuous manual playthrough. The earlier revision 4 save
recompiled its original script and resaved. The `bio-scenes` case in
`tools/tests/awakening_m05_m06_runtime.py` passed both from a fresh map and
with its `phase.save` loaded in a separate client. It checks the reinforcement,
scanner poses, staggered rise, registration, both conveyor bindings and final
release. `tools/tests/awakening_content_repairs.py --require-content` checks
the recovered links, actors, script anchors, animation and speech keys.

Separate sound-enabled probes verified the handoffs at the glass and bridge,
the Pain Lord's entrance and rescue, and Darnell's boarding order. A kill
during the arm's first rotation left pod 1 bound in revision 4. Revision 5
returned it unbound to the same authored exit mark. The freight lift reached
Z 3008 with all four escorts alive. From the upper landing save the exit
trigger played Vansen's call once, started the MCC landing sequence and
wrote the `game/m06_mcc` autosave.

## MCC arrival revision 3 and Invasion revision 4

The December review compared the recovered maps and mission scripts with
`def/levels/m06_mcc.def`, the Bio-Processing extraction dialogue, the
installed animations and voice samples, and the retail `mcc_1` and `mcc_2`
scripts that still supply eight callbacks.

| Recovered content | MCC | MCC Invasion |
| --- | ---: | ---: |
| Named entities | 2,636 | 2,039 |
| Character and monster placements | 81 | 40 |
| Script functions | 76 | 67 |
| Namespaced callbacks including world entry | 54 | 31 |
| Direct scripted AI animation calls | 110 | 23 |
| Direct speech calls outside the orphan Tarrant function | 80 | 32 |

`tools/tests/awakening_content_repairs.py --require-content` checks the
script anchors, actor classes, named references, callbacks, trigger poses,
dialogue keys and samples. The five fighter routes also resolve their
35 dynamically named spawners, movers, splines, speakers and start marks.
The original maps have 32 and 128 dangling target or binding references
respectively. These include discarded retail intro and convoy relays,
lights in unused influence groups and medical staff in the closed section
of the invaded ship. No surviving M06 script sends the player to meet
those staff. The unused Tarrant function has no caller, actor or destination.
The spare chair has a retail Kane animation for a different model. Kane's
live Awakening scene is in the medical bay.

### MCC arrival

The fifth landing actor is an inference. The alpha still assigns
`introwalk_1` to Mitchell, but M05 reports his death and evacuates Strauss
with Dekard, Tak, Darnell and Navajas. The technician uses the same persona
and unarmed role as the rescued actor. His placement, destination and
departure match the original fifth walker. The briefing uses the two
Strauss body and chair takes together, with the close-ups aimed at his
leaning position. Both return to idle at the camera cuts.

Morris stopped about 37 units from his mark and walked in place until
the 30-second movement timeout. A 40-unit arrival tolerance lets him turn
and settle beside the table. The medical camera now holds until Dekard's
double has retired. Starting the reinforcement column twice in the same
trigger interval previously counted the same marines twice and left the
player barrier up. The column now starts once.

### MCC Invasion

The Sci-Tech alarm, three hatch climbs and hangar briefing each admit one
start. The second hatch checks the guard and console operator before
starting. The hangar normally stages its personnel through
`trig_explosion_3`. When that volume was missed, the camera cut to empty
floor while Tak and Markswell spoke. The briefing now wakes any still
hidden members of that group, including Morgan and Naymushin, without
restarting active characters. The player returns to Dekard's mark after
his double is gone. The two lab chairs, four moving monitor lights and
the second light on the bike lift follow their surviving map parents.

### MCC verification

The staged Windows x64 Vulkan SP client ran the `arrival` and `speeder`
cases in `tools/tests/awakening_m05_m06_runtime.py`. Sound-enabled probes
also checked both Strauss close-ups, the return of Morris and Cortez,
the salutes, Kane and Yoshida, the doctors, Cloud's escort, the officer
conversation, the column clearing its barrier, the mess and news area,
and the Sci-Tech exit relay loading Invasion.

The Invasion probes covered the Sci-Tech conversation and attack, all
three hatch departures, the two corridor guards, vehicle entry, both
harvesters, Belica's weapon handoff and the trip back through the damaged
ship. A post-defence save resumed through the command-room attack, door
repair, gladiator pull, thrown crate, Darnell and Navajas, and hangar
briefing. With the approach explosion skipped, all four hangar crew were
visible. A separate run waited for the last spoken order, verified player
control and the unlocked bike, then boarded and reached `game/m07_race`.
The teleporter case destroyed all three cores and verified their broken
models, spawner cleanup and thread shutdown. Destroying the hull during
the defence failed the mission and blocked a subsequent save. An arrival v2 checkpoint
after the briefing and an Invasion v3 checkpoint in the locked cannon
both recompiled their original scripts, resumed and saved again.
These were directed runs with console positioning, scripted triggers
and controlled damage. They leave uninterrupted player traversal open.

## Save and campaign boundaries

Fresh starts compile corrected copies of the installed scripts into private
`oq4_m05`, `oq4_m05_painlord`, `oq4_m06` and `oq4_m06b` namespaces, using
versioned virtual map-script names. Only callbacks in that fresh map are
redirected. The default program and legacy save statement layout stay intact.
The harvester's installed animation frame callback deliberately keeps its
original `m06b::TURRET_DEAD` flag; the corrected encounter waits for that flag.

Saved corrected programs recompile the same virtual version, regardless of the
fresh-start toggle. Fresh starts use v5 for M05, v4 for MCC Invasion and v3 for MCC arrival.
Earlier generated scripts retain their statement layouts. If a new edit
no longer matches, the loader tries that map's previous revision. Unrecognised
source, a changed world callback, or a mapper's map sidecar leave the original
mission in control. Missing source on a corrected
save fails its load instead of substituting a different suspended program.

Restart these maps to adopt script changes. `g_awakeningM05M06 0` selects original
scripts on a fresh start for comparison; it does not disable Pain Lord AI fixes.
Retail and multiplayer receive no mission-script substitution. The payload
format is unchanged. The third review leaves both v1 and v2 script statements
unchanged. AI improvements apply to existing saves; restart a map to adopt its
corrected entity panels, lights and monitor assignments. Restart each MCC map
to adopt its new scenes, and M05 to adopt its revision 3
(Mitchell after the lift, the stinger, Tak's radio and Toalson's persona) and
revision 4 (Mitchell's callouts and his two scene lines), along with the
revision 5 scenes above.

## Validation

`tools/tests/awakening_status_behavior.py` executes extracted production methods:
136 checks cover the new thresholds, both hit orders, removed weak points,
overkill, processing completion/interruption and normal/rage recovery, alongside
the existing status and targeting controls.

`tools/tests/awakening_m05_m06_runtime.py` uses the staged SP client, hidden and
windowed, with input disabled and isolated `.tmp/awakening-m05-m06/` profiles.
It starts existing mission functions, applies engine damage commands, reads
entity/vehicle state, saves and restores in fresh processes, and captures only
through the engine screenshot command. Reports retain binary identity and exact
launch arguments. Windows x64 `debugoptimized` builds and staging pass using
`tools/build/meson_setup.ps1`; the gameplay/CI contracts and repository path
portability checks pass. All twelve shipped language tables contain the rescue
title and hint. The nine audited installed input files retain their hashes.

Evidence is under `.tmp/awakening-m05-m06/` in the task checkout:

| Probe | Evidence and observed outcome |
| --- | --- |
| Fresh M05 boss | `boss-final/report.json`: first stun at 5333 HP, second at 2666, rescue objective present, boss dead and Strauss alive/visible, then escort objective; processing thread removed. |
| Restored M05 boss | `boss-qualified/report.json`: resume a stun in a fresh process, destroy both captives, verify hits on their removed joints leave body health unchanged, finish the rescue and resave. |
| Uninterrupted processing | `processing/verification.json`: all three console animations complete before Strauss dies; the failure returns to the menu and no new save is written. The original report expected the failed map to remain loaded; the completed log was re-evaluated with the correct menu expectation. |
| MCC arrival | `arrival/report.json`: introduction completes and Mitchell's stale arrival actor is absent. |
| Cannon defense | `defense/report.json`: seated weapon fires, combat exit is refused, both harvester stages finish, player exits at the interior teleport and the hull-monitor thread ends. |
| Restored defense, Vulkan | `defense-vulkan/report.json`: the OpenGL cannon save resumes, completes, and survives actual hull destruction (`health=-999`) after victory; final save succeeds. |
| Hull failure | `failure/report.json`: restore the cannon phase, destroy the hull, and verify the mission refuses a new save. |
| Speeder handoff | `speeder/report.json`: board the unlocked bike, save aboard it, lower the hangar platform and enter `m07_race`; engine capture and save complete there. |
| Original-script save | `legacy/report.json` and `legacy-restore/report.json`: create a checkpoint with fresh-start corrections disabled, then restore/resave with the default enabled. |

Engine captures of the rescue, arrival, cannon, interior exit and M07 handoff
were inspected. These are functional encounter checks with scripted damage and
god mode, not difficulty or aiming evaluations. Native checks additionally cover
both weak-point hit orders and processing interruption/recovery. The final
processing retry has source and native-state coverage; a player-driven last-second
interruption is not qualified by the unattended processing probe.

### Second review

Evidence is under `.tmp/awakening-m05-m06-round2/`. The collision-owner
regression executes the same extracted production methods from both SP and MP:
`tools/tests/clip_owner_behavior.py` passes 12 checks covering deletion, copied
clips, slot/address reuse, explicit reassignment, restore ordering and high-bit
spawn generations. Both ordinary CI workflows run it.
The SP and MP restore-resource executables also pass their immediate-fixup and
interrupted-allocation checks.

| Probe | Evidence and observed outcome |
| --- | --- |
| Early cannon save | `cannon-owner-diagnostic/` identifies the old warning as the collision owner of `projectile_q4x_strogg_fighter_bullet`. After the fix, `cannon-resave/report.json` restores the same v1 checkpoint and resaves at 13.6 seconds with the cannon occupied and locked, without a missing-object diagnostic. |
| Three escape teleporters | `teleporters-final/report.json`: all cores and enemy spawners are removed, broken models show, repeated monitor calls are harmless and no rotation/health threads survive. |
| Active-core restore | `teleporters-restored/report.json`: a fresh process resumes all three active cores, repeats the callbacks and destruction, then resaves cleanly. |
| Destruction-boundary restore | `teleporters-breaking/report.json`: resume the save made one frame after core damage; shutdown completes, callbacks cannot restart it, and another save succeeds. |
| Fresh M05 rescue | `boss-final/report.json`: the station approach starts before the kill but never reaches its console after victory; Strauss survives, the rescue objective completes and the lamp reports `bind=elevator2`. The outro no longer telefrags Dekard's cinematic stand-in. The engine rescue capture was inspected. |
| Cannon failure through vehicle entry | `cannon-failure-final/report.json`: activate `dummyTurret`, verify the named encounter thread is waiting, destroy the hull, verify the encounter/wave threads are cancelled and saving is refused. |
| Cannon victory through vehicle entry | `cannon-defense/report.json`: enter through the vehicle callback, fire, verify the combat exit lock, finish both harvester stages, exit inside the MCC, destroy the hull after victory and resave without failing the escape. |
| First-review M05 save | `boss-v1-restored/report.json`: restore the original v1 stun checkpoint, finish both weak-point stages, rescue Strauss and resave with the new collision-owner code. |
| Second-review M05 save | `boss-v2-restored/report.json`: restore the final v2 stun checkpoint in a fresh process, finish the rescue without late processing or a cinematic telefrag, and resave. |
| Fresh MCC arrival | `arrival/report.json`: v2 compiles, the landing finishes without Mitchell's stale double, and the checkpoint saves. |

The earlier exploratory teleporter run exposed suspended mover waiters even
after `killthread`. The final version calls `stopRotating` first, waking the
waiter so cancellation can retire it. Temporary serializer diagnostics used for
the cannon investigation are removed from the final code.
The initial failure probe incorrectly treated registered threads as runnable.
`listThreads` now reports waiting/ready/cancelled state in both modules: a
cancelled timed thread can remain registered until its queued wake-up, especially
while the failed-save modal pauses gameplay. The test checks cancellation state.

### Third review

Evidence is under `.tmp/awakening-m05-m06-round3/`. The native regression
`tools/tests/medic_yield_behavior.py` executes the matching production methods
from SP and MP: 21 checks cover the follower eligibility guards, existing move
preservation, target separation, boundary distance and destination rejection.
Both ordinary CI workflows include the regression. Windows x64 build/staging,
SP/MP restore-resource executables, gameplay/CI contracts, media-fallback
contracts and repository path checks pass.

| Probe | Evidence and observed outcome |
| --- | --- |
| Blocked medic approach | `medic-final/report.json`: restore the post-rescue v2 checkpoint with zero armor; Strauss yields, Tak reaches the player and repairs armor to 100 without a navigation watchdog warning. Strauss, Navajas and Darnell remain alive and visible. |
| Mid-approach restore | `medic-restored/report.json`: restore the save made during the corrected approach in a fresh process; the same repair completes. |
| Fresh M05 rescue/media | `boss-final/report.json`: the full boss/rescue probe passes; all freight panels are noninteractive with no obsolete target, all four lamps name the intended material, and repaired image references no longer default. |
| Freight boarding/ascent | `freight-boarded-final/report.json`: resume the squad's completed boarding checkpoint, enter the platform, and reach the upper floor with the player and all four squad members. The panel remains noninteractive. |
| Mid-ascent restore | `freight-restored-final/report.json`: resume the correctly boarded mid-ride checkpoint in a fresh process; the platform, player and all four squad members reach the upper floor and resave. |
| Fresh MCC invasion, Vulkan | `mcc-v3-final/report.json`: all four monitors load the installed ambient GUI, repaired image references no longer default, and killing all three cores during the command-room activation delay finishes without a missing-entity event. Core/spawner removal, broken models and monitor/rotation shutdown pass. |
| Delayed activation restore, OpenGL | `mcc-v3-restored/report.json`: restore the Vulkan checkpoint before delayed activation, destroy the cores, and resave after clean shutdown with no script-event error. |
| Earlier MCC invasion save | `mcc-v2-restored/report.json`: the pre-existing v2 cannon checkpoint restores with its occupied, locked vehicle and writes another save using the final build. |

The door bypass and all four boarding waits complete in the `freight` and
`freight-final` exploratory logs. Those early probes exposed command-syntax and
view-height mistakes in the harness, not a failed squad route. The final boarding
probe uses an unobstructed player position and checks the player's origin as well
as the platform and squad. The earlier embedded-player restore is excluded from
qualification. The first `mcc-media` run also exposed a late-activation error
missed by the older assertions; it is superseded by `mcc-v3-final`. The native yield search diagnostic likewise showed why requesting
movement alone was insufficient: the old callback accepted its current position.

Engine captures of the repaired medic approach and freight ride were inspected.
`script-version-compat.log` compares the old and current production generators:
all six v1/v2 virtual scripts are byte-for-byte identical, while invasion v3 adds
the late-activation guard. `source-integrity.json` also confirms that all nine
audited installed inputs remain unchanged. The probes use scripted entry
points and checkpoints; they do not replace a complete player-driven traversal.

### Helmeted voice and M05 radio filtering — 21 December 2026

- **Toalson's helmet voice:** PVT Toalson (`redshirt1`, `glassMarine` in M05;
  `tolson_RS` in M04) wears `char_marinehead_helmet_tech` and uses retail
  `persona_marine_5_helmet`'s helmeted combat barks (`sound/vo/ai/marine_5/helmet/*`),
  while his alpha dialogue recordings (`vo_fox5_*`) were dry. `Awakening_SpeechFlags`
  now passes `SSF_RADIO_VOICE` on dry lines spoken by helmeted Awakening marines,
  and the sound system synthesizes a cached derived `|radio` sample using retail
  Quake 4's measured helmet/radio chain (`SoundRadioFilter.h`) without altering
  retail helmet copies or re-voiced tracks.
- **M05 dry radio chatter:** Burleson's distress radio call (`vo_viper1_johnvip`)
  and Toalson's radio alert (`vo_fox5_incom`), along with dry alpha M05 radio
  takes when re-voiced CVars are disabled, now receive `SSF_RADIO_VOICE` via
  `Awakening_RadioFlags` in `idFuncRadioChatter::Event_Activate`. Already-filtered
  lines (`vo_vansen_hannfalsq`, re-voiced `oq4_*` radio takes) are left untouched.
- **Verification:** `SoundRadioFilterTest` (39 checks), `SoundDialogueTest`,
  `awakening_content_repairs.py`, and a live headless `game/m05_bio` probe
  (`s_logSpeech 1`) confirming `|radio` synthesis on Toalson, `glassMarine`,
  `vo_viper1_johnvip` and `vo_fox5_incom`, no double-filtering on retail helmet
  barks or `vo_vansen_hannfalsq`/`oq4_vo_tak_gotalok`, and clean dry fallback
  under `g_awakeningContentRepairs 0`.

## Remaining limits

The alpha still contains missing media and abandoned ancillary callbacks.
M06's unused Tarrant routine references deleted actors;
it is not on the active route and is not resurrected.
Unused teleporter binds still name a deleted static parent; their current
world placements and the tested core-destruction sequence work without it.
Existing item-in-solid, missing animation, duplicate sound and shadow-map
fallback diagnostics remain in the runtime logs. Two remaining missing-image
references originate in retail files: `burn_misc_sm` in the failed-transfer eye
material and `hurt03` in the GEV machinegun flesh-impact effect. Neither named
image exists in the audited retail archives; this pass does not invent artwork
or silently substitute a different decal.

Generic mover damage ignores the console command's damage scale; the hull probes
use three explicit retail telefrag-damage events and verify actual hull health.

The focused probes do not qualify every escort path, optional conversation,
camera angle, the full walking route between encounters, or combat balance. They do not
provide Linux/macOS gameplay or full audiovisual parity evidence.
