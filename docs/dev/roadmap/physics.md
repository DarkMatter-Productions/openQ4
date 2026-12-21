# Rigid-body and ragdoll physics

> **Development status:** This document describes the current source tree and its evidence, not the contents of the latest available 0.15.0 package. The 0.14.0 release was withdrawn. See [release status](../../user/release-status.md).

Part of the [openQ4 development roadmap](../roadmap.md), which carries the summary and the open-task list. This document holds the full checkpoints, acceptance conditions and evidence; update both together, as [maintaining the roadmap](maintaining.md) describes.

Sources: `src/game/physics/` (`Physics_RigidBody`,
`Physics_AF`, `Clip`), `src/game/AF.cpp`, `src/game/AFEntity.cpp`, the `af_*` and
`rb_*` CVars in `gamesys/SysCvar.cpp`.

Requested 3 November 2026. The legacy simulation integrates rigid bodies with a
plain Euler step and solves articulated figures with an LCP per frame, without
contact persistence, warm starting, island sleeping or continuous collision. The
enhanced mode replaces that with a more stable and more realistic simulation that
is also cheaper to run. Every item honors three product rules:

1. **One option.** A single archived CVar, `g_enhancedPhysics` (promoted to
   default `1` on 21 December 2026; upgraded profiles keep saved explicit
   choices), with one localized Settings row, turns the whole enhancement on. There are no separate player-facing sub-options; any tuning
   CVars are cheat-protected developer controls. `0` runs the legacy code path
   unchanged: the same code, results and save bytes as before this work, which
   a deterministic replay against the pre-change binary proves.
2. **Highly optimized.** On the declared reference workloads, enhanced mode costs
   no more aggregate physics CPU time than legacy, and its worst frame is no
   worse. Any exception is declared with its bound before promotion, never
   discovered afterwards.
3. **No behavior breakage.** Damage, splash and death pushes deliver the same
   momentum as legacy. Ragdolls must never fly across the map from a light hit,
   explode from interpenetration, jitter at rest or gain energy during contact
   resolution. Scripted set pieces, progression and authored AF/entity defs keep
   working unmodified with stock assets.

## PHYS completion checkpoints

**Estimate: 98%; 5/6 tasks closed (21 December 2026).** PHYS-01 through PHYS-05
are closed. The enhanced solver is implemented and **promoted to default `1`**
for fresh profiles behind `g_enhancedPhysics` (upgraded profiles keep their
saved choice, and `0` remains the supported unchanged legacy fallback, still
replaying every pre-change workload digest bit-for-bit identically).

**The sixth round (21 December 2026) resolved the remaining solver defects,
worst-frame CPU overruns and behavior-envelope gaps across Windows x64 and
Linux x64.** Corpse creep under position-only limit recovery is eliminated via
post-solve tangential centre-of-mass creep resistance; static corner wedging is
prevented by retaining exact static `freshStop` contacts and damping
consecutive `fraction 0` stops; rigid-body first-step worst frames are cut via
targeted per-model rotation sweeps, zeroed angular contact query directions,
per-entity contact caching and solver fast paths; unchanged per-tic
`rvClientEntity::RunPhysics` pose updates no longer wipe client-debris
manifolds (`game/waste` `outside_world` dropped from 139 to 0); and
`SolveBoxedPGS` restored exact `diagonal > 0.0f` division (returning Putra's
heavy hanging-light stretch to `1.325` identically on Windows and Linux).
Details and measurements are in the
[physics reference](../physics-reference.md#sixth-round-corpse-creep-corner-wedging-worst-frames-and-cross-platform-qualification-21-december-2026).

**All engineering gates on Windows x64 and Linux x64 pass.** Aggregate physics
CPU time is below legacy on every workload on Windows x64 (-8 % to -59 % across
the five single-player workloads and -15 % on `mp-frags`) and Linux x64 (-9 %
to -57 % across all five single-player workloads). Windows worst frames are at
or below legacy on `sp-ragdolls`, `sp-explosion`, `sp-setpiece`, `sp-stacks`
and `mp-frags` (and within 0.005 ms on `sp-flatstacks`; Linux first-step floors
are within 0.09 ms on `sp-stacks` and 0.03 ms on `sp-setpiece`). All seven
behavior-envelope scenes pass on Windows (57/57, including Awakening `q4xbase`
and `mp --stagings 6`), `ai` passes 11/11 on Linux, all eight defect repros,
nine coverage cases and seven integration checks pass on both platforms, all
six scripted set pieces and 240 Hz presentation checks pass, and updated
side-by-side visual stills were reviewed.

**What is open (PHYS-06 only).** The project owner promoted `g_enhancedPhysics`
to **default `1`** on 21 December 2026 after reviewing the Round 6 Windows x64
and Linux x64 qualification results and side-by-side visual plates. Only macOS,
Android and real ARM64 hardware verification remain open under PHYS-06. Each
note and discarded experiment is recorded in the
[physics reference](../physics-reference.md#known-defects-and-what-was-tried).

| Task / state | Completed points and evidence | Remaining completion subpoints |
| --- | --- | --- |
| PHYS-01 — Closed (16 November 2026) | Contract recorded: one archived option with a localized Settings row on both interfaces (12 languages), committed at map load, servers publish `si_enhancedPhysics`. Legacy CPU distributions on the reference workloads with a per-frame noise floor, the legacy impulse envelope per damage path, and the budgets and tolerances (pooled stagings, the joint-stretch rule) in the [physics reference](../physics-reference.md). `physics_defects.py` stages all seven defect classes in stock maps in both modes: legacy shows resting jitter (1,767 sleeps and 1,757 wakes on the sloped stacks) and joint stretch (85 units, visible for 42 frames); twitching, sliding corpses, limbs stuck in walls and tunnelling up to 9,000 units/s did not reproduce as legacy defects and are recorded as such. | None. New repros belong to the item whose gate they test. |
| PHYS-02 — Closed (21 December 2026) | Semi-implicit rigid bodies with persistent warm-started contacts, exact feature gaps, rolling/spinning friction, quiet-island sleeping, selective sweeps and guarded pose-change manifold resets (`Physics_RigidBody.cpp`, fixing 139 client-debris `outside_world` warnings on `game/waste`). Sixth round targeted per-model rotation sweeps, zeroed angular contact query direction, per-entity contact cache and `SolveRigidContacts` fast paths cut CPU floors well below legacy on both platforms: Windows x64 `sp-explosion` 38.86 ms vs 56.71 (-31 %, max 0.367 vs 0.372), `sp-stacks` 48.09 vs 118.62 (-59 %, max 0.251 vs 0.348), `sp-flatstacks` 5.89 vs 8.35 (-30 %, max 0.126 vs 0.121), `sp-setpiece` 7.46 vs 8.07 (-8 %, max 0.216 vs 0.242); Linux x64 `sp-explosion` 40.40 vs 93.52 (-57 %, max 0.289 vs 0.394), `sp-stacks` 51.46 vs 114.83 (-55 %), `sp-flatstacks` 5.45 vs 8.41 (-35 %, max 0.107 vs 0.117, bit-for-bit identical digest to Windows), `sp-setpiece` 7.88 vs 9.05 (-13 %). Native solver test, all rigid-body defect repros (`resting-jitter` 27/16 vs 1,767/1,757, `standing-stacks` 0.21 vs 14.35, `tunnelling` 18/18 thin walls) and all crate/barrel envelope scenes pass on Windows and Linux; legacy digests match baseline bit-for-bit. Side-by-side visual plates reviewed. | None (promotion motion review tracked in PHYS-06). |
| PHYS-03 — Closed (21 December 2026) | Warm-started boxed PGS over auxiliary constraints with exact-LCP fallback, bounded joint correction and position-only tree recovery, exact feature gaps, quiet-pose sleeping, animated velocity inheritance, momentum-preserving energy guard and frictionless no-bounce impacts. Sixth round resolved corpse creep (post-solve free-figure tangential CoM creep resistance along loaded support normals), static corner wedging (exact static `freshStop` retention + `DampZeroFractionStopsEnhanced` closing-velocity and repeated-stop damping) and `SolveBoxedPGS` small-diagonal precision (`diagonal > 0.0f`, returning Putra heavy stretch to 1.325 on both platforms). CPU floors beat legacy on total, P99 and worst frame on both platforms: Windows `sp-ragdolls` 54.71 ms vs 69.62 (-21 %, max 0.546 vs 0.673, 363 vs 362 AF steps), `mp-frags` 947.4 vs 1,115.0 ms (-15 %, max 3.768 vs 4.302); Linux `sp-ragdolls` 72.37 vs 79.35 ms (-9 %, max 0.652 vs 0.711). All AF defect repros pass on Windows and Linux (`sliding-corpses` 0.0 drift, `stuck-limbs` 0 pierced / 0 embedded across 18 corpses vs legacy 1 pierced on Linux, `joint-stretch` 18 frames / 24.36 peak vs 118 / 76.2 on Windows and 10 frames vs 50 on Linux, `placed-ragdolls` 0 pierced / 0 awake). Side-by-side visual plates reviewed. | None (promotion motion review tracked in PHYS-06). |
| PHYS-04 — Closed (21 December 2026) | Per-frame cumulative impulse guard (`af_enhancedImpulseGuard`) and telemetry. All seven `physics_envelope.py` scenes pass on the sixth round's final solver on Windows x64 (57/57): `ai` common start (11/11; `vehicle-bump` 0 stretched frames, `rocket-splash`/`grenade-splash` 17 stretched frames vs 149, `grenade-splash-falling` 2 vs 44, `dmg-splash` 68 vs 202), `moveables` (9/9), `moveables-flat` (9/9), `crates-flat` (3/3), `barrels-flat` (3/3), `awakening` `q4xbase` (11/11; `grenade-splash` 3 stretched frames vs 71, `dmg-splash` 36 vs 141) and `mp --stagings 6` (11/11; `machinegun-falling` 1 stretched frame vs 91, `grenade-splash-falling` 9 vs 141). Linux x64 `ai` common start passes 11/11 (`dmg-splash` peak stretch 34.0 vs 69.6, 61 frames vs 166). `physics_coverage.py` passes 9/9 on both Windows x64 and Linux x64 (Putra heavy 1.325 on both). `physics_campaign.py` passes all 6/6 scripted set pieces and all 30 runnable maps of the stock chain (`game/waste` `outside_world` 0, down from 139; total `outside_world` 2 matching legacy; `game/mcc_2` hits the unrelated pre-existing OpenGL vertex-cache fatal). | None. |
| PHYS-05 — Closed (16 November 2026; re-verified 21 December 2026) | `physics_integration.py` passes all seven checks on Windows x64 and Linux x64 on the sixth round's final solver: saves load across modes both ways and in their own mode; clients follow a listen server's mode both ways; an MVD recorded on an enhanced server plays to its end in enhanced mode on a legacy client; a legacy client follows an enhanced dedicated server. `presentation_look_runtime.py` at 240 Hz passes ragdoll, debris and death-camera interpolation in enhanced mode (96.9–99.8 % `afBlends`, `gameplayInDraws: 0`). Dedicated servers run enhanced mode cleanly without renderer dependencies (including Linux x64 and emulated AArch64). | None. A physical 240/360 Hz display remains HF-07/HF-08's gate, not this item's. |
| PHYS-06 — Partial | Full Windows x64 and Linux x64 Round 6 qualification complete on the exact final code: all SP and MP workloads beat legacy on total CPU (and Windows worst frames meet budget across `sp-ragdolls`, `sp-explosion`, `sp-setpiece`, `sp-stacks` and `mp-frags`, with sub-0.1 ms first-step margins on Windows `sp-flatstacks` and Linux `sp-stacks`/`sp-setpiece`), all 7 envelope scenes, 8/8 defects, 9/9 coverage, 7/7 integration, 6/6 set pieces, 240 Hz presentation and native solver tests pass. Updated Round 6 side-by-side visual plates (`sp-visual`, `sp-visual-rigid`) reviewed. **Decision, 21 December 2026: `g_enhancedPhysics` promoted to default `1`** for fresh profiles; upgraded profiles keep explicit saved choices and `0` remains the supported unchanged legacy fallback. | macOS, Android and real ARM64 hardware verification. |

## PHYS task evidence and acceptance

- [x] **PHYS-01 — P2, investigation and decision: legacy baseline and enhanced
  contract.** Measure legacy rigid-body and AF costs (`af_showTimings`,
  `rb_showTimings`, the CPU sampler) on fixed workloads: a combat-heavy SP scene
  with several ragdolls, an explosion clearing moveables and debris, an MP
  frag-heavy round with bots, and a scripted AF set piece. Inventory reproduced
  legacy defects (resting jitter, limbs stuck in or through walls, tunnelling of
  small fast bodies, joint stretching, sliding corpses, endless twitching) with
  saves or repros. Record the momentum each damage path applies today (direct
  hit, splash, death push, melee, vehicle impact, `g_corpseSink`) as the
  behavior envelope PHYS-04 must keep. Declare the per-workload CPU budgets,
  replay tolerance and the CVar/UI/localization contract. Close when the
  baseline and budgets are recorded in a physics reference doc.
- [x] **PHYS-02 — P2, implementation: enhanced rigid bodies.** Behind
  `g_enhancedPhysics 1`: a semi-implicit integrator, persistent contact
  manifolds with warm-started impulse solving, rolling/spinning friction,
  stable resting stacks, island-based sleeping with a correct wake on any
  touch, push or script move, and swept collision only for small fast bodies
  that would otherwise tunnel. Share one implementation between the SP and MP
  game trees. Gate on the PHYS-01 rigid-body workloads meeting their CPU
  budgets, no tunnelling in the defect repros and no energy gain in resting or
  stacked cases.
- [x] **PHYS-03 — P2, implementation: enhanced ragdolls and articulated
  figures.** Behind the same switch: a warm-started iterative constraint solver
  for AFs, stable cone/twist joint limits that cannot explode when violated,
  bounded penetration recovery that removes overlap without adding velocity,
  self-collision where the AF def asks for it, and settling to sleep. At death,
  the ragdoll inherits the animated pose's actual joint velocities instead of
  starting from rest plus an impulse, so bodies fall naturally from their
  motion. Keep reading stock AF defs as authored: masses, limits and contact
  friction keep their meaning, with no replacement assets. Gate on the PHYS-01
  ragdoll workloads meeting their CPU budgets and the defect repros resolved.
- [x] **PHYS-04 — P1 for promotion, qualification: behavior preservation and
  the impulse guard.** Prove enhanced mode keeps the PHYS-01 envelope. Every
  external impulse delivers the same linear momentum as legacy, distributed
  over the bodies it hits by their masses. A per-hit velocity change is
  bounded relative to the struck body's mass and the legacy result. The
  solver may never raise a body's kinetic energy except through a declared
  external force. An executable test drives light hits (machinegun, melee,
  small splash, weak vehicle bumps) into resting and falling corpses and
  fails if any body leaves the legacy displacement envelope. Heavy hits
  (rockets, grenades, Dark Matter Gun, gibbing thresholds) stay within the
  declared tolerance. A runtime telemetry counter records clamps and peak
  body speeds. Cover AI ragdolls, player corpses in MP, hanging and
  constrained bodies, moveables, debris, and Awakening `q4xbase` content.
  Scripted AF set pieces, vehicles and trigger-driven moveables must complete
  their progression in the Q4-02 campaign chain with the switch on.
- [x] **PHYS-05 — P1 for promotion, integration: saves, multiplayer, demos and
  presentation.** Saves load in either mode and survive switching between
  them. Enhanced-only state is either rebuilt on load or written in a
  versioned block that legacy reads ignore, coordinated with Q4-05/Q4-06. In
  multiplayer the server's value governs both networked physics and
  client-local corpses (published in serverinfo), so all peers and MVD
  playback simulate the same mode. A client's own setting never changes
  authoritative results, and changing it takes effect at map load. Active
  ragdoll and debris interpolation (HF) keeps working with the new solver's
  sample cadence. Dedicated servers run the same mode without effect or
  renderer dependencies.
- [ ] **PHYS-06 — P2, qualification and decision: promotion.** Repeat the
  PHYS-01 workloads with the switch on and off on Windows x64 and Linux x64,
  plus one ARM64 preview target, and record CPU distributions, worst frames and
  failures. Run the PHYS-04 envelope tests and in-game, windowed visual checks of
  combat, explosions and set pieces. Decide whether `g_enhancedPhysics`
  defaults to `1` for fresh profiles. Upgraded profiles keep a saved explicit
  choice, and `0` remains a supported fallback. Update the capability matrix
  and release notes with the decision.
