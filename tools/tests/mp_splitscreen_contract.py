#!/usr/bin/env python3
"""Static and structural contract for MP-25 multiplayer splitscreen (up to 4 seats).

Guards Decisions D1-D6 and Stages 1-7 across engine, game, renderer, audio, UI,
networking, MVD, and all 12 shipped localization tables.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

LANG_FILES = (
    "brazilian_openq4.lang",
    "czech_openq4.lang",
    "english_openq4.lang",
    "french_openq4.lang",
    "german_openq4.lang",
    "hungarian_openq4.lang",
    "italian_openq4.lang",
    "polish_openq4.lang",
    "russian_openq4.lang",
    "spanish_openq4.lang",
    "turkish_openq4.lang",
    "ukrainian_openq4.lang",
)

SPLITSCREEN_KEYS = tuple(f"#str_{code}" for code in range(234400, 234430))


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def main() -> int:
    # 1. Core pure headers & constants
    split_h = read("src/framework/Splitscreen.h")
    split_net_h = read("src/framework/SplitscreenNetwork.h")
    multi_snd_h = read("src/sound/MultiListener.h")
    require(split_h, "MAX_SPLITSCREEN_SEATS = 4", "Splitscreen.h")
    require(split_h, "ComputeSplitscreenLayout(", "Splitscreen.h")
    require(split_h, "ComputeSplitscreenResolutionScale(", "Splitscreen.h")
    require(split_net_h, "SPLITSCREEN_PROTOCOL_MINOR = 44", "SplitscreenNetwork.h")
    require(split_net_h, "EvaluateSplitscreenConnect(", "SplitscreenNetwork.h")
    require(split_net_h, "EncodeMultiSeatDemoMeta(", "SplitscreenNetwork.h")
    require(split_net_h, "DecodeMultiSeatDemoMeta(", "SplitscreenNetwork.h")
    require(multi_snd_h, "ResolveMultiListenerEuclidean(", "MultiListener.h")

    # 2. Protocol 2.44 & ABI versions (D1)
    async_net_h = read("src/framework/async/AsyncNetwork.h")
    oob_h = read("src/framework/async/OutOfBandReply.h")
    game_h = read("src/game/Game.h")
    game_local_h = read("src/game/Game_local.h")
    game_net_cpp = read("src/game/Game_network.cpp")
    render_h = read("src/renderer/RenderSystem.h")
    require(async_net_h, "const int ASYNC_PROTOCOL_MINOR\t\t= 44;", "AsyncNetwork.h")
    require(async_net_h, "SERVER_RELIABLE_MESSAGE_SEAT_GAME", "AsyncNetwork.h")
    require(async_net_h, "CLIENT_UNRELIABLE_MESSAGE_MULTISEAT_USERCMD", "AsyncNetwork.h")
    require(async_net_h, "CLIENT_RELIABLE_MESSAGE_SEAT_GAME", "AsyncNetwork.h")
    require(async_net_h, "CLIENT_RELIABLE_MESSAGE_SEAT_CLIENTINFO", "AsyncNetwork.h")
    require(oob_h, "CAPABILITY_SPLITSCREEN = 1 << 1;", "OutOfBandReply.h")
    require(oob_h, "SPLITSCREEN_CONNECT_TAG = 0x4f513453;", "OutOfBandReply.h")
    require(game_h, "GAME_API_VERSION", "Game.h")
    require(game_h, "ServerWriteMultiSeatSnapshot(", "Game.h")
    require(game_h, "SetLocalClients(", "Game.h")
    require(game_local_h, "const int GAME_SNAPSHOT_PROTOCOL\t\t\t= 44;", "Game_local.h")
    require(game_net_cpp, "GAME_SNAPSHOT_PROTOCOL_243", "Game_network.cpp")
    require(game_net_cpp, "GAME_SNAPSHOT_PROTOCOL_242", "Game_network.cpp")
    require(game_net_cpp, "GAME_SNAPSHOT_PROTOCOL_LEGACY", "Game_network.cpp")
    require(game_net_cpp, "GAME_SNAPSHOT_PROTOCOL_RETAIL", "Game_network.cpp")
    require(game_net_cpp, "GAME_UNRELIABLE_MESSAGE_SEAT_TARGET", "Game_network.cpp")
    require(render_h, "SetActiveViewSlot(", "RenderSystem.h")
    require(render_h, "SetUIViewportOverride(", "RenderSystem.h")
    require(render_h, "SetScenePresentViewport(", "RenderSystem.h")

    # 3. Multiplexed server/client transport & D2 atomic admission
    server_cpp = read("src/framework/async/AsyncServer.cpp")
    client_cpp = read("src/framework/async/AsyncClient.cpp")
    require(server_cpp, "EvaluateSplitscreenConnect(", "AsyncServer.cpp D2 admission")
    require(server_cpp, "ServerWriteMultiSeatSnapshot(", "AsyncServer.cpp union-PVS snapshot")
    require(server_cpp, "case CLIENT_UNRELIABLE_MESSAGE_MULTISEAT_USERCMD:", "AsyncServer.cpp multi-seat usercmd")
    require(server_cpp, "case CLIENT_RELIABLE_MESSAGE_SEAT_CLIENTINFO:", "AsyncServer.cpp seat clientinfo")
    require(server_cpp, "case CLIENT_RELIABLE_MESSAGE_SEAT_GAME:", "AsyncServer.cpp seat reliable game")
    require(server_cpp, "SERVER_RELIABLE_MESSAGE_SEAT_GAME", "AsyncServer.cpp seat reliable send")
    require(server_cpp, "if ( client.clientState == SCS_FREE || client.isSplitGuest )", "AsyncServer.cpp guest packet guard")
    require(client_cpp, "CLIENT_UNRELIABLE_MESSAGE_MULTISEAT_USERCMD", "AsyncClient.cpp multi-seat usercmd")
    require(client_cpp, "case SERVER_RELIABLE_MESSAGE_SEAT_GAME:", "AsyncClient.cpp seat reliable receive")
    require(client_cpp, "SPLITSCREEN_CONNECT_TAG", "AsyncClient.cpp seat slot map")
    require(client_cpp, "SendGuestUserInfosToServer();", "AsyncClient.cpp guest userinfo push")

    # 4. D3 Retained-only & MP-only enforcement + D6 cheat-gated probes
    split_sys_cpp = read("src/framework/SplitscreenSystem.cpp")
    require(split_sys_cpp, "#str_234400", "SplitscreenSystem.cpp D3 Stock UI refusal")
    require(split_sys_cpp, "CanActivateSplitscreen(", "SplitscreenSystem.cpp policy gate")
    require(split_sys_cpp, "si_allowSplitscreen", "SplitscreenSystem.cpp server policy cvar")
    require(split_sys_cpp, "si_splitscreenMaxGuests", "SplitscreenSystem.cpp max guests cvar")
    require(split_sys_cpp, "net_allowCheats", "SplitscreenSystem.cpp D6 probe cheat gate")
    require(split_sys_cpp, "seatSpectate", "SplitscreenSystem.cpp seat spectate command")
    require(split_sys_cpp, "seatTeam", "SplitscreenSystem.cpp seat team command")

    # 5. Stage 3 renderer isolation (GL + Vulkan + Game_render + Session top-left coords)
    session_cpp = read("src/framework/Session.cpp")
    game_render_cpp = read("src/game/Game_render.cpp")
    draw_common_cpp = read("src/renderer/draw_common.cpp")
    vk_gui_cpp = read("src/renderer/Vulkan/vk_GuiExecutor.cpp")
    vk_post_cpp = read("src/renderer/Vulkan/vk_PostProcess.cpp")
    require(session_cpp, "DrawSplitscreenGame(", "Session.cpp")
    require(session_cpp, "SetScenePresentViewport( rect.uiX, rect.uiY, rect.uiW, rect.uiH )", "Session.cpp top-left viewport")
    require(game_render_cpp, "storedTemporalHistorySlots[", "Game_render.cpp temporal slots")
    require(draw_common_cpp, "rbTemporalSlots", "draw_common.cpp GL temporal slots")
    require(draw_common_cpp, "rbHDRExposureSlots", "draw_common.cpp GL HDR exposure slots")
    require(vk_gui_cpp, "vkDirectHistorySlots", "vk_GuiExecutor.cpp Vulkan temporal slots")
    require(vk_post_cpp, "vkHDRSlots", "vk_PostProcess.cpp Vulkan HDR slots")

    # 6. Stage 4 UI HUD isolation & Create Server verb parity
    ui_local_h = read("src/ui/UserInterfaceLocal.h")
    ui_retained_cpp = read("src/ui/UserInterfaceRetained.cpp")
    create_py = read("tools/ui/retained_create_server.py")
    require(ui_local_h, "remasteredSlots[", "UserInterfaceLocal.h per-seat HUD slots")
    for verb in ("createSplitSeats", "createSplitLayout", "createAllowSplitscreen", "createSplitMaxGuests"):
        require(ui_retained_cpp, f'"{verb}"', "UserInterfaceRetained.cpp Create Server allowlist")
        require(create_py, verb, "retained_create_server.py Create Server generator")

    # 7. Stage 5 multi-listener audio & per-seat rumble (D4)
    snd_world_cpp = read("src/sound/snd_world.cpp")
    snd_emitter_cpp = read("src/sound/snd_emitter.cpp")
    snd_system_cpp = read("src/sound/snd_system.cpp")
    require(snd_world_cpp, "idSoundWorldLocal::PlaceListeners(", "snd_world.cpp")
    require(snd_emitter_cpp, "ResolveMultiListenerEuclidean(", "snd_emitter.cpp")
    require(snd_system_cpp, "Sys_UpdateSeatJoystickRumble(", "snd_system.cpp")

    # 8. Stage 7 multi-seat MVD
    mvd_cpp = read("src/framework/async/MultiViewDemo.cpp")
    require(mvd_cpp, "MVD_FEATURE_MULTI_SEAT_VIEW", "MultiViewDemo.cpp")
    require(mvd_cpp, "MVD_RECORD_SPLIT_META", "MultiViewDemo.cpp")
    require(mvd_cpp, "mvd_splitPlayback", "MultiViewDemo.cpp")
    require(mvd_cpp, "DecodeMultiSeatDemoMeta(", "MultiViewDemo.cpp")

    # 9. All 30 localization keys present in all 12 language tables
    lang_dir = ROOT / "content/baseoq4/pak0/strings"
    for filename in LANG_FILES:
        text = (lang_dir / filename).read_text(encoding="utf-8")
        for key in SPLITSCREEN_KEYS:
            if not re.search(rf'"{re.escape(key)}"\s+"[^"]+"', text):
                raise AssertionError(f"Missing or empty localization key {key} in {filename}")

    print("mp_splitscreen_contract: ok (D1-D6, Stages 1-7, 12 languages x 30 keys verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
