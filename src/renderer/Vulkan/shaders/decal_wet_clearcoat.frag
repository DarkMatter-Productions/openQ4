#version 450
#extension GL_GOOGLE_include_directive : require
#include "framebuffer_coords.glsl"

// REN-26: Shadow-gated wet-blood dielectric clearcoat fragment stage.
// Runs immediately after pre-fog decals (additive ONE, ONE; depth LEQUAL,
// depthWrite=FALSE, polygonOffset) so crisp Fresnel specular sheen and
// meniscus normal relief sit physically on top of dark blood pigment rather
// than being crushed by GL_ZERO, GL_ONE_MINUS_SRC_COLOR blending.
//
// Shadow gating reads the pre-decal lit scene luminance (set 1) so fresh
// blood in dark rooms or shadows never glows.

layout(set = 0, binding = 0) uniform sampler2D decalTex;
layout(set = 1, binding = 0) uniform sampler2D preDecalScene;

layout(push_constant) uniform DecalPushConstants {
    mat4 mvp;
    vec4 a; // xy = preDecalUVScale, zw = preDecalUVMax
    vec4 b; // xy = vpOriginGL, zw = invVpSize
    vec4 c; // x = fbHeight, y = preDecalFlipY (0 or 1), z = 0, w = 0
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
    vec4 coatParams;           // x = roughness, y = sheen, z = relief, w = lightCount
    vec4 lightPosRadius[4];    // xyz = world pos (or unit dir if w < 0), w = invRadius
    vec4 lightColor[4];        // rgb = light color
} decal;

layout(location = 0) in vec2 vTexCoord;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 4) in vec3 vWorldTangent0;
layout(location = 5) in vec3 vWorldTangent1;

layout(location = 0) out vec4 outColor;

vec3 SafeNormalize(vec3 v, vec3 fallback) {
    float len2 = dot(v, v);
    return len2 > 1.0e-8 ? v * inversesqrt(len2) : fallback;
}

float ExtractCoverage(vec4 tex, int covMode, vec4 vertColor) {
    if (covMode == 0) {
        return clamp(tex.a * vertColor.a, 0.0, 1.0);
    } else if (covMode == 1) {
        vec3 c = tex.rgb * vertColor.rgb;
        float raw = max(c.r, max(c.g, c.b));
        return smoothstep(0.08, 0.72, raw);
    } else if (covMode == 2) {
        float raw = 1.0 - min(tex.r, min(tex.g, tex.b));
        float fade = clamp(max(vertColor.r, max(vertColor.g, vertColor.b)) * vertColor.a, 0.0, 1.0);
        return smoothstep(0.08, 0.70, raw) * fade;
    } else {
        vec3 dev = abs(tex.rgb - vec3(128.0 / 255.0)) * 2.0;
        float raw = max(dev.r, max(dev.g, dev.b));
        float fade = clamp(min(vertColor.a, max(vertColor.r, max(vertColor.g, vertColor.b))), 0.0, 1.0);
        return smoothstep(0.08, 0.65, raw) * fade;
    }
}

void main() {
    // Compute derivatives strictly in uniform control flow before any discard.
    vec2 dUdx = dFdx(vTexCoord);
    vec2 dUdy = dFdy(vTexCoord);
    vec3 dPdx = dFdx(vWorldPos);
    vec3 dPdy = dFdy(vWorldPos);

    int flags = int(decal.cameraOriginAndFlags.w + 0.5);
    int covMode = flags & 7;

    vec4 centerTex = texture(decalTex, vTexCoord);
    float cov = ExtractCoverage(centerTex, covMode, vColor);
    if (cov <= 0.004) {
        discard;
    }

    // Shadow-accurate illumination gate from the pre-decal lit scene buffer.
    vec2 fragGL = vec2(gl_FragCoord.x, CanonicalWindowY(pc.c.x));
    vec2 vpUV = clamp((fragGL - pc.b.xy) * pc.b.zw, vec2(0.0), vec2(1.0));
    vec2 sampleUV = vec2(vpUV.x, (pc.c.y > 0.5) ? (1.0 - vpUV.y) : vpUV.y);
    vec2 sceneUV = clamp(sampleUV * pc.a.xy, vec2(0.0), pc.a.zw);
    vec3 preLit = textureLod(preDecalScene, sceneUV, 0.0).rgb;
    float preLuma = dot(preLit, vec3(0.2126, 0.7152, 0.0722));
    float shadowGate = smoothstep(0.015, 0.14, preLuma);
    if (shadowGate <= 0.001) {
        discard;
    }

    vec3 V = SafeNormalize(decal.cameraOriginAndFlags.xyz - vWorldPos, vec3(0.0, 0.0, 1.0));
    vec3 faceN = SafeNormalize(cross(dPdx, dPdy), vec3(0.0, 0.0, 1.0));
    if (dot(faceN, V) < 0.0) {
        faceN = -faceN;
    }
    vec3 N = SafeNormalize(vWorldNormal, faceN);
    if (dot(N, V) < 0.0) {
        N = -N;
    }
    vec3 T = SafeNormalize(vWorldTangent0 - N * dot(vWorldTangent0, N),
        SafeNormalize(cross(abs(N.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0), N), vec3(1.0, 0.0, 0.0)));
    vec3 B = SafeNormalize(vWorldTangent1 - N * dot(vWorldTangent1, N), cross(N, T));

    // Meniscus film-edge normal relief via 4-tap UV finite differences on
    // real visible film thickness (never adds isotropic glow on faint mist).
    float relief = clamp(decal.coatParams.z, 0.0, 1.0);
    vec3 coatN = N;
    if (relief > 0.001) {
        vec2 uvStep = clamp(max(abs(dUdx) + abs(dUdy), vec2(1.0 / 512.0)) * 1.5,
            vec2(1.0 / 512.0), vec2(0.035));
        float hR = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord + vec2(uvStep.x, 0.0), 0.0), covMode, vColor));
        float hL = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord - vec2(uvStep.x, 0.0), 0.0), covMode, vColor));
        float hU = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord + vec2(0.0, uvStep.y), 0.0), covMode, vColor));
        float hD = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord - vec2(0.0, uvStep.y), 0.0), covMode, vColor));
        vec2 gradUV = vec2(hR - hL, hU - hD);
        coatN = SafeNormalize(N - (T * gradUV.x + B * gradUV.y) * (relief * 1.35), N);
    }

    float roughness = clamp(decal.coatParams.x, 0.04, 0.50);
    float sheen = clamp(decal.coatParams.y, 0.0, 2.0);
    int numLights = clamp(int(decal.coatParams.w + 0.5), 0, 4);

    float alpha = roughness * roughness;
    float a2 = alpha * alpha;
    float broadRough = clamp(roughness * 2.4, 0.16, 0.48);
    float ba = broadRough * broadRough;
    float ba2 = ba * ba;
    float k = (roughness + 1.0);
    k = (k * k) * 0.125;
    const float F0 = 0.045;
    float NdotV = max(dot(coatN, V), 0.001);

    vec3 directSpec = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        if (i >= numLights) {
            break;
        }
        vec4 lp = decal.lightPosRadius[i];
        vec3 L;
        float atten;
        if (lp.w < 0.0) {
            L = SafeNormalize(lp.xyz, vec3(0.0, 0.0, 1.0));
            atten = 1.0;
        } else {
            vec3 toL = lp.xyz - vWorldPos;
            float dist = length(toL);
            L = toL / max(dist, 1.0e-4);
            float t = clamp(1.0 - dist * lp.w, 0.0, 1.0);
            atten = t * t;
        }
        float NdotL = max(dot(coatN, L), 0.0);
        if (NdotL > 0.0001 && atten > 0.001) {
            vec3 H = SafeNormalize(L + V, coatN);
            float NdotH = max(dot(coatN, H), 0.0);
            float VdotH = max(dot(V, H), 0.0);
            float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
            float D = a2 / max(3.14159265 * denom * denom, 1.0e-5);
            float bDenom = NdotH * NdotH * (ba2 - 1.0) + 1.0;
            float Db = ba2 / max(3.14159265 * bDenom * bDenom, 1.0e-5);
            float Gv = NdotV / (NdotV * (1.0 - k) + k);
            float Gl = NdotL / (NdotL * (1.0 - k) + k);
            float F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
            float spec = min(((D + Db * 0.28) * Gv * Gl * F) / max(4.0 * NdotV * NdotL, 0.001), 5.0);
            directSpec += decal.lightColor[i].rgb * (spec * NdotL * atten);
        }
    }

    float filmMask = smoothstep(0.16, 0.68, cov);
    float litScale = clamp(preLuma * 2.5, 0.0, 1.25);
    float fresnelV = F0 + (1.0 - F0) * pow(1.0 - NdotV, 4.0);
    vec3 envSheen = preLit * (fresnelV * 0.34) * sheen * shadowGate;
    vec3 coat = (directSpec * (shadowGate * litScale * sheen * 0.72) + envSheen) * filmMask;
    // Soft highlight shoulder prevents harsh 8-bit clipping on bright lamps.
    coat = coat / (vec3(1.0) + coat * 0.35);

    outColor = vec4(coat, 0.0);
}
