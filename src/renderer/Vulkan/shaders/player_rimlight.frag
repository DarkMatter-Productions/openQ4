#version 450

// Multiplayer player rimlight. A port of
// content/baseoq4/pak0/glprogs/player_rimlight.fs; see that file for the
// shaping parameters.

layout(std140, set = 6, binding = 0) uniform RimlightBlock {
    vec4 modelRow0;
    vec4 modelRow1;
    vec4 modelRow2;
    vec4 viewOrigin;
    vec4 color;
    // x: falloff exponent, y: intensity scale, z: floor, w: unused
    vec4 rimParams;
} block;

layout(location = 0) in vec3 vWorldNormal;
layout(location = 1) in vec3 vWorldPosition;
layout(location = 0) out vec4 outColor;

void main() {
	float normalLen2 = dot( vWorldNormal, vWorldNormal );
	vec3 normal = ( normalLen2 > 1e-12 ) ? ( vWorldNormal * inversesqrt( normalLen2 ) ) : vec3( 0.0, 0.0, 1.0 );
	vec3 viewVec = block.viewOrigin.xyz - vWorldPosition;
	float viewLen2 = dot( viewVec, viewVec );
	vec3 viewDir = ( viewLen2 > 1e-12 ) ? ( viewVec * inversesqrt( viewLen2 ) ) : vec3( 0.0, 0.0, 1.0 );

	// abs(dot) keeps two-sided and grazing triangles smooth instead of saturating
	// back-tilted normals to full rim intensity.
	float ndv = clamp( abs( dot( normal, viewDir ) ), 0.0, 1.0 );
	float fresnel = pow( max( 1.0 - ndv, 0.0 ), max( block.rimParams.x, 0.001 ) );

	// Remap [0, 1] into [floor, 1] via mix() so the floor scales with entity
	// strength and never clips the upper Fresnel gradient into a flat band.
	float rim = mix( clamp( block.rimParams.z, 0.0, 1.0 ), 1.0, fresnel );

	// Premultiplied mix+add (paired with ONE, ONE_MINUS_SRC_ALPHA):
	// dst' = mix( dst, color, 0.72 * weight ) + color * ( 0.45 * weight ).
	float weight = clamp( block.color.a * rim * block.rimParams.y, 0.0, 1.0 );
	float mixWeight = 0.72 * weight;
	float addWeight = 0.45 * weight;
	outColor = vec4( block.color.rgb * ( mixWeight + addWeight ), mixWeight );
}
