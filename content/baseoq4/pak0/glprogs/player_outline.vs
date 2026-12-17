#version 110

// x: outline width in viewport pixels
// y: clip-space units per horizontal pixel ( 2 / viewport width )
// z: clip-space units per vertical pixel ( 2 / viewport height )
// w: distance-fade enable ( > 0.5 tapers distant outlines so far players stay crisp )
uniform vec4 uOutlineParams;

void main() {
	vec4 clipPosition = gl_ModelViewProjectionMatrix * gl_Vertex;
	if ( uOutlineParams.x > 0.0 && clipPosition.w > 0.01 ) {
		float normalLen2 = dot( gl_Normal, gl_Normal );
		vec3 safeNormal = ( normalLen2 > 0.000001 ) ? ( gl_Normal * inversesqrt( normalLen2 ) ) : vec3( 0.0, 0.0, 1.0 );
		vec3 eyeNormal = gl_NormalMatrix * safeNormal;

		// True screen-space derivative of clip.xy / clip.w under perspective
		// projection (quotient rule): dclip.xy - clip.xy * (dclip.w / clip.w).
		// Dropping the -clip.xy * dclip.w term skews off-center silhouettes at
		// wide FOV and pinches the ring near screen edges.
		vec4 dclip = gl_ProjectionMatrix * vec4( eyeNormal, 0.0 );
		vec2 clipNormal = dclip.xy - clipPosition.xy * ( dclip.w / clipPosition.w );

		// Pick the direction in pixel space, not in clip space. Clip x and y span
		// different pixel counts on any viewport that is not square, so a direction
		// that is unit length in clip space does not point along the screen normal:
		// normalizing there tilts the push towards the short axis and thins the ring
		// wherever the silhouette runs diagonally. The error grows with the aspect
		// ratio - a few percent at 16:9, closer to a fifth of the width at 32:9.
		vec2 pixelsPerClip = vec2( 1.0 / uOutlineParams.y, 1.0 / uOutlineParams.z );
		vec2 pixelNormal = clipNormal * pixelsPerClip;
		float pixelLength = length( pixelNormal );
		if ( pixelLength > 0.0001 ) {
			float widthPx = uOutlineParams.x;
			if ( uOutlineParams.w > 0.5 ) {
				// Gently taper wide outlines at long range (320..1600u) down to at
				// least 1px (without thickening sub-pixel widths) so distant players
				// remain crisp silhouettes rather than solid colour blobs.
				float fade = clamp( ( clipPosition.w - 320.0 ) * ( 1.0 / 1280.0 ), 0.0, 1.0 );
				float farWidth = min( widthPx, max( 1.0, widthPx * 0.45 ) );
				widthPx = mix( widthPx, farWidth, fade );
			}

			// Scaling by w cancels the perspective divide, so the offset stays
			// the requested pixel count at any distance from the camera.
			vec2 offset = ( pixelNormal / pixelLength ) * vec2( uOutlineParams.y, uOutlineParams.z );
			clipPosition.xy += offset * widthPx * clipPosition.w;
		}
	}

	gl_Position = clipPosition;
}
