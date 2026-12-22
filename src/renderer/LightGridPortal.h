#pragma once

struct rbLightGridPortalBlend_t {
	const LightGrid *neighborLightGrid;
	idPlane			 portalPlane;
	idBounds		 portalBounds;
	float			 blendDistance;
};

// The GL environment pass can draw both grids, unlike a single-grid scene packet.
const LightGrid *RB_PrepareEnvironmentLightGrid( const drawSurf_t *surf, rbLightGridPortalBlend_t &blend );
