#include "tr_local.h"
#include "RasterSmoke.h"
#include "RendererMetrics.h"

#include <cmath>

namespace {

static const int RASTER_SMOKE_MAX_DIAG_SURFS = 16;

struct rasterSmokeDiagEntry_t {
	char	materialName[96];
	idVec3	worldCenter;
	float	cubeMeanRgb[3];
	float	primeRgb[3];
	int		opticalClass;
	int		contributingLights;
	bool	additive;
	bool	rtBypassed;
};

struct rasterSmokeViewCache_t {
	const viewDef_t *				viewDef;
	int								frameCount;
	int								numLights;
	openq4::RasterSmokeLightInput_t	lights[openq4::RASTER_SMOKE_MAX_VIEW_LIGHTS];
};

struct rasterSmokeStats_t {
	int						frameCount;
	const viewDef_t *		viewDef;
	bool					enabled;
	int						activeLights;
	int						litSurfs;
	int						scatterSurfs;
	int						sootSurfs;
	int						additiveSmokeSurfs;
	int						rtBypassedSurfs;
	int						skippedEmissiveSurfs;
	double					cpuUsec;
	int						diagCount;
	rasterSmokeDiagEntry_t	diag[RASTER_SMOKE_MAX_DIAG_SURFS];
};

static rasterSmokeViewCache_t g_smokeLightCache = {};
static rasterSmokeStats_t g_lastSmokeStats = {};

static const char *R_RasterSmoke_ClassName( int opticalClass ) {
	switch ( opticalClass ) {
		case openq4::PARTICLE_CLASS_SCATTER_SMOKE:
			return "smoke";
		case openq4::PARTICLE_CLASS_ABSORBING_SOOT:
			return "soot";
		default:
			return "emissive";
	}
}

static void R_RasterSmoke_EnsureLightCache( const viewDef_t *viewDef ) {
	if ( viewDef == NULL ) {
		return;
	}
	if ( g_smokeLightCache.viewDef == viewDef && g_smokeLightCache.frameCount == backEnd.frameCount ) {
		return;
	}

	g_smokeLightCache.viewDef = viewDef;
	g_smokeLightCache.frameCount = backEnd.frameCount;
	g_smokeLightCache.numLights = 0;

	// Match id Tech 4's r_lightScale (default 2.0) direct-light radiance scale
	// so nearby fire, console, and beacon lights visibly illuminate smoke plumes.
	const float lightScale = Max( 0.0f, r_lightScale.GetFloat() ) * 0.90f;
	for ( const viewLight_t *vl = viewDef->viewLights;
			vl != NULL && g_smokeLightCache.numLights < openq4::RASTER_SMOKE_MAX_VIEW_LIGHTS;
			vl = vl->next ) {
		if ( vl->lightShader == NULL || vl->shaderRegisters == NULL ) {
			continue;
		}
		if ( vl->lightShader->IsFogLight() || vl->lightShader->IsBlendLight() ) {
			continue;
		}
		const bool isAmbient = vl->lightShader->IsAmbientLight();
		// Sum visible light stages (matching id Tech 4 light register evaluation).
		float rgb[3] = { 0.0f, 0.0f, 0.0f };
		const int numStages = vl->lightShader->GetNumStages();
		for ( int s = 0; s < numStages; ++s ) {
			const shaderStage_t *st = vl->lightShader->GetStage( s );
			if ( st == NULL || vl->shaderRegisters[st->conditionRegister] == 0.0f ) {
				continue;
			}
			const float sr = Max( 0.0f, vl->shaderRegisters[st->color.registers[0]] );
			const float sg = Max( 0.0f, vl->shaderRegisters[st->color.registers[1]] );
			const float sb = Max( 0.0f, vl->shaderRegisters[st->color.registers[2]] );
			rgb[0] += sr;
			rgb[1] += sg;
			rgb[2] += sb;
		}
		rgb[0] *= lightScale;
		rgb[1] *= lightScale;
		rgb[2] *= lightScale;
		if ( openq4::smoke_detail::LumaRec709( rgb[0], rgb[1], rgb[2] ) <= 0.005f ) {
			continue;
		}

		openq4::RasterSmokeLightInput_t &dst = g_smokeLightCache.lights[g_smokeLightCache.numLights++];
		memset( &dst, 0, sizeof( dst ) );
		dst.origin[0] = vl->globalLightOrigin.x;
		dst.origin[1] = vl->globalLightOrigin.y;
		dst.origin[2] = vl->globalLightOrigin.z;
		dst.color[0] = rgb[0];
		dst.color[1] = rgb[1];
		dst.color[2] = rgb[2];
		dst.isParallel = vl->parallel;
		dst.isPointLight = vl->pointLight;
		dst.isAmbient = isAmbient;

		if ( vl->parallel ) {
			idVec3 dir = vl->globalLightOrigin;
			if ( dir.Normalize() <= 1e-5f ) {
				dir.Set( 0.0f, 0.0f, 1.0f );
			}
			dst.direction[0] = dir.x;
			dst.direction[1] = dir.y;
			dst.direction[2] = dir.z;
		}

		if ( vl->pointLight || isAmbient ) {
			dst.radius[0] = Max( 16.0f, idMath::Fabs( vl->lightRadius.x ) );
			dst.radius[1] = Max( 16.0f, idMath::Fabs( vl->lightRadius.y ) );
			dst.radius[2] = Max( 16.0f, idMath::Fabs( vl->lightRadius.z ) );
		} else if ( vl->frustumTris != NULL && !vl->frustumTris->bounds.IsCleared() ) {
			const idVec3 halfExt = ( vl->frustumTris->bounds[1] - vl->frustumTris->bounds[0] ) * 0.5f;
			const float maxExt = Max( 32.0f, Max( halfExt.x, Max( halfExt.y, halfExt.z ) ) );
			dst.radius[0] = maxExt;
			dst.radius[1] = maxExt;
			dst.radius[2] = maxExt;
		} else {
			dst.radius[0] = dst.radius[1] = dst.radius[2] = 256.0f;
		}

		if ( vl->frustumTris != NULL && !vl->frustumTris->bounds.IsCleared() ) {
			dst.boundsMin[0] = vl->frustumTris->bounds[0].x;
			dst.boundsMin[1] = vl->frustumTris->bounds[0].y;
			dst.boundsMin[2] = vl->frustumTris->bounds[0].z;
			dst.boundsMax[0] = vl->frustumTris->bounds[1].x;
			dst.boundsMax[1] = vl->frustumTris->bounds[1].y;
			dst.boundsMax[2] = vl->frustumTris->bounds[1].z;
			dst.hasBounds = true;
		} else if ( !vl->parallel ) {
			dst.boundsMin[0] = dst.origin[0] - dst.radius[0];
			dst.boundsMin[1] = dst.origin[1] - dst.radius[1];
			dst.boundsMin[2] = dst.origin[2] - dst.radius[2];
			dst.boundsMax[0] = dst.origin[0] + dst.radius[0];
			dst.boundsMax[1] = dst.origin[1] + dst.radius[1];
			dst.boundsMax[2] = dst.origin[2] + dst.radius[2];
			dst.hasBounds = true;
		}

		if ( vl->lightDef != NULL && !vl->parallel ) {
			for ( int p = 0; p < 6; ++p ) {
				dst.frustum[p][0] = vl->lightDef->frustum[p][0];
				dst.frustum[p][1] = vl->lightDef->frustum[p][1];
				dst.frustum[p][2] = vl->lightDef->frustum[p][2];
				dst.frustum[p][3] = vl->lightDef->frustum[p][3];
			}
			dst.hasFrustum = true;
		}
	}

	if ( !viewDef->isSubview ) {
		if ( g_lastSmokeStats.frameCount != backEnd.frameCount || g_lastSmokeStats.viewDef != viewDef ) {
			memset( &g_lastSmokeStats, 0, sizeof( g_lastSmokeStats ) );
			g_lastSmokeStats.frameCount = backEnd.frameCount;
			g_lastSmokeStats.viewDef = viewDef;
		}
		g_lastSmokeStats.enabled = true;
		g_lastSmokeStats.activeLights = g_smokeLightCache.numLights;
	}
}

} // anonymous namespace

bool R_RasterSmoke_ViewActive( const viewDef_t *viewDef ) {
	if ( !r_smokeLighting.GetBool() || viewDef == NULL ) {
		return false;
	}
	if ( viewDef->isEditor || viewDef->isXraySubview || ( viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return false;
	}
	return true;
}

openq4::ParticleOpticalClass_t R_RasterSmoke_ClassifyMaterial( const idMaterial *shader ) {
	if ( shader == NULL ) {
		return openq4::PARTICLE_CLASS_EMISSIVE;
	}
	if ( shader->TestMaterialFlag( MF_PARTICLE_ABSORBING ) ) {
		return openq4::PARTICLE_CLASS_ABSORBING_SOOT;
	}
	if ( shader->TestMaterialFlag( MF_PARTICLE_SMOKE ) ) {
		return openq4::PARTICLE_CLASS_SCATTER_SMOKE;
	}
	return openq4::PARTICLE_CLASS_EMISSIVE;
}

openq4::ParticleOpticalClass_t R_RasterSmoke_StageClass( const viewDef_t *viewDef,
		const drawSurf_t *surf, const shaderStage_t *pStage ) {
	if ( !R_RasterSmoke_ViewActive( viewDef ) || surf == NULL || pStage == NULL || surf->material == NULL ) {
		return openq4::PARTICLE_CLASS_EMISSIVE;
	}
	if ( ( surf->dsFlags & DSF_BSE_EFFECT ) == 0 ) {
		return openq4::PARTICLE_CLASS_EMISSIVE;
	}
	return R_RasterSmoke_ClassifyMaterial( surf->material );
}

void R_RasterSmoke_BeginView( const viewDef_t *viewDef ) {
	if ( viewDef == NULL || viewDef->isSubview || viewDef->viewEntitys == NULL ) {
		return;
	}
	memset( &g_lastSmokeStats, 0, sizeof( g_lastSmokeStats ) );
	g_lastSmokeStats.frameCount = backEnd.frameCount;
	g_lastSmokeStats.viewDef = viewDef;
	g_lastSmokeStats.enabled = R_RasterSmoke_ViewActive( viewDef );
}

void R_RasterSmoke_EvaluateSurface( const viewDef_t *viewDef,
		const drawSurf_t *surf,
		openq4::ParticleOpticalClass_t opticalClass,
		bool additiveBlend,
		bool linearTarget,
		bool sceneColorReady,
		openq4::RasterSmokeUniformData_t &outUniforms ) {
	memset( &outUniforms, 0, sizeof( outUniforms ) );
	if ( opticalClass == openq4::PARTICLE_CLASS_EMISSIVE || viewDef == NULL || surf == NULL
			|| surf->geo == NULL || surf->space == NULL ) {
		return;
	}

	const bool mainView = !viewDef->isSubview;
	const unsigned long long startUs = mainView ? R_RendererMetrics_CpuClock() : 0;

	R_RasterSmoke_EnsureLightCache( viewDef );

	idVec3 localCenter = vec3_origin;
	float radius = 32.0f;
	if ( !surf->geo->bounds.IsCleared() ) {
		localCenter = surf->geo->bounds.GetCenter();
		radius = Max( 8.0f, surf->geo->bounds.GetRadius( localCenter ) );
	}
	idVec3 worldCenter;
	R_LocalPointToGlobal( surf->space->modelMatrix, localCenter, worldCenter );

	// Quake 4 viewaxis: [0]=forward, [1]=left, [2]=up.
	// Billboard camera space: +X = right (-viewaxis[1]), +Y = up (viewaxis[2]),
	// +Z = toward viewer (-viewaxis[0]).
	const idVec3 &fwd = viewDef->renderView.viewaxis[0];
	const idVec3 &left = viewDef->renderView.viewaxis[1];
	const idVec3 &up = viewDef->renderView.viewaxis[2];
	const float camRight[3] = { -left.x, -left.y, -left.z };
	const float camUp[3] = { up.x, up.y, up.z };
	const float camToward[3] = { -fwd.x, -fwd.y, -fwd.z };
	const float samplePos[3] = { worldCenter.x, worldCenter.y, worldCenter.z };

	// Base subtle ambient floor from r_forceAmbient if enabled.
	const float forcedAmb = Max( 0.0f, r_forceAmbient.GetFloat() ) * 0.65f;
	const float baseAmb[3] = { forcedAmb, forcedAmb, forcedAmb };

	openq4::RasterSmokeLightingState_t lightState;
	openq4::RasterSmoke_EvaluateSceneLights(
		samplePos,
		radius,
		camRight,
		camUp,
		camToward,
		baseAmb,
		g_smokeLightCache.lights,
		g_smokeLightCache.numLights,
		lightState );

	openq4::RasterSmoke_PackUniforms(
		opticalClass,
		lightState,
		r_smokeDarknessFade.GetFloat(),
		r_smokeDarknessFloor.GetFloat(),
		r_smokeLightStrength.GetFloat(),
		r_smokeAbsorbDensity.GetFloat(),
		r_smokeForwardScatter.GetFloat(),
		linearTarget,
		sceneColorReady,
		outUniforms );

	if ( mainView ) {
		const unsigned long long endUs = R_RendererMetrics_CpuClock();
		if ( endUs >= startUs ) {
			g_lastSmokeStats.cpuUsec += static_cast<double>( endUs - startUs );
		}
		g_lastSmokeStats.litSurfs++;
		if ( additiveBlend ) {
			g_lastSmokeStats.additiveSmokeSurfs++;
		}
		if ( opticalClass == openq4::PARTICLE_CLASS_ABSORBING_SOOT ) {
			g_lastSmokeStats.sootSurfs++;
		} else {
			g_lastSmokeStats.scatterSurfs++;
		}
		if ( g_lastSmokeStats.diagCount < RASTER_SMOKE_MAX_DIAG_SURFS ) {
			rasterSmokeDiagEntry_t &d = g_lastSmokeStats.diag[g_lastSmokeStats.diagCount++];
			idStr::Copynz( d.materialName,
				surf->material != NULL ? surf->material->GetName() : "<null>",
				sizeof( d.materialName ) );
			d.worldCenter = worldCenter;
			for ( int c = 0; c < 3; ++c ) {
				float sum = 0.0f;
				for ( int f = 0; f < 6; ++f ) sum += lightState.cube[f][c];
				d.cubeMeanRgb[c] = sum * ( 1.0f / 6.0f );
				d.primeRgb[c] = lightState.primeColor[c];
			}
			d.opticalClass = static_cast<int>( opticalClass );
			d.contributingLights = lightState.contributingLights;
			d.additive = additiveBlend;
			d.rtBypassed = false;
		}
	}
}

void R_RasterSmoke_RecordRTBypass( const viewDef_t *viewDef, const drawSurf_t *surf ) {
	if ( viewDef == NULL || viewDef->isSubview || !r_smokeLighting.GetBool() ) {
		return;
	}
	if ( g_lastSmokeStats.frameCount != backEnd.frameCount || g_lastSmokeStats.viewDef != viewDef ) {
		R_RasterSmoke_BeginView( viewDef );
	}
	g_lastSmokeStats.rtBypassedSurfs++;
	if ( surf != NULL && g_lastSmokeStats.diagCount < RASTER_SMOKE_MAX_DIAG_SURFS ) {
		rasterSmokeDiagEntry_t &d = g_lastSmokeStats.diag[g_lastSmokeStats.diagCount++];
		memset( &d, 0, sizeof( d ) );
		idStr::Copynz( d.materialName,
			surf->material != NULL ? surf->material->GetName() : "<null>",
			sizeof( d.materialName ) );
		d.opticalClass = static_cast<int>( R_RasterSmoke_ClassifyMaterial( surf->material ) );
		d.rtBypassed = true;
	}
}

void R_RasterSmoke_RecordSkippedEmissive( const viewDef_t *viewDef ) {
	if ( viewDef == NULL || viewDef->isSubview || !r_smokeLighting.GetBool() ) {
		return;
	}
	if ( g_lastSmokeStats.frameCount != backEnd.frameCount || g_lastSmokeStats.viewDef != viewDef ) {
		R_RasterSmoke_BeginView( viewDef );
	}
	g_lastSmokeStats.skippedEmissiveSurfs++;
}

void R_RasterSmoke_Status_f( const idCmdArgs &args ) {
	R_RenderThread_Sync( "rendererSmokeLightingStatus" );
	const bool verbose = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "verbose" ) == 0 );
	const bool enabled = r_smokeLighting.GetBool();
	const rasterSmokeStats_t emptyStats = {};
	const rasterSmokeStats_t &st = enabled ? g_lastSmokeStats : emptyStats;
	common->Printf(
		"smokeLighting: enabled=%d darknessFade=%.2f darknessFloor=%.2f lightStrength=%.2f "
		"absorbDensity=%.2f forwardScatter=%.2f frame=%d activeLights=%d litSurfs=%d "
		"scatter=%d soot=%d additive=%d rtBypassed=%d skippedEmissive=%d cpuUs=%.1f\n",
		enabled ? 1 : 0,
		r_smokeDarknessFade.GetFloat(),
		r_smokeDarknessFloor.GetFloat(),
		r_smokeLightStrength.GetFloat(),
		r_smokeAbsorbDensity.GetFloat(),
		r_smokeForwardScatter.GetFloat(),
		st.frameCount,
		st.activeLights,
		st.litSurfs,
		st.scatterSurfs,
		st.sootSurfs,
		st.additiveSmokeSurfs,
		st.rtBypassedSurfs,
		st.skippedEmissiveSurfs,
		st.cpuUsec );
	if ( verbose && enabled ) {
		for ( int i = 0; i < st.diagCount; ++i ) {
			const rasterSmokeDiagEntry_t &d = st.diag[i];
			common->Printf(
				"  [%d] class=%s add=%d rtBypass=%d mat=%s pos=(%.1f,%.1f,%.1f) lights=%d cube=(%.2f,%.2f,%.2f) prime=(%.2f,%.2f,%.2f)\n",
				i,
				R_RasterSmoke_ClassName( d.opticalClass ),
				d.additive ? 1 : 0,
				d.rtBypassed ? 1 : 0,
				d.materialName,
				d.worldCenter.x, d.worldCenter.y, d.worldCenter.z,
				d.contributingLights,
				d.cubeMeanRgb[0], d.cubeMeanRgb[1], d.cubeMeanRgb[2],
				d.primeRgb[0], d.primeRgb[1], d.primeRgb[2] );
		}
	}
}
