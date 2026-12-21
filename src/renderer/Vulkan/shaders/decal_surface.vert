#version 450

// REN-26: Shared vertex stage for reactive decal surface-mask and
// wet-blood clearcoat passes. Uses VK_EXTRA_VERTEX_DRAWVERT (idDrawVert)
// and VK_Exec_InteractionPipelineLayout (set 6 UBO + 128B push constants).

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec3 inTangent0;
layout(location = 4) in vec3 inTangent1;
layout(location = 5) in vec2 inTexCoord;

layout(push_constant) uniform DecalPushConstants {
    mat4 mvp;
    vec4 a;
    vec4 b;
    vec4 c;
    vec4 d;
} pc;

layout(set = 6, binding = 0, std140) uniform DecalSurfaceBlock {
    vec4 texMatS;
    vec4 texMatT;
    vec4 stageColor;
    vec4 modelRow0;
    vec4 modelRow1;
    vec4 modelRow2;
    vec4 cameraOriginAndFlags; // xyz = world viewOrigin, w = packed modeBits
    vec4 coatParams;           // mask pass: x=classSign(+1/-1), y=relief, z=0, w=0
                               // clearcoat: x=roughness, y=sheen, z=relief, w=lightCount
    vec4 lightPosRadius[4];
    vec4 lightColor[4];
} decal;

layout(location = 0) out vec2 vTexCoord;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec3 vWorldPos;
layout(location = 3) out vec3 vWorldNormal;
layout(location = 4) out vec3 vWorldTangent0;
layout(location = 5) out vec3 vWorldTangent1;

void main() {
    gl_Position = pc.mvp * vec4(inPosition, 1.0);

    vec4 st4 = vec4(inTexCoord.x, inTexCoord.y, 0.0, 1.0);
    vTexCoord = vec2(dot(st4, decal.texMatS), dot(st4, decal.texMatT));

    // flags bit 8 = SVC_MODULATE (multiply vertex color), bit 16 = SVC_INVERSE_MODULATE
    int flags = int(decal.cameraOriginAndFlags.w + 0.5);
    if ((flags & 8) != 0) {
        vColor = inColor * decal.stageColor;
    } else if ((flags & 16) != 0) {
        vColor = (vec4(1.0) - inColor) * decal.stageColor;
    } else {
        vColor = decal.stageColor;
    }

    vec4 pos4 = vec4(inPosition, 1.0);
    vWorldPos = vec3(
        dot(decal.modelRow0, pos4),
        dot(decal.modelRow1, pos4),
        dot(decal.modelRow2, pos4));
    vWorldNormal = vec3(
        dot(decal.modelRow0.xyz, inNormal),
        dot(decal.modelRow1.xyz, inNormal),
        dot(decal.modelRow2.xyz, inNormal));
    vWorldTangent0 = vec3(
        dot(decal.modelRow0.xyz, inTangent0),
        dot(decal.modelRow1.xyz, inTangent0),
        dot(decal.modelRow2.xyz, inTangent0));
    vWorldTangent1 = vec3(
        dot(decal.modelRow0.xyz, inTangent1),
        dot(decal.modelRow1.xyz, inTangent1),
        dot(decal.modelRow2.xyz, inTangent1));
}
