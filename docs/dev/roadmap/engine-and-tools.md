# Engine loading safety and developer tools

> **Development status:** This document describes the current source tree and its evidence, not the contents of the latest available 0.15.0 package. The 0.14.0 release was withdrawn. See [release status](../../user/release-status.md).

Part of the [openQ4 development roadmap](../roadmap.md), which carries the summary and the open-task list. This document holds the full checkpoints, acceptance conditions and evidence; update both together, as [maintaining the roadmap](maintaining.md) describes.

Sources: [job service](../parallel-job-system.md), [loading caches](../loading-cache-modernization.md),
[loading presentation](../loading-presentation.md), [Air Defense 1 loading profile](../airdefense1-optimization-evidence.md),
[runtime refinements](../core-runtime-refinements.md), [map workspace](../level-editor-modernization.md),
[AAS compiler](../aas-compiler.md), [dmap](../dmap-compilation.md).

The map-editor work resumed on 6 November 2026 and TOOL-01 through TOOL-04 are
closed; the editor stays labelled experimental. Compiler/runtime compatibility
fixes and the UI visual editor have their own items.

## CORE completion checkpoints

**Estimate: 76%; 12/20 tasks closed (26 December 2026).** CORE-01, CORE-02 (not promoted), CORE-03,
CORE-04, CORE-05, CORE-06, CORE-08, CORE-09, CORE-10, CORE-11, CORE-12 and CORE-13 are
closed. CORE-07, one game module for single-player and multiplayer, is
implemented and qualified on Windows x64, Linux x64, Linux ARM64 (`qemu-aarch64`)
and Android (verified ARM64 release APK and passing API 35 x86_64 emulator SP/MP
smokes), leaving macOS and a human cross-mode session. CORE-14 through CORE-17
track native glTF 2.0 loading, SIMD joint blending with jobified pose/BSE
emission and compact animation caches, thread-safe collision queries with
deferred AI visibility caching, and core `idLib` allocator/atlas/spatial
math/diagnostic upgrades. CORE-18 through CORE-20 establish the phased
multi-threading foundation (work-stealing sub-millisecond `idJobSystem`
Phase 0, deterministic parallel 60 Hz simulation Phase 3, and timeline
instrumentation, TSan/parity gates and cross-platform core/power scaling
Phase 4), coordinating with `REN-07`/`REN-16`/`REN-31` (Phase 1) and
`VK-09` (Phase 2).
macOS, a preview platform, is qualified through its own evidence gate rather
than CORE-01 or the desktop CORE-08..CORE-13 closures.

| Task / state | Completed points and evidence | Remaining completion subpoints |
| --- | --- | --- |
| CORE-01 — Closed | GUI precache, expression-storage, coordinates and hit-map fixes; clean 0.14.1 Windows x64 and Linux x64 packages pass dedicated and SP tours with jobs on and off, jobs parity, dedicated exits, renderer budgets on both backends and the retail baseline; Linux jobs-on level-change memory growth fixed. | — |
| CORE-02 — Closed: not promoted | Current-build cold/warm tours, corrupt-cache fallback, bounded staging and map-change generations measured; the opt-in cache is slower cold (40%) and warm (7-14%), so it stays off. | — |
| CORE-03 — Closed | SP load profiled: remaining main-thread image decode is under 5% of the load, not worth moving; dedicated servers no longer read and discard every level image prefetch (media finish 8.5 s to 1.5 s over 24 loads). | — |
| CORE-04 — Closed | Strict strings; configure warnings fixed (RmlUi's not reproduced); diagnostics reviewed; collision contents decoding fixed; MSVC ASan gameplay (dedicated tour, SP combat, compilers, malformed and fuzzed AAS data) with no report; T-junction ASan/UBSan fixture. | — |
| CORE-05 — Closed | `hub2` sliver and silhouette repairs; #209's maps profiled and compiling in minutes with byte-identical output; collision contents decoded as retail; rebuilt maps load, render and navigate (AI take cover) in SP with compile memory recorded. | — |
| CORE-06 — Closed | Tactical features generated as Quake 4 does (98.8% of 7,422 retail features reproduced exactly); `runAASTactical`; rebuilt `airdefense1` AI takes cover as on retail data; malformed data dropped or rejected, fuzzed. | — |
| CORE-07 — Partial | One game tree and one library (`game_<arch>`) serve the campaign and network play, game API 64 (67 since 10 December); campaign saves, the network protocol, network demos and MVDs unchanged and cross-loaded with the pre-merge build; mode switches in one process (resident in-place switching closed under CORE-12 on Windows x64 and Linux x64); Windows x64 tests and smokes. Linux x64: dedicated, client-demo, save and mode-switch smokes, saves cross-loading with Windows. Linux ARM64 cross build validated, packaged and passes `qemu-aarch64` dedicated smoke; Android ARM64 release APK & x86_64 emulator APK pass `android_elf.py` + `verify_android_apk.py` (`bf44603d8`), and Android API 35 x86_64 emulator passes both SP (`hangar1` save/restore) and MP (`q4dm1`) gameplay smokes on `libgame_x64.so`. Every official map A/B against the pre-merge build; eleven cross-mode leaks gated; third/fourth reviews clean. | macOS build and smoke; a human session across both modes; then remaining split-workaround cleanup below. |
| CORE-08 — Closed | Windows x64, Linux x64 & Linux ARM64 (`805632012`, `f812a8925`): shared `idCommon::RunParallelFor`/`GetParallelWorkerCount` (`RENDER_API_VERSION 41`, `GAME_API_VERSION 67`), worker-safe `RenderGeometryTriSurf`/model parsers, parallel `.proc`/static-model surface cleanup, parallel `.md5anim` decode and `LoadAASBatch`, and early bounded DDS prefetch (`com_earlyImagePrefetch 1`, multi-map `completedList` UAF fixed in `f812a8925`). SP VK `game/airdefense1`: `4,189 -> 2,535 ms` (-39.5%) on Windows and `10,799 -> 9,993 ms` on Linux with exact parity (`1777` entities, `28313` interactions, `jobsShutdown PASS`); Linux ded `jobs 0/1/det` parity (`351` entities) & flat 24-load RSS (`187.9 MiB`); Linux ARM64 `qemu-aarch64` multi-map smoke PASS; native Meson + Python tests pass on Windows & Linux. | — |
| CORE-09 — Closed | Windows x64, Linux x64 & Linux ARM64 (`8c12551ce`): zero-primitive entity-only `.map` parse + streaming CRC (`verifyFastMapParse PASS maps=64` on Windows `67×` and Linux `mmap` `6.4×`; editor-rebuilt `dmap mp/core09_rebuilt` `143×` faster + missing-`.cm` transparent fallback verified), lock-free `MapViewOfFile`/`mmap` PK4 reads (`-32.3%` ded wall), `zip64_container_contract.py` & `core09_fast_map_contract.py` pass under ASan+UBSan on Windows & Linux, and `zlib-ng 2.3.3` vs `libdeflate` evaluation recorded (32,681 retail DEFLATED files; full `airdefense1` decode already 358 ms off main thread — `libdeflate` not justified). | — |
| CORE-10 — Partial | Windows x64, Linux x64 & Linux ARM64 (`6c90db3c3`, `9fb223253`): `.oqgc` v2 `CRC32C` envelope, async post-load writer, `CreateOSPath` negative-dir cache preservation (`9,901 -> 171` checks), `com_levelLoadCacheSync 0` + `MAX_OPEN_FILES 32`, 512 lazy preloads, single-pass worker DDS SHA-256. 24-load ded warm tours: Windows `-42.3%` (`12,968 -> 7,483 ms`, cold `+2.0%`), Linux `-20.2%` (`30,035 -> 23,972 ms`, cold `+6.3%`), Linux ARM64 `qemu-aarch64` `-59.3%`; real corrupt `.oqgc`/`.banim` fallback & `si_pure 1` refusal pass on Windows & Linux. Promotion decision recorded: keep `com_levelLoadModernization` default `0` (opt-in) while cold SP NTFS first-visit creation (`~1,018` files) stays `+38.2%` (`7,593 -> 10,526 ms`). | Optional single-container per-map cache bundle if default-on promotion (`≤ 5%` cold SP overhead) is later pursued; macOS preview check. |
| CORE-11 — Closed | Windows x64 (RTX 4060 + Iris Xe) & Linux x64 (`64cea09e3`, `b2767c5c1`): Vulkan 2×32 MiB persistently mapped staging ring + whole-texture upload (SP VK `mediaFinish -35.6%`, MP VK `-52.4%`); optional dedicated transfer queue (`r_vkDedicatedTransferQueue`, validated 0 errors on RTX 4060 `family 1 -> 0`, A/B `81–86 ms` graphics vs `126–130 ms` transfer -> default `0` opt-in, 71 selection unit tests); background secondary-`VkPipelineCache` 15-pipeline warmup (`r_vkAsyncPipelineWarmup 1`, 0 validation errors on RTX 4060, Iris Xe, Linux `lavapipe`); load-time RT BLAS pre-build & compaction (`1587/1587`, `9.85 -> 3.57 MiB` in `198 ms`, 0 errors); full OpenGL `GL_ARB_get_program_binary` disk cache (14 modern GL + 5 shadow/interaction) + `GL_KHR_parallel_shader_compile` async checkpointing (RTX 4060 `airdefense1 -37.6%`, Cryofac `-72.9%` / handoff gap `37.0 ms` vs `171 ms`; Linux Mesa GL 4.5 `-45.4%`); MP `WarmFirstGameFrame`; RTX 4060 `hitch_firstuse` `58–60 Hz` (`p99 16.7–21.9 ms`) on both VK & GL with matching captures. | — |
| CORE-12 — Closed | Windows x64 & Linux x64 (`4729f632f`): parallel startup decl scanning (`Initializing Decls 477 -> 285 ms` `-40.3%`, startup-to-session `3,702 -> 2,310 ms` `-37.6%`, 100% byte-identical SHA-256 `5ea9f2ed...` across Windows & Linux), retained-UI shorthand & 24-entry content-stamped parsed document LRU cache (`loading.rui 28 -> 2–3 ms`) with off-critical-path prefetch/warm, and resident in-place `game_<arch>` SP ↔ MP mode switching (`com_residentGameModeSwitch 1`) passing `game_mode_switch_smoke.py` on Windows NVIDIA GL (`28.3 s`) and Linux x64 Mesa GL (`88.1 s`) plus live Windows SP → Arena Campaign (bots) → MP → SP tour (`516 ms` / `293 ms`, `arena_campaign.py` & `arena_restart_in_place.py` PASS, 0 errors). | — |
| CORE-13 — Closed | Windows x64 (RTX 4060 + Iris Xe), Linux x64 & Android API 35 emulator (`3c4871718`): opt-in `image_mipStreaming` cutting blocking dynamic texture storage `-58.6%` stock (`254.6 -> 105.5 MiB`), `-66.5%` on HD/PBR pack (`686.0 -> 229.7 MiB`, `r_vkTextureMemoryLimit 256` held strictly <= 256 MiB), `-47.6%` on Awakening (`293.3 -> 153.6 MiB`, `-16.8%` entry load), and `-64.0%` on Android GLES (`1,133.7 -> 408.2 MiB`, `-725.5 MiB` saved on entry), with 0 Vulkan validation errors (RTX 4060, Iris Xe, Linux `lavapipe`) and crisp captures; unified `AssetResidency` (`listAssetResidency`); bounded `com_levelLoadAssetRetentionMB 128` LRU cutting Windows SP hub↔spoke `-26.1%`/`-28.6%`, Awakening revisit `-48.2%`, Windows MP 8-load lap 2 `-63.5%`, and Linux 8-load client lap 2 `-55.4%` at a flat `1,914–1,945` plateau while retaining `0.0 MiB` under `si_pure 1`. | — |
| CORE-14 — Not started | None yet. | Clean-room/permissive `.gltf`/`.glb` static and skeletal model/animation loader in `idRenderModelManager` and `idAnimManager` with PBR material binding, collision/bounds extraction, top-4 normalized joint weights, explicit local-space `R/S/T` scale blending, and binary caching via `CORE-10`/`CORE-15`. |
| CORE-15 — Partial | Windows x64 + Linux TSan/ASan/ARM64 native (`CORE-15` Phase 1 Milestone 2, 26 December 2026): quadratic counter-warped SIMD NLERP `BlendJoints` (`src/idlib/math/Simd_BlendJoints.h`, `Simd_SSE2.*`, new ARM64 `Simd_NEON.*` wired in `Simd.cpp`) passing `openq4-simd-blend-joints` under MSVC, Clang ASan+UBSan (`maxQuatErr=0.003660`), full 9-method `idSIMD_NEON` vs `idSIMD_Generic` verification under `aarch64-linux-gnu-g++ -Wall -Wextra` (0 warnings) + `qemu-aarch64` (`fails=0`), and scoring `85%` clock reduction (`289 -> 43` clocks, `6.72×`, `ok`) in built-in `testSIMD`; flat POD command-buffer parallel skeletal pose evaluation (`g_parallelAnimPose 1`, `Anim.h`, `Anim_Blend.cpp`, `Entity.cpp`, `Game_local.cpp`, `>= 8`, `grain=4`, preserving virtual `UpdatePresentationPose`, no-op parent `CreateFrame` token survival, and exact AF blend counters); two-wave parallel MD5 `MultiplyJoints` + worker-safe CPU skinning (`Model_md5.cpp`, `RenderGeometryTriSurf.cpp`, `tr_light.cpp`); and two-phase gather/count → exclusive prefix-sum → parallel-write BSE particle emission (`bse_parallelEmit 1`, `src/bse/BSE_ParallelEmit.h`, `BSE_Segment.cpp`, `>= 256`, `grain=128`, passing `openq4-bse-parallel-emit` under MSVC and Linux Clang 18 TSan/ASan with `0` races). Live Windows x64 Vulkan (`r_vkValidation 1`, `r_gpuSkinning 1`, `r_md5Subdivision 1`, `r_vkRenderThread 2`, `vid_restart`, `0` errors) and OpenGL (`0` errors) pass on `game/airdefense1`, `game/hub2`, and `mp/q4dm1` with `jobs_enable 0` / `jobs_deterministic 1` fallback intact. | 48-bit smallest-three quaternion + sparse-keyframe binary animation caches (`CORE-10`/`CORE-14`); per-joint bounding-radius coordination with `OPT-02`; cross-effect BSE emitter batching for many small emitters; Horde 32-monster, `combat_airdefense1` and `effects_airdefense1` multi-lap profiles (`FPS-08`); physical ARM64 and non-Windows full engine builds. |
| CORE-16 — Partial | Windows x64 + Linux Clang 18 TSan/ASan+UBSan (`CORE-16` Phase 3): refactored `idCollisionModelManagerLocal` (`src/cm/CollisionModel_*.cpp`, `CollisionModel_local.h`) to remove mutable shared query state (`checkCount`, `trmPolygons`, `trmBrushes`, `getContacts`, `contacts`, `maxContacts`, `numContacts`), zero `tw.trace` on pooled context acquire (`cm_scopedTraceContext_t`), eliminate in-place polygon/brush/edge/vertex `checkcount`/`side`/`sideSet` mutations via stamped `cm_traceVisitedTable_t` tables plus a 3-frame deferred TRM recycler (`CM_AdvanceFrame()` in `Common.cpp`), made `idMatX`/`idVecX` temp stacks `thread_local` (with standard C++17 `alignas(16)` placement), eliminated shared `idClipModel::checked` and `TraceRenderModel` mutations in `idClip` (`Clip.*`) with read-only parallel guards (`idClipScopedParallelReadOnly`), and guarded `idAASLocal` routing caches (`AAS_local.h`, `AAS_routing.cpp`, `AAS_pathing.cpp`); added header-only opt-in normal-clustered max-area contact manifold reduction and 6-axis omni-directional proximity contacts (`src/cm/CollisionManifold.h`, `idClip::OmniContacts`, `rb_enhancedManifoldReduction`/`rb_enhancedOmniContacts`/`af_enhancedManifoldReduction` default `0`, keeping `g_enhancedPhysics 0` bit-exact); and added quantized frame-throttled LRU deferred AI/bot LOS visibility caching (`ai_visCache`, `ai_visCacheCellSize`, `ai_visCacheTTLFrames`, `ai_visCacheCapacity`, `ai_visCacheBudgetPerFrame`, with duplicate-bucket-free `RebuildBuckets` and `ValidateInvariants`) plus an AAS-masked 8×8 player visibility grid (`ai_visGrid`, `ai_visGridStride`, `src/game/ai/AIVisibilityCache.*`) wired into `rvAIManager`, `idActor::CanSeeFrom` (exact 16-unit cache + sync fallback, no coarse grid short-circuit on combat LOS), and Horde (`MP-26`) with `aiVisCacheStats`. Verified via `openq4-collision-parallel`, permanent Meson target `openq4-cm-real-parallel`, and `openq4-ai-visibility-cache` under MSVC and Linux Clang 18 `-Wall -Wextra -Werror` TSan (`0` races) and ASan+UBSan (`0` errors; `1,800` real-`src/cm` queries × `4` passes across `8` `idJobSystem` workers, `100%` bit-exact), `physics_workloads.py` (`legacy`, `enhanced`, and opt-in omni+manifold `sp-ragdolls`/`sp-explosion`/`sp-stacks`/`sp-flatstacks` all `100%` bit-exact across `jobs_enable 0/1`), and live Horde waves 4–5 + wave-12 boss (`79.9%` LOS cache hit rate on waves 4–5 with `7,342` evictions and `19,806` AAS-pruned grid cells; `59.5%` / `9,254` evictions / `21,260` AAS-pruned cells on wave 12). | Full Linux/macOS/ARM64 engine builds and multi-lap 32-monster Horde / 12-bot CPU-spike benchmarks (`FPS-08`). |
| CORE-17 — Partial | Warning summaries count repeats by exact message and support text filtering with `listWarnings`. | Core `idLib` and engine hygiene: union-backed `idBlockAlloc` with `FreeEmptyBlocks()`, 2D Morton/interleaved bitmask atlas allocator, fixed-storage 6×6 spatial math for AFs, thread-safe interned strings / `idBoundsShort` / explicit strong handles, regex warning filtering, and evaluation of a packed 32-byte GPU vertex upload stream preserving `color2[4]`. |
| CORE-18 — Partial | Windows x64 + Linux x64/ARM64 native (`CORE-18` Phase 0): upgraded `idJobSystem` (`ParallelJobSystem.*`, `JobTypes.h`) with per-worker lock-free Chase-Lev work-stealing deques, bounded MPMC injection/slot/counter rings, zero-allocation frame jobs with generation-tagged `idJobCounter` handles and 64-bit generation-tagged lock-free continuation chains, caller-helps wait, bounded adaptive spin-pause-park (`jobs_spinMicroseconds 50`), foreground/background QoS lanes with hybrid P/E-core topology detection (`hybrid(12P/8E) -> fg=11 bg=8` + Windows EcoQoS + Linux `cpu_capacity`/`cpu_core`/`cpu_atom`), per-worker linear frame scratch slabs with epoch-validated identity, thread-exit external slot reclamation (`16` slots) and lazy frame reset (`jobs_scratchKB 256`), POD cross-module `idCommon` ABI (`RENDER_API_VERSION 46`, `GAME_API_VERSION 70`), `RunParallelFor` non-pumping frame-job fast path, and `R_TTFForEachGlyphBlock` consolidation onto `JOB_LANE_BACKGROUND`. Verified via 24 native `openq4-job-system` tests passing under Windows MSVC (`0.38 s`, 5/5), Windows Clang 20 `-Wall -Wextra -Werror` (`0.45–1.12 µs` `ParallelForFrame(64, grain=8)`, 5/5), Linux GCC 13, Linux Clang 18 **ThreadSanitizer (`0` data races)**, Linux Clang 18 **ASan+UBSan (`detect_stack_use_after_return=1`, `0` errors)**, and Linux ARM64 `aarch64-linux-gnu-g++` + `qemu-aarch64`, plus `openq4-level-load-pipeline`, `openq4-engine-thread-adoption`, `openq4-checkpoint-{commit,preview,storage}`, `audio_decode_budget.py`, 22 contract suites, `performance_cvar_defaults.py`, and live SP Vulkan/GL `game/airdefense1` (`1777` entities, `28313` interactions, `r_vkValidation 1`: `0` errors) + MP dedicated `mp/q4dm1` (`351` entities across `jobs_enable 1/0` and `jobs_deterministic 1`, `jobsSelfTest PASS v1`, `jobsShutdown PASS v1`). | Full Linux/macOS/FreeBSD/Android engine builds and macOS AppleClang QoS verification; progressive consolidation of remaining ad-hoc background pools (`PBREnvironment`, `ImageManager`, `LightGridBake`) where measured. |
| CORE-19 — Partial | Windows x64 + Linux Clang 18 TSan/ASan+UBSan (`CORE-19` Phase 3): implemented Gather → Parallel Compute → Deterministic Commit simulation waves on `CORE-18` `JOB_LANE_FOREGROUND` frame jobs and `CORE-16` stateless collision: (1) batched parallel SP AI, MP bot 7-sample visibility (`BotCombatPrecomputeSightBatch`), and Horde (`MP-26`) monster-to-fighter LOS + AAS routing warm-up (`g_parallelPerception` default `1`, running inline parity on `jobs_enable 0` with `passEntity = monster`) committed in deterministic entity order; (2) deterministic X-sweep + contact-graph + barrier-aware Union-Find physics island partitioning (`src/game/physics/PhysicsIslandSolver.h`, `g_parallelPhysics` default `1`, strictly bypassed when `g_enhancedPhysics 0`, neighbor-overflow fail-safe) driving parallel isolated passive `idPhysics_RigidBody`, dead-ragdoll `idPhysics_AF` (with read-only two-phase self-collision, `CONTENTS_RENDERMODEL` rejection, rollback-safe mid-wave invalidation, and deferred `Link`/`DisableClip`/`SwapStates` commit), and client debris waves (`debrisConsumed=100%` verified via `parallelSimStats`) with honest wall-clock `physicsStats` attribution; (3) game-side authoritative `TH_ANIMATE` pose wave (`PrepareParallelAuthoritativePoseCommand` with full `ForceUpdate()` invalidation coverage) and cross-effect BSE render wave (`rvBSEManagerLocal::RenderEffectsBatch` in `R_AddEffectSurfaces`, pre-flushing vertex caches on main thread and verifying pre-allocated surfaces); and (4) opt-in multi-core dedicated server mode (`+set jobs_enable 1 +set jobs_deterministic 0`) preserving default deterministic dedicated server parity (`jobs_deterministic 1`), retail campaign save format, and MP wire compatibility, plus `parallelSimStats` and `simDigest` diagnostics. Verified via `openq4-physics-island-solver` (MSVC + Linux Clang 18 TSan `0` races + ASan+UBSan `0` errors), all `8/8` multithreading native tests, `27/27` Python contract/physics/savegame/bot suites (including `clip_query_fast_path_contract.py`, `linux_arm64_source_portability.py`, `mp_bot_intelligence.py`), Linux Clang 18 `-fsyntax-only` across all `20` modified game/BSE TUs, `physics_workloads.py` (`11/11` bit-exact workload digests across `jobs_enable 0/1` in `legacy`, `enhanced`, and opt-in omni+manifold modes; opt-in `sp-ragdolls` `140.92 -> 90.25 ms` / `1.56×`, `sp-stacks` `1622.5 -> 459.86 ms` / `3.53×`), live SP `game/airdefense1` (Vulkan `r_vkValidation 1`: `0` errors, `debrisConsumed=3389/3389`, OpenGL) & `game/hub2` (bit-exact `SIM_DIGEST` + `PHYSICS_DIGEST` across `jobs_enable 0/1`), `12`-bot DM dedicated server (`mp/q4dm1`, `animWaves=246` / `6,991` poses, `jobsSelfTest PASS v1`, `jobsShutdown PASS v1`), and Horde waves 4–5 + wave-12 boss (`mp_horde_smoke.py --client` PASS in deterministic and opt-in multi-core modes; wave 12 `23` monsters, `264` physics waves / `559` AF solves / `30,823` poses / `87,114` batched rays). | Multi-body coupled island parallelization (currently serialized cleanly), broader 32-monster Horde / 12-bot multi-lap 60 Hz tic-time profiling (`FPS-08`), and full Linux/macOS/ARM64 engine builds. |
| CORE-20 — Partial | Windows x64 + Linux Clang 18 TSan/ASan+UBSan + ARM64 (`CORE-20` Phase 4, 26 December 2026): lazily allocated lock-free per-thread atomic seqlock timeline ring buffers (`ParallelJobSystem.*`, `JobTypes.h`, `48` slots × `512` events, fair-share bounded snapshots preventing external-thread starvation, zero allocations and `0` recorded events when `jobs_trace 0` and `com_showProfiler 0`), cross-module POD instrumentation ABI (`RENDER_API_VERSION 47`, `GAME_API_VERSION 71`, `idScopedJobTimeline`, `RunFrameParallelForNamed` across engine frame, portal culling, light/MD5/ambient prep, Vulkan `RenderThread` / secondary recording / async compute, 60 Hz sim perception/physics/anim, and BSE waves), `jobsTraceClear` / `jobsTraceExport` Chrome/Perfetto JSON export (`core20-timeline-v1`, verified `8,486` events / `21` threads on VK and `7,675` events / `20` threads on GL), power/core scaling profiles (`jobs_powerProfile auto|performance|balanced|powersave`, zero spin + capped workers on handheld/lowpower/powersave), permanent Meson targets `openq4-timeline-profiler` and `openq4-cm-real-parallel`, and `tools/tests/multithreading_parity_gate.py` wired into `openq4_validate.py` and CI workflows (`commit-validation.yml`, `push-verification.yml`). Verified via 12/12 MSVC native tests, Linux Clang 18 TSan (`0` races) & ASan+UBSan (`0` errors) across `TimelineProfilerTest`, `ParallelJobSystemTest`, and real-`src/cm` `CollisionModelRealParallelTest` (`1,800 × 4 × 8`, `100%` bit-exact), ARM64 `qemu-aarch64` (`TimelineProfilerTest` PASS), 21/21 contract suites + CI YAML check, and live `multithreading_parity_gate.py --runtime` on both Vulkan and OpenGL (3-way bit-exact SP `hub2` `SIM_DIGEST 79da9c58c8e13f09` + `PHYSICS_DIGEST f8cdc37718e26eaa`, dedicated `q4dm1` `351`-entity parity, and `airdefense1` scaling sweep confirming `powersave` `spinUs=0` / `4` workers and load speedup `3,923 -> 3,197 ms`). | Physical Steam Deck/handheld battery draw, macOS Apple Silicon, and physical ARM64 multi-core scaling measurements; dedicated CI TSan lane execution on GitHub runners. |

## CORE task evidence and acceptance

- [x] **CORE-01 — P1, qualification: foundation final-package evidence.** Repeat
  job on/off, renderer-budget, retail baseline, map-cycle/cancellation and
  deterministic dedicated shutdown checks on clean committed final packages and
  required platforms. Keep installed content read-only and dedicated BSE disabled.
  Progress, 26 October: three map-cycle defects a Codex AUD-03 round found on
  23 October are fixed. Map precache instantiated the multiplayer menu GUIs
  afresh on every load and never freed them (about 1.1 GiB over its community
  map tour); precache now reuses the GUI template. Every interface window
  reserved 4,096 expression entries up front (the bulk of The Awakening's
  Trian Factory growth); the storage now grows on demand. Windows never drawn
  kept unset coordinates that abort an autosave. Hit maps are freed by the
  engine's own allocator through the declaration manager (renderer API 25).
  Static fixtures with failing controls cover each; the map tours themselves
  were not rerun on main, and the tour harnesses remain to be refitted to
  main's audio interfaces.
  Progress, 6 November: [map-cycle tours](../parallel-job-system.md#map-cycle-and-shutdown-evidence-6-november-2026)
  on the Windows x64 development build. The dedicated server loaded `q4dm1`-
  `q4dm8` three times with jobs threaded and with `jobs_enable 0`: 24/24 loads
  each, lap peaks 391/427/427 MiB, exit 0 within 0.42 s and `jobsShutdown PASS`.
  The SP client toured four campaign maps three times, then `airdefense1`/
  `hangar2` six times; both settle within a fixed band (the last four
  `airdefense1` visits within 27 MiB) and shut down cleanly.
  Closed 6 November on [clean final packages](../parallel-job-system.md#final-package-qualification-6-november-2026):
  0.14.1 Windows x64 and Linux x64 packages built from `00f4b4003` as the
  release workflow builds them, recording `openq4_dirty=false`. On both, the
  dedicated 24-load tours with jobs on and off, five starts and quits each with
  one synchronous self-test, the SP campaign with jobs on and off and the
  `airdefense1`/`hangar2` tours plateau and end in `jobsShutdown PASS`, and the
  dedicated server never starts its effects runtime. Four `storage1` runs give
  identical game state with jobs on and off. All nine required renderer-budget
  cases pass on OpenGL and Vulkan, and the retail baseline passes its SP
  capture, demo playback, save and load and multiplayer server and client. The Linux tours
  found SP memory rising about 60 MiB per level change with jobs on, because
  glibc kept the worker heap arenas; the engine now returns free heap memory
  after each load, and the eight-lap tour stays level with jobs off. A fast
  package also exposed a frame-counted lift settle in `sp-storage1-second`,
  which now waits in real time as well. macOS, a preview platform, is qualified
  through the macOS evidence gate.
- [x] **CORE-02 — P2, optimization: cache and loading promotion.** Investigate cold
  load regressions, per-file Sync, cache identity and rewrite churn before enabling
  learned/generated-cache experiments. Default worker DDS reading already exists.
  Require cold/warm baselines, corrupt-cache fallback, bounded memory and cancel/
  restart/disconnect coverage; generated data remains disposable under savepath.
  Closed 6 November, [not promoted](../loading-cache-modernization.md#current-build-measurement-and-promotion-decision-6-november-2026):
  on three dedicated laps of eight stock maps, `com_levelLoadModernization 1`
  took 8.5 s cold and 7.7-7.9 s warm against 6.1-7.2 s for the classic path,
  although every warm load replayed its manifest without rejection and staging
  stayed under 1 MiB. All 45 deliberately corrupted payloads were rebuilt from
  source with no partial file left, and map changes closed every generation.
  The experiment stays default-off.
- [x] **CORE-03 — P2, implementation: justified background asset work.** Extend
  detached decode/transcode/upload scheduling and portal-aware prioritization only
  after profiling, with immutable ownership handoffs, backpressure, cancellation
  and main-thread adoption. Do not move game callbacks, GL calls or live parsers
  onto workers without a proven lifetime and thread-safety contract.
  Closed 6 November after [profiling](../parallel-job-system.md#background-asset-work-profile-6-november-2026):
  of a 15.9 s SP `airdefense1` load, image decode left on the main thread is
  0.72 s and GL upload 0.31 s, with the DDS reads already on workers; moving the
  decode would save under 5% and is not justified. The profile showed dedicated
  servers reading and discarding every prefetched level image; only a running
  renderer now prefetches, which cut media finish from 8.5 s to 1.5 s over 24
  dedicated loads.
- [x] **CORE-04 — P2, implementation and qualification: compiler and safety debt.**
  Strict-string compliance is done (31 October): the sources are const-correct
  and `/Zc:strictStrings-` is removed, so MSVC enforces it. Broaden sanitizer
  gameplay and focused fuzzing for remaining parsers, event normalization and
  geometry. Preserve existing bounds, malformed-network rejection, archive/path
  safety and source provenance. Track reproduced issues individually rather than
  treating prior hardening as proof of every parser or full restore transaction.
  Reproduce historical RmlUi wrap/revision and four native input fixtures' SDL
  subproject-header warnings on a fresh current configure; repair remaining
  dependency/header mismatches without updating dependencies solely to satisfy
  an obsolete warning. Recheck lazy pre-cache/missing-retail-image diagnostics
  separately.
  Progress, 6 November ([details](../core-runtime-refinements.md#follow-up-configure-warnings-and-diagnostics-6-november-2026)):
  a fresh configure reproduced the SDL include-sandbox warning, now in three
  engine libraries as well as the fixtures, plus a content-pack newline warning;
  both are fixed, and a fresh configure with native tests prints no Meson
  warning. The RmlUi wrap warning does not reproduce on a fresh configure. A
  dedicated `q4dm1` load logs no lazy pre-cache warning; `burn_misc_sm` and the
  `explosion_deform3` stage are genuine retail data gaps and keep their warnings;
  dedicated program-path lines now end. Shipped `.cm` contents were decoded by
  name although Quake 4 wrote them through a shifted table, so vehicle, fly, shot
  and item clips loaded as the wrong contents; see
  [collision contents names](../dmap-compilation.md#collision-contents-names-6-november-2026).
  New coverage: the T-junction fixture checks the indexed hash against the
  original bin scans under Clang ASan+UBSan and MSVC, and 30 seeded mutations of
  AAS tactical sections load safely. Closed with
  [AddressSanitizer gameplay](../core-runtime-refinements.md#addresssanitizer-gameplay-6-november-2026):
  with `/INFERASANLIBS:NO` and explicit `/MD` runtime libraries an MSVC ASan
  build links every module. A dedicated 16-load tour, SP combat on the rebuilt
  #209 map, `dmap` of `hub2` and the #209 map, tactical generation, and all
  malformed and fuzzed AAS inputs ran with no report. Linux ASan gameplay was
  not run (system-drive space).
- [x] **CORE-05 — P1, implementation and qualification: safe compiled geometry.**
  The historical `hub2` 36,635,340-index failure is repaired, not an outstanding
  request to raise the 16,777,216-index safety bound or redesign the surface format.
  [T-junction sliver repair](../dmap-compilation.md#sliver-multiplication-in-t-junction-repair-31-october-2026)
  reduced the supplied map to 298,438 triangles with a 153,000-index largest
  surface on the recorded Windows build. The compile produces collision and
  navigation data, loads into SP gameplay and saves. Optimizer zero-area rejection
  has separate Windows/Linux evidence. The
  [silhouette scratch repair](../dmap-compilation.md#silhouette-edges-on-large-surfaces-1-november-2026)
  preserves all 78,794 edges in the large pipe surface, removes the previous
  `MAX_SIL_EDGES` warnings and retains small-surface behavior. Production fixtures
  and runtime stencil views are recorded; the traceability table records the
  reporter's successful rebuild confirmation.
  Remaining: complete bounded-memory rendering, collision and actual AI behavior
  qualification, and investigate other diagnostics individually. Successful AAS
  generation and map entry alone do not prove navigation or whole-map parity.
  Track #209's separate excessive compile time on the supplied `airdefense1` and
  `core1` maps. The reporter confirms eventual completion, with two days reported
  for `airdefense1`; the maps' increased explicit subdivision is a profiling lead.
  Confirm the completed-run command/build and `hidef2kbc72` asset identity, then
  measure stage timings and memory against stock assets and profile the slow pass.
  The earlier log ending in global T-junction repair does not establish that the
  whole delay occurs there or that the earlier `hub2` fixes regressed. See the
  [5 November evidence](../dmap-compilation.md#airdefense1-and-core1-slow-compile-report-5-november-2026).
  Closed 6 November. Profiling the supplied #209 maps against the retail
  packages found passes that grew with the square of a curve's triangles. dmap
  scanned per-plane groups, crowded vertex bins and growing triangle lists once
  per triangle, and the AAS leaf merge tested every portal plane against every
  portal point. Indexes, list tails and a bounds test fix each pass
  ([evidence](../dmap-compilation.md#compile-time-on-dense-patches-6-november-2026)).
  The supplied `airdefense1` now compiles in 4-5 minutes (138-198 s geometry,
  64 s AAS, 1.18 GB peak) and `core1` in about 3 (1.75 GB). Six stock maps give
  byte-identical `.proc` files and four identical AAS files, and stock
  `airdefense1`'s AAS fell from 692 s to 58 s. Its rebuilt map and the supplied
  one load in SP with valid navigation, render, and give tactical AI cover.
  Shipped collision files now decode their clip contents as Quake 4 wrote them
  ([collision contents names](../dmap-compilation.md#collision-contents-names-6-november-2026)).
  Compiler diagnostics such as `BuildOptTriangles: couldn't locate opposite`
  are kept unchanged. #209 itself stays open for the reporter to confirm on a
  published build.
  7 December: thin slab cells (brush entities and patches) gave gravitational
  and ledge splits a separating portal unbounded along the slab. The leaf merge
  then missed a tree reference and freed a node still in use, which crashed
  Horde's `aasEnsure` on q4dm7, q4dm8 and q4dm10. Splits now clip by the
  planes above the node, and merged nodes are freed only after the tree has
  been repointed. The `aas_compiler_contract.py` contract and its opt-in
  `--runtime` check guard both
  ([evidence](../aas-compiler.md#thin-cells-and-the-leaf-merge-7-december-2026)).
- [x] **CORE-06 — P2, implementation and qualification: AAS tactical generation.**
  Complete cover/lean/corner/pinch/vantage generation or retain an explicit
  rebuilt-map limitation; path/swim compilation already exists. Test stock/custom
  rebuilt data and actual AI consumers, including malformed or absent tactical
  data. These compiler gaps remain independent of the map-editor pause.
  Closed 6 November ([evidence](../aas-compiler.md#tactical-features)): the AAS
  compiler places cover, lean, look-over and corner features after optimization,
  reproducing the rules of Quake 4's own generator, and `runAASTactical`
  regenerates them on existing files. On the retail geometry of all 28 shipped
  `aas32` files it reproduced 7,333 of 7,422 retail features (98.8%), each with
  retail's flags and normal; `core2`, `convoy1`, `convoy2`, `network2` and
  `storage2` match exactly. Each area now lists only its own features, unlike
  retail's modulo-1024 bucket quirk. A fully rebuilt `airdefense1` (242
  features) loads in SP, and spawned tactical AI take cover at the same spot as
  on retail data. The loader rejects truncated or negative sections and drops
  inconsistent spans or indexes with a warning; 30 seeded mutations all load
  safely. Pinch and vantage come only from `info_tactical_feature`, as in Quake 4.
- [ ] **CORE-07 — P1, implementation and qualification: one game module.**
  Merge the single-player (`src/game/`) and multiplayer (`src/mpgame/`) game
  trees into one tree and one library that the engine loads for either mode,
  without changing either mode's behaviour, campaign saves, the network
  protocol or any demo format. Contract and evidence:
  [unified game module](../unified-game-module.md).
  Progress, 24 November: implemented. `src/game/` is the only game tree and
  builds `game_<arch>`; the engine passes the mode in `gameImport_t` (API 64)
  and still reloads the library when the next session needs the other mode.
  Real differences are runtime gates (`gameLocal.isMultiplayer`,
  `gameLocal.IsMultiplayerMode()`, `idModeCVar`). Every save and message
  serializer matches its original tree; two merged constants that would have
  changed campaign saves are guarded. On Windows x64: base and Awakening saves
  cross-load with the pre-merge build, older saves behave as before, both
  builds join each other in network play, retail 1.4.2 network demos and
  cross-build MVDs play, and one process switches campaign, network play and
  campaign again. Packaging, staging, CI and the test suite expect the single
  module; staging and the Windows installer remove the retired
  `game-sp`/`game-mp` files.
  Progress, 25 November: Linux x64 builds `game_x64.so`, which exports only
  its entry points. The dedicated smoke and all 22 client-demo checks pass.
  Linux and Windows restore each other's campaign saves with identical object
  tables. One process switches campaign, network play and campaign again, and
  the dynamic loader shows the module finalised and loaded fresh at each
  change. The Linux ARM64 cross build passes the workflow's ELF and export
  checks, the stage validator and packaging, and its dedicated smoke passes
  under qemu. The Android build produces `libgame_arm64.so`, and its release
  APK passes `verify_android_apk.py`. To link, the APK needed a scratch fix for
  a GLES renderer link break on main that is not part of this item. macOS was
  not run: no Apple hardware here, and the hosted lanes need a push.
  Also 25 November: every official map against the pre-merge build: 42
  campaign maps, and 49 multiplayer maps in each listed game type, on servers
  and listen clients. The A/B found eleven places where merged text had
  reached the other mode. They are now gated and pinned by
  `unified_game_mode_parity_contract.py`. Since then, campaign saves match the
  old build byte for byte apart from the documented server-info keys and
  fields neither build initialises. Every map logs the old build's warnings
  exactly, and server and client entity lists match on every multiplayer case.
  Third review, 25 November: every cvar and console command compared with both
  old trees, and five hunk-by-hunk reviews of the merge (three for the
  campaign, two for network play, including its menus with no map loaded and
  the single-player-only sources now compiled into it). No difference in
  gameplay, saves, the wire format or anything visible; seven minor ones
  (debug prints, a cheat's vehicle branch, load-time work) are now gated to the
  mode whose library had them. Five recovered game regressions had failed since
  the merge, hidden because their suite already failed before it; they pass
  again. The mode cvars now follow the mode even where a platform keeps the
  module's image loaded across a mode change (macOS keeps any image with
  thread-local variables). The in-game updater retires the old split modules,
  and a mod that still ships only those gets a console warning. A mode change
  no longer reports the mode cvars as declared twice. Rechecked against the
  pre-merge build: six campaign maps, eight server cases and a listen server
  log the same warnings and hold the same entities and saved object tables.
  Remaining: the macOS build and smoke; an Android emulator or device run; a
  human session across both modes. Follow-ups once closed: keep one
  loaded library across a mode change, and remove the engine's workarounds for
  the split (the multiplayer menu cvars it declares for the campaign module).
  Fourth check, 28 November: the tree, build, loader, packaging, updater,
  launch generator and tests hold no split-module assumption beyond four
  stale descriptions, now corrected. The campaign, network play and campaign
  switch in one process has a checked-in smoke,
  `tools/tests/game_mode_switch_smoke.py`, which passes on Windows x64.
  openPR06 (PREY, always one library) has no merge technique to adopt. It
  never reloads its module between modes, which is the first follow-up here.
  Found and fixed the same day (user decision): a mode cvar's value survived
  a mode change, so a listen server started after the campaign or from the
  main menu kept the campaign's `pm_usecylinder 0` (box collision) and
  archived it, where a dedicated server used the cylinder. The pre-merge build
  did the same. The value now follows the mode until the player sets it, and
  an archived default is read as that default, which repairs affected configs.
  The campaign no longer saves the box it follows, so the config keeps only a
  value the player set
  ([unified game module](../unified-game-module.md#fourth-check-28-november-2026)).
  Progress, 10 December (`bf44603d8`): Android `arm64-v8a` release APK and
  `x86_64` emulator APK pass `android_elf.py --api 24` and
  `verify_android_apk.py` (after aligning `mobile/android/package-manifest.gradle`
  with `zpak_english_awakening.pk4`), and the KVM-accelerated Android API 35
  `x86_64` emulator passes both `android_emulator_smoke.py --mode sp` (`hangar1`
  gameplay + save/restore) and `--mode mp` (`mp/q4dm1`) on `libgame_x64.so` with
  clean captures; Linux ARM64 Wayland cross build also re-verified with
  `qemu-aarch64` multi-map smoke. Remaining: macOS build/smoke and a human
  session across both modes.
- [x] **CORE-08 — P2, implementation: parallel level-load phases, model/animation
  workers and early image prefetch.** Overlap independent CPU phases in
  `Session.cpp` (`rw->InitFromMap` `.proc` parse/surface finalization alongside
  `.cm` collision, `.aas` and game script initialization), parallelize deferred
  `idRenderModelManagerLocal::EndLevelLoad()` (`src/renderer/ModelManager.cpp`)
  and `.md5anim`/static-model decode plus tangent and silhouette derivation on
  `idJobSystem` workers with detached immutable handoffs and deterministic
  main-thread adoption, and begin bounded DDS/image prefetching during
  `gameInit` as materials and models register image references instead of
  waiting until `idImageManager::LoadLevelImages()` at `EndLevelLoad`. Keep
  `LoadingFramePacer` 60 Hz presentation responsive, stock PK4s read-only, and
  pure-server authorization unchanged. Acceptance: measurable multi-second
  reduction in warm SP `airdefense1` and MP map-load times (`com_showLevelLoadTimes 1`),
  identical entity/render output across `jobs_enable 1` and `jobs_enable 0` /
  `jobs_deterministic 1`, flat multi-lap memory on Windows and Linux
  (`Sys_ReleaseFreeHeapMemory`), and clean `jobsShutdown PASS`.
  Closed 10 December (`805632012`, `f812a8925`,
  [evidence](../parallel-job-system.md#core-08-and-core-12-parallel-level-load-and-startup-work-10-december-2026)):
  exposed shared `idCommon::RunParallelFor`/`GetParallelWorkerCount`
  (`RENDER_API_VERSION 41`, `GAME_API_VERSION 67`), made `RenderGeometryTriSurf`
  and static-model parsers worker-safe, parallelized `.proc`/static-model
  surface cleanup, added map-wide and per-`modelDef` parallel `.md5anim` decode
  and parallel multi-AAS `LoadAASBatch`, and started early bounded direct-DDS
  prefetching during `gameInit` (`com_earlyImagePrefetch 1`). Fixed a
  multi-map `completedList`/`hasCompleted` use-after-free in
  `idEarlyLevelImagePrefetch` caught during Linux 8-load testing (`f812a8925`).
  Verified on Windows x64 (SP VK `game/airdefense1` `4,189 -> 2,535 ms`, -39.5%,
  MP VK `mp/q4dm1` `1,076 ms`, -21.5%), Linux x64 (SP GL `game/airdefense1`
  `10,799 -> 9,993 ms`, identical `1777` entities / `28313` interactions; ded
  `jobs_enable 0/1` & `jobs_deterministic 1` exact `351`-entity parity; 24-load
  flat `187.9 MiB` RSS with `Sys_ReleaseFreeHeapMemory`; 6/6 native Meson tests
  and `parallel_job_system.py` PASS), and Linux ARM64 (`qemu-aarch64` multi-map
  smoke PASS, `jobsShutdown PASS`). macOS follows the preview evidence gate.
- [x] **CORE-09 — P2, implementation: fast `.map` entity-only parsing and
  lock-free PK4 reads.** Add a zero-primitive-allocation entity-only plus
  streaming-CRC parse path to `idMapFile::Parse` (`src/idlib/MapFile.cpp`,
  `src/game/Game_local.cpp`) when matching precompiled `.cm` and `.aas` files
  exist, avoiding allocating tens of thousands of `idMapBrush` and `idMapPatch`
  objects that `RemovePrimitiveData()` immediately discards while falling back
  transparently to full primitive parsing whenever `.cm` or `.aas` are missing,
  stale, or edited. Replace `FILE*` / `unzReOpen` handle-pool bottlenecks in
  `src/framework/Unzip.cpp` and `FileSystem.cpp` with read-only memory-mapped
  PK4 views (`MapViewOfFile` / `mmap` on 64-bit) or stateless `pread` /
  `ReadFile(OVERLAPPED)` so concurrent job workers inflate PK4 members lock-free
  without OS handle caps or per-handle 64 KiB read buffers; evaluate
  whole-member `libdeflate` alongside `zlib-ng` for single-shot asset reads if
  benchmarks justify the dependency. Acceptance: byte-identical
  `GetGeometryCRC()`, entity lists, and collision/AAS matching across all 79
  retail maps and editor-rebuilt maps, zero handle exhaustion under worker
  concurrency, measurable reductions in `mapParse` and PK4 inflate wall times,
  and ASan/UBSan-clean bounds validation on malformed archives and `.map` files.
  Closed 10 December (`8c12551ce`,
  [evidence](../loading-cache-modernization.md#core-09-and-core-10-fast-map-parsing-pk4-reads-and-generated-cache-v2-10-december-2026)):
  zero-primitive entity-only `.map` parse + streaming CRC passed
  `verifyFastMapParse` across all 64 accessible Steam 1.4.2 retail maps with
  100% CRC parity on Windows (`fullMs=50274`, `fastMs=750`, 67× faster) and
  Linux x64 `mmap` (`fullMs=63299`, `fastMs=9851`, 6.4× faster), plus an
  editor-rebuilt `dmap mp/core09_rebuilt` check (`fullMs=1005`, `fastMs=7`,
  143× faster; deleting `.cm` transparently fell back to full primitive parse +
  runtime collision with 0 errors) and Android (`loaded .map file (entity-only
  fast)`). Lock-free `MapViewOfFile`/`mmap` PK4 reads cut a 2-lap dedicated
  stock tour by 32.3%, and `zip64_container_contract.py` +
  `core09_fast_map_contract.py` pass under ASan+UBSan on both Windows and Linux.
  `zlib-ng 2.3.3` vs `libdeflate` evaluation recorded: across all 32,681
  DEFLATED retail PK4 members (`2,700.1 -> 7,716.5 MiB`), full `airdefense1`
  texture decode is already `357.9 ms` off the main thread via SIMD `zlib-ng` +
  parallel prefetch (< 1% potential gain), so adding `libdeflate` is declined.
  **22 December 2026, PK4 seeks.** In `openq4-file-memory`, 128 one-byte
  reads starting at offset three of an 8 MiB member now ask the inflater
  for one 64 KiB block in total. The old read-ahead rule would have
  unpacked the entire member. Above the 32 MiB cache limit, forward seeks
  keep the stream position and backward seeks reopen the member. The test
  also covers short reads, cache boundaries and extreme signed offsets.
  Memory files and the level-load readers share the same offset checks.
- [x] **CORE-10 — P2, implementation: fast generated-cache pipeline
  (`com_levelLoadModernization` v2) and single-pass image identity.** Resolve
  the three measured bottlenecks recorded under CORE-02
  ([loading-cache-modernization.md](../loading-cache-modernization.md)) that
  kept `com_levelLoadModernization` default-off: (1) replace the double SHA-256
  passes over local disposable `.oqgc` envelopes with a single fast
  non-cryptographic integrity checksum (`XXH3` or hardware `CRC32C` via
  `zlib-ng`), keeping pure-server security enforced by refusing generated-cache
  reads under pure locks; (2) move `.oqgc` cache writes off the load critical
  path onto a bounded async post-load writer (matching `.banim`'s background
  promotion path) or atomic per-map bundle to eliminate cold-visit per-file
  `Sync()` stalls; and (3) open `.oqpm` manifest preload handles lazily from a
  small worker pool so replay covers the full learned working set instead of
  capping at 64 upfront handles. Alongside this, remove redundant double
  SHA-256 hashing of loaded DDS/image payloads (`R_MakeImageFileContent` +
  `R_MakeImageBinaryContent` in `src/renderer/Image_load.cpp` /
  `ImageManager.cpp`) via a single-pass content identity path, benefiting
  non-SHA-NI x86 and ARM64 CPUs. Acceptance: cold first-visit load overhead
  within ≤ 5% of classic default and measurable warm speedup (target ≥ 25% on
  SP `airdefense1` and faster multi-map dedicated tours), full corrupt-cache
  fallback and `pure_level_load_cache_contract.py` compliance, and a recorded
  promotion decision before changing `com_levelLoadModernization` from `0`.
  Progress, 10 December (`6c90db3c3`, `9fb223253`,
  [evidence](../loading-cache-modernization.md#core-09-and-core-10-fast-map-parsing-pk4-reads-and-generated-cache-v2-10-december-2026)):
  `.oqgc` v2 `CRC32C` envelope, async post-load cache writer, 512 lazy preload
  scaling, zero-copy cache reads, single-pass worker-offloaded DDS SHA-256,
  `CreateOSPath` negative-directory cache preservation (`9,901 -> 171` checks),
  and `com_levelLoadCacheSync 0` + `MAX_OPEN_FILES 32` landed; kept default `0`
  while ~1,018 loose files still added `+38.2%` cold SP overhead.
  Closed, 20 December
  ([evidence](../loading-cache-modernization.md#single-container-per-map-oqcb-bundles-and-default-on-promotion-core-10-20-december-2026)):
  consolidated all four generated cache kinds (`RENDER_MODEL`, `RENDER_WORLD`,
  `COLLISION_MODEL`, `ANIMATION`) into one 4 KiB-aligned, `CRC32C`-verified,
  read-only memory-mapped per-map `.oqcb` bundle (`com_levelLoadCacheBundle 1`,
  under `fs_cachepath`) with zero-inflate `FS_ProbeLevelLoadSourceIdentity`
  verification, worker-parallel animation/world encode & decode, zero-copy
  model/collision/bundle slices, and clean unmapping before promotion and
  in-game `clearCache`. Windows x64 `game/airdefense1` consolidated 1,018 loose
  files into 1 `.oqcb` (`99.85 MiB`) + 1 `.oqpm` (`0.56 MiB`), cutting cold
  overhead from `+38.2%` to `-5.68%` to `+0.52%` on Vulkan (`≤ 5%` bar met)
  with warm speedups of **-27.3% to -42.3%** (VK) and **-21.7% to -36.7%** (GL)
  (`1,205/1,205` bundle hits); 24-load (3-lap × 8-map `mp/q4dm1..8`) dedicated
  tours ran **-21.2%** faster warm under normal LRU (`-60.7%` with
  `com_purgeAll 1`) and **-28.0%** faster on fresh `mp/q4dm1` boot; single-entry
  bit-flip, half-truncation, corrupt manifest, multi-map + `clearCache` (`0`
  locked `.oqcb` files), and live `si_pure 1` server/client (`0` hits/writes)
  drills plus native tests and `pure_level_load_cache_contract.py --mutations`
  (`25` mutations) all passed. Promoted `com_levelLoadModernization` default
  `0 -> 1` with CLI-respecting `Common_MigrateLegacyReleaseDefaults` Step 2.
  Physical Apple-hardware macOS runtime validation remains tracked under
  `PLAT-*`.
- [x] **CORE-11 — P2, implementation: Vulkan persistent staging ring,
  whole-texture uploads and shader/BLAS load pre-warming.** Replace per-mip
  `vmaCreateBuffer`/`vmaDestroyBuffer` staging allocations and per-mip
  full-image barriers in `src/renderer/Vulkan/vk_Image.cpp`
  (`VK_Image_RecordUpload`) and `VulkanDevice.cpp` (`VK_Device_BatchedUpload`)
  with a double-buffered persistently mapped staging ring (e.g., 2 × 32 MiB
  with two upload command buffers/fences), a whole-texture multi-mip upload
  entry point (one `UNDEFINED → TRANSFER_DST`, one multi-region
  `vkCmdCopyBufferToImage`, one `TRANSFER_DST → SHADER_READ_ONLY`), and optional
  dedicated Vulkan transfer-queue submission when exposed. Pre-build and compact
  static `.proc` RT BLASes asynchronously during `rw->InitFromMap()` /
  `EndLevelLoad` when `r_rayTracing > 0` instead of lazily inside rendered
  frames (`VK_RT_GetOrQueueStaticBlas` in `vk_RayTracing.cpp`). Eliminate the
  remaining shader and hand-off stalls recorded in
  [loading-presentation.md](../loading-presentation.md) via persistent
  `GL_ARB_get_program_binary` disk caching and async linking for late-bound
  OpenGL programs (e.g., Cryofac shadow-map compile), background Vulkan pipeline
  pre-warming (secondary `VkPipelineCache` + `vkMergePipelineCaches` or
  `VK_EXT_graphics_pipeline_library`), and multiplayer pre-snapshot shader/target
  warming. Acceptance: zero per-mip VMA staging buffer allocations during level
  loads, ~10× fewer upload barriers, measurable drop in Vulkan texture-upload
  time plus cold shader, RT entry, and MP hand-off stalls
  (`com_loadingFrameTrace 1`, `performance_suite.py hitch`), zero Vulkan
  validation errors (`r_vkValidation 1`), and pixel-identical captures on both
  backends.
  Closed 10 December (`64cea09e3`, `b2767c5c1`,
  [evidence](../loading-presentation.md#core-11-core-12-and-core-13-upload-retained-ui-mip-streaming-and-lru-pass-10-december-2026)):
  landed Vulkan 2×32 MiB persistently mapped staging ring + whole-texture
  `UploadWholeImage` (SP VK `mediaFinish -35.6%`, MP VK `-52.4%`), optional
  dedicated Vulkan transfer queue (`r_vkDedicatedTransferQueue`, validated `0`
  errors on RTX 4060 `family 1 -> graphics family 0`, unit-tested in 71
  `VulkanDeviceSelectionTest` cases, set default `0` opt-in after RTX 4060 A/B
  showed graphics-queue uploads are faster during idle-GPU loads at `81–86 ms`
  vs `126–130 ms`), background secondary-`VkPipelineCache` pre-warming
  (`r_vkAsyncPipelineWarmup 1`, merges 15 core pipelines with `0` validation
  errors on RTX 4060, Intel Iris Xe, and Linux Mesa `lavapipe`), load-time RT
  static `.proc` BLAS pre-build & compaction (`1587/1587`, `9.85 -> 3.57 MiB` in
  `198 ms`, `r_vkValidation 1`: 0 errors), full OpenGL
  `GL_ARB_get_program_binary` disk caching across all 14 modern GL + 5
  shadow/interaction loaders (`draw_arb2.cpp`) with
  `GL_KHR_parallel_shader_compile` async checkpointing (RTX 4060 `airdefense1`
  `5,246 -> 3,275 ms`, `-37.6%`, `mediaFinish -77.2%`; Awakening `m08_cryofac`
  `14,578 -> 3,952 ms`, `-72.9%`, `mediaFinish -83.3%`, handoff gap `37.0 ms` vs
  `171 ms`; Linux Mesa GL 4.5 `mp/q4dm1` `5,560 -> 3,036 ms`, `-45.4%`, `19`
  `.glbin`s), and MP pre-snapshot `WarmFirstGameFrame`. RTX 4060
  `performance_suite.py hitch_firstuse` passes locked at `58–60 Hz`
  (`p99 16.7–21.9 ms`) across all 7 scenarios on both Vulkan and OpenGL with
  matching captures; contract and native suites pass on Windows & Linux.
- [x] **CORE-12 — P2, implementation: parallel startup declarations,
  retained-UI caching and in-place mode switching.** Parallelize startup
  declaration scanning and tokenization (`idDeclManagerLocal::Init` across
  `.mtr`, `.def`, `.fx`, `.sndshd`, `.skin`, `.af`, `.pda`) on `idJobSystem`
  workers with deterministic PK4-order merge into the declaration table. Reduce
  synchronous `Runtime::LoadCanonical` (50–80 ms) gaps noted in
  [loading-presentation.md](../loading-presentation.md) through parsed
  stylesheet/document caching and off-critical-path menu preparation. Complete
  CORE-07's follow-up keeping one loaded `game_<arch>` library resident across
  SP ↔ MP / Arena mode switches instead of unloading and reloading the module
  and tearing down menus on each transition, while preserving exact `idModeCVar`,
  pure-lock, and cross-mode state isolation. Acceptance: faster cold startup
  (`com_loadingFrameTrace 1`), byte-identical declaration order and checksums
  versus serial startup, reduced startup and spawn retained-UI gaps, and
  passing `game_mode_switch_smoke.py` SP ↔ MP ↔ SP tours without library reload
  or cross-mode leakage.
  Closed 10 December (`4729f632f`,
  [parallel decls](../parallel-job-system.md#core-08-and-core-12-parallel-level-load-and-startup-work-10-december-2026),
  [retained-UI cache](../loading-presentation.md#core-11-core-12-and-core-13-upload-retained-ui-mip-streaming-and-lru-pass-10-december-2026),
  [resident mode switching](../unified-game-module.md#resident-mode-switching-core-12-10-december-2026)):
  parallel startup decl scanning cut `Initializing Decls` 477 -> 285 ms (-40.3%)
  and startup-to-session 3,702 -> 2,310 ms (-37.6%) with 100% byte-identical
  SHA-256 (`5ea9f2ed...`) across all 19,606 file-defined decls on both Windows
  x64 and Linux x64; retained-UI shorthand & 24-entry content-stamped parsed
  document LRU caching cut repeat `loading.rui` loads 28 -> 2–3 ms
  (`openq4-retained-ui-test` PASS) alongside off-critical-path prefetch/warm;
  and `com_residentGameModeSwitch 1` passes `game_mode_switch_smoke.py` on
  Windows NVIDIA GL (`28.3 s`) and Linux x64 Mesa GL (`88.1 s`) plus a live
  Windows SP → Arena Campaign (with bots) → ordinary MP → SP tour (`516 ms` /
  `293 ms`, `arena_campaign.py` & `arena_restart_in_place.py` PASS, 0 errors,
  `jobsShutdown PASS`).
- [x] **CORE-13 — P3, implementation: progressive texture mip streaming and
  cross-level LRU asset retention.** Add an opt-in progressive mip-streaming
  path (default-off initially) that uploads tail mips up to a configurable entry
  ceiling (e.g., 128×128 / 256×256) during the blocking load and streams top
  mips asynchronously over the first ~1 s prioritized by camera visibility and
  portal distance, honoring `r_vkTextureMemoryLimit` and VRAM pressure rules
  for HD/PBR packs, Awakening, Steam Deck, and Android. Add a memory-budgeted
  cross-level LRU retention cache backed by a unified per-resource residency
  accounting table (tracking memory, static/dynamic lifetime and eviction counts
  across textures, models and audio, feeding `TOOL-06`) for recently purged
  static models and textures across `EndLevelLoad()` transitions (strictly
  bounded by RAM/VRAM limits and cleared immediately under pure locks or memory
  pressure) to accelerate hub ↔ spoke campaign transitions, cross-map
  quickloads, and MP map rotations. Acceptance: opt-in rollback restores exact
  blocking full-mip loading and immediate purge; measurable entry-time
  reductions on stock and HD texture packs with zero missing-texture frames or
  LOD thrash; 8-lap multi-map tours stay bounded on Windows and Linux;
  pure-server contract preserved.
  Closed 10 December (`3c4871718`,
  [evidence](../loading-presentation.md#core-11-core-12-and-core-13-upload-retained-ui-mip-streaming-and-lru-pass-10-december-2026)):
  opt-in `image_mipStreaming` cut blocking dynamic texture storage **-58.6%** on
  stock `airdefense1` (`254.6 -> 105.5 MiB`, 339 textures promoted,
  `r_vkTextureMemoryLimit 96` honored), **-66.5%** on the HD/PBR pack
  (`E:\Games\openQ4-PBR`, 2,488 textures, `686.0 -> 229.7 MiB`,
  `r_vkTextureMemoryLimit 256` held strictly <= 256 MiB, `r_vkValidation 1`: 0
  errors), **-47.6%** on The Awakening `m01_stranarus_trench1` (`293.3 -> 153.6
  MiB`, `-16.8%` entry load, 180 textures promoted), and **-64.0%** on the
  Android API 35 GLES emulator (`1,133.7 -> 408.2 MiB`, `-725.5 MiB` saved on
  entry, 339 textures queued, 0 errors), plus Linux Mesa Vulkan `lavapipe`
  `r_vkValidation 1` (0 errors). Unified `AssetResidency.h`/`listAssetResidency`
  accounting and bounded `com_levelLoadAssetRetentionMB 128` cross-level LRU cut
  Windows SP hub↔spoke 2nd visits `-26.1%`/`-28.6%`, Awakening `m01 -> m02 -> m01`
  revisit `-48.2%` (`1,464` texture + `83` model hits), Windows unpure 8-load MP
  lap 2 `-63.5%` (2.74×), and Linux 8-load client lap 2 `-55.4%` (`10,121 ->
  4,511 ms`, flat `1,914–1,945` loaded-image plateau) while retaining `0.0 MiB`
  under `si_pure 1` on both Windows and Linux. Contract suites and live gameplay
  screenshots pass across all targets (Steam Deck / physical phone hardware signoff
  belongs under `PLAT-01` / `AND-02`).
- [ ] **CORE-14 — P2, implementation: glTF 2.0 static and skeletal
  model/animation pipeline.** Integrate a permissively licensed `.gltf`/`.glb`
  loader into `idRenderModelManager` and `idAnimManager` so mods and custom
  maps can author static meshes and skeletal animations in modern 3D tools
  without converting through legacy `.md5`/`.lwo`/`.ase` exporters. Support
  positions, normals, tangents/bitangents, UVs, vertex colors, skeletal joints
  with top-4 normalized skinning weights (compatible with CPU skinning and
  `r_gpuSkinning` under `OPT-02`) and explicit local-space `R/S/T` scale
  blending prior to matrix conversion, material bindings to openQ4 PBR
  declarations (`REN-05`), collision/bounds generation, and fast binary caching
  through `CORE-10` (optionally using `CORE-15`'s compact quaternion/sparse
  keyframe packing) without modifying stock retail PK4s. Acceptance:
  representative static and animated `.gltf`/`.glb` assets load and render
  identically on OpenGL and Vulkan (including shadow maps, stencil shadows, PBR
  shading, and Vulkan RT BLAS builds), honor pure-server and `mod.json`
  boundaries, pass native parser/malformed-input fuzz tests on Windows and
  Linux, and leave stock `.md5`/`.lwo`/`.ase` loading byte-identical.
- [ ] **CORE-15 — P2, implementation: SIMD joint blending, jobified skeletal
  pose/BSE emission and compact animation caches.** Close three runtime CPU
  animation and effects bottlenecks via clean-room, stock-asset-compatible
  upgrades: (1) implement SIMD NLERP `BlendJoints` in `src/idlib/math/Simd_SSE2`
  (and ARM NEON) so `idAnimator::CreateFrame` no longer falls back to scalar
  SLERP; (2) flatten active `idAnimator` channel blends into stateless POD
  command lists with per-worker scratch buffers so joint evaluation, CPU MD5
  skinning (`idMD5Mesh::UpdateMesh`), and two-phase gather/count → prefix-sum →
  parallel-write BSE particle vertex emission (`src/bse/BSE_Segment*.cpp`) run
  concurrently on `idJobSystem` workers with deterministic `jobs_enable 0`
  fallback; and (3) optionally pack `CORE-10`/`CORE-14` disposable binary
  animation caches with 48-bit smallest-three quaternions and sparse
  per-channel keyframe bitmaps while leaving stock `.md5anim` sources
  untouched. Coordinate per-joint vertex bounding radii with `OPT-02` so
  `r_gpuSkinning 1` can skip redundant CPU bounds skinning. Acceptance:
  `jobs_enable 1` and `jobs_enable 0` produce identical poses, bounds and
  rendered pixels across stock SP combat and MP-26 Horde 32-monster waves;
  native SIMD and anim-cache unit/fuzz tests pass on x64 and ARM64; measurable
  CPU frame-time drop in `combat_airdefense1`, `effects_airdefense1` and Horde
  32-monster profiles (`FPS-08`) with zero memory growth across multi-lap tours.
  Progress, 26 December 2026 (Milestone 2 / Phase 1): (1) implemented shared
  quadratic counter-warped SIMD NLERP `BlendJoints` (`src/idlib/math/Simd_BlendJoints.h`),
  overrode `idSIMD_SSE2::BlendJoints` (`Simd_SSE2.*`), and added the ARM64 NEON
  backend (`Simd_NEON.*`, wired in `Simd.cpp`); `openq4-simd-blend-joints`
  passes under MSVC, Linux Clang 18 ASan+UBSan (`maxQuatErr=0.003660 < 1e-2`,
  `maxTransErr=0`, `maxNormErr=2e-7`), and Linux ARM64 `aarch64-linux-gnu-g++` +
  `qemu-aarch64`, while live engine `testSIMD` measures `289 -> 43` clocks
  (`85%` reduction / `6.72×`, `ok`); (2) implemented flat POD command-buffer
  two-wave (authoritative + presentation) skeletal pose evaluation
  (`g_parallelAnimPose 1`, `Anim.h`, `Anim_Blend.cpp`, `Entity.cpp`,
  `Game_local.cpp`, `>= 6` candidates, `grain=2`, using `common->AllocJobFrameScratch`
  and preserving virtual `UpdatePresentationPose()` dispatch) alongside
  two-wave parallel MD5 `MultiplyJoints` and CPU skinning (`Model_md5.cpp`,
  `tr_light.cpp`); and (3) implemented two-phase gather/count → exclusive
  prefix-sum → parallel-write BSE particle emission (`bse_parallelEmit 1`,
  `src/bse/BSE_ParallelEmit.h`, `BSE_Segment.cpp`, `>= 128` particles,
  `grain=64`, covering sprite/line/oriented/linked/oriented-linked/model segments
  without burn trails), passing `openq4-bse-parallel-emit` under MSVC and Linux
  Clang 18 TSan (`0` races) and ASan+UBSan (`0` errors). Live Windows x64
  Vulkan (`r_vkValidation 1`, `r_vkRenderThread 0/2`, `0` errors) and OpenGL
  (`r_ignoreGLErrors 0`, `0` errors) verified across `game/airdefense1`
  (`5,215` live BSE particles), `game/hub2`, and `mp/q4dm1` (4 bots + lit 3D
  parity). Remaining: 48-bit smallest-three quaternion / sparse-keyframe binary
  animation cache packing (`CORE-10`/`CORE-14`), per-joint bounding-radius
  coordination with `OPT-02`, cross-effect BSE batching so dozens of tiny
  emitters share one dispatch wave, Horde 32-monster / `combat_airdefense1` /
  `effects_airdefense1` multi-lap profiles (`FPS-08`), and full Linux/macOS/
  Android/ARM64 engine builds.
- [ ] **CORE-16 — P2, implementation: thread-safe collision queries, contact
  manifold reduction and deferred AI visibility cache.** Remove mutable shared
  query state on `idCollisionModelManagerLocal` (`src/cm/CollisionModel_contacts.cpp`)
  in favor of stack/worker-local trace work plus a 3-frame deferred trace-model
  recycler so collision traces and contact queries execute safely from
  `idJobSystem` workers. Add opt-in normal-clustered max-area contact manifold
  reduction (reducing clustered contacts to the maximal-area support triangle)
  and omni-directional proximity contacts (available to `PHYS-02`/`PHYS-03`
  without altering `g_enhancedPhysics 0` legacy behavior). Add a quantized,
  frame-throttled LRU deferred LOS visibility cache (with TTL expiry and a
  per-frame submission cap) plus an AAS-masked 8×8 visibility grid for SP AI,
  MP bots and Horde's 32-monster waves (`MP-26`), with exact synchronous
  fallback. Acceptance: concurrent collision stress and native contact-reduction
  tests pass under ASan/UBSan on Windows and Linux with zero data races and
  unchanged single-threaded results; legacy `g_enhancedPhysics 0` replay
  digests remain byte-identical; deferred visibility caching measurably cuts AI
  trace CPU spikes in Horde 32-monster and 12-bot matches without missed enemy
  detection or target-acquisition regressions.
  Progress, 26 December 2026: refactored `idCollisionModelManagerLocal` (`src/cm/CollisionModel_local.h`,
  `CollisionModel_contacts.cpp`, `CollisionModel_contents.cpp`, `CollisionModel_translate.cpp`,
  `CollisionModel_rotate.cpp`, `CollisionModel_load.cpp`, `CollisionModel_debug.cpp`) to move
  all mutable query state into pooled `thread_local` `cm_scopedTraceContext_t` / stamped
  `cm_traceVisitedTable_t` tables (eliminating all in-place `checkcount`/`side`/`sideSet` writes)
  with a 3-frame deferred TRM recycler driven by `CM_AdvanceFrame()` in `idCommonLocal::Frame()`;
  converted `idMatX`/`idVecX` temp stacks to `thread_local`, removed shared `idClipModel::checked`
  and `TraceRenderModel` mutations in `idClip` (`Clip.*`) with read-only parallel guards, and
  protected `idAASLocal` routing caches (`AAS_local.h`, `AAS_routing.cpp`, `AAS_pathing.cpp`).
  Added `src/cm/CollisionManifold.h` (opt-in normal-clustered max-area contact manifold reduction
  and 6-axis omni-directional proximity contacts via `idClip::OmniContacts`, `rb_enhancedManifoldReduction`,
  `rb_enhancedOmniContacts`, `af_enhancedManifoldReduction` all default `0`) and
  `src/game/ai/AIVisibilityCache.*` (quantized frame-throttled LRU deferred LOS visibility cache
  plus AAS-masked 8×8 player visibility grid wired into `rvAIManager`, `idActor::CanSeeFrom`,
  and Horde spawn/stall checks with exact synchronous fallback and `aiVisCacheStats`). Verified via
  `openq4-collision-parallel` and `openq4-ai-visibility-cache` under MSVC and Linux Clang 18
  `-Wall -Wextra -Werror` TSan (`0` races) and ASan+UBSan (`0` errors), direct Linux Clang 18 TSan and
  ASan+UBSan stress linking the real `src/cm/CollisionModel_{trace,translate,rotate,contents,contacts,debug}.cpp`
  (`1,800` queries × `4` passes across `8` `idJobSystem` workers, `626` hits, `114` solid contents, `800`
  contacts, `0` races/errors, `100%` bit-exact), bit-exact `physics_workloads.py` digests across `legacy`,
  `enhanced`, and opt-in omni+manifold (`sp-ragdolls`, `sp-explosion`, `sp-stacks`, `sp-flatstacks`), and
  live Horde waves 4–5 + wave-12 boss (`mp_horde_smoke.py --client`: `79.9%` LOS cache hit rate / `7,342`
  evictions / `19,806` AAS-pruned cells on waves 4–5; `59.5%` / `9,254` evictions / `21,260` AAS-pruned
  cells on wave 12, `failures: []`). Remaining: full Linux/macOS/ARM64 engine builds, permanent Meson
  registration of the real-`src/cm` TSan target (`CORE-20`), and multi-lap 32-monster Horde CPU-spike benchmarks.
- [ ] **CORE-17 — P3, implementation: core `idLib` allocators, atlas packing,
  spatial math and diagnostic warning hygiene.** Clean-room low-level `idLib`
  and framework improvements: (1) upgrade `idBlockAlloc` (`src/idlib/Heap.h`)
  to union free-list pointers over unused element storage with
  `FreeEmptyBlocks()` reclamation on level unloads; (2) add a reusable 2D
  Morton/interleaved bitmask atlas allocator (`idBitBlockAllocator` pattern)
  for shadow, decal and particle atlases; (3) add fixed-storage 6×6 spatial
  matrix/vector types eliminating heap `idMatX`/`idVecX` churn in articulated
  figure solves (`PHYS-03`); (4) add thread-safe interned strings, 12-byte
  quantized `idBoundsShort`, and explicit strong handle/number wrappers where
  justified; (5) replace `Common.cpp`'s linear `warningList` with hashed
  deduplication carrying occurrence counts and opt-in regex warning filtering;
  and (6) evaluate a packed 32-byte GPU vertex upload stream (preserving Raven
  `color2[4]` vertex-blend compatibility) if bandwidth profiling justifies it.
  Acceptance: each adopted primitive passes dedicated native unit/ASan tests on
  Windows and Linux, leaves retail saves, network protocols and `g_enhancedPhysics 0`
  replays byte-identical, and demonstrates measurable memory, allocation-churn
  or warning-diagnostic improvement before promoting hot-path changes.

  **22 December 2026.** Warning collection now uses a hash table. The first
  256 distinct messages keep their counts even after the table fills. Further
  occurrences of untracked messages go into one overflow count. `listWarnings`
  accepts a case-insensitive substring. The console and `warnings.txt` share
  the same sorted summary. The Windows x64 native test and a Clang sanitizer
  run covered long messages, case distinctions, saturation, reset and snapshot
  lifetime. On Air Defense 1 the parser tests generated 23 warnings across
  19 messages. `listWarnings PBR` matched 14 warnings across 10 messages.
  Regex filtering remains open.

  **22 December 2026, lists and strings.** Appending 4,096 elements to
  an empty list at the default granularity took 14 allocations and 14,048
  assignments, down from 256 and 526,336. The final allocation held 5,040
  slots. Explicit sizing and `Condense` still let callers release spare
  space. Null removal now moves each survivor at most once. The tests
  also cover integer and fractional ordering, initializers that point into
  a growing list, and substring replacements that reuse the source buffer.
  A failed string search no longer copies the input.
- [ ] **CORE-18 — P2, implementation: high-frequency work-stealing `idJobSystem`
  foundation (Phase 0).** Upgrade `src/framework/ParallelJobSystem.*` for
  sub-millisecond per-frame parallel workloads alongside the existing coarse
  `idJobList` API: per-worker lock-free Chase-Lev work-stealing deques and
  bounded MPMC injection rings, zero-allocation pooled frame jobs with atomic
  completion counters (`idJobCounter`) and lock-free continuation fan-out,
  caller-helps `Wait` preventing nested worker deadlock, adaptive bounded
  spin-pause-park wakeup for latency-sensitive bursts with zero idle CPU burn,
  two priority/QoS lanes (foreground frame lane vs background throughput/I/O
  lane with hybrid P/E-core topology detection, QoS hints, and progressive
  consolidation of ad-hoc background thread pools), per-worker linear frame
  scratch allocators with lazy generation reset, and a POD cross-module
  `idCommon` frame-job ABI (`RENDER_API_VERSION`, `GAME_API_VERSION`)
  preserving exact `jobs_enable 0` and `jobs_deterministic 1` synchronous
  deterministic parity. Acceptance: native unit, work-stealing stress,
  nested caller-helps, continuation DAG, scratch-allocator and latency tests
  (`openq4-job-system`) pass under MSVC and Clang/sanitizers; `parallel_job_system.py`
  and `audio_decode_budget.py` pass; live SP/MP runs pass `jobsSelfTest PASS v1`
  and `jobsShutdown PASS v1` with matching `jobs_enable 0/1` behavior.
  Progress, 26 December 2026 ([evidence](../parallel-job-system.md#phase-0-work-stealing-frame-job-foundation-core-18-26-december-2026)):
  implemented and hardened the complete Phase 0 scheduler, cross-module POD
  `idCommon` ABI (`JobTypes.h`, `RENDER_API_VERSION 46`, `GAME_API_VERSION 70`),
  hybrid P/E-core topology and QoS lane split (`jobs_hybridQoS 1`, including
  Linux `cpu_capacity` and x86-64 `cpu_core`/`cpu_atom`), bounded adaptive
  spin-pause-park (`jobs_spinMicroseconds 50`), per-worker linear frame scratch
  slabs (`jobs_scratchKB 256`, epoch-validated identity with 16 automatically
  reclaimed external thread slots, reset lazily at `idCommonLocal::Frame()`),
  64-bit generation-tagged continuation chains, RAII `ParallelForFrame` worker
  drain guard with per-chunk `BACKGROUND` scratch scoping, non-pumping
  `RunParallelFor` frame-job dispatch, and `R_TTFForEachGlyphBlock`
  consolidation onto `JOB_LANE_BACKGROUND`. Verified on Windows x64
  (i7-13700H `hybrid(12P/8E) -> fg=11 bg=8`, RTX 4060) and Linux x64/ARM64
  (WSL Ubuntu 24.04): full MSVC `debugoptimized` build and `.install/` staging
  clean; `openq4-job-system` (24 suites including sync→threaded & 16→2 reinit
  epoch isolation, short-lived external-thread slot reclamation, throwing
  `ParallelForFrame` drain/parity & per-chunk `BACKGROUND` scratch scoping,
  concurrent multi-attacher Treiber-stack seal races, `SubmitFrameJobsAfter`
  during `Shutdown()` ordering, 4,096-job work-stealing stress, 1/4-worker
  nested caller-helps, and 9,000-job pool-saturation fallback) passes 5/5 under
  MSVC (`0.38 s`, `0.39–1.91 µs` `ParallelForFrame(64, grain=8)`), 5/5 under
  Windows Clang 20 (`0.45–1.12 µs`), Linux GCC 13 `-Wall -Wextra -Werror`,
  Linux Clang 18 ThreadSanitizer (`0` data races), Linux Clang 18 ASan+UBSan
  (`detect_stack_use_after_return=1`, `0` errors), and Linux ARM64
  `aarch64-linux-gnu-g++` + `qemu-aarch64`; `openq4-level-load-pipeline`,
  `openq4-level-load-cache-format`, `openq4-engine-thread-adoption`,
  `openq4-checkpoint-{commit,preview,storage}`, `audio_decode_budget.py`,
  `parallel_job_system.py`, `performance_cvar_defaults.py` (`1020` cvars) and
  all 22 ABI/contract suites pass; live SP `game/airdefense1` (Vulkan
  `r_vkValidation 1` with `0` errors, OpenGL, `jobs_enable 1` vs `0`) matches
  `1777` entities / `28313` interactions (`gameInit 4,808 -> 1,292 ms`, total
  `6,662 -> 2,702 ms`, `830–949` frame jobs, `jobsSelfTest PASS v1`,
  `jobsShutdown PASS v1`) and MP dedicated `mp/q4dm1` matches `351` entities
  across `jobs_enable 1`, `jobs_enable 0`, and `jobs_deterministic 1` (`752`
  frame jobs, `0` errors). Remaining: full Linux/macOS/FreeBSD/Android engine
  builds, macOS AppleClang QoS verification, and migrating remaining ad-hoc
  background pools where justified.
- [ ] **CORE-19 — P2, implementation: deterministic parallel 60 Hz game
  simulation (Phase 3).** Parallelize heavy 60 Hz simulation stages on top of
  `CORE-18` frame jobs and `CORE-16` stateless lock-free collision using a
  strict **Gather → Parallel Compute → Deterministic Commit** architecture so
  entity state, script threads, saves, demos and network wire formats remain
  invariant: (1) batched parallel AI, bot and Horde (`MP-26`) perception,
  sight/hearing queries and AAS pathfinding; (2) parallel independent physics
  islands and articulated-figure/ragdoll solves (`PHYS-02`/`PHYS-03`) with
  deterministic entity-ID-ordered commit; (3) game-side skeletal animation and
  BSE simulation waves coordinated with `CORE-15`; and (4) opt-in multi-core
  dedicated server execution (`jobs_deterministic 0`) preserving deterministic
  snapshot state. Acceptance: `jobs_enable 1` and `jobs_enable 0` /
  `jobs_deterministic 1` produce matching simulation digests across SP combat,
  12-bot MP matches and 32-monster Horde waves; ASan/UBSan/TSan race-free
  stress verification; unchanged save/demo/protocol compatibility; measurable
  60 Hz tic-time reduction under `FPS-08`.
  Progress, 26 December 2026: implemented deterministic **Gather → Parallel Compute → Deterministic Commit**
  simulation waves across `src/game/` and `src/bse/`: (1) `rvAIManager::RunParallelPerceptionWave`,
  `BotCombatPrecomputeSightBatch`, and Horde (`Horde.cpp`) monster-to-fighter LOS + AAS routing
  batching (`g_parallelPerception 1`) with deterministic entity-order commit; (2) deterministic
  Union-Find island partitioning (`src/game/physics/PhysicsIslandSolver.h`, `g_parallelPhysics 1`,
  strictly bypassed under `g_enhancedPhysics 0`) driving contiguous passive `idPhysics_RigidBody` /
  `idPhysics_AF` waves (with exact two-phase read-only self-collision and deferred `Link`/`DisableClip`
  commit) plus `RunParallelClientDebrisPhysicsWave` and honest `physicsStats` wall-clock attribution;
  (3) game-side `TH_ANIMATE` pose wave (`PrepareParallelAuthoritativePoseCommand`) and cross-effect
  BSE render batching (`rvBSEManagerLocal::RenderEffectsBatch` in `R_AddEffectSurfaces`); and
  (4) opt-in multi-core dedicated server mode (`+set jobs_enable 1 +set jobs_deterministic 0`)
  preserving default `jobs_deterministic 1` server behavior, plus `parallelSimStats` and `simDigest`
  commands. Verified via `openq4-physics-island-solver` (MSVC + Linux Clang 18 TSan `0` races +
  ASan+UBSan `0` errors), `8/8` multithreading native tests, `27/27` Python contract/physics/savegame/bot
  suites (including `clip_query_fast_path_contract.py`, `linux_arm64_source_portability.py`, `mp_bot_intelligence.py`,
  `performance_cvar_defaults.py`), Linux Clang 18 `-fsyntax-only` across all `20` modified game/BSE TUs,
  `physics_workloads.py` (`11/11` bit-exact workload digests across `jobs_enable 0/1` in `legacy`, `enhanced`,
  and opt-in omni+manifold modes; opt-in `sp-ragdolls` `140.92 -> 90.25 ms` / `1.56×`, `sp-stacks`
  `1622.5 -> 459.86 ms` / `3.53×`), live SP `game/airdefense1` (Vulkan `r_vkValidation 1`: `0` errors,
  `debrisConsumed=3389/3389`; OpenGL) & `game/hub2` (bit-exact `SIM_DIGEST` `993c7f68e3ebe94e` and
  `PHYSICS_DIGEST` `f8cdc37718e26eaa` across `jobs_enable 0/1`), `12`-bot DM `openQ4-ded_x64` (`mp/q4dm1`,
  `animWaves=246` / `6,991` poses, `fgWorkers=11 bgWorkers=8`, `jobsSelfTest PASS v1`, `jobsShutdown PASS v1`),
  and Horde waves 4–5 + wave-12 boss (`mp_horde_smoke.py --client` PASS in deterministic and opt-in multi-core
  modes: wave 12 `23` monsters, `264` physics waves, `559` AF solves, `30,823` parallel poses, `87,114` batched
  perception rays).
  Remaining: coupled multi-body island parallelization, 32-monster Horde / 12-bot multi-lap 60 Hz
  tic benchmarks (`FPS-08`), and full Linux/macOS/ARM64 engine builds.
- [ ] **CORE-20 — P2, qualification: multi-threading timeline instrumentation,
  TSan/parity gates and cross-platform scaling (Phase 4).** Provide permanent
  observability and regression guardrails across Phases 0–3: (1) a lock-free
  per-thread timeline ring buffer recording job-lane, worker, steal, wake and
  pass spans (consumed by `TOOL-06`'s live developer overlay and exportable to
  standard Chrome-trace JSON with zero cost when disabled); (2) automated
  ThreadSanitizer (TSan) and `jobs_enable 1` vs `jobs_deterministic 1` /
  `jobs_enable 0` deterministic parity gates in validation suites; and
  (3) cross-platform core-topology and power-profile scaling validation across
  high-core desktop x64, hybrid P+E CPUs, handheld/Steam Deck power budgets,
  and ARM64 targets with zero idle battery regression. Acceptance: TSan and
  parity gates pass cleanly on supported lanes, trace export validates with
  zero overhead when inactive, and scaling measurements confirm positive
  frame-time gains from 4 to 16+ cores without idle CPU burn.
  Progress, 26 December 2026 ([evidence](../parallel-job-system.md#phase-4-timeline-instrumentation-parity-gates-and-powercore-scaling-core-20--tool-06-26-december-2026)):
  implemented the lazily allocated lock-free per-thread atomic seqlock timeline
  ring buffer (`48` slots × `512` events, fair-share bounded snapshots, zero
  overhead and `0` recorded events when `jobs_trace 0` and `com_showProfiler 0`),
  cross-module POD instrumentation ABI (`RENDER_API_VERSION 47`, `GAME_API_VERSION 71`,
  `idScopedJobTimeline`, `RunFrameParallelForNamed` wired across engine frame,
  renderer front-end/back-end, Vulkan `RenderThread` / secondary recording /
  async compute, 60 Hz simulation waves, and BSE), `jobsTraceClear` and
  `jobsTraceExport` (`core20-timeline-v1` Chrome/Perfetto JSON), power/core
  scaling profiles (`jobs_powerProfile auto|performance|balanced|powersave` with
  zero idle spin and bounded workers on handheld/powersave hosts), permanent
  Meson registration of `openq4-timeline-profiler` and real-`src/cm`
  `openq4-cm-real-parallel`, `tools/tests/multithreading_parity_gate.py` wired
  into `openq4_validate.py`, `commit-validation.yml`, and `push-verification.yml`,
  and an automated Clang ThreadSanitizer multithreading native-test step in
  `commit-validation.yml` (`linux-sanitizer`, running all 11 multithreading
  targets under `-Db_sanitize=thread`). Verified on Windows x64 (i7-13700H
  `12P/8E`, RTX 4060) and WSL2 Linux x64/ARM64: 12/12 MSVC native tests pass;
  real Meson Linux Clang 18 TSan (`11/11`, `0` data races) and ASan+UBSan
  (`11/11`, `0` errors) pass across `openq4-job-system`,
  `openq4-timeline-profiler` (including post-`ClearTimeline()` fair-share,
  rapid toggle/re-init, and math edge-case regressions), real-`src/cm`
  `openq4-cm-real-parallel` (`1,800` queries × `4` passes × `8` workers, `100%`
  bit-exact), `openq4-vulkan-parallel-record`, and all Phase 1–3 concurrent
  suites; Linux ARM64 `aarch64-linux-gnu-g++ -Wall -Wextra -Werror` +
  `qemu-aarch64` passes `TimelineProfilerTest`; 24/24 Python contract/ABI/lang
  suites + CI YAML validation pass; and live staged `.install/`
  `multithreading_parity_gate.py --runtime` passes on both Vulkan
  (`r_vkValidation 1`: `0` errors) and OpenGL (`r_ignoreGLErrors 0`: `0`
  errors), proving 3-way bit-exact SP `game/hub2` parity (`SIM_DIGEST
  79da9c58c8e13f09`, `PHYSICS_DIGEST f8cdc37718e26eaa`), dedicated `mp/q4dm1`
  parity (`351` entities), rich Chrome/Perfetto JSON traces (`7,863` events
  across `21` threads on Vulkan; `7,507` events across `20` threads on OpenGL),
  strict `jobsTraceExport` path-traversal/backslash rejection,
  `timeline=off(0 events)` when inactive, and `airdefense1` profile scaling
  (`serial-0 3,857 ms -> threads-8 3,163 ms`, `powersave-cap workers=4
  spinUs=0`). Remaining: physical handheld/Steam Deck power-draw measurements,
  physical ARM64/macOS scaling runs, and remote GitHub Actions TSan run
  confirmation.

## TOOL completion checkpoints

**Estimate: 72%; 4/6 tasks closed (26 December 2026).** TOOL-01 through TOOL-04
closed on 6 November 2026 and the [level editor](../level-editor-modernization.md)
authors, builds and plays Quake 4 maps. It stays labelled experimental; the
legacy Radiant source remains unbuilt and separate, and the UI visual editor is
a separate UI-06 obligation. TOOL-05 and TOOL-06 extend authoring with external
Valve 220/TrenchBroom map interoperability and an opt-in in-engine developer
profiler and live lighting/PBR inspector.
macOS, a preview platform, is qualified through its own evidence gate.

| Task / state | Completed points and evidence | Remaining completion subpoints |
| --- | --- | --- |
| TOOL-01 — Closed | Docked, tabbed and resizable panels with persisted layout; 3D plus top/front/side wireframe views and quad; per-map camera and view state; static entity models; typed inspector from entityDef `editor_*` declarations; source-linked diagnostics; all labels fit in 12 languages at 720p, 1080p and 2160p; GL and Vulkan. | — |
| TOOL-02 — Closed | Lossless brushDef3/patch adapters; grid, snap, move, turn, scale and texture lock; one undo step per gesture or tool; groups, layers, prefabs, duplicate, reference-repairing rename; bounded background asset index; all 543,372 retail primitives round-trip. | — |
| TOOL-03 — Closed | Sandboxed child-process builds with progress, cancel and linked diagnostics; outputs published only after a whole successful build; isolated play client; editor state kept; authored and stock maps built and played with AI on the rebuilt navigation. | — |
| TOOL-04 — Closed | Fault-injected storage and builds, external-edit detection, atomic saves, recovery, randomized undo/redo, renderer switch and resized restart, Windows and Linux runs, declared latency budgets met; the old restart label defect no longer reproduces. | — |
| TOOL-05 — Not started | None yet. | Native Valve 220 brush texture-projection parsing in `idMapFile`/`dmap` (and load/preview support in `editorExperimental`), plus TrenchBroom game config, `.fgd` entity-definition export, preview texture/material export and `convertMapToValve220`. |
| TOOL-06 — Partial | Windows x64 (`TOOL-06` / `CORE-20`, 26 December 2026): opt-in, zero-overhead-when-off developer profiler overlay (`com_showProfiler 0|1|2`, `com_profilerTimelineWindowMs`, `com_profilerWarningFilter`, `com_profilerPause`, `DeveloperProfilerMath.h`, `Console.cpp`, `RenderSystem::GetProfilerSnapshot` at `RENDER_API_VERSION 47`, `WarningSummary::CaptureSnapshot`) rendering live scrolling CPU stacked-phase + GPU frame-time graphs with non-overlapping budget pills and level-load history resets, Vulkan `VK-09` secondary-recording & async-compute / OpenGL GPU pass-timer telemetry, live per-thread `CORE-18`/`CORE-20` job-system timeline lanes (`Main`, `RenderThread`, `FG-*`, `BG-*`), unified `CORE-13` texture/model/audio & VRAM/LRU residency bars, and live-filterable `CORE-17` hashed warning summaries (including while paused) with UTF-8 codepoint-safe clipping and 12-language localization (`#str_234430`–`#str_234441`). Verified visually across `1920×1080`, `1280×720`, and `800×600` in English, Russian, and Ukrainian on live SP `game/airdefense1` & `game/hub2` (with audio enabled, `vid_restart`, live warnings, filter match/zero-match, and pause) across Vulkan (`r_vkValidation 1`, `r_vkRenderThread 2`, `0` errors) and OpenGL (`r_ignoreGLErrors 0`, `0` errors) with `0` timeline events recorded when `com_showProfiler 0`. | Console watch expressions, regex warning filtering, and interactive in-viewport light/probe/PBR tuning backed by transactional editor saves (`TOOL-01`/`TOOL-02`) with MP cheat/pure-server guards. |

## TOOL task evidence and acceptance

- [x] **TOOL-01 — P2, implementation: complete the map workspace.** Build on the
  existing transactional document service and source preview. Add docking,
  orthographic views/camera persistence, richer entity/model previews, typed
  properties and linked diagnostics. Qualify localized responsive layouts, native
  input/high DPI and desktop backends. This is not restored MFC Radiant.
  Closed 6 November ([workspace](../level-editor-modernization.md#milestone-4-the-docked-workspace-tool-01),
  [evidence](../level-editor-modernization.md#qualification-evidence-6-november-2026)):
  Panels dock left, right or (Problems) under the views, two to a
  dock as tabs, resize and persist in `editorExperimental_layout`. Top, front
  and side wireframes drawn through the GUI device context join the 3D view,
  alone or as a quad; each map's cameras, view mode, grid, texture lock, layers
  and selection persist. Point entities show their static models, loaded
  within a per-frame budget; the inspector types properties from entityDef
  `editor_*` declarations and refuses ill-typed values, and validation links
  each problem to its entity or primitive. Every label fits in all 12
  languages at 1280x720, 1920x1080 and 2538x1312 in two layouts (the first
  runs found wrapping in nine languages). OpenGL and Vulkan pass the workspace
  phase, including a renderer switch and a resized restart; input is driven
  through engine events into the workspace GUI, and a physical pointer and
  keyboard pass remains the owner's hands-on check.
- [x] **TOOL-02 — P2, implementation: geometry and asset authoring.** Add lossless
  brush/patch adapters, grid/snapping/transforms, texture locking, one undo action
  per gesture, layers/groups/prefabs and safe rename/reference repair. Make asset
  indexing asynchronous and bounded. Test cancellation, mixed selections, large
  maps and preservation of untouched source.
  Closed 6 November ([geometry](../level-editor-modernization.md#milestone-3-geometry-and-asset-authoring-tool-02)):
  Lossless `brushDef3`/patch adapters rewrite only changed numbers;
  all 543,372 primitives of the 79 retail maps serialize byte for byte and every
  valid one survives locked transforms (five degenerate retail brushes are
  reported). Move, turn, scale and snap act on mixed selections with per-face
  texture lock; grouped transactions make each gesture or tool one undo step,
  and a cancelled gesture restores the exact revision. `func_group` groups,
  `editor_layer` layers, prefabs that rename collisions and keep their links,
  duplicates whose links follow the copies, and renames that repair `target`,
  `bind` and entityDef-declared references. Asset names are indexed a bounded
  slice per frame, with cancellation and size limits. On a 20,000-brush map,
  turning 5,000 brushes and 1,000 entities is one 146-227 ms step.
- [x] **TOOL-03 — P2, implementation: build and play workflow.** Integrate dmap/AAS
  progress, cancellation and source-linked diagnostics with an isolated play
  sandbox and editor-state restoration. Preserve previous playable output on
  failure. Consume CORE-05/CORE-06 compiler capabilities and qualify stock/custom map
  round trips and AI use of rebuilt data.
  Closed 6 November ([build and play](../level-editor-modernization.md#milestone-5-build-and-play-tool-03)):
  Builds run the dedicated server as a child process (SDL3, or
  `posix_spawn` where the Linux dedicated server has no SDL3) against a sandbox
  save path; `com_compilerOutput` keeps `.proc`/`.aas` there. Progress, cancel
  and diagnostics are mapped through `idMapFile::Resolve`'s renumbering to the
  source brush. Outputs replace the previous set only after a whole successful
  build, with rollback; leaks, errors, timeouts, cancels and hung compilers
  leave it untouched. Play starts an isolated client with the sandbox as its
  profile while the editor keeps its state. A room authored only with editor
  commands built (navigation with 5 areas and 8 reachabilities) and its
  marines walked about 200 and 150 units around a pillar; stock `airdefense1`
  was edited, rebuilt (1,170 areas, 242 tactical features) and played with
  tactical AI taking cover. Two engine defects found on the way are fixed: a
  leak in a map whose folder was not beside the engine aborted `dmap`, and the
  dedicated server then hung in shutdown.
- [x] **TOOL-04 — P2, qualification: authoring reliability.** Cover forced I/O
  failure, external edits, atomic saves, recovery, repeated undo/redo, renderer
  switches and Windows/Linux/macOS workflows. Declare startup/edit/selection/view
  latency budgets. Keep the known unbuilt legacy Radiant defects distinct from
  the supported experimental workspace and the separate UI visual editor.
  Reproduce and fix workspace labels disappearing after full video restart on
  GL/Vulkan; Vulkan reactivation helping one run does not close both backends.
  Closed 6 November ([qualification](../level-editor-modernization.md#milestone-6-qualification-tool-04)):
  Fault-injected storage covers short writes, sync, backup and
  promotion failures and conflicts (2,938 document checks), and build staging
  and promotion failures roll back; external edits are detected while a map
  is open; 2,000 randomized edits and gestures undo to the original bytes.
  The workspace phase covers a renderer switch, a resized restart, view state
  across a client restart and the declared budgets on `airdefense1`: startup
  6 s, edit 100 ms, selection 16 ms, view drawing 16 ms at the 95th percentile
  and validation 250 ms, all met on both backends. Windows is qualified end to
  end; Linux passes the native suites under GCC and Clang sanitizers and the
  build-and-play phase on a GCC build under Xvfb; macOS is qualified through the platform evidence gate.
  The restart label defect no longer reproduces with the old or the new
  editor on either backend. Legacy Radiant defects stay recorded as unbuilt
  source, apart from this editor and the UI visual editor.
- [ ] **TOOL-05 — P2, implementation: Valve 220 `.map` and TrenchBroom
  authoring interoperability.** Support the Valve 220 brush texture-projection
  syntax directly in `idMapFile` and `dmap` (with clean load, preview, and
  conversion in `editorExperimental`) so mappers using TrenchBroom or
  compatible external brush editors can compile maps natively alongside Quake
  4's `brushDef3` format without affecting retail `.map` parsing or pure-server
  contracts. Add engine/tool export commands (`convertMapToValve220`, `.fgd`
  entity-definition generation from `def/*.def` and `editor_*` metadata,
  TrenchBroom game-profile templates, and preview material/texture export)
  writing strictly to user/mod working directories while keeping retail PK4s
  read-only. Acceptance: Valve 220 maps with arbitrary UV rotation/scale,
  patches, and entities compile cleanly via `dmap`, `runAAS`, and
  `runAASTactical` and play identically in SP and MP; `convertMapToValve220`
  round-trips representative stock maps with matching geometry and UV
  orientation; generated `.fgd` and preview exports pass native contract tests
  on Windows and Linux; stock `brushDef3` parsing and serialization stay
  byte-identical.
- [ ] **TOOL-06 — P3, implementation: interactive in-engine developer profiler
  and live lighting/PBR inspector.** Add an opt-in, developer-only in-engine
  overlay (built on the retained UI layer or a gated debug UI module, strictly
  off by default and excluded from release-play HUD budgets) providing live
  CPU/GPU frame-time and per-pass breakdown graphs (`RendererMetrics`,
  `profileFrameWork`, `CORE-18`/`CORE-20` lock-free per-thread job-system
  timeline lanes, and Vulkan/OpenGL GPU phase spans), live console watch
  expressions, unified per-subsystem resource/VRAM residency counters
  (`CORE-13`), hashed warning-count/regex filter inspection (`CORE-17`), and
  interactive in-viewport light, reflection-probe, and
  PBR material tuning controls. Any persistence of scene/light edits must route
  through the transactional map document service (`TOOL-01`/`TOOL-02`) with
  cheat and pure-server guards enforced in multiplayer. Acceptance: zero frame
  overhead and zero allocations when inactive; works cleanly on OpenGL and
  Vulkan with zero validation errors; live light/probe adjustments remain
  non-destructive unless explicitly saved, and never modify retail PK4s or
  bypass multiplayer restrictions.
  Progress, 26 December 2026: landed the opt-in, allocation-free developer
  profiler overlay (`com_showProfiler 0|1|2`, `com_profilerTimelineWindowMs`,
  `com_profilerWarningFilter`, `com_profilerPause`; `src/framework/DeveloperProfilerMath.h`,
  `src/framework/Console.cpp`, `src/framework/WarningSummary.h`,
  `src/renderer/RenderSystem.{h,cpp}`, `src/renderer/RendererMetrics.{h,cpp}`,
  `src/renderer/Vulkan/VulkanDevice.{h,cpp}`, `RENDER_API_VERSION 47`,
  `GAME_API_VERSION 71`, localized across all 12 language tables via
  `#str_234430`–`#str_234441` with UTF-8 codepoint-safe clipping) providing live
  CPU phase-stacked + GPU frame-time graphs, non-overlapping budget pills,
  Vulkan `VK-09` parallel-recording/async-compute and OpenGL pass-timer
  readouts, prioritized live per-thread `CORE-18`/`CORE-20` job-system timeline
  lanes (`Main`, `RenderThread`, `FG-*`, `BG-*`), unified `CORE-13` asset/VRAM/LRU
  residency panels (textures, models, and audio), and live-filterable `CORE-17`
  hashed warning counts while keeping the central 3D viewport unobstructed and
  paying zero allocations / zero timeline recording when `com_showProfiler 0`.
  Verified via `openq4-timeline-profiler` (MSVC + Meson Linux Clang 18
  TSan/ASan+UBSan + ARM64), `multithreading_parity_gate.py`, and live staged
  `.install/` SP `game/airdefense1` & `game/hub2` captures across `1920×1080`,
  `1280×720`, and `800×600` (English, Russian, Ukrainian; pause, live filter
  updates, `vid_restart`, and audio residency) on both Vulkan
  (`r_vkValidation 1`, `r_vkRenderThread 2`: `0` errors) and OpenGL
  (`r_ignoreGLErrors 0`: `0` errors). Remaining: live console watch expressions,
  regex warning filtering, and interactive in-viewport light/probe/PBR tuning
  routed through transactional map document saves (`TOOL-01`/`TOOL-02`).
