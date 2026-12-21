// openQ4 Vulkan direct-interaction effects:
// - REN-19: per-light screen-space contact shadows (2x2 Bayer-staggered depth
//   march with depth-guarded quad-derivative averaging, zero separate blur pass)
// - REN-22: asset-free analytical skin/flesh subsurface scattering (RGB wrapped
//   diffuse terminator + warm red-shifted shadow penumbra scatter)
//
// Included only by direct-light interaction shaders (interaction.frag,
// interaction_shadow.frag, interaction_shadow_point.frag, and
// interaction_rt_shadow.glsl). When both effects are disabled, csParams0.x == 0
// and sssParams.x == 0, reducing every helper to a zero-cost identity.

#ifndef VK_RT_SHADOW_SHADER
#include "framebuffer_coords.glsl"
#endif

layout(set = 6, binding = 1, std140) uniform InteractionEffectsBlock {
    vec4 csLightView;   // xyz = eye-space light pos (w=1) or unit dir toward light (w=0)
    vec4 csProj;        // x = P[0], y = P[5], z = P[8], w = P[9]
    vec4 csDepth;       // x = P[10], y = P[14], z = weaponDepthScale (1 or 2), w = fbHeight
    vec4 csViewport;    // xy = viewport origin (GL bottom-left px), zw = 1 / viewport size
    vec4 csDepthRect;   // xy = depth UV scale (vpW/texW, vpH/texH), zw = depth UV clamp max
    vec4 csParams0;     // x = strength (0 = disabled), y = length, z = thickness, w = steps
    vec4 csParams1;     // x = softness, y = bias, z = invFadeDist, w = unused
    vec4 sssParams;     // x = strength (0 = disabled), y = wrap, z = scatter, w = shadowTint
    vec4 decalParams;   // x = enabled (>0.5), y = matteRoughness, z = matteSpecDamp, w = bloodRoughness
} fx;

layout(set = 6, binding = 2) uniform sampler2D sceneDepthMap;
layout(set = 6, binding = 3) uniform sampler2D decalSurfaceMap;

bool DecalSurfaceActive() {
    return fx.decalParams.x > 0.5;
}

// Returns vec2(wet, matte) in [0, 1] at the current framebuffer pixel;
// exact vec2(0.0) when disabled or outside reactive decals.
vec2 SampleDecalSurfaceClass() {
    if (fx.decalParams.x <= 0.5) {
        return vec2(0.0);
    }
    ivec2 sz = textureSize(decalSurfaceMap, 0);
    if (sz.x <= 1 || sz.y <= 1) {
        return vec2(0.0);
    }
    ivec2 coord = clamp(ivec2(gl_FragCoord.xy), ivec2(0), sz - ivec2(1));
    vec4 m = texelFetch(decalSurfaceMap, coord, 0);
    if (m.a <= 0.004) {
        return vec2(0.0);
    }
    float signedClass = (m.r - (128.0 / 255.0)) * (255.0 / 127.0);
    return vec2(clamp(signedClass, 0.0, 1.0), clamp(-signedClass, 0.0, 1.0));
}

void ApplyDecalSurfaceClassic(inout vec3 diffuse, inout vec3 specular) {
    if (fx.decalParams.x <= 0.5) {
        return;
    }
    vec2 wm = SampleDecalSurfaceClass();
    if (wm.y > 0.001) {
        specular *= (1.0 - wm.y * clamp(fx.decalParams.z, 0.0, 1.0));
    }
    if (wm.x > 0.001) {
        specular *= (1.0 - wm.x * 0.70);
        diffuse *= mix(1.0, 0.92, wm.x);
    }
}

bool SkinSubsurfaceActive() {
    return fx.sssParams.x > 0.001;
}

vec3 EvaluateSkinSubsurfaceDiffuse(float rawNdotL) {
    float base = max(rawNdotL, 0.0);
    float s = clamp(fx.sssParams.x, 0.0, 1.0);
    if (s <= 0.001) {
        return vec3(base);
    }
    float wrap = clamp(fx.sssParams.y, 0.0, 1.0);
    float scatter = clamp(fx.sssParams.z, 0.0, 1.0);
    vec3 w = wrap * vec3(1.0, 0.52, 0.24);
    vec3 wrapped = max(vec3(rawNdotL) + w, vec3(0.0)) / (vec3(1.0) + w);
    float termBand = clamp(1.0 - abs(rawNdotL), 0.0, 1.0);
    float terminator = termBand * termBand * smoothstep(-wrap - 0.15, 0.25, rawNdotL);
    vec3 sssDiffuse = wrapped + vec3(1.0, 0.30, 0.12) * (scatter * 0.45 * terminator);
    return mix(vec3(base), sssDiffuse, s);
}

vec3 EvaluateSkinSubsurfaceShadow(float shadowFactor) {
    float sh = clamp(shadowFactor, 0.0, 1.0);
    float t = clamp(fx.sssParams.x, 0.0, 1.0) * clamp(fx.sssParams.w, 0.0, 1.0);
    if (t <= 0.001 || sh <= 0.0001 || sh >= 0.9999) {
        return vec3(sh);
    }
    vec3 gammaRgb = mix(vec3(1.0), vec3(0.65, 0.90, 1.12), t);
    return pow(vec3(sh), gammaRgb);
}

#ifdef VK_RT_SHADOW_SHADER
bool ContactShadowsActive() {
    return false;
}

float EvaluateContactShadow() {
    return 1.0;
}
#else
bool ContactShadowsActive() {
    return fx.csParams0.x > 0.001;
}

float ContactShadowViewZ(float depth01) {
    float ndcZ = depth01 * 2.0 - 1.0;
    float denom = ndcZ + fx.csDepth.x;
    if (abs(denom) < 1.0e-5) {
        denom = (denom < 0.0) ? -1.0e-5 : 1.0e-5;
    }
    return (-fx.csDepth.y) / denom;
}

// Must be called in dynamically uniform control flow (guarded only by
// ContactShadowsActive() and draw-uniform flags) so the 2x2 quad-derivative
// smoothing stays well-defined on every GPU.
float EvaluateContactShadow() {
    if (fx.csParams0.x <= 0.001) {
        return 1.0;
    }

    vec2 fragGL = vec2(gl_FragCoord.x, CanonicalWindowY(fx.csDepth.w));
    vec2 vpUV = (fragGL - fx.csViewport.xy) * fx.csViewport.zw;
    float weaponScale = fx.csDepth.z;
    bool weaponMode = weaponScale > 1.5;
    float fragDepth = clamp(gl_FragCoord.z * weaponScale, 0.0, 0.999999);
    float viewZ = ContactShadowViewZ(fragDepth);
    float viewDist = -viewZ;
    float distFade = 1.0 - smoothstep(0.65, 1.0, viewDist * fx.csParams1.z);

    float occlusion = 0.0;
    if (distFade > 0.001 && vpUV.x >= 0.0 && vpUV.y >= 0.0 && vpUV.x <= 1.0 && vpUV.y <= 1.0) {
        vec2 ndc = vpUV * 2.0 - 1.0;
        vec3 viewPos = vec3(
            -viewZ * (ndc.x + fx.csProj.z) / fx.csProj.x,
            -viewZ * (ndc.y + fx.csProj.w) / fx.csProj.y,
            viewZ);

        vec3 toLight = (fx.csLightView.w > 0.5)
            ? (fx.csLightView.xyz - viewPos)
            : fx.csLightView.xyz;
        float lightDist = length(toLight);
        if (lightDist > 1.0e-4) {
            vec3 rayDir = toLight / lightDist;
            float spaceScale = weaponMode ? 0.35 : 1.0;
            float rayLen = fx.csParams0.y * spaceScale;
            if (fx.csLightView.w > 0.5) {
                rayLen = min(rayLen, lightDist * 0.85);
            }
            float thickness = max(fx.csParams0.z * spaceScale, 0.25);
            float bias = fx.csParams1.y * spaceScale + viewDist * (weaponMode ? 0.0015 : 0.0025);
            float softness = clamp(fx.csParams1.x, 0.0, 1.0);
            int stepCount = clamp(int(fx.csParams0.w + 0.5), 4, 16);
            float invSteps = 1.0 / float(stepCount);

            // 2x2 quad-staggered Bayer start offset (0.125, 0.625, 0.875, 0.375)
            // paired with the depth-guarded 2x2 quad average below gives 4x
            // effective step density with zero speckle and no separate blur pass.
            int px = int(floor(gl_FragCoord.x)) & 1;
            int py = int(floor(gl_FragCoord.y)) & 1;
            float jitter = float(px * 2 + (px ^ py)) * 0.25 + 0.125;

            float edgeSoft = max(thickness * (0.15 + 0.55 * softness), 0.15);
            for (int i = 0; i < 16; ++i) {
                if (i >= stepCount) {
                    break;
                }
                float t = (float(i) + jitter) * invSteps;
                vec3 samplePos = viewPos + rayDir * (bias + rayLen * t);
                if (samplePos.z >= -0.25) {
                    break;
                }
                vec2 sampleNdc = vec2(
                    samplePos.x * fx.csProj.x / (-samplePos.z) - fx.csProj.z,
                    samplePos.y * fx.csProj.y / (-samplePos.z) - fx.csProj.w);
                vec2 sampleVpUV = sampleNdc * 0.5 + 0.5;
                if (sampleVpUV.x < 0.0 || sampleVpUV.y < 0.0 || sampleVpUV.x > 1.0 || sampleVpUV.y > 1.0) {
                    break;
                }
                vec2 depthUV = clamp(sampleVpUV * fx.csDepthRect.xy, vec2(0.0), fx.csDepthRect.zw);
                float rawDepth = textureLod(sceneDepthMap, depthUV, 0.0).r;
                if (weaponMode && rawDepth >= 0.4995) {
                    continue;
                }
                float sampleDepthZ = ContactShadowViewZ(clamp(rawDepth * weaponScale, 0.0, 0.999999));
                // View Z is negative in front of the camera: closer occluder has larger sampleDepthZ.
                float delta = sampleDepthZ - samplePos.z;
                if (delta > bias * 0.35 && delta < thickness + edgeSoft) {
                    float nearHit = smoothstep(bias * 0.35, bias + edgeSoft * 0.5, delta);
                    float farHit = 1.0 - smoothstep(thickness * 0.55, thickness + edgeSoft, delta);
                    float rayEndFade = 1.0 - smoothstep(0.70, 1.0, t);
                    vec2 border = min(sampleVpUV, vec2(1.0) - sampleVpUV);
                    float screenFade = smoothstep(0.0, 0.04, min(border.x, border.y));
                    occlusion = max(occlusion, nearHit * farHit * rayEndFade * screenFade);
                }
            }
        }
    }

    // Depth-guarded 2x2 quad averaging (uniform control flow): blends all four
    // staggered Bayer phases across each pixel quad while preserving silhouette edges.
    vec2 quadSign = vec2(
        ((int(floor(gl_FragCoord.x)) & 1) == 0) ? 1.0 : -1.0,
        ((int(floor(gl_FragCoord.y)) & 1) == 0) ? 1.0 : -1.0);
    float depthTol = max(abs(viewZ) * 0.025, 0.5);
    float occX = occlusion + dFdx(occlusion) * quadSign.x;
    float zX = viewZ + dFdx(viewZ) * quadSign.x;
    float wX = exp(-abs(zX - viewZ) / depthTol);
    float occH = (occlusion + occX * wX) / (1.0 + wX);

    float occY = occH + dFdy(occH) * quadSign.y;
    float zY = viewZ + dFdy(viewZ) * quadSign.y;
    float wY = exp(-abs(zY - viewZ) / depthTol);
    occlusion = (occH + occY * wY) / (1.0 + wY);

    return 1.0 - clamp(occlusion, 0.0, 1.0) * fx.csParams0.x * distFade;
}
#endif
