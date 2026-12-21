#version 450

// REN-26: Screen-space reactive decal surface-mask fragment stage.
// Renders into RGBA8 _vkDecalSurfaceMask (cleared to 128/255, 128/255, 128/255, 0)
// with hardware depth test (LEQUAL, depthWrite=FALSE), polygonOffset, and
// Porter-Duff over blending (SRC_ALPHA, 1-SRC_ALPHA for RGB; ONE, 1-SRC_ALPHA for A).
//
// Encoding:
//   R = signed surface class (128/255 neutral; >128/255 WetBlood; <128/255 MatteGrime)
//   G, B = screen-space film-edge meniscus normal relief (128/255 = 0)
//   A = reactive decal coverage

layout(set = 0, binding = 0) uniform sampler2D decalTex;

layout(set = 6, binding = 0, std140) uniform DecalSurfaceBlock {
    vec4 texMatS;
    vec4 texMatT;
    vec4 stageColor;
    vec4 modelRow0;
    vec4 modelRow1;
    vec4 modelRow2;
    vec4 cameraOriginAndFlags;
    vec4 coatParams; // x = classSign (+1 WetBlood, -1 MatteGrime), y = relief
    vec4 lightPosRadius[4];
    vec4 lightColor[4];
} decal;

layout(location = 0) in vec2 vTexCoord;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 4) in vec3 vWorldTangent0;
layout(location = 5) in vec3 vWorldTangent1;

layout(location = 0) out vec4 outMask;

float ExtractCoverage(vec4 tex, int covMode, vec4 vertColor) {
    if (covMode == 0) {
        // SRC_ALPHA, ONE_MINUS_SRC_ALPHA
        return clamp(tex.a * vertColor.a, 0.0, 1.0);
    } else if (covMode == 1) {
        // ZERO, ONE_MINUS_SRC_COLOR (splat1..16, dsplat*, grunge1..3)
        // Proportional to real pigment density so faint mist never creates hard halos.
        vec3 c = tex.rgb * vertColor.rgb;
        float raw = max(c.r, max(c.g, c.b));
        return smoothstep(0.08, 0.72, raw);
    } else if (covMode == 2) {
        // DST_COLOR, ZERO (filter: blood_drip1, sdirt*, stain01b, skid*)
        float raw = 1.0 - min(tex.r, min(tex.g, tex.b));
        float fade = clamp(max(vertColor.r, max(vertColor.g, vertColor.b)) * vertColor.a, 0.0, 1.0);
        return smoothstep(0.08, 0.70, raw) * fade;
    } else {
        // DST_COLOR, SRC_COLOR (mod2x: scorch1, blasterscorch, wallbullets*, grunge5..18, slime)
        vec3 dev = abs(tex.rgb - vec3(128.0 / 255.0)) * 2.0;
        float raw = max(dev.r, max(dev.g, dev.b));
        float fade = clamp(min(vertColor.a, max(vertColor.r, max(vertColor.g, vertColor.b))), 0.0, 1.0);
        return smoothstep(0.08, 0.65, raw) * fade;
    }
}

void main() {
    // Keep derivatives strictly in uniform control flow before any discard.
    vec2 dUdx = dFdx(vTexCoord);
    vec2 dUdy = dFdy(vTexCoord);

    int flags = int(decal.cameraOriginAndFlags.w + 0.5);
    int covMode = flags & 7;

    vec4 centerTex = texture(decalTex, vTexCoord);
    float cov = ExtractCoverage(centerTex, covMode, vColor);
    if (cov <= 0.004) {
        discard;
    }

    float classSign = decal.coatParams.x;
    float relief = decal.coatParams.y;
    vec2 screenRelief = vec2(0.0);

    // 4-tap UV finite-difference meniscus bevel gradient for WetBlood decals.
    // Smooth per-pixel bevel without 2x2 quad blockiness.
    if (classSign > 0.0 && relief > 0.001) {
        vec2 uvStep = clamp(max(abs(dUdx) + abs(dUdy), vec2(1.0 / 512.0)) * 1.5,
            vec2(1.0 / 512.0), vec2(0.035));
        float hR = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord + vec2(uvStep.x, 0.0), 0.0), covMode, vColor));
        float hL = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord - vec2(uvStep.x, 0.0), 0.0), covMode, vColor));
        float hU = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord + vec2(0.0, uvStep.y), 0.0), covMode, vColor));
        float hD = smoothstep(0.18, 0.80, ExtractCoverage(textureLod(decalTex, vTexCoord - vec2(0.0, uvStep.y), 0.0), covMode, vColor));
        vec2 gradUV = vec2(hR - hL, hU - hD);

        float sx = dot(gradUV, dUdx) / max(length(dUdx), 1.0e-5);
        float sy = dot(gradUV, dUdy) / max(length(dUdy), 1.0e-5);
        screenRelief = clamp(vec2(-sx, -sy) * (relief * 1.35), vec2(-1.0), vec2(1.0));
    }

    const float kNeutral = 128.0 / 255.0;
    const float kScale = 127.0 / 255.0;
    float encR = kNeutral + classSign * kScale;
    float encG = kNeutral + screenRelief.x * kScale;
    float encB = kNeutral + screenRelief.y * kScale;

    outMask = vec4(encR, encG, encB, cov);
}
