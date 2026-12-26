# Portable Job System

openQ4 now owns a portable bounded job service for coarse engine work. It is
available in client, tool, and dedicated builds without changing Quake 4 asset,
save, demo, or network formats. Its first production consumer is the learned
level-load read/decode pipeline: workers read independently opened,
identity-checked source handles, perform the PK4 inflation reached by those
reads, validate supported source framing plus whole-buffer integrity, and
publish a sealed immutable DTO. Resource owners still perform asset-specific
parse/decode, validation, adoption, and upload on their established main path;
no live renderer, audio, archive, or game state is mutated by those jobs.

The architecture was informed by id Software's GPLv3
[Doom 3 BFG `idParallelJobList`](https://github.com/id-Software/DOOM-3-BFG/blob/1caba1979589971b5ed44e315d9ead30b278d8b4/neo/idlib/ParallelJobList.h).
The implementation is original openQ4 code. It deliberately replaces BFG's
platform-specific worker assumptions and spinning list wait with portable C++
threads and condition variables, explicit saturation, and cooperative
cancellation. Both projects use GPLv3-compatible licensing; no BFG source file
was copied into this subsystem, so the audited BFG-lineage source-file count is
unchanged.

## Runtime policy and lifecycle

`idCommon` initializes the engine-owned service before commands and higher-level
runtime systems can submit work. Shutdown stops admission, requests cancellation,
waits for running callers and workers, and joins every worker before network,
session, renderer, or other subsystem teardown begins.

The startup-only controls are:

- `jobs_enable 1` enables threaded scheduling. Setting it to `0` never discards
  work; accepted lists execute inline in deterministic insertion order.
- `jobs_deterministic 1` selects the same synchronous implementation for tests
  and debugging. Dedicated builds default this setting to `1`, so they create no
  background job workers unless explicitly configured otherwise; threaded
  client execution requires `jobs_enable 1` with `jobs_deterministic 0`.
- `jobs_numThreads 0` reserves one hardware thread when possible and clamps the
  worker count to 1-32. An explicit value selects that bounded count.
- `jobs_queueCapacity 64` bounds admitted lists and accepts values from 1-1024.

Synchronous work participates in the same active-list and quiescence contract as
threaded work. A concurrent `CancelAll`, `WaitAll`, or shutdown therefore sees
and joins an inline list running on another submitting thread. Concurrent inline
submissions sleep until their submit sequence reaches the front rather than
spinning.

### Level-load read/decode consumer

The level-load manager validates an exact learned manifest and applies its own
entry, per-file, staging/decode aggregate-byte, and read/decode chunk budgets
before creating one high-priority list. Every candidate file is opened through
ordinary VFS and pure-PK4 policy on the main thread, and its current path, size,
loose timestamp, and PK4 checksum must match before admission. Workers perform
bounded reads, PK4 inflation, typed framing validation for supported RIFF/WAVE,
Ogg, PNG, and JPEG sources, and whole-buffer transport/SHA-256 integrity walks with
cooperative cancellation. DDS and other owner-specific formats remain opaque.
Complete results become sealed immutable DTOs backed by shared byte arrays;
partial, malformed, late, failed, or cancelled results are never published.

When an owner later opens a resource, the normal VFS lookup runs first. Only an
already-ready exact-identity result may replace the bytes behind that authorized
handle, without waiting. Image, sound, model, world, collision, declaration,
GUI, effect, skin, animation, and raw-file owners therefore keep their ordinary
asset-specific parse/decode/adopt/upload behavior and source fallback. Map
failure, unload, filesystem restart, module reload, and shutdown cancel and join
the generation before dependent state is released.

`com_levelLoadModernization 0` disables the complete experimental consumer;
when explicitly enabled, `com_levelLoadPreload 0` disables preload without
disabling validated generated model/world/collision payloads. If the scheduler is deterministic,
disabled, saturated, or unavailable, the admitted bounded batch runs inline;
unadmitted sources continue through ordinary VFS reads. The exact campaign key,
budgets, controls, rollback, and still-pending promotion evidence are documented
in [Level-Load Cache Modernization](loading-cache-modernization.md).

## Submission contract

Each `idJobList` declares fixed job and dependency capacities when it is created.
The implementation also fails closed above 1,048,576 jobs or 256 dependencies
per list. Combined with the configured active-list bound, this places a finite
upper limit on admitted work. Scheduler list and worker storage is reserved
before workers start; admission, dependency refresh, cancellation, and teardown
do not grow scheduler-owned containers. Job functions receive their payload,
worker index, and an `idJobCancellationToken`; payload ownership and lifetime
remain the caller's responsibility through the list's terminal state.

Admission returns an explicit `idJobSubmitResult`. In particular,
`QUEUE_FULL` leaves the list in its building state so the owner can wait for its
own safe join point and retry. Work is never silently dropped or placed in an
unbounded overflow queue. Callers must handle every non-success result; the
service does not guess whether blocking, inline fallback, or cancellation is
safe for a consumer.

Dependencies are deliberately chronological: a list may depend only on a list
already submitted to the same service. Self-dependencies, duplicate edges,
foreign-service lists, unsubmitted dependencies, and reverse edges into an
already-submitted list fail closed. This makes a dependency cycle
unrepresentable. A dependent list sleeps until all prerequisites complete and
is cancelled if a prerequisite fails or is cancelled.

Lists have low, normal, or high priority. Higher priority wins initially, while
every skipped runnable list gains a scheduling age. At the starvation threshold,
aged lists enter a primary oldest-age selection class which ignores base
priority; equal ages use the monotonic submit sequence. A continuously runnable
low-priority list therefore runs after a bounded number of dispatches even when
nine or more earlier high-priority lists remain runnable. Selection is
deterministic even though completion timing with multiple workers is necessarily
concurrent.

Cancellation is cooperative. Jobs that have not started are accounted for and
never invoked; running jobs must poll `context.IsCancellationRequested()` and
leave their own data in a safe state. List waits, worker waits, dependency waits,
and shutdown waits all use condition variables. There is no spin or sleep-poll
loop in the scheduler.

## Diagnostics and validation

`jobsStats` prints current admission, queue high-water, running/sleeping worker,
completion, rejection, cancellation, failure, wake, priority-promotion,
execution-time, and wait-time counters. Per-list status and timing counters are
also available through the C++ API.

`jobsSelfTest` exercises engine-service execution, dependency ordering, batch
work, and counters in either threaded or synchronous mode. Automation should
require the exact versioned success prefix:

```text
jobsSelfTest PASS v1
```

Engine shutdown emits this exact clean-quiescence marker only after all accepted
work has reached a terminal state and every worker has joined:

```text
jobsShutdown PASS v1 initialized=0 queued=0 running=0
```

The focused native test covers deterministic inline execution, worker
parallelism, fixed capacities, retryable saturation, dependency and failure
propagation, self/cycle rejection, cooperative cancellation, low-priority aging,
threaded shutdown, and cancellation/join of an inline job submitted from another
thread. `tools/tests/parallel_job_system.py` keeps the production lifecycle,
public contract, build registration, and documentation wired into the default
validation suite.

## Consumer boundary and promotion evidence

Production consumers must have immutable inputs, caller-owned result storage,
and an explicit main-thread join point. The learned preload consumer meets that
contract with a worker-produced framing/integrity DTO whose generation, semantic
type, authoritative source identity, frame metadata, transport checksum,
SHA-256 integrity, and backing bytes are sealed before publication. This is a
real decode stage, but it deliberately stops before asset-specific owner parsing
or transformation. Future image/audio/model decode, transcode, upload, or
generated-cache preparation jobs require their own detached result and
main-owner adoption contract. Archive mutation, live game-state mutation, and
renderer API calls from arbitrary workers remain out of bounds.

The current light-grid CPU integration lives inside a dynamically loaded renderer
module. That module does not import the engine's `jobSystem` through
`RenderModuleAPI`, so wiring it directly would create an unresolved/duplicate
service boundary and unclear shutdown ownership. Light-grid work should adopt
the service only after a narrow renderer job import or engine-owned work packet
contract is designed; it remains outside this consumer migration.

The learned level-load read/framing pipeline is the first production migration.
`jobs_enable 1` and `jobs_enable 0` must still produce identical owner-visible
results even though one may stage reads concurrently and the other runs the
same bounded work inline. The 2026-08-19 current-build validation closed the
earlier local Milestone A lifecycle gate:
jobs-on and jobs-off `game/storage1` produced identical engine TGA bytes and
matching game state; both OpenGL modes and jobs-on Vulkan completed the repeated
`game/mcc_2` -> `game/storage1` -> `game/storage2` -> `game/storage1` ->
`game/tram1` campaign with clean shutdown markers; and five dedicated-server
runs each exited normally with exactly one synchronous self-test and one clean
shutdown marker.

Those runs used an immutable development runtime built from an uncommitted
source tree. Release promotion still requires the same evidence to be retained
from clean source and a freshly staged final package. Multiplayer evidence must
retain `ui_autoJoin 1` unless the join flow itself is under test. Milestone B's
new consumer parity, cancellation, corruption, memory, and timing evidence is
also still pending in
[loading-cache-modernization.md](loading-cache-modernization.md); the integrated
consumer is not itself a final performance or platform claim.

## Map-cycle and shutdown evidence (6 November 2026)

CORE-01 reran the map-cycle checks on the Windows x64 debugoptimized build with
a harness that records the process's private bytes after each load settles and
then quits. Each tour ran from a fresh save path against the installed retail
packages.

| Tour | Loads | Exit | Peak private MiB by lap | Jobs shutdown |
|---|---:|---|---|---|
| Dedicated, `mp/q4dm1`-`q4dm8` x3, `jobs_enable 1` | 24/24 | 0, 0.42 s after the last command | 391 / 427 / 427 | PASS |
| Dedicated, same, `jobs_enable 0` | 24/24 | 0, 0.41 s | 392 / 426 / 427 | PASS |
| SP client, airdefense1/airdefense2/hangar1/hangar2 x3 | 12/12 | 0, 2.3 s | 3,386 / 3,439 / 3,582 | PASS |
| SP client, airdefense1/hangar2 x6 | 12/12 | 0 | airdefense1 3,381-3,514; last four 3,462-3,489 | PASS |

The first lap loads each map's assets once; afterwards memory stays in a fixed
band. On the dedicated server it moves between about 370 and 427 MiB rather than
rising, with the same pattern whether jobs run threaded or inline. The client
needed six laps to show it: `airdefense1` rose for two visits and then held
within 27 MiB, and `hangar2` within 20 MiB. No run logged an error, and every
run's last line was `jobsShutdown PASS v1 initialized=0 queued=0 running=0`.
The SP client ran with a hidden window and OpenGL. These are local development
runs, not release packages, and no other platform was toured.

## Final-package qualification (6 November 2026)

CORE-01 repeated the checks on release-style packages built from clean source
at `00f4b4003` the way `manual-release.yml` builds them (`debugoptimized`,
`b_ndebug=true`, forced fallback dependencies, stable track, version 0.14.1)
and packed by `package_release.py`. Each package's `VERSION.txt` records that
commit with `openq4_dirty=false`. They were extracted and run in place, against
the installed retail packages, which stayed read-only.

| Package | SHA-256 |
|---|---|
| `openq4-0.14.1-windows-x64.zip` | `5dc827ebbd58b86f5711f9081b58af47536aec793dcc239c2f4cf8ef60e04db5` |
| `openq4-0.14.1-linux-x64.tar.xz` | `f7b5d6e16194f61c4c3c3df80444d45f74a4f12d8a7549a20ec7adb3744be933` |

Windows x64 ran on the development machine; Linux x64 ran on Ubuntu under WSL,
the client under Xvfb with Mesa llvmpipe. Memory is private bytes on Windows
and anonymous resident plus swapped memory on Linux, at each load's settle.

| Check | Windows x64 | Linux x64 |
|---|---|---|
| Dedicated `q4dm1`-`q4dm8` x3, `jobs_enable 1` | 24/24, lap peaks 389/423/421 MiB, exit 0.42 s after the last command | 24/24, 118/120/120 MiB, exit 0.2 s |
| Same, `jobs_enable 0` | 24/24, 390/423/424 MiB | 24/24, 118/120/120 MiB |
| Dedicated starts and quits | 5/5 exit 0, one synchronous self-test and one shutdown pass each; 5 packaged smokes pass | 5/5, the same; packaged smoke passes |
| SP campaign `mcc_2`-`storage1`-`storage2`-`storage1`-`tram1` | OpenGL jobs on and off and Vulkan jobs on: 5/5 loads each | Jobs on and off: 5/5 each |
| SP `airdefense1`/`hangar2` tour | 6 laps, peaks 3,338-3,449 MiB, last four laps within 30 MiB | 8 laps, 1,815-1,917 MiB (see below) |
| Jobs on/off parity, `game/storage1` | Four runs (on, off, both repeated): identical view, identical 2,837-line entity list | — |

Every run exited 0 with no logged error, and every run's last job line was
`jobsShutdown PASS v1 initialized=0 queued=0 running=0`. Every client log
records the effects system starting (`BSE Init`) and no dedicated log does:
the dedicated server kept its effects runtime disabled. The parity screenshots
are not byte-identical, but two runs with the same setting differ as much as jobs on
and off do (mean difference 3.2-4.5 against 5.9). The differences lie in the
animated smoke over the drop zone; the lift and player model match.

The Linux tours found a memory defect the Windows runs could not show. With
jobs on, every `airdefense1`/`hangar2` load added about 60 MiB: 2,370 MiB on
the first lap, 3,125 MiB by the eighth and still rising, against a flat
1,800-1,894 MiB with `jobs_enable 0`. Job workers allocate from their own glibc
heap arenas and the main thread frees that memory, so glibc kept the pages. The
engine now hands free heap memory back to the system after each level load
(`Sys_ReleaseFreeHeapMemory`, `malloc_trim` on glibc, nothing on Windows,
whose heap does this itself). The release costs 21-31 ms per load and is
reported by `com_showLevelLoadTimes`; with it, the same eight-lap tour peaks at
1,815-1,917 MiB, level with jobs off, and load times are unchanged.

Renderer budgets ran on the Windows package with the required benchmark
profile:

| Backend | Result |
|---|---|
| OpenGL | 9/9 required cases within budget. `storage2` and `medlabs` exceeded it while other clients shared the machine (CPU p95 28 and 58 ms) and pass on a quiet rerun (CPU p95 3.8 and 4.1 ms). |
| Vulkan | 9/9 required cases within budget. |

The optimized package exposed a timing assumption in `sp-storage1-second`:
720 settling frames at a 240 fps cap are only 3 s of game time, so both
backends sampled the starting lift still rising. The scene contract now also
waits 6 s of real time (`stock-entry-view-v2`), and the case passes on both
backends.

The [retail baseline](stock-asset-baseline.md) ran the Windows package against a
view of the 40 retail PK4s alone, bound to a manifest approved in a separate dry
run. SP capture on `storage1`, save and load, demo playback and the `q4dm1`
listen server and client all pass, within their per-map budgets on a quiet
machine; the engine screenshots show the expected scenes. A first attempt on
the shared machine failed only the server's p99 (154 ms): its
p50 stayed at 6-8 ms while isolated frames reached 150 ms, and the rerun's p99
was 9.8 ms.

macOS is a preview platform without maintainer hardware or retail assets on
continuous integration; its evidence comes from reporters through the macOS
evidence gate in [release completion](release-completion.md), not from CORE-01.

## Background asset work profile (6 November 2026)

CORE-03 profiled what level-load work is left on the main thread before moving
more of it to workers. A hidden-window SP load of `game/airdefense1` took
15.9 s: render world 0.3, game initialization 6.3, player spawn 0.5, media
finish 3.2 and settle 5.6. Image work in media finish was 1.6 s across 1,835
files: timestamp probes 181 ms, generated-image reads 61 ms, decode 721 ms and
GL upload 311 ms. One 32 MiB environment cube map was 236 ms of the decode.
The DDS prefetch already moves the reads of 1,750 of those files to workers.

Moving the remaining decode would save at most about 0.7 s, under 5% of the
load, and would need image programs and their buffers to cross threads; it is
not justified on this evidence. The profile did find work that was wasted
outright: dedicated servers read every prefetched image and discarded it. Only
a running renderer now prefetches (see
[Air Defense 1 evidence](airdefense1-optimization-evidence.md)).

## CORE-08 and CORE-12 parallel level-load and startup work (10 December 2026)

- **Shared `idJobSystem` parallel-for, model/animation/AAS workers and early DDS prefetch (`CORE-08`, `805632012`).**
  Exposed `idCommon::RunParallelFor` and `idCommon::GetParallelWorkerCount` across the engine/renderer/game ABI (`RENDER_API_VERSION` 40 -> 41, `GAME_API_VERSION` 66 -> 67), made `RenderGeometryTriSurf.cpp` and static-model parsers safe for worker execution, parallelized `.proc` and static-model surface cleanup, added map-wide and per-`modelDef` parallel `.md5anim` decode via `idDeclManager::GetDeclSourceText`, added parallel multi-AAS batch loading (`LoadAASBatch`), and started bounded direct-DDS prefetching during `gameInit` (`com_earlyImagePrefetch 1`).
  On Windows x64: `openq4-job-system-test.exe` and `parallel_job_system.py` pass; SP Vulkan `game/airdefense1` dropped from **4,189 ms** (`jobs_enable 0`) to **2,535 ms** (`jobs_enable 1` + `com_earlyImagePrefetch 1`, **-39.5%**) with identical parity (`1777 entities spawned`, `28313 interaction take 4983088 bytes`, `1753 of 1753 prefetched files taken`, `720–753` early during load, `jobsShutdown PASS`), and MP Vulkan `mp/q4dm1` dropped to **1,076 ms** (**-21.5%**).
- **Parallel startup declaration scanning (`CORE-12`, `4729f632f`).**
  Parallelized `idDeclManagerLocal::Init` (`src/framework/DeclManager.h`, `src/framework/DeclManager.cpp`) via `HuffmanCompressTextPure`, `idDeclFile::PreParseFromMemoryWorker`, and `AdoptPreParsed` in deterministic PK4-order batches (64 handles per batch) with serial fallback on warnings or errors. Across all **19,606 file-defined declarations in 1,787 files**, `openq4_declFingerprint` produced a **100% byte-identical SHA-256** (`5ea9f2edcda5595ff4cd6890d359f4a07aeb15c37e0ace34eb262a854a42851f`) versus `jobs_enable 0`, while cutting `Initializing Decls` from **477 ms to 285 ms (-40.3%)** and total startup-to-session time from **3,702 ms to 2,310 ms (-37.6%)**.
- **Cross-platform qualification and multi-map fix (`f812a8925`, closed 10 December 2026).**
  - Fixed a multi-map use-after-free in `idEarlyLevelImagePrefetch` (`src/renderer/ImageManager.cpp`) caught by the Linux 8-load tour: `DrainForHandoff()` and `Abort()` now clear `completedList` and reset `hasCompleted` so stale pointers from prior levels can never reach `ReclaimFinishedHandles()`.
  - **Linux x64 (GCC 13.3.0, Mesa GL 4.5 / Vulkan `lavapipe`):** all 6 CORE native Meson tests (`openq4-job-system`, `openq4-level-load-pipeline`, etc.) and `parallel_job_system.py` pass; dedicated `mp/q4dm1` matches across `jobs_enable 0` (`1,561 ms`), `jobs_enable 1` (`1,396 ms`), and `jobs_deterministic 1` (`1,489 ms`, `351` entities each, `0` errors, `jobsShutdown PASS`); SP client `game/airdefense1` drops `10,799 -> 9,993 ms` with exact `1777`-entity / `28313`-interaction parity; 24-load dedicated tour stays flat at `187.9 MiB` RSS with `Sys_ReleaseFreeHeapMemory`; and `openq4_declFingerprint` matches the Windows SHA-256 (`5ea9f2edcda5595ff4cd6890d359f4a07aeb15c37e0ace34eb262a854a42851f`) byte for byte across `jobs_enable 0` and `jobs_enable 1`.
  - **Linux ARM64 (`aarch64-linux-gnu-g++` Wayland cross-build + `qemu-aarch64`):** all 1,886 targets compile with exact `game_arm64.so` exports (`GetGameAPI`, `openQ4_Mem_GetModuleStats`, zero X11/GLX dependencies), and a multi-map dedicated smoke (`mp/q4dm1 -> mp/q4dm2 -> mp/q4dm1`) passes with `0` errors and `jobsShutdown PASS`. macOS follows the preview evidence gate.

## Phase 0: work-stealing frame-job foundation (`CORE-18`, 26 December 2026)

`idJobSystem` (`src/framework/ParallelJobSystem.h`, `src/framework/ParallelJobSystem.cpp`) now pairs the existing coarse `idJobList` service with a sub-millisecond, zero-allocation frame-job scheduler sharing the same engine-owned worker pool:

- **Lock-free work stealing & bounded pools:** per-worker fixed-capacity Chase-Lev deques (`4,096` slots, atomic cells for C++20/TSan-clean speculative thief reads) combined with bounded Vyukov MPMC injection queues (`8,192` FG / `4,096` BG) and pre-allocated frame-job (`8,192`) and generation-tagged counter (`2,048`) pools. Under extreme pool/queue saturation, excess frame jobs execute inline immediately so work is never dropped.
- **Atomic counters & lock-free continuations:** `SubmitFrameJobs`, `SubmitFrameJobsAfter`, `WaitForCounter`, `IsCounterComplete`, `ReleaseCounter`, and `ParallelForFrame`. Continuations attach via a generation-tagged 64-bit lock-free Treiber stack (`(generation << 32) | headSlot`) + `CONTINUATION_SEALED` atomic exchange, resetting tentative tail links on sealed/stale CAS exits and publishing full completion strictly after sealing so counter recycling and concurrent multi-attacher races cannot hijack or double-execute chains. `ParallelForFrame` uses 64-bit chunk indices, per-chunk `BACKGROUND` scratch scoping, and an RAII worker-drain guard (`CounterDrainGuard`) so exceptions can never unwind past stack-local state.
- **Caller-helps wait & adaptive spin-pause-park:** waiting threads actively pop/steal ready frame jobs before parking (eliminating nested worker-pool deadlock even with 1 worker). Foreground workers perform a bounded architectural pause (`jobs_spinMicroseconds`, default `50`, `0` disables) right after frame bursts before parking cleanly on `workCondition` (`0%` idle CPU).
- **Foreground/background QoS lanes & hybrid topology:** `idJobSystem::DetectCpuTopology()` detects hybrid P/E-core topologies (Windows `GetSystemCpuSetInformation`, macOS `hw.perflevel*`, Linux ARM/CPPC `cpu_capacity` and x86-64 `/sys/devices/cpu_core/cpus` + `cpu_atom/cpus`), splits workers into foreground (`idJobLane::FOREGROUND`, P-cores) and background (`idJobLane::BACKGROUND`, E-cores with Windows EcoQoS / macOS `QOS_CLASS_UTILITY` / Linux nice `+5` when `jobs_hybridQoS 1`), and remains work-conserving when either lane is idle.
- **Per-worker linear frame scratch allocator:** cache-line-separated bump slabs (`jobs_scratchKB`, default `256` KiB per worker + `16` external thread slots with epoch-validated thread-local identity and automatic slot reclamation on thread exit) supporting 16–4096 B absolute alignment, RAII `idJobScopedScratch` scopes (used automatically for background/`idJobList` jobs), and race-free lazy generation resets in `idCommonLocal::Frame()`.
- **Cross-module POD ABI (`src/framework/JobTypes.h`):** appended to `idCommon` (`RENDER_API_VERSION 46`, `GAME_API_VERSION 70`) with zero STL types and zero function-pointer aliasing; non-pumping `idCommon::RunParallelFor` dispatches on the lock-free frame path, and `R_TTFForEachGlyphBlock` (`src/renderer/tr_fontTTF.cpp`) now routes through `JOB_LANE_BACKGROUND` instead of spawning ad-hoc `std::thread` pools.
- **Deterministic parity:** `jobs_enable 0` and `jobs_deterministic 1` execute frame jobs, continuations, and `ParallelForFrame` chunks inline in exact insertion order with `workerIndex = 0`.

### Cross-platform & sanitizer validation (26 December 2026)

- **Windows x64 (Intel i7-13700H `topology=hybrid(12P/8E) -> workers=19 (fg=11 bg=8)`, NVIDIA RTX 4060 Laptop):**
  - Full MSVC `debugoptimized` build and `.install/` staging clean; `openq4-job-system` (**24 native suites**, including sync→threaded & 16→2 re-initialization epoch isolation, 24 sequential short-lived external-thread slot reclamation, `ParallelForFrame` exception drain/parity & per-chunk `BACKGROUND` scratch scoping, concurrent multi-attacher Treiber-stack seal races, `SubmitFrameJobsAfter` during `Shutdown()` ordering, 4,096-job work-stealing stress, 1/4-worker 5-level nested caller-helps, 9,000-job saturation fallback, and spin latency) passes 5/5 under MSVC (`0.38 s`, `0.39–1.91 µs` average `ParallelForFrame(64, grain=8)`) and 5/5 under Windows Clang 20 `-std=c++20 -O2 -Wall -Wextra -Werror` (`0.45–1.12 µs`). `openq4-level-load-pipeline`, `openq4-level-load-cache-format`, `openq4-engine-thread-adoption`, `openq4-checkpoint-{commit,preview,storage}`, `audio_decode_budget.py`, `parallel_job_system.py`, `performance_cvar_defaults.py` (`1020` cvars), and all 22 ABI/contract suites pass.
  - **Live gameplay parity:** SP `game/airdefense1` matches `1777` entities / `28313` interactions across Vulkan (`jobs_enable 1` + `r_vkValidation 1`: `gameInit 1,292 ms`, total `2,702 ms`, `830` frame jobs, `0` validation errors; `jobs_enable 0`: `gameInit 4,808 ms`, total `6,662 ms`) and OpenGL (`jobs_enable 1`: `949` frame jobs, `0` errors); MP dedicated `mp/q4dm1` matches `351` entities across `jobs_enable 1 + jobs_deterministic 0` (`752` frame jobs), `jobs_enable 0`, and `jobs_deterministic 1`. Every run ends in `jobsSelfTest PASS v1` and `jobsShutdown PASS v1 initialized=0 queued=0 running=0`.
- **Linux x64 & ARM64 (WSL Ubuntu 24.04 — GCC 13.3, Clang 18.1, `aarch64-linux-gnu-g++` + `qemu-aarch64`):**
  - All 24 suites of `ParallelJobSystemTest.cpp` compile with `-std=c++20 -Wall -Wextra -Werror` (0 warnings) and pass under Linux GCC 13 (`-O2`), Linux Clang 18 **ThreadSanitizer (`-fsanitize=thread`: 0 data races)**, Linux Clang 18 **ASan + UBSan (`-fsanitize=address,undefined` with `detect_stack_use_after_return=1`: 0 memory/UB errors)**, and Linux ARM64 cross-compile under `qemu-aarch64`.
- **Remaining:** full Linux/macOS/FreeBSD/Android engine builds, macOS AppleClang QoS/topology verification, and migrating remaining ad-hoc background pools where justified.

## Phase 4: timeline instrumentation, parity gates and power/core scaling (`CORE-20` / `TOOL-06`, 26 December 2026)

Phase 4 adds permanent lock-free observability, deterministic parity & sanitizer gates, power/topology scaling profiles, and an opt-in in-engine developer profiler overlay across the entire multithreading stack:

- **Zero-overhead-when-off lock-free timeline ring buffer (`src/framework/ParallelJobSystem.*`, `src/framework/JobTypes.h`):**
  - Lazily allocates `48` per-thread `TimelineSlotBuffer` rings (`512` all-atomic seqlock `TimelineCell`s each) only on first activation (`jobs_trace 1` or `com_showProfiler > 0`). When inactive, job execution performs a single relaxed atomic bool check with zero buffer allocation and `0` recorded events.
  - Exposes a cross-module POD instrumentation ABI (`RENDER_API_VERSION 47`, `GAME_API_VERSION 71`: `IsJobTimelineEnabled`, `GetJobTimelineClockMicroseconds`, `RecordJobTimelineSpan`, `SetCurrentThreadTimelineName`, `RunFrameParallelForNamed`, and RAII `idScopedJobTimeline`) wired across engine frame phases (`FrameWait`, `FrameEvents`, `FrameSession`, `FrameDraw`), renderer front-end/back-end (`FrontEnd`, `BackEnd`, `PortalEntCull`, `PortalLightCull`, `LightSurfPrep`, `MD5Joints`, `MD5Skin`, `EntScissor`, `AmbientEval`, `TTFGlyph`), Vulkan (`RenderThread` `VkRenderThread`, `VkDepthSec`, `VkInterSec`, `VkProjShSec`, `VkPtShSec`, `VkAsyncCompute` / `async.ssao`), 60 Hz game simulation (`SimAnim`, `SimAnimAuth`, `SimAnimPres`, `SimPhysics`, `SimDebris`, `AIPercept`, `BotSight`, `HordePercept`), and BSE (`BSERender`, `BSEEmit`).
  - `SnapshotTimelineEvents` prioritizes external threads (`Main`, `RenderThread`) and pre-filters active slots by generation/window so stale cleared or out-of-window slots never dilute fair-share per-slot quotas on bounded snapshots, while `FormatTimelineChromeTraceJson` (`jobsTraceExport`, `jobsTraceClear`, with strict relative-path / backslash / control-char validation) exports lossless Chrome/Perfetto Trace Event JSON (`schema: "core20-timeline-v1"`) with full metadata and JSON escaping.
- **Cross-platform core & power scaling profiles (`jobs_powerProfile`):**
  - Startup-only `jobs_powerProfile` (`auto`, `performance`, `balanced`, `powersave`; default `auto`) resolves `auto` to `powersave` on handheld/Steam Deck/Android/iOS or explicit low-power/Raspberry Pi hosts (honoring `OPENQ4_DISABLE_STEAMDECK_AUTODETECT`) and `performance` on desktop hosts.
  - `powersave` forces `spinUs=0` (immediate condition-variable park, zero idle CPU spin), enables hybrid QoS, and caps automatic workers (`<= 4`, while honoring explicit `jobs_numThreads`); `balanced` caps spin to `<= 15 µs` and reserves extra headroom on high-core hosts; `performance` preserves full core utilization and configured spin.
- **Opt-in in-engine developer profiler overlay (`TOOL-06`, `com_showProfiler 0|1|2`, `com_profilerTimelineWindowMs`, `com_profilerWarningFilter`, `com_profilerPause`):**
  - Strictly off by default (`com_showProfiler 0`) and allocation-free on the draw path (`src/framework/DeveloperProfilerMath.h`, `src/framework/Console.cpp`, `src/renderer/RenderSystem.{h,cpp}`, `src/renderer/RendererMetrics.{h,cpp}` with atomic RenderThread gating, `src/renderer/Vulkan/VulkanDevice.{h,cpp}` with mutex-guarded stats snapshot/reset, `src/framework/WarningSummary.h`, localized in all 12 languages via `#str_234430`–`#str_234441` with UTF-8 codepoint-safe clipping).
  - Renders live stacked CPU-phase + GPU frame-time graphs (with level-load/toggle history resets and collision-free `60Hz`/`120Hz`/`240Hz` budget pills), Vulkan `VK-09` parallel-recording/async-compute and OpenGL GPU pass-timer readouts, prioritized live per-thread `CORE-18`/`CORE-20` timeline lanes, `CORE-13` unified texture/model/audio VRAM & LRU residency bars, and live-filterable `CORE-17` warning counts (including while paused) while leaving the center 3D viewport open.
- **Permanent sanitizer & parity gates (`meson.build`, `tools/tests/multithreading_parity_gate.py`, CI workflows):**
  - Registered permanent Meson native targets `openq4-timeline-profiler` (`TimelineProfilerTest.cpp`), real-`src/cm` `openq4-cm-real-parallel` (`CollisionModelRealParallelTest.cpp`, linking production `src/cm/CollisionModel*.cpp` + `ParallelJobSystem.cpp`), and engine-independent `openq4-vulkan-parallel-record`.
  - Wired `tools/tests/multithreading_parity_gate.py` into `tools/validation/openq4_validate.py`, `.github/workflows/commit-validation.yml`, and `.github/workflows/push-verification.yml`, and added an automated Clang ThreadSanitizer step (`-Db_sanitize=thread`) running all 11 multithreading native tests inside `linux-sanitizer` in `.github/workflows/commit-validation.yml`; `--runtime` qualifies live 3-way SP `game/hub2` deterministic parity, Chrome trace JSON export, dedicated `mp/q4dm1` parity, and optional `--scaling` profile sweeps on `game/airdefense1`.

### Phase 4 validation evidence (26 December 2026)

- **Windows x64 (Intel i7-13700H `hybrid(12P/8E)`, NVIDIA RTX 4060 Laptop) & WSL2 Linux x64/ARM64:**
  - `12/12` MSVC native multithreading/profiler tests pass (`openq4-timeline-profiler`, `openq4-cm-real-parallel` `1,800 × 4 × 8` `100%` bit-exact, `openq4-job-system`, `openq4-simd-blend-joints`, `openq4-frame-memory-arena`, `openq4-bse-parallel-emit`, `openq4-collision-parallel`, `openq4-ai-visibility-cache`, `openq4-physics-island-solver`, `openq4-vulkan-parallel-record`, `openq4-warning-summary`, `openq4-level-load-pipeline`).
  - **Real Meson Linux Clang 18 ThreadSanitizer (`11/11`, `0` data races) & ASan+UBSan (`11/11`, `0` errors):** mirrors the exact `commit-validation.yml` TSan command across all 11 multithreading native targets including `openq4-timeline-profiler`, `openq4-job-system`, real-`src/cm` `openq4-cm-real-parallel` (`1,800 × 4 × 8`, `100%` bit-exact), and `openq4-vulkan-parallel-record`; Linux ARM64 `aarch64-linux-gnu-g++ -Wall -Wextra -Werror` + `qemu-aarch64` passes `TimelineProfilerTest`.
  - `24/24` Python ABI/contract/encoding suites (`multithreading_parity_gate.py`, `parallel_job_system.py`, `linux_sanitizer_ci.py`, `lang_table_encoding.py`, `openxr_vr_contract.py`, `performance_cvar_defaults.py` `1,031` cvars, `roadmap_index_contract.py`, etc.) and CI workflow YAML validation pass.
  - **Live staged `.install/` parity, scaling & visual captures:**
    - `multithreading_parity_gate.py --runtime` passes on **both Vulkan and OpenGL**: 3-way SP `game/hub2` (`threaded == deterministic == serial`) produces bit-exact `SIM_DIGEST 79da9c58c8e13f09` and `PHYSICS_DIGEST f8cdc37718e26eaa`, dedicated `mp/q4dm1` (`det-default == multicore`) matches `351` entities, and `game/airdefense1` scaling confirms `powersave` enforces `workers=4 (fg=3 bg=1)` with `spinUs=0` while scaling cuts load time `3,857 ms` (`serial-0`) to `3,163 ms` (`threads-8`).
    - Live SP `game/airdefense1` & `game/hub2` `TOOL-06` profiler captures (`com_showProfiler 1` & `2` at `1920×1080`, `1280×720`, and `800×600`, in English, Russian, and Ukrainian with live audio residency, warnings, filter match/zero-match, pause, and `vid_restart`) pass with **`0` Vulkan validation errors** (`r_vkValidation 1`, `r_vkRenderThread 2`, `r_vkParallelRecord 1`, `r_vkAsyncCompute 1`) and **`0` OpenGL errors** (`r_ignoreGLErrors 0`), export valid Chrome/Perfetto JSON traces (`7,863` events / `21` threads on Vulkan; `7,507` events / `20` threads on OpenGL), reject unsafe `jobsTraceExport` paths (`..`, absolute, drive letters, backslashes, non-`.json`, empty stem), and confirm `timeline=off(0 events)` when `com_showProfiler 0` and `jobs_trace 0`.
- **Remaining:** physical handheld/Steam Deck battery measurements, physical ARM64/macOS scaling runs, remote GitHub Actions TSan run confirmation, and `TOOL-06` watch expressions / regex filter / transactional light & PBR inspector controls.
