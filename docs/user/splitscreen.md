# Multiplayer Splitscreen

openQ4 supports local multiplayer splitscreen for up to **4 players** on one screen — playing together on a local listen server, fighting alongside or against bots, tackling **Horde mode** waves together, or joining remote LAN and dedicated servers over a single connection.

> **Multiplayer only:** Splitscreen is available in multiplayer modes (Deathmatch, Team DM, CTF, Clan Arena, Freeze Tag, Red Rover, Overload, Harvester, Domination, Attack & Defend, DeadZone, Tourney, Duel, and Horde mode). Single-player campaign, *The Awakening*, and SP Arena remain single-player.

> **Retained interface required:** Splitscreen runs on openQ4's retained interface (`ui_retained 1`, the default). If you launch with the legacy stock interface (`ui_retained 0`), splitscreen is refused with a localized notice and the session stays single-player.

## Quick start

1. Open **Multiplayer → Create Server** (or use the console before joining a server).
2. Set **Local Players** (`split_seats`) to `2`, `3`, or `4`.
3. Optionally pick **Split Layout** (`split_layout`):
   - `0` — **Auto** (chooses horizontal or vertical for 2 players based on your screen aspect ratio, 1+2 for 3 players, and a 2×2 grid for 4 players)
   - `1` — **Horizontal** (stacked top / bottom for 2 players)
   - `2` — **Vertical** (side-by-side left / right for 2 players)
4. Connect controllers for Players 2–4 (Player 1 can use keyboard + mouse or a controller) and start or join a multiplayer match.

## Controllers, keyboard & mouse

- **Keyboard + mouse** always form at most one seat (Seat 1 by default).
- **Controllers** bind per seat using SDL3 device instance IDs. Each controller's player LED / indicator reflects its assigned seat (1–4), and rumble / trigger feedback is routed independently per seat.
- **Hot-plug & reconnect:** If a guest controller disconnects mid-match, a localized notice appears only inside that player's viewport while the other players keep playing. Reconnecting the same controller automatically reclaims its seat.
- **Console lobby helpers:**
  - `splitscreen status` — shows active seats, client slots, assigned devices, and menu state.
  - `splitscreen seats <1-4>` — sets the desired local seat count.
  - `splitscreen layout <auto|horizontal|vertical>` — sets the 2P/3P split orientation.
  - `splitscreen swap <seatA> <seatB>` — swaps two seats' devices and profiles.
  - `splitscreen remove <seat>` — drops a local guest seat.

## Per-seat profiles & menus

Each guest seat (Players 2–4) inherits Player 1's global settings by default and can override its own display name, player model, preferred team, look inversion, stick speeds, dead zones, aim assist, rumble, FOV, and controller layout via archived cvars (`split_p2_*`, `split_p3_*`, `split_p4_*`):

| CVar pattern (`N` = `2`, `3`, `4`) | Purpose |
| --- | --- |
| `split_pN_name` | Display name for Player N |
| `split_pN_model` | Preferred player model (empty inherits default) |
| `split_pN_team` | Preferred team (`-1` auto, `0` Marine, `1` Strogg) |
| `split_pN_invertLook` | Invert look (`-1` inherit, `0` off, `1` on) |
| `split_pN_yawSpeed` / `split_pN_pitchSpeed` | Stick turn speed in deg/s (`0` inherits) |
| `split_pN_fov` | Per-seat horizontal FOV override (`0` inherits) |
| `split_pN_rumble` / `split_pN_rumbleScale` | Per-seat controller vibration toggle and scale |
| `split_pN_aimAssist` | Per-seat aim-assist level (`-1` inherits, `0`–`3`) |

- **Per-seat pause overlay:** Pressing **Start** on a guest controller opens a compact menu inside that player's own viewport (Resume, Spectate / Join, Switch Team, Toggle Invert Look, Close Menu) while all other local players continue playing uninterrupted.
- **Independent spectating:** Any seat can toggle between playing and spectating independently (`splitscreen seatSpectate <seat 0-3> [Play|Spectate]` or via that seat's pause menu), or switch teams independently (`splitscreen seatTeam <seat 0-3> [Marine|Strogg]`).

## Joining LAN & dedicated servers

When a splitscreen client connects to a remote or dedicated server (protocol `2.44`), all local seats travel over **one UDP connection** using union-PVS snapshots and multiplexed per-seat commands:

- Every local seat occupies a full server player slot with its own name, model, score, lag compensation, and player identity.
- Server operators control splitscreen admission with two server-info cvars (also exposed in **Create Server**):
  - `si_allowSplitscreen` (default `1`) — allow or refuse remote splitscreen guests.
  - `si_splitscreenMaxGuests` (default `3`, range `0`–`3`) — cap the number of local guests per remote connection.
- Every seat counts against `si_maxPlayers` and `net_serverMaxClientsPerAddress`. If a server does not have room for all requested local seats, the connection is refused atomically with a clear localized message instead of spawning partial seats.

## Audio & display tuning

- **Multi-listener audio:** Up to 4 listeners run simultaneously. Shared world sounds spatialize and attenuate from the nearest local listener so explosions and weapons never double up in volume. Private announcer lines, pickup chimes, and hit feedback route cleanly without bleeding across seats.
- **Resolution scale & dividers:**
  - `split_resScale` (`0` = automatic per-seat scaling by layout, or explicit `50`–`100` percent) keeps frame rates smooth across 2P, 3P, and 4P.
  - `split_dividers` (default `1`) draws a crisp 2 px separator between viewports.
  - `split_lateLook` (default `1`) enables per-seat late look for responsive aiming on high-refresh displays.
  - `split_debugFocusSeat` (default `-1`, or `0`–`3`) temporarily focuses one seat full-screen for inspection.

## Multi-view demo playback

Multi-view demos (`.mvd`) recorded during a splitscreen session store the active seats in an optional metadata record. Set `mvd_splitPlayback 1` (default) to replay the recording in splitscreen layout, or `mvd_splitPlayback 0` to replay in a single viewport with standard follow and free-camera controls.
