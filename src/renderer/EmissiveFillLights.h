#ifndef OPENQ4_EMISSIVE_FILL_LIGHTS_H
#define OPENQ4_EMISSIVE_FILL_LIGHTS_H

struct drawSurf_s;
struct viewDef_s;
class idGuiModel;
class idImage;
class idVec3;
class idCmdArgs;
class idMaterial;

// Per-view GUI emitter recording hook invoked by R_RenderGuiSurf only when
// r_emissiveFillLights is enabled. Stored in frame memory on viewDef_t so
// nested subviews, mirrors, and stereo eyes remain completely re-entrant.
struct emissiveFillGuiRecord_s {
	struct emissiveFillGuiRecord_s *	next;
	const struct drawSurf_s *			hostSurf;
	float								center[3];
	float								normal[3];
	float								right[3];
	float								up[3];
	float								halfWidth;
	float								halfHeight;
	float								surfaceArea;
	float								rawRgb[3];
	bool								isWeapon;
};

void R_EmissiveFill_RecordGuiSurface( const struct drawSurf_s *hostSurf,
		const idVec3 &guiOrigin, const idVec3 guiAxis[3], const idGuiModel *guiModel );
void R_EmissiveFill_SynthesizeViewLights( struct viewDef_s *viewDef );
void R_EmissiveFill_ClearCache( void );
void R_EmissiveFill_SyncFalloffImage( void );
void R_EmissiveFill_ProjImageGenerator( idImage *image );
void R_EmissiveFill_FalloffImageGenerator( idImage *image );
const idMaterial *R_EmissiveFill_LightMaterial( void );
void R_EmissiveFill_Status_f( const idCmdArgs &args );

#endif // OPENQ4_EMISSIVE_FILL_LIGHTS_H
