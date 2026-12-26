# Multiplayer Splitscreen (MP-25)

This engineering record documents the architecture, settled decisions,
measured performance and network budgets, and verification evidence for
multiplayer splitscreen (`MP-25`) supporting 2 to 4 local players on one screen.

Splitscreen is **multiplayer only**: single-player campaign, *The Awakening*
(`q4xbase`), and SP Arena never activate multi-seat mode (`gameLocal.IsMultiplayerMode()`
and `idSplitscreenSystem` gate splitscreen exclusively to multiplayer sessions).

## Settled Design Decisions (D1–D6)

| Decision | Choice | Summary |
| --- | --- | --- |
| **D1 — Remote transport** | Multiplexed single connection (`ASYNC_PROTOCOL_MINOR = 44`, `GAME_SNAPSHOT_PROTOCOL = 44`) | One client UDP channel carries all seats: union-PVS snapshot with per-seat private player state + `CLIENT_UNRELIABLE_MESSAGE_MULTISEAT_USERCMD` + `SERVER/CLIENT_RELIABLE_MESSAGE_SEAT_GAME` + `CLIENT_RELIABLE_MESSAGE_SEAT_CLIENTINFO`. Legacy/retail demos (`43`, `42`, `41`, `85`) remain playable. |
| **D2 — Seat identity & server policy** | Full client slots + atomic admission | Every local guest occupies a real server client slot (`isSplitGuest`, `splitOwnerClientNum`, `splitSeatIndex`) with its own userinfo, name, model, team, score, and MP-17 identity. Admission atomically enforces `si_allowSplitscreen`, `si_splitscreenMaxGuests`, `si_maxPlayers`, and `net_serverMaxClientsPerAddress` before reserving slots; dropping the primary cascades cleanly to all owned guests, and map changes preserve guest bindings. |
| **D3 — Interface policy** | Retained UI only (`ui_retained 1`) | Splitscreen renders per-seat Retained HUDs and per-seat pause/settings overlays. Launching splitscreen under the legacy Stock UI (`ui_retained 0`) refuses activation with localized notice `#str_234420` and falls back to 1-player mode. |
| **D4 — Audio listener model** | Nearest-seat listener (`listeners[4]`) + per-seat private channels | `idSoundWorld::PlaceListeners()` installs up to four active listeners (`MultiListener.h`). World emitters resolve distance, attenuation, and spatialization against the nearest listener so shared world audio never doubles; `SCHANNEL_PRIVATE` / `listenerId` channels (announcer, hit tones, pickups) route cleanly to each local seat. |
| **D5 — Keyboard & mouse** | Single seat (Seat 0) | Keyboard + mouse together drive one seat; Steam Deck built-in controls map as one seat; additional seats bind independently to SDL3 gamepad instance IDs with per-seat rumble and PAD-08 player LEDs. |
| **D6 — Automated seats** | Cheat-gated seat probes | `splitscreen probe <seat> <fwd> <right> <yaw> <pitch> <buttons> <msec>` drives individual seats deterministically under `net_allowCheats 1` without synthesizing OS input events. |

## Architecture Overview (Stages 1–8)

### Stage 1 — Seats, Input, and Per-Seat Profiles
- **Core types & system:** `src/framework/Splitscreen.h`, `src/framework/SplitscreenSystem.h/.cpp` manage seat assignment, layout geometry (`ComputeSplitscreenLayout`), device binding, hot-plug/reconnect retention, lobby join state, and `split_p2_*`..`split_p4_*` profile namespaces.
- **Multi-gamepad & command generation:** `src/sys/sdl3/sdl3_backend.cpp` opens and routes every SDL3 gamepad instance ID (`VirtualController.inl` parity preserved); `src/framework/UsercmdGen.h/.cpp` maintains independent `idUsercmdGen` command streams per seat (`GetDirectUsercmdForSeat`, per-seat deadzones, sensitivity, inversion, aim assist, and rumble).

### Stage 2 — Listen-Server Multi-Seat & Game Module (`GAME_API_VERSION 69`)
- **Server & network bridge:** `idAsyncServer::InitLocalSeatClient`, `GetLocalSeatClients`, `DropLocalSeat`, and `LocalClientInput` (`src/framework/async/AsyncServer.cpp`) run extra local seats directly as networkless local clients alongside Seat 0.
- **Per-seat game context:** `src/game/Game_local.h/.cpp`, `Game_network.cpp`, `Player.cpp`, `PlayerView.cpp`, `Weapon.cpp`, `HitMarker.cpp`, `MultiplayerGame.cpp`, `Horde.cpp`, `IdentityHost.cpp`, `VoiceComms.cpp`, `ScorePlums.cpp`, `ItemTimers.cpp`, `TeamInfo.cpp`, and `mp/HitFeedback.cpp` route `GetLocalPlayer()` / `localClientNum` calls through the active seat draw/HUD context (`SetActiveLocalClient` / `ScopedLocalClient`), keeping scoreboards, voting, team balance, chat, hit feedback, and **Horde mode** wave HUD/tactical radar isolated per seat.

### Stage 3 — Split Views & Renderer Isolation (`RENDER_API_VERSION 45`)
- **Viewport & aspect correction:** `ComputeSplitscreenLayout` computes per-seat viewport rectangles with aspect-corrected FOV and crisp 2px matte dividers (`split_dividers 1`) across 2P horizontal, 2P vertical, 3P (`1+2`), and 4P (`2x2`) layouts (`split_layout 0=auto, 1=horizontal, 2=vertical`).
- **Per-seat history & effect isolation:** Temporal presentation (`TemporalPresentation.cpp`), HDR auto-exposure, motion blur history, and direct temporal history widen slot indexing across `MAX_TEMPORAL_HISTORY_SLOTS` (seat × eye) on both OpenGL (`draw_common.cpp`) and Vulkan (`vk_GuiExecutor.cpp`, `vk_PostProcess.cpp`, `vk_RayTracing.cpp`).
- **3P asymmetric tile-size scratch isolation:** In 3P (`1+2`), Seat 0 renders at full width (`W × H/2`) while Seats 1–2 render at half width (`W/2 × H/2`). Both backends maintain a lazy 2-bank post-process scratch pool (OpenGL `RB_POST_SCRATCH_BANKS` in `draw_common.cpp`, Vulkan `VK_POST_SCRATCH_BANKS` in `vk_PostProcess.cpp`) plus a bounded Vulkan splitscreen resize park/swap cache (`vk_Image.cpp`, `_smokeSceneColor` banking in `vk_GuiExecutor.cpp`). Zero extra targets are allocated in 1P/2P/4P, while 3P eliminates per-frame GPU image/FBO reallocation and render-thread sync stalls.
- **Vulkan screenshot & HDR composition safety:** `VK_TemporalPresentation_HDRCaptureInFrame` is gated with `!view->splitscreenActive` and `presentViewport` is plumbed through `VK_TemporalPresentation_DrawPendingSceneSpatial` and its blit fallback so earlier seats are never overwritten during HDR screenshot capture (`r_hdrToneMap 1`). `Game_render.cpp` flushes each seat's Retained HUD before leaving `SetUseUIViewportFor2D(true)`.

### Stage 4 — Retained HUD, Per-Seat Menus, Create Server UI & Localization
- **Per-seat Retained HUD & overlays:** `RetainedUI.cpp`, `RetainedHud.cpp`, `UserInterfaceRetained.cpp`, and `Session_menu.cpp` confine each seat's HUD, hit markers, item timers, kill feed, and pause/settings overlay to that seat's viewport rectangle. Opening Seat `k`'s pause menu inhibits only Seat `k`'s gameplay input while all other seats keep playing.
- **Create Server controls & 12-language localization:** `tools/ui/retained_create_server.py` and `tools/ui/retained_tooltips.py` generate `createserver.rui` and `touch/createserver.rui` with `Local Splitscreen`, `Splitscreen Layout`, `Allow Splitscreen Guests`, and `Max Splitscreen Guests` rows; 30 localized strings (`#str_234400`..`#str_234429`) are authored across all 12 `content/baseoq4/pak0/strings/*_openq4.lang` tables.

### Stage 5 — Multi-Listener Audio & Per-Seat Rumble
- `src/sound/MultiListener.h` implements pure nearest-listener selection and attenuation weighting, integrated into `snd_world.cpp`, `snd_emitter.cpp`, and `snd_system.cpp` alongside per-seat private sound filtering and per-seat controller haptics.

### Stage 6 — Multiplexed Remote & Dedicated Networking (Protocol 2.44)
- **Connect & capability handshake:** `CAPABILITY_SPLITSCREEN = 1 << 1` and `SPLITSCREEN_CONNECT_TAG = 0x4f513453` (`OutOfBandReply.h`) negotiate guest slots atomically in `ProcessConnectMessage` (`AsyncServer.cpp`) and `ProcessConnectResponseMessage` (`AsyncClient.cpp`).
- **Reliable join-burst headroom & transport deduplication:** `ProcessUnreliableClientMessage` queues critical join reliables (`SendSyncedCvarsToClient`, `SendEnterGameToClient`, primary and guest `ServerClientBegin`, and `ServerWriteInitialReliableMessages`) ahead of `SendPendingUserInfo`, and `RunFrame`/`SendUserInfoBroadcast` hold 8 KiB (`SPLITSCREEN_PENDING_USERINFO_RESERVE_BYTES`) when serving a multi-seat primary. `networkSystem->ServerGetClientTransportOwner( clientNum )` deduplicates shared world/instance/match/chat reliable sends (`rvInstance::JoinInstance`/`Populate`, `ServerSendInstanceReliableMessage*`, `SendChangedMatchViews`, and `ProcessChatMessage`) to once per physical connection instead of 4× per guest seat, preventing reliable queue overflow and repeated client `PopulateFromMessage()` stalls when a 4-seat splitscreen client joins a populated server over a high-RTT, lossy link.

### Stage 7 — Independent Spectating & Multi-Seat MVD
- Each seat can independently toggle between playing and spectating/following without affecting other local seats.
- `MultiViewDemo.h/.cpp` adds optional `MVD_FEATURE_MULTI_SEAT_VIEW` / `MVD_OPTIONAL_MULTI_SEAT` (`MVD_RECORD_SPLIT_META`) recording and strict `DecodeMultiSeatDemoMeta` validation, controlled on playback by `mvd_splitPlayback` (`1` restores the recorded multi-seat split layout; `0` plays a single primary viewport).

## Measured Performance & Network Budgets

### Frame-Time Scaling (Stage 8)

Measured on the Windows x64 reference machine (**NVIDIA GeForce RTX 4060 Laptop GPU**,
driver `591.74`), `mp/q4dm1` listen server with **4 bots** (`bot_minPlayers 4`),
`r_swapInterval 0`, `com_maxfps 0`, 3-second `framePacingSnapshot` after 2-second settle.
Window requested `1280×720` logical (`2560×1440` physical swapchain on Vulkan under 200%
Windows DPI scaling; `1280×720` framebuffer on OpenGL).

| Seats / Layout | OpenGL avg (`Hz`) | OpenGL p50 / p95 / p99 | Vulkan avg (`Hz`) | Vulkan p50 / p95 / p99 |
| --- | --- | --- | --- | --- |
| **1P (Full)** | `6.07 ms` (`164.7 Hz`) | `6.35 / 9.65 / 12.90 ms` | `4.79 ms` (`208.6 Hz`) | `4.10 / 6.55 / 11.80 ms` |
| **2P (`2×1` horiz)** | `6.88 ms` (`145.4 Hz`) | `5.65 / 10.65 / 14.35 ms` | `6.39 ms` (`156.6 Hz`) | `6.30 / 9.80 / 10.80 ms` |
| **3P (`1+2`)** | `12.07 ms` (`82.8 Hz`) | `11.80 / 18.70 / 21.80 ms` | `9.67 ms` (`103.4 Hz`) | `9.50 / 12.50 / 15.10 ms` |
| **4P (`2×2` grid)** | `17.04 ms` (`58.7 Hz`) | `16.40 / 22.90 / 27.25 ms` | `15.16 ms` (`66.0 Hz`) | `15.30 / 22.10 / 27.60 ms` |

*3P optimization delta:* Adding the 2-bank scratch pools and Vulkan resize park/swap
cache reduced 3P frame time from `22.73 ms` (`44.0 Hz`) to `12.07 ms` (`82.8 Hz`) on
OpenGL (−46.9%) and from `29.34 ms` (`34.1 Hz`) to `9.67 ms` (`103.4 Hz`) on Vulkan
(−67.0%, 3.03× speedup), restoring monotonic linear scaling across 1P → 2P → 3P → 4P
on both graphics backends.

### Dedicated-Server Network Bandwidth (Stage 6 & MP-08)

Measured with `com_showAsyncStats 1`, `net_serverSnapshotDelay 33` (30 snapshots/s),
`128,000 B/s` rate cap (`mp/q4dm1`):

| Scenario | Players (Seats + Bots) | Link Profile | Snapshots/s (avg bytes) | Server Out / In Rate | Overflows / Late Cmds |
| --- | --- | --- | --- | --- | --- |
| **2P Dedicated (GL)** | 2 + 0 | Loopback | `30/s` (`80–116 B`) | `4.4–7.4 KB/s` out · `4.5–5.6 KB/s` in | `0` / `0` |
| **4P Dedicated (GL)** | 4 + 0 | Loopback | `30/s` (`106–190 B`) | `6.2–10.2 KB/s` out · `6.7–9.1 KB/s` in | `0` / `0` |
| **2P Dedicated (VK)** | 2 + 0 | Loopback | `30/s` | `4.8–8.8 KB/s` out · `3.9–5.5 KB/s` in | `0` / `0` |
| **4P Dedicated (VK)** | 4 + 0 | Loopback | `30/s` | `7.5–13.8 KB/s` out · `6.5–9.2 KB/s` in | `0` / `0` |
| **4P Dedicated Impaired (MP-08)** | 4 + 4 (8 total) | `40 ms` latency, `15 ms` jitter, `3%` drop | `29–30/s` (`121–242 B`) | `8.5–14.1 KB/s` steady (`22.3 KB/s` join burst) · `6.8–9.6 KB/s` in | `0` overflows · `0` late cmds |

All measured steady-state rates stay well below 15% of the `128 KB/s` client rate cap
and comfortably inside MP-08's 1,132-byte unfragmented packet budget.

## Verification Evidence

### Automated Native & Contract Gates (All Passing)
- **Native C++ unit/contract suites (10/10):**
  - `openq4-splitscreen-core-test` (seat table, layout geometry, hot-plug/reconnect, profile namespaces, D2 policy)
  - `openq4-splitscreen-audio-test` (D4 nearest-listener selection, attenuation, private channel isolation)
  - `openq4-splitscreen-network-test` (D1 wire framing, multi-seat usercmd packing, MVD `MVD_RECORD_SPLIT_META` validation)
  - `openq4-splitscreen-render-test` (per-seat view rects, aspect-corrected FOV, temporal slot bounds)
  - Existing controller/network non-regression tests: `openq4-controller-aim-assist-test`, `openq4-controller-gyro-test`, `openq4-controller-look-test`, `openq4-controller-roster-test`, `openq4-connect-roster-test`, `openq4-voice-packet-test`
- **Python contract, localization, security & UI gates (9/9):**
  - `tools/tests/mp_splitscreen_contract.py`
  - `tools/tests/ui_retained_gate.py`
  - `tools/tests/lang_table_encoding.py`
  - `tools/tests/competitive_match_localization.py`
  - `tools/tests/network_security.py`
  - `tools/tests/oob_reply_contract.py`
  - `tools/tests/multiview_demo.py`
  - `tools/tests/repository_path_portability.py`
  - `tools/tests/roadmap_index_contract.py`

### Live Runtime & Visual Verification (OpenGL + Vulkan)
- **`tools/tests/mp_splitscreen_smoke.py --apis gl vk` (18/18 scenarios pass):**
  - Listen server on OpenGL and Vulkan: `2p_horiz` (with D6 independent seat motion, Seat 1 pause menu input inhibition, Seat 1 independent spectate, and multi-seat MVD recording), `2p_vert`, `3p`, `4p_grid`.
  - Dedicated server on OpenGL and Vulkan: `ded_2p`, `ded_4p`.
  - Policy & compatibility checks: `d2_disabled` (`si_allowSplitscreen 0`), `d2_guest_cap` (`si_splitscreenMaxGuests 1`), `d2_per_addr` (`net_serverMaxClientsPerAddress 2`), `d3_stock_ui_refusal` (`ui_retained 0`), and Stage 7 MVD playback (`mvd_splitPlayback 1` restoring 2-seat view vs `mvd_splitPlayback 0` forcing 1-seat view).
  - Automated per-tile luminance/variance validation confirms every splitscreen tile renders non-black 3D geometry on every OpenGL and Vulkan screenshot, backed by direct visual inspection across all layouts on both APIs.
- **Impaired 4P dedicated smoke (MP-08):** 4 seats + 4 bots over `net_forceLatency 40`, `net_forceJitter 15`, `net_forceDrop 3` passes cleanly with zero reliable overflows and 0 late commands.
- **Non-regression:** `tools/tests/mp_round_remote_smoke.py` passes cleanly (1P remote match unaffected).

## Remaining Human & Platform Gates

Implementation and automated Windows x64 OpenGL + Vulkan qualification for Stages 1–8
are complete. Formal closure of `MP-25` still requires the physical hardware and
cross-platform checks recorded in
[MP-25 human qualification checklist](mp-human-qualification.md#mp-25-multiplayer-splitscreen-by-hand):
- 2–4 physical gamepads (binding, hot-plug/reconnect mid-match, PAD-08 LEDs, per-seat feel)
- Per-seat pause menu and PAD-05 on-screen keyboard chat with real controllers
- D4 nearest-listener audio listening check by ear
- Multi-aspect (`21:9`, `4:3`) by-eye layout checks and **Horde mode** splitscreen play
- Linux and Steam Deck runs
