#version 450

// Final SDR display mapping, matching RB_ApplyColorMappingsToBackBuffer.
// The swapchain and copy are UNORM: no implicit sRGB decode/encode is wanted.
// Optional triangular-PDF 64x64 blue-noise dithering (REN-15) runs when
// pc.settings.z > 0 (bypassed automatically on VK-08 HDR10/scRGB output).
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 1, binding = 0) uniform sampler2D blueNoise;
layout(location = 0) in vec2 fragUV;
layout(push_constant) uniform DisplayMapping {
    vec4 settings; // x: brightness, y: gamma, z: ditherScale (0 = off), w: temporalPhase
} pc;
layout(location = 0) out vec4 outColor;

vec4 ApplyDisplayColorMapping(vec4 sampleColor, vec2 mapping) {
    vec3 color = clamp(sampleColor.rgb * mapping.x, 0.0, 1.0);
    float safeGamma = max(mapping.y, 0.001);
    color = pow(color, vec3(1.0 / safeGamma));
    return vec4(color, sampleColor.a);
}

void main() {
    // CopyRender preserves the engine's bottom-up capture convention. Undo
    // that flip once, fetching one texel per output pixel without filtering.
    ivec2 size = textureSize(scene, 0);
    ivec2 pixel = ivec2(fragUV * vec2(size));
    ivec2 flipped = ivec2(pixel.x, size.y - 1 - pixel.y);
    vec4 mapped = ApplyDisplayColorMapping(texelFetch(scene, flipped, 0), pc.settings.xy);
    if (pc.settings.z > 0.0) {
        ivec2 bnCoord = ivec2(pixel.x & 63, pixel.y & 63);
        vec3 bn = fract(texelFetch(blueNoise, bnCoord, 0).rgb + vec3(pc.settings.w));
        vec3 orig = bn * 2.0 - 1.0;
        vec3 mag = vec3(1.0) - sqrt(max(vec3(0.0), vec3(1.0) - abs(orig)));
        vec3 tri = mix(mag, -mag, step(orig, vec3(0.0)));
        vec3 interior = step(vec3(1.0e-6), mapped.rgb) * step(mapped.rgb, vec3(1.0 - 1.0e-6));
        mapped.rgb = clamp(mapped.rgb + tri * pc.settings.z * interior, 0.0, 1.0);
    }
    outColor = mapped;
}
