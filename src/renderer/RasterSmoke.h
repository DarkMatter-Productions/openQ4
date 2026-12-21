#ifndef OPENQ4_RASTER_SMOKE_H
#define OPENQ4_RASTER_SMOKE_H

#include "Material.h"
#include "RasterSmokeCore.h"

struct viewDef_s;
struct drawSurf_s;
class idCmdArgs;

bool R_RasterSmoke_ViewActive( const struct viewDef_s *viewDef );
openq4::ParticleOpticalClass_t R_RasterSmoke_ClassifyMaterial( const idMaterial *shader );
openq4::ParticleOpticalClass_t R_RasterSmoke_StageClass( const struct viewDef_s *viewDef,
		const struct drawSurf_s *surf, const shaderStage_t *pStage );

void R_RasterSmoke_BeginView( const struct viewDef_s *viewDef );
void R_RasterSmoke_EvaluateSurface( const struct viewDef_s *viewDef,
		const struct drawSurf_s *surf,
		openq4::ParticleOpticalClass_t opticalClass,
		bool additiveBlend,
		bool linearTarget,
		bool sceneColorReady,
		openq4::RasterSmokeUniformData_t &outUniforms );
void R_RasterSmoke_RecordRTBypass( const struct viewDef_s *viewDef, const struct drawSurf_s *surf );
void R_RasterSmoke_RecordSkippedEmissive( const struct viewDef_s *viewDef );
void R_RasterSmoke_Status_f( const idCmdArgs &args );

#endif // OPENQ4_RASTER_SMOKE_H
