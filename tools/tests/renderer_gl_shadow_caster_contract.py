#!/usr/bin/env python3
"""Contract checks for OpenGL shadow-map caster state and Intel program binary quirk.

Guards the fixes for the Intel Arc (Battlemage igxe2hpgicd64.dll) OpenGL-on-Vulkan
shadow-map caster crash (null vkState.stage[0] in UpdateVertexInputState):
- Every non-zero glUseProgramObjectARB() pass in draw_arb2.cpp and draw_common.cpp
  disables legacy GL_VERTEX_PROGRAM_ARB / GL_FRAGMENT_PROGRAM_ARB *before* binding
  the GLSL program, never after.
- Projected and point shadow-caster passes (classic and shared-world) enable
  GL_TEXTURE_COORD_ARRAY on unit 0, bind glTexCoordPointer alongside glVertexPointer
  for caster shaders that read gl_MultiTexCoord0, and restore it on every exit.
- Intel Windows OpenGL registers RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE,
  covers Arc B580 and Iris Xe in RendererCompatibilityGates_RunSelfTest(), and
  R_GLProgramBinaryCache_IsSupported() honors that quirk.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FAILURES: list[str] = []


def read(relative: str) -> str:
    raw = (ROOT / relative).read_bytes()
    try:
        return raw.decode("utf-8").replace("\r\n", "\n")
    except UnicodeDecodeError:
        return raw.decode("latin-1").replace("\r\n", "\n")


def function_body(source: str, signature: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"missing function: {signature}")
    brace = source.find("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1 : index]
    raise AssertionError(f"unterminated body for: {signature}")


def code_only(text: str) -> str:
    pattern = r"//[^\n]*|/\*[\s\S]*?\*/|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'"
    return re.sub(pattern, lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def check(condition: bool, message: str) -> None:
    if not condition:
        FAILURES.append(message)


def main() -> int:
    arb2 = read("src/renderer/draw_arb2.cpp")
    common = read("src/renderer/draw_common.cpp")

    for rel, text in (("src/renderer/draw_arb2.cpp", arb2), ("src/renderer/draw_common.cpp", common)):
        lines = code_only(text).splitlines()
        for idx, line in enumerate(lines, 1):
            if "glUseProgramObjectARB(" in line and not re.search(r"glUseProgramObjectARB\(\s*0\s*\)", line):
                following = "\n".join(lines[idx : idx + 6])
                check(
                    "glDisable( GL_VERTEX_PROGRAM_ARB )" not in following
                    and "glDisable( GL_FRAGMENT_PROGRAM_ARB )" not in following,
                    f"{rel}:{idx}: must disable ARB assembly programs before glUseProgramObjectARB",
                )

    for fn_sig in (
        "static bool RB_RenderShadowMap(",
        "static bool RB_RenderPointShadowMap(",
        "static bool RB_SharedWorldInteractionGLRenderProjectedMap(",
        "static bool RB_SharedWorldInteractionGLRenderPointMap(",
    ):
        body = code_only(function_body(arb2, fn_sig))
        en_pos = body.find("glEnableClientState( GL_TEXTURE_COORD_ARRAY );")
        dis_pos = body.rfind("glDisableClientState( GL_TEXTURE_COORD_ARRAY );")
        check(
            en_pos >= 0 and dis_pos > en_pos,
            f"{fn_sig} must enable and restore GL_TEXTURE_COORD_ARRAY for caster draws",
        )

    for fn_sig in (
        "static bool RB_ShadowMapDrawCasterChain(",
        "static bool RB_PointShadowMapDrawCasterChain(",
        "static void RB_SharedWorldInteractionGLSubmitMapCaster(",
    ):
        body = code_only(function_body(arb2, fn_sig))
        check(
            "glVertexPointer(" in body and "glTexCoordPointer(" in body,
            f"{fn_sig} must supply glTexCoordPointer alongside glVertexPointer",
        )

    for fn_sig in (
        "static void RB_ShadowMapDrawPerforatedCasterProgram(",
        "static void RB_PointShadowMapFinishAlphaTestStage(",
        "static void RB_PointShadowMapDrawPerforatedCaster(",
        "static void RB_SharedWorldInteractionGLDrawProjectedMapCaster(",
        "static void RB_SharedWorldInteractionGLDrawPointMapCaster(",
    ):
        body = code_only(function_body(arb2, fn_sig))
        check(
            "glDisableClientState( GL_TEXTURE_COORD_ARRAY )" not in body,
            f"{fn_sig} must not disable GL_TEXTURE_COORD_ARRAY mid-pass before subsequent opaque casters",
        )

    caps_hdr = read("src/renderer/RendererCaps.h")
    caps_src = read("src/renderer/RendererCaps.cpp")
    shader_lib = read("src/renderer/ModernGLShaderLibrary.cpp")

    check(
        "RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE" in caps_hdr,
        "RendererCaps.h must define RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE",
    )
    check(
        "RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE" in caps_src
        and '"disableProgramBinaryCache"' in caps_src
        and '"Intel"' in caps_src
        and '"Build "' in caps_src,
        "RendererCaps.cpp must register and format the Intel Windows OpenGL program-binary quirk",
    )
    self_test = function_body(caps_src, "bool RendererCompatibilityGates_RunSelfTest( void ) {")
    check(
        "Intel(R) Arc(TM) B580 Graphics" in self_test
        and "Intel(R) Iris(R) Xe Graphics" in self_test
        and "RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE" in self_test,
        "RendererCompatibilityGates_RunSelfTest must cover Intel Arc B580 and Iris Xe program-binary quirk",
    )
    bin_supported = code_only(function_body(shader_lib, "bool R_GLProgramBinaryCache_IsSupported( void ) {"))
    check(
        "RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE" in bin_supported,
        "R_GLProgramBinaryCache_IsSupported must honor RENDERER_DRIVER_QUIRK_DISABLE_PROGRAM_BINARY_CACHE",
    )

    for failure in FAILURES:
        print("FAIL:", failure)
    if FAILURES:
        return 1
    print("renderer_gl_shadow_caster_contract: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
