#version 110

uniform vec4 uViewOrigin;
uniform vec4 uColor;

// x: falloff exponent, from r_playerRimlightPower. Higher tightens the band to
//    the silhouette, lower spreads it across the body.
// y: intensity scale applied on top of the entity's rimlight alpha
// z: floor added to the rim term, so a thin sliver of colour survives even where
//    the surface faces the camera head on
// w: unused
uniform vec4 uRimParams;

varying vec3 vWorldNormal;
varying vec3 vWorldPosition;

void main() {
	float normalLen2 = dot( vWorldNormal, vWorldNormal );
	vec3 normal = ( normalLen2 > 0.000001 ) ? ( vWorldNormal * inversesqrt( normalLen2 ) ) : vec3( 0.0, 0.0, 1.0 );
	vec3 viewVec = uViewOrigin.xyz - vWorldPosition;
	float viewLen2 = dot( viewVec, viewVec );
	vec3 viewDir = ( viewLen2 > 0.000001 ) ? ( viewVec * inversesqrt( viewLen2 ) ) : vec3( 0.0, 0.0, 1.0 );

	// abs(dot) keeps two-sided and grazing triangles smooth instead of saturating
	// back-tilted normals to full rim intensity.
	float ndv = clamp( abs( dot( normal, viewDir ) ), 0.0, 1.0 );
	float fresnel = pow( max( 1.0 - ndv, 0.0 ), max( uRimParams.x, 0.001 ) );

	// Remap [0, 1] into [floor, 1] via mix() so the floor scales with entity
	// strength and never clips the upper Fresnel gradient into a flat band.
	float rim = mix( clamp( uRimParams.z, 0.0, 1.0 ), 1.0, fresnel );

	// Premultiplied mix+add (paired with GL_ONE, GL_ONE_MINUS_SRC_ALPHA):
	// dst' = mix( dst, color, 0.72 * weight ) + color * ( 0.45 * weight ).
	// Preserves saturated rim hue on bright armor highlights while staying
	// luminous in shadow.
	float weight = clamp( uColor.a * rim * uRimParams.y, 0.0, 1.0 );
	float mixWeight = 0.72 * weight;
	float addWeight = 0.45 * weight;
	gl_FragColor = vec4( uColor.rgb * ( mixWeight + addWeight ), mixWeight );
}
