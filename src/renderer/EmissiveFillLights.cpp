#include "tr_local.h"
#include "EmissiveFillLights.h"
#include "EmissiveFillLightCore.h"
#include "RendererMetrics.h"

#include <cmath>
#include <new>
#include <unordered_map>
#include <vector>

namespace {

static const int EMISSIVE_FILL_CLUSTER_CACHE_LIMIT = 2048;
static const int EMISSIVE_FILL_MAX_TRIS_SAMPLED = 256;
static const int EMISSIVE_FILL_MAX_CANDIDATES = 128;

struct emissiveSurfaceClusterCacheKey_t {
	const srfTriangles_t *	tri;
	int						numVerts;
	int						numIndexes;

	bool operator==( const emissiveSurfaceClusterCacheKey_t &other ) const {
		return tri == other.tri && numVerts == other.numVerts && numIndexes == other.numIndexes;
	}
};

struct emissiveSurfaceClusterCacheHash_t {
	size_t operator()( const emissiveSurfaceClusterCacheKey_t &k ) const noexcept {
		size_t h = reinterpret_cast<size_t>( k.tri ) >> 4;
		h ^= static_cast<size_t>( k.numVerts ) * 2654435761u;
		h ^= static_cast<size_t>( k.numIndexes ) * 40503u;
		return h;
	}
};

struct emissiveSurfaceClusterEntry_t {
	int									count;
	openq4::EmissiveSurfaceCluster_t	clusters[openq4::EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE];
};

static std::unordered_map<
	emissiveSurfaceClusterCacheKey_t,
	emissiveSurfaceClusterEntry_t,
	emissiveSurfaceClusterCacheHash_t>	g_emissiveClusterCache;

static float g_generatedFalloffExponent = -1.0f;

struct emissiveFillLightDiag_t {
	idVec3	center;
	idVec3	normal;
	idVec3	color;
	float	reach;
	float	score;
	int		areaNum;
	int		category;
	int		receivers;
};

struct emissiveFillViewStats_t {
	int						frameCount;
	bool					enabled;
	bool					bypassedByRT;
	int						guiCandidates;
	int						surfaceCandidates;
	int						weaponCandidates;
	int						mergedCandidates;
	int						synthesizedLights;
	int						linkedReceivers;
	double					cpuUsec;
	emissiveFillLightDiag_t	lights[openq4::EMISSIVE_FILL_MAX_LIGHTS_CAP];
};

static emissiveFillViewStats_t g_lastEmissiveFillStats = {};

static const char *R_EmissiveFill_CategoryName( int category ) {
	switch ( category ) {
		case openq4::EMISSIVE_FILL_CAT_GUI:
			return "gui";
		case openq4::EMISSIVE_FILL_CAT_WEAPON:
			return "weapon";
		default:
			return "surface";
	}
}

static bool R_EmissiveFill_MaterialNameExcluded( const char *name ) {
	if ( name == NULL || name[0] == '\0' ) {
		return true;
	}
	if ( idStr::Icmpn( name, "textures/common/", 16 ) == 0
		|| idStr::Icmpn( name, "textures/editor/", 16 ) == 0
		|| idStr::Icmpn( name, "textures/sfx/", 13 ) == 0
		|| idStr::Icmpn( name, "gfx/effects/", 12 ) == 0
		|| idStr::Icmpn( name, "lights/", 7 ) == 0
		|| idStr::Icmpn( name, "_retained", 9 ) == 0 ) {
		return true;
	}
	if ( idStr::FindText( name, "sky", false ) >= 0
		|| idStr::FindText( name, "flare", false ) >= 0
		|| idStr::FindText( name, "smoke", false ) >= 0
		|| idStr::FindText( name, "steam", false ) >= 0
		|| idStr::FindText( name, "fog", false ) >= 0
		|| idStr::FindText( name, "cloud", false ) >= 0
		|| idStr::FindText( name, "decal", false ) >= 0 ) {
		return true;
	}
	return false;
}

static bool R_EmissiveFill_MaterialNameGlassOrWater( const char *name ) {
	if ( name == NULL ) {
		return false;
	}
	return idStr::FindText( name, "glass", false ) >= 0
		|| idStr::FindText( name, "window", false ) >= 0
		|| idStr::FindText( name, "water", false ) >= 0
		|| idStr::FindText( name, "liquid", false ) >= 0
		|| idStr::FindText( name, "slime", false ) >= 0
		|| idStr::FindText( name, "lava", false ) >= 0;
}

static bool R_EmissiveFill_StageHasEmissiveImage( const shaderStage_t *st, idImage *&outImg, bool &outLiveScreen ) {
	outImg = NULL;
	outLiveScreen = false;
	if ( st == NULL || st->lighting != SL_AMBIENT ) {
		return false;
	}
	if ( ( st->drawStateBits & GLS_COLORMASK ) != 0 ) {
		return false;
	}
	idImage *img = st->texture.image;
	if ( st->texture.dynamic == DI_REMOTE_RENDER && img != NULL ) {
		outImg = img;
		outLiveScreen = true;
		return true;
	}
	if ( st->texture.cinematic != NULL ) {
		outImg = ( img != NULL ) ? img : ( globalImages != NULL ? globalImages->cinematicImage : NULL );
		outLiveScreen = ( outImg != NULL );
		return outLiveScreen;
	}
	if ( st->texture.texgen != TG_EXPLICIT ) {
		return false;
	}
	if ( img == NULL || img->GetOpts().textureType != TT_2D ) {
		return false;
	}
	if ( globalImages != NULL && ( img == globalImages->blackImage || img == globalImages->defaultImage ) ) {
		return false;
	}
	outImg = img;
	return true;
}

static bool R_EmissiveFill_MaterialPotentiallyEmissive( const idMaterial *shader ) {
	if ( shader == NULL || !shader->IsDrawn() ) {
		return false;
	}
	if ( shader->IsPortalSky() || shader->TestMaterialFlag( MF_SKY )
		|| shader->HasSubview() || shader->TestMaterialFlag( MF_NEED_CURRENT_RENDER ) ) {
		return false;
	}
	const float sort = shader->GetSort();
	if ( sort >= SS_POST_PROCESS || ( sort >= SS_DECAL && sort < SS_FAR ) ) {
		return false;
	}
	if ( shader->Deform() != DFRM_NONE ) {
		return false;
	}
	if ( R_EmissiveFill_MaterialNameExcluded( shader->GetName() ) ) {
		return false;
	}
	if ( shader->HasPBR() ) {
		const pbrMaterialInfo_t &pbr = shader->GetPBRInfo();
		if ( pbr.emissive.present && pbr.emissive.image != NULL ) {
			return true;
		}
	}
	const bool translucent = ( shader->Coverage() == MC_TRANSLUCENT );
	const bool glassOrWater = translucent && R_EmissiveFill_MaterialNameGlassOrWater( shader->GetName() );
	const int numStages = shader->GetNumStages();
	for ( int s = 0; s < numStages; ++s ) {
		const shaderStage_t *st = shader->GetStage( s );
		idImage *img = NULL;
		bool isLiveScreen = false;
		if ( !R_EmissiveFill_StageHasEmissiveImage( st, img, isLiveScreen ) ) {
			continue;
		}
		const int srcB = st->drawStateBits & GLS_SRCBLEND_BITS;
		const int dstB = st->drawStateBits & GLS_DSTBLEND_BITS;
		const bool isAdditive = ( dstB == GLS_DSTBLEND_ONE )
			&& ( srcB == GLS_SRCBLEND_ONE || srcB == GLS_SRCBLEND_SRC_ALPHA );
		const bool isOpaqueUnlit = ( srcB == GLS_SRCBLEND_ONE && dstB == GLS_DSTBLEND_ZERO )
			&& !shader->ReceivesLighting() && !shader->HasGui() && !translucent;
		if ( isLiveScreen || ( isAdditive && !glassOrWater ) || isOpaqueUnlit ) {
			return true;
		}
	}
	return false;
}

static bool R_EmissiveFill_ExtractMaterialEmission( const idMaterial *shader, const float *regs,
		float outRawRgb[3] ) {
	outRawRgb[0] = outRawRgb[1] = outRawRgb[2] = 0.0f;
	if ( shader == NULL || regs == NULL ) {
		return false;
	}

	bool anyStage = false;
	if ( shader->HasPBR() ) {
		const pbrMaterialInfo_t &pbr = shader->GetPBRInfo();
		if ( pbr.emissive.present && pbr.emissive.image != NULL ) {
			float stageColor[3] = { 1.0f, 1.0f, 1.0f };
			for ( int c = 0; c < 3; ++c ) {
				if ( pbr.emissiveColorRegisters[c] >= 0 ) {
					stageColor[c] = Max( 0.0f, regs[pbr.emissiveColorRegisters[c]] );
				}
			}
			float flux[3] = { 0.0f, 0.0f, 0.0f };
			openq4::EmissiveFill_CombineStageWithSummary(
				stageColor, pbr.emissive.image->GetEmissiveSummary(), false, 1.0f, flux );
			outRawRgb[0] += flux[0];
			outRawRgb[1] += flux[1];
			outRawRgb[2] += flux[2];
			anyStage = true;
		}
	}

	const bool translucent = ( shader->Coverage() == MC_TRANSLUCENT );
	const bool glassOrWater = translucent && R_EmissiveFill_MaterialNameGlassOrWater( shader->GetName() );
	const int numStages = shader->GetNumStages();
	for ( int s = 0; s < numStages; ++s ) {
		const shaderStage_t *st = shader->GetStage( s );
		idImage *img = NULL;
		bool isLiveScreen = false;
		if ( !R_EmissiveFill_StageHasEmissiveImage( st, img, isLiveScreen ) ) {
			continue;
		}
		if ( regs[st->conditionRegister] == 0.0f ) {
			continue;
		}
		const int srcB = st->drawStateBits & GLS_SRCBLEND_BITS;
		const int dstB = st->drawStateBits & GLS_DSTBLEND_BITS;
		const bool isAdditive = ( dstB == GLS_DSTBLEND_ONE )
			&& ( srcB == GLS_SRCBLEND_ONE || srcB == GLS_SRCBLEND_SRC_ALPHA );
		const bool isOpaqueUnlit = ( srcB == GLS_SRCBLEND_ONE && dstB == GLS_DSTBLEND_ZERO )
			&& !shader->ReceivesLighting() && !shader->HasGui() && !translucent;
		if ( !isLiveScreen && !( isAdditive && !glassOrWater ) && !isOpaqueUnlit ) {
			continue;
		}
		const float stageRgb[3] = {
			Max( 0.0f, regs[st->color.registers[0]] ),
			Max( 0.0f, regs[st->color.registers[1]] ),
			Max( 0.0f, regs[st->color.registers[2]] )
		};
		const float stageAlpha = idMath::ClampFloat( 0.0f, 1.0f, regs[st->color.registers[3]] );
		const bool alphaWeighted = ( srcB == GLS_SRCBLEND_SRC_ALPHA );
		float flux[3] = { 0.0f, 0.0f, 0.0f };
		openq4::EmissiveImageSummary_t summary = img->GetEmissiveSummary();
		if ( isLiveScreen && !summary.valid ) {
			summary.avgRgb[0] = summary.avgRgb[1] = summary.avgRgb[2] = 0.60f;
			summary.brightRgb[0] = summary.brightRgb[1] = summary.brightRgb[2] = 0.75f;
			summary.avgAlpha = 1.0f;
			summary.coverage = 0.65f;
			summary.maxLuma = 0.75f;
			summary.valid = true;
		}
		openq4::EmissiveFill_CombineStageWithSummary( stageRgb, summary, alphaWeighted, stageAlpha, flux );
		outRawRgb[0] += flux[0];
		outRawRgb[1] += flux[1];
		outRawRgb[2] += flux[2];
		anyStage = true;
	}

	if ( !anyStage ) {
		return false;
	}
	const float luma = openq4::detail::EmissiveRec709Luma( outRawRgb[0], outRawRgb[1], outRawRgb[2] );
	return luma > 0.035f;
}

static int R_EmissiveFill_ExtractClustersFromTri( const srfTriangles_t *tri, bool allowCache,
		openq4::EmissiveSurfaceCluster_t *outClusters, int maxClusters ) {
	if ( tri == NULL || tri->numIndexes < 3 || tri->numVerts < 3 ) {
		return 0;
	}
	const bool hasClassicVerts = ( tri->verts != NULL && tri->indexes != NULL );
	if ( !hasClassicVerts ) {
		return 0;
	}

	const bool useCache = allowCache && !tri->deformedSurface && tri->ambientSurface == NULL;
	if ( useCache ) {
		const emissiveSurfaceClusterCacheKey_t key = { tri, tri->numVerts, tri->numIndexes };
		const auto it = g_emissiveClusterCache.find( key );
		if ( it != g_emissiveClusterCache.end() ) {
			const int copyCount = Min( maxClusters, it->second.count );
			for ( int i = 0; i < copyCount; ++i ) {
				outClusters[i] = it->second.clusters[i];
			}
			return copyCount;
		}
	}

	const int totalTris = tri->numIndexes / 3;
	const int stride = ( totalTris > EMISSIVE_FILL_MAX_TRIS_SAMPLED )
		? Max( 1, totalTris / EMISSIVE_FILL_MAX_TRIS_SAMPLED ) : 1;
	openq4::EmissiveTriangleSample_t samples[EMISSIVE_FILL_MAX_TRIS_SAMPLED];
	int sampleCount = 0;
	for ( int t = 0; t < totalTris && sampleCount < EMISSIVE_FILL_MAX_TRIS_SAMPLED; t += stride ) {
		const int i0 = tri->indexes[t * 3 + 0];
		const int i1 = tri->indexes[t * 3 + 1];
		const int i2 = tri->indexes[t * 3 + 2];
		if ( i0 < 0 || i0 >= tri->numVerts || i1 < 0 || i1 >= tri->numVerts || i2 < 0 || i2 >= tri->numVerts ) {
			continue;
		}
		const idVec3 &p0 = tri->verts[i0].xyz;
		const idVec3 &p1 = tri->verts[i1].xyz;
		const idVec3 &p2 = tri->verts[i2].xyz;
		openq4::EmissiveTriangleSample_t &dst = samples[sampleCount++];
		dst.v0[0] = p0.x; dst.v0[1] = p0.y; dst.v0[2] = p0.z;
		dst.v1[0] = p1.x; dst.v1[1] = p1.y; dst.v1[2] = p1.z;
		dst.v2[0] = p2.x; dst.v2[1] = p2.y; dst.v2[2] = p2.z;
	}

	emissiveSurfaceClusterEntry_t entry;
	entry.count = openq4::EmissiveFill_ClusterTriangles(
		samples, sampleCount, 48.0f, 0.707f,
		entry.clusters, openq4::EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE );
	if ( stride > 1 ) {
		for ( int i = 0; i < entry.count; ++i ) {
			entry.clusters[i].surfaceArea *= static_cast<float>( stride );
		}
	}

	if ( useCache ) {
		if ( static_cast<int>( g_emissiveClusterCache.size() ) >= EMISSIVE_FILL_CLUSTER_CACHE_LIMIT ) {
			g_emissiveClusterCache.clear();
		}
		const emissiveSurfaceClusterCacheKey_t key = { tri, tri->numVerts, tri->numIndexes };
		g_emissiveClusterCache.emplace( key, entry );
	}

	const int copyCount = Min( maxClusters, entry.count );
	for ( int i = 0; i < copyCount; ++i ) {
		outClusters[i] = entry.clusters[i];
	}
	return copyCount;
}

static srfTriangles_t *R_EmissiveFill_BuildFrameFrustumTris( const openq4::EmissiveFillProjectedParams_t &params ) {
	srfTriangles_t *tri = (srfTriangles_t *)R_ClearedFrameAlloc( sizeof( *tri ) );
	tri->numVerts = 8;
	tri->numIndexes = 36;
	tri->verts = (idDrawVert *)R_ClearedFrameAlloc( 8 * sizeof( idDrawVert ) );
	tri->indexes = (glIndex_t *)R_FrameAlloc( 36 * sizeof( glIndex_t ) );
	tri->bounds.Clear();
	for ( int i = 0; i < 8; ++i ) {
		tri->verts[i].xyz.Set( params.corners[i][0], params.corners[i][1], params.corners[i][2] );
		tri->bounds.AddPoint( tri->verts[i].xyz );
	}
	static const glIndex_t boxIndices[36] = {
		0, 1, 2,  0, 2, 3,	// near face
		4, 6, 5,  4, 7, 6,	// far face
		0, 4, 5,  0, 5, 1,	// bottom
		3, 2, 6,  3, 6, 7,	// top
		0, 3, 7,  0, 7, 4,	// left
		1, 5, 6,  1, 6, 2	// right
	};
	memcpy( tri->indexes, boxIndices, sizeof( boxIndices ) );
	return tri;
}

static idScreenRect R_EmissiveFill_CalcFrustumScissor( const viewDef_t *viewDef,
		const openq4::EmissiveFillProjectedParams_t &params ) {
	idScreenRect rect;
	rect.Clear();
	const int viewW = viewDef->viewport.x2 - viewDef->viewport.x1;
	const int viewH = viewDef->viewport.y2 - viewDef->viewport.y1;
	if ( viewW <= 0 || viewH <= 0 ) {
		return rect;
	}

	const float *mv = viewDef->worldSpace.modelViewMatrix;
	const float zNear = r_znear.GetFloat() * ( viewDef->renderView.cramZNear ? 0.25f : 1.0f );
	bool anyBehindNear = false;
	for ( int i = 0; i < 8; ++i ) {
		const idVec3 p( params.corners[i][0], params.corners[i][1], params.corners[i][2] );
		const float eyeZ = p.x * mv[2] + p.y * mv[6] + p.z * mv[10] + mv[14];
		if ( eyeZ > -zNear - 1.0f ) {
			anyBehindNear = true;
			break;
		}
		idVec3 ndc;
		R_GlobalToNormalizedDeviceCoordinates( p, ndc );
		const float sx = ( ndc[0] * 0.5f + 0.5f ) * static_cast<float>( viewW );
		const float sy = ( ndc[1] * 0.5f + 0.5f ) * static_cast<float>( viewH );
		rect.AddPoint( sx, sy );
	}

	if ( anyBehindNear ) {
		// Light volume crosses the camera near plane: fall back conservatively
		// to the full view scissor so close lights never clip on screen.
		rect = viewDef->scissor;
	} else {
		rect.Expand();
		rect.Intersect( viewDef->scissor );
	}

	// Conservative depth bounds matching R_AddLightSurfaces so hardware depth
	// bounds testing accelerates synthesized fill lights identically.
	rect.zmin = 0.0f;
	rect.zmax = 1.0f;
	if ( r_useDepthBoundsTest.GetBool() && !viewDef->obliqueNearPlane ) {
		float minEyeZ = 1.0e30f;
		float maxEyeZ = -1.0e30f;
		for ( int i = 0; i < 8; ++i ) {
			const float *v = params.corners[i];
			const float eyeZ = v[0] * mv[2] + v[1] * mv[6] + v[2] * mv[10] + mv[14];
			if ( eyeZ < minEyeZ ) minEyeZ = eyeZ;
			if ( eyeZ > maxEyeZ ) maxEyeZ = eyeZ;
		}
		const float eyePad = Max( 4.0f, ( maxEyeZ - minEyeZ ) * 0.025f );
		maxEyeZ += eyePad;
		minEyeZ -= eyePad;
		float lightZMin = 0.0f;
		float lightZMax = 1.0f;
		if ( maxEyeZ < -1.0e-3f ) {
			R_TransformEyeZToWin( maxEyeZ, viewDef->projectionMatrix, lightZMin );
		}
		if ( minEyeZ < -1.0e-3f ) {
			R_TransformEyeZToWin( minEyeZ, viewDef->projectionMatrix, lightZMax );
		} else {
			lightZMax = 0.0f;
		}
		rect.zmin = idMath::ClampFloat( 0.0f, 1.0f, lightZMin );
		rect.zmax = idMath::ClampFloat( rect.zmin, 1.0f, lightZMax );
	}
	return rect;
}

static bool R_EmissiveFill_FrustumIntersectsView( const viewDef_t *viewDef, const idBounds &worldBounds ) {
	if ( worldBounds.IsCleared() ) {
		return false;
	}
	static const float identityMatrix[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f
	};
	return !R_CullLocalBox( worldBounds, identityMatrix, 5, viewDef->frustum );
}

static bool R_EmissiveFill_PortalBoundsIntersectFrustum( const idWinding *w, const idPlane lightFrustum[6] ) {
	if ( w == NULL || w->GetNumPoints() <= 0 ) {
		return false;
	}
	idBounds portalBounds;
	portalBounds.Clear();
	for ( int i = 0; i < w->GetNumPoints(); ++i ) {
		portalBounds.AddPoint( (*w)[i].ToVec3() );
	}
	portalBounds.ExpandSelf( 4.0f );
	static const float identityMatrix[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f
	};
	return !R_CullLocalBox( portalBounds, identityMatrix, 6, lightFrustum );
}

// Compute bitmask/list of portal areas directly reachable by a fill light from
// emitterArea (itself plus any immediately adjacent area through an open
// non-blocked portal whose opening intersects the light frustum). This keeps
// fill lights strictly contained inside rooms without bleeding across closed
// doors or partition walls between portal areas.
static int R_EmissiveFill_BuildAllowedAreas( const idRenderWorldLocal *world, int emitterArea,
		const idPlane lightFrustum[6], int outAreas[16] ) {
	if ( world == NULL || emitterArea < 0 || emitterArea >= world->numPortalAreas ) {
		return 0;
	}
	int count = 0;
	outAreas[count++] = emitterArea;
	const portalArea_t &area = world->portalAreas[emitterArea];
	for ( const portal_t *portal = area.portals; portal != NULL && count < 16; portal = portal->next ) {
		if ( portal->doublePortal == NULL || ( portal->doublePortal->blockingBits & PS_BLOCK_VIEW ) != 0 ) {
			continue;
		}
		const int neighbor = portal->intoArea;
		if ( neighbor < 0 || neighbor >= world->numPortalAreas ) {
			continue;
		}
		bool duplicate = false;
		for ( int i = 0; i < count; ++i ) {
			if ( outAreas[i] == neighbor ) {
				duplicate = true;
				break;
			}
		}
		if ( duplicate ) {
			continue;
		}
		if ( R_EmissiveFill_PortalBoundsIntersectFrustum( portal->w, lightFrustum ) ) {
			outAreas[count++] = neighbor;
		}
	}
	return count;
}

static bool R_EmissiveFill_SurfaceInAllowedAreas( const idRenderWorldLocal *world,
		const drawSurf_t *surf, const int *allowedAreas, int numAllowedAreas ) {
	if ( world == NULL || numAllowedAreas <= 0 || surf == NULL ) {
		return true;
	}
	const portalArea_t *base = world->portalAreas;
	if ( base == NULL ) {
		return true;
	}
	if ( surf->space != NULL && surf->space->entityDef != NULL && surf->space->entityDef->entityRefs != NULL ) {
		for ( const areaReference_t *ref = surf->space->entityDef->entityRefs; ref != NULL; ref = ref->ownerNext ) {
			if ( ref->area == NULL ) {
				continue;
			}
			const int surfArea = static_cast<int>( ref->area - base );
			for ( int i = 0; i < numAllowedAreas; ++i ) {
				if ( allowedAreas[i] == surfArea ) {
					return true;
				}
			}
		}
		return false;
	}
	if ( surf->area != NULL ) {
		const int surfArea = static_cast<int>( surf->area - base );
		for ( int i = 0; i < numAllowedAreas; ++i ) {
			if ( allowedAreas[i] == surfArea ) {
				return true;
			}
		}
		return false;
	}
	return true;
}

struct existingDirectLightInfo_t {
	idVec3	origin;
	float	luma;
};

static int R_EmissiveFill_CollectExistingDirectLights( const viewDef_t *viewDef,
		existingDirectLightInfo_t *outLights, int maxLights ) {
	int count = 0;
	for ( const viewLight_t *vl = viewDef->viewLights; vl != NULL && count < maxLights; vl = vl->next ) {
		if ( vl->isEmissiveFillLight || vl->lightShader == NULL || vl->shaderRegisters == NULL ) {
			continue;
		}
		if ( vl->parallel || vl->lightShader->IsAmbientLight()
			|| vl->lightShader->IsFogLight() || vl->lightShader->IsBlendLight() ) {
			continue;
		}
		float bestLuma = 0.0f;
		const int numStages = vl->lightShader->GetNumStages();
		for ( int s = 0; s < numStages; ++s ) {
			const shaderStage_t *st = vl->lightShader->GetStage( s );
			if ( st == NULL || vl->shaderRegisters[st->conditionRegister] == 0.0f ) {
				continue;
			}
			const float r = Max( 0.0f, vl->shaderRegisters[st->color.registers[0]] );
			const float g = Max( 0.0f, vl->shaderRegisters[st->color.registers[1]] );
			const float b = Max( 0.0f, vl->shaderRegisters[st->color.registers[2]] );
			const float l = openq4::detail::EmissiveRec709Luma( r, g, b );
			if ( l > bestLuma ) {
				bestLuma = l;
			}
		}
		if ( bestLuma > 0.15f ) {
			outLights[count].origin = vl->globalLightOrigin;
			outLights[count].luma = bestLuma;
			count++;
		}
	}
	return count;
}

} // anonymous namespace

void R_EmissiveFill_ProjImageGenerator( idImage *image ) {
	if ( image == NULL ) {
		return;
	}
	static byte projData[openq4::EMISSIVE_FILL_PROJ_TEX_SIZE * openq4::EMISSIVE_FILL_PROJ_TEX_SIZE * 4];
	openq4::EmissiveFill_GenerateProjectionTexture( projData, openq4::EMISSIVE_FILL_PROJ_TEX_SIZE );
	image->GenerateImage( projData, openq4::EMISSIVE_FILL_PROJ_TEX_SIZE, openq4::EMISSIVE_FILL_PROJ_TEX_SIZE,
		TF_LINEAR, TR_CLAMP_TO_ZERO, TD_LIGHT );
}

void R_EmissiveFill_FalloffImageGenerator( idImage *image ) {
	if ( image == NULL ) {
		return;
	}
	const float exponent = idMath::ClampFloat( 0.5f, 4.0f, r_emissiveFillFalloff.GetFloat() );
	g_generatedFalloffExponent = exponent;
	static byte falloffData[openq4::EMISSIVE_FILL_FALLOFF_TEX_WIDTH * openq4::EMISSIVE_FILL_FALLOFF_TEX_HEIGHT * 4];
	openq4::EmissiveFill_GenerateFalloffTexture(
		falloffData,
		openq4::EMISSIVE_FILL_FALLOFF_TEX_WIDTH,
		openq4::EMISSIVE_FILL_FALLOFF_TEX_HEIGHT,
		exponent );
	image->GenerateImage( falloffData,
		openq4::EMISSIVE_FILL_FALLOFF_TEX_WIDTH,
		openq4::EMISSIVE_FILL_FALLOFF_TEX_HEIGHT,
		TF_LINEAR, TR_CLAMP_TO_ZERO, TD_LIGHT );
}

void R_EmissiveFill_SyncFalloffImage( void ) {
	if ( globalImages == NULL || globalImages->emissiveFillFalloffImage == NULL ) {
		return;
	}
	const float desired = idMath::ClampFloat( 0.5f, 4.0f, r_emissiveFillFalloff.GetFloat() );
	if ( g_generatedFalloffExponent > 0.0f && idMath::Fabs( desired - g_generatedFalloffExponent ) <= 1e-3f ) {
		return;
	}
	R_RenderThread_Sync( "emissive fill falloff" );
	R_EmissiveFill_FalloffImageGenerator( globalImages->emissiveFillFalloffImage );
}

void R_EmissiveFill_ClearCache( void ) {
	g_emissiveClusterCache.clear();
}

const idMaterial *R_EmissiveFill_LightMaterial( void ) {
	const idMaterial *mat = declManager != NULL ? declManager->FindMaterial( "_emissiveFillLight" ) : NULL;
	if ( mat == NULL || mat->GetNumStages() < 1 ) {
		return NULL;
	}
	return mat;
}

void R_EmissiveFill_RecordGuiSurface( const drawSurf_t *hostSurf,
		const idVec3 &guiOrigin, const idVec3 guiAxis[3], const idGuiModel *guiModel ) {
	if ( !r_emissiveFillLights.GetBool() ) {
		return;
	}
	if ( hostSurf == NULL || hostSurf->geo == NULL || hostSurf->space == NULL
		|| guiModel == NULL || tr.viewDef == NULL ) {
		return;
	}
	if ( tr.viewDef->renderWorld == NULL || tr.viewDef->isXraySubview
		|| ( tr.viewDef->renderFlags & RF_PORTAL_SKY ) != 0 || tr.viewDef->isEditor ) {
		return;
	}

	const bool isWeapon = hostSurf->space->weaponDepthHack
		|| ( hostSurf->space->entityDef != NULL
			&& hostSurf->space->entityDef->parms.allowSurfaceInViewID != 0
			&& hostSurf->space->entityDef->parms.allowSurfaceInViewID == tr.viewDef->renderView.viewID );
	if ( isWeapon ) {
		if ( !r_emissiveFillWeapon.GetBool() ) {
			return;
		}
	} else {
		if ( !r_emissiveFillGui.GetBool() ) {
			return;
		}
	}

	const idList<guiModelSurface_t> &surfaces = guiModel->Surfaces();
	const idList<idDrawVert> &verts = guiModel->Verts();
	const idList<glIndex_t> &indexes = guiModel->Indexes();
	if ( surfaces.Num() <= 0 || verts.Num() <= 0 || indexes.Num() < 3 ) {
		return;
	}

	// Accumulate area-weighted emitted RGB across all visible GUI quads in
	// 640x480 GUI canvas space. Dark backing panels contribute ~0 while bright
	// glowing UI elements, text, readouts, and icons contribute their true hue.
	double rgbSum[3] = { 0.0, 0.0, 0.0 };
	const double invCanvasArea = 1.0 / ( 640.0 * 480.0 );
	for ( int si = 0; si < surfaces.Num(); ++si ) {
		const guiModelSurface_t &s = surfaces[si];
		if ( s.material == NULL || s.numVerts < 3 || s.numIndexes < 3 ) {
			continue;
		}
		if ( s.firstVert < 0 || s.firstVert + s.numVerts > verts.Num()
			|| s.firstIndex < 0 || s.firstIndex + s.numIndexes > indexes.Num() ) {
			continue;
		}
		const float surfAlpha = idMath::ClampFloat( 0.0f, 1.0f, s.color[3] );
		if ( surfAlpha <= 0.01f ) {
			continue;
		}

		// Compute total 2D triangle area in 640x480 GUI coordinates and mean vertex color.
		double area2D = 0.0;
		for ( int ii = 0; ii + 2 < s.numIndexes; ii += 3 ) {
			const int i0 = s.firstVert + indexes[s.firstIndex + ii + 0];
			const int i1 = s.firstVert + indexes[s.firstIndex + ii + 1];
			const int i2 = s.firstVert + indexes[s.firstIndex + ii + 2];
			if ( i0 < 0 || i0 >= verts.Num() || i1 < 0 || i1 >= verts.Num() || i2 < 0 || i2 >= verts.Num() ) {
				continue;
			}
			const idVec3 &p0 = verts[i0].xyz;
			const idVec3 &p1 = verts[i1].xyz;
			const idVec3 &p2 = verts[i2].xyz;
			const double crossZ = static_cast<double>( p1.x - p0.x ) * static_cast<double>( p2.y - p0.y )
				- static_cast<double>( p1.y - p0.y ) * static_cast<double>( p2.x - p0.x );
			area2D += std::fabs( crossZ ) * 0.5;
		}
		const float areaFrac = idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( area2D * invCanvasArea ) );
		if ( areaFrac <= 1e-5f ) {
			continue;
		}

		float vCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		const int sampleStep = ( s.numVerts > 16 ) ? ( s.numVerts / 16 ) : 1;
		int vCount = 0;
		for ( int vi = 0; vi < s.numVerts; vi += sampleStep ) {
			const idDrawVert &v = verts[s.firstVert + vi];
			vCol[0] += static_cast<float>( v.color[0] ) * ( 1.0f / 255.0f );
			vCol[1] += static_cast<float>( v.color[1] ) * ( 1.0f / 255.0f );
			vCol[2] += static_cast<float>( v.color[2] ) * ( 1.0f / 255.0f );
			vCol[3] += static_cast<float>( v.color[3] ) * ( 1.0f / 255.0f );
			vCount++;
		}
		if ( vCount > 0 ) {
			const float invV = 1.0f / static_cast<float>( vCount );
			for ( int c = 0; c < 4; ++c ) vCol[c] *= invV;
		}

		const float *regs = s.material->ConstantRegisters();
		float evalRegs[128];
		if ( regs == NULL && s.material->GetNumRegisters() <= 128 ) {
			float parms[MAX_ENTITY_SHADER_PARMS] = {};
			parms[0] = s.color[0];
			parms[1] = s.color[1];
			parms[2] = s.color[2];
			parms[3] = s.color[3];
			s.material->EvaluateRegisters( evalRegs, parms, tr.viewDef, NULL );
			regs = evalRegs;
		}

		const int numStages = s.material->GetNumStages();
		for ( int stIdx = 0; stIdx < numStages; ++stIdx ) {
			const shaderStage_t *st = s.material->GetStage( stIdx );
			if ( st == NULL || ( st->drawStateBits & GLS_COLORMASK ) != 0 ) {
				continue;
			}
			if ( regs != NULL && regs[st->conditionRegister] == 0.0f ) {
				continue;
			}
			const int srcB = st->drawStateBits & GLS_SRCBLEND_BITS;
			const int dstB = st->drawStateBits & GLS_DSTBLEND_BITS;
			// Skip multiplicative darkening stages.
			if ( srcB == GLS_SRCBLEND_ZERO || srcB == GLS_SRCBLEND_DST_COLOR
				|| dstB == GLS_DSTBLEND_SRC_COLOR ) {
				continue;
			}
			float stRgb[3] = { s.color[0], s.color[1], s.color[2] };
			float stAlpha = surfAlpha;
			if ( regs != NULL ) {
				stRgb[0] = Max( 0.0f, regs[st->color.registers[0]] );
				stRgb[1] = Max( 0.0f, regs[st->color.registers[1]] );
				stRgb[2] = Max( 0.0f, regs[st->color.registers[2]] );
				stAlpha = idMath::ClampFloat( 0.0f, 1.0f, regs[st->color.registers[3]] );
			}
			if ( st->vertexColor == SVC_MODULATE ) {
				stRgb[0] *= vCol[0];
				stRgb[1] *= vCol[1];
				stRgb[2] *= vCol[2];
				stAlpha *= vCol[3];
			}
			if ( stAlpha <= 0.01f ) {
				continue;
			}

			idImage *img = st->texture.image;
			if ( st->texture.cinematic != NULL && img == NULL && globalImages != NULL ) {
				img = globalImages->cinematicImage;
			}
			if ( globalImages != NULL && img == globalImages->blackImage ) {
				continue;
			}
			const bool alphaBlended = ( srcB == GLS_SRCBLEND_SRC_ALPHA );
			float flux[3] = { stRgb[0] * stAlpha, stRgb[1] * stAlpha, stRgb[2] * stAlpha };
			if ( img != NULL && ( globalImages == NULL || img != globalImages->whiteImage ) ) {
				const openq4::EmissiveImageSummary_t summary = img->GetEmissiveSummary();
				if ( summary.valid ) {
					openq4::EmissiveFill_CombineStageWithSummary( stRgb, summary, alphaBlended, stAlpha, flux );
				}
			}
			const float w = areaFrac * 1.45f;
			rgbSum[0] += flux[0] * w;
			rgbSum[1] += flux[1] * w;
			rgbSum[2] += flux[2] * w;
		}
	}

	const float totalLuma = openq4::detail::EmissiveRec709Luma(
		static_cast<float>( rgbSum[0] ),
		static_cast<float>( rgbSum[1] ),
		static_cast<float>( rgbSum[2] ) );
	if ( totalLuma <= 0.025f ) {
		return;
	}

	idVec3 localCenter;
	if ( !hostSurf->geo->bounds.IsCleared() ) {
		localCenter = hostSurf->geo->bounds.GetCenter();
	} else {
		localCenter = guiOrigin + guiAxis[0] * 0.5f + guiAxis[1] * 0.5f;
	}

	idVec3 worldCenter, worldRight, worldUp, worldNormal;
	R_LocalPointToGlobal( hostSurf->space->modelMatrix, localCenter, worldCenter );
	R_LocalVectorToGlobal( hostSurf->space->modelMatrix, guiAxis[0], worldRight );
	R_LocalVectorToGlobal( hostSurf->space->modelMatrix, guiAxis[1], worldUp );
	R_LocalVectorToGlobal( hostSurf->space->modelMatrix, guiAxis[2], worldNormal );
	if ( R_SpaceWindsReflected( hostSurf->space ) ) {
		worldNormal = -worldNormal;
	}
	if ( worldNormal.Normalize() <= 1e-5f ) {
		return;
	}
	const float halfW = Max( 2.0f, 0.5f * worldRight.Length() );
	const float halfH = Max( 2.0f, 0.5f * worldUp.Length() );
	if ( worldRight.Normalize() <= 1e-5f ) {
		worldNormal.NormalVectors( worldRight, worldUp );
	} else {
		worldUp = worldNormal.Cross( worldRight );
		if ( worldUp.Normalize() <= 1e-5f ) {
			worldNormal.NormalVectors( worldRight, worldUp );
		}
	}

	emissiveFillGuiRecord_s *rec = (emissiveFillGuiRecord_s *)R_FrameAlloc( sizeof( *rec ) );
	rec->hostSurf = hostSurf;
	rec->center[0] = worldCenter.x; rec->center[1] = worldCenter.y; rec->center[2] = worldCenter.z;
	rec->normal[0] = worldNormal.x; rec->normal[1] = worldNormal.y; rec->normal[2] = worldNormal.z;
	rec->right[0] = worldRight.x;   rec->right[1] = worldRight.y;   rec->right[2] = worldRight.z;
	rec->up[0] = worldUp.x;         rec->up[1] = worldUp.y;         rec->up[2] = worldUp.z;
	rec->halfWidth = halfW;
	rec->halfHeight = halfH;
	rec->surfaceArea = 4.0f * halfW * halfH;
	rec->rawRgb[0] = static_cast<float>( rgbSum[0] );
	rec->rawRgb[1] = static_cast<float>( rgbSum[1] );
	rec->rawRgb[2] = static_cast<float>( rgbSum[2] );
	rec->isWeapon = isWeapon;
	rec->next = tr.viewDef->emissiveFillGuiRecords;
	tr.viewDef->emissiveFillGuiRecords = rec;
}

void R_EmissiveFill_SynthesizeViewLights( viewDef_t *viewDef ) {
	if ( !r_emissiveFillLights.GetBool() ) {
		if ( viewDef != NULL && !viewDef->isSubview ) {
			memset( &g_lastEmissiveFillStats, 0, sizeof( g_lastEmissiveFillStats ) );
			g_lastEmissiveFillStats.frameCount = tr.frameCount;
			g_lastEmissiveFillStats.enabled = false;
		}
		return;
	}
	if ( viewDef == NULL || viewDef->renderWorld == NULL || r_skipInteractions.GetBool() ) {
		return;
	}
	if ( viewDef->isXraySubview || viewDef->isEditor || ( viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return;
	}

	const bool mainView = !viewDef->isSubview;
	// Full path-traced RT (mode 2) already traces emissive surfaces directly via
	// ReSTIR-DI emissive triangles; skip raster synthesis there so RT never
	// double-counts emissives.
	if ( r_rayTracing.GetInteger() >= 2 && R_RayTracing_IsActiveInFrontEnd() ) {
		if ( mainView ) {
			memset( &g_lastEmissiveFillStats, 0, sizeof( g_lastEmissiveFillStats ) );
			g_lastEmissiveFillStats.frameCount = tr.frameCount;
			g_lastEmissiveFillStats.enabled = true;
			g_lastEmissiveFillStats.bypassedByRT = true;
		}
		return;
	}

	const int maxLights = idMath::ClampInt( 0, openq4::EMISSIVE_FILL_MAX_LIGHTS_CAP, r_emissiveFillMaxLights.GetInteger() );
	const float intensityScale = idMath::ClampFloat( 0.0f, 2.0f, r_emissiveFillIntensity.GetFloat() );
	if ( maxLights <= 0 || intensityScale <= 0.001f ) {
		if ( mainView ) {
			memset( &g_lastEmissiveFillStats, 0, sizeof( g_lastEmissiveFillStats ) );
			g_lastEmissiveFillStats.frameCount = tr.frameCount;
			g_lastEmissiveFillStats.enabled = true;
		}
		return;
	}

	const idMaterial *fillMaterial = R_EmissiveFill_LightMaterial();
	if ( fillMaterial == NULL || globalImages == NULL
		|| globalImages->emissiveFillProjImage == NULL
		|| globalImages->emissiveFillFalloffImage == NULL ) {
		return;
	}

	const unsigned long long startClock = mainView ? R_RendererMetrics_CpuClock() : 0;
	R_EmissiveFill_SyncFalloffImage();

	idRenderWorldLocal *world = static_cast<idRenderWorldLocal *>( viewDef->renderWorld );
	const idVec3 viewOrg = viewDef->renderView.vieworg;
	const int cameraArea = viewDef->areaNum;
	const float maxDist = idMath::ClampFloat( 128.0f, 4096.0f, r_emissiveFillMaxDist.GetFloat() );
	const float radiusCap = idMath::ClampFloat( 24.0f, 384.0f, r_emissiveFillRadius.GetFloat() );
	const float weaponRadiusCap = idMath::ClampFloat( 16.0f, 160.0f, r_emissiveFillWeaponRadius.GetFloat() );
	const float coneDeg = idMath::ClampFloat( 45.0f, 155.0f, r_emissiveFillCone.GetFloat() );
	const float saturation = idMath::ClampFloat( 0.0f, 2.0f, r_emissiveFillSaturation.GetFloat() );
	const bool allowSpecular = r_emissiveFillSpecular.GetBool();
	const bool wantGui = r_emissiveFillGui.GetBool();
	const bool wantSurfaces = r_emissiveFillSurfaces.GetBool();
	const bool wantWeapon = r_emissiveFillWeapon.GetBool();

	openq4::EmissiveFillCandidate_t candidates[EMISSIVE_FILL_MAX_CANDIDATES];
	int numCandidates = 0;
	int guiCount = 0;
	int surfaceCount = 0;
	int weaponCount = 0;

	// 1. Collect recorded in-world GUI screen emitters.
	for ( const emissiveFillGuiRecord_s *rec = viewDef->emissiveFillGuiRecords;
			rec != NULL && numCandidates < EMISSIVE_FILL_MAX_CANDIDATES; rec = rec->next ) {
		if ( rec->isWeapon && !wantWeapon ) {
			continue;
		}
		if ( !rec->isWeapon && !wantGui ) {
			continue;
		}
		const idVec3 center( rec->center[0], rec->center[1], rec->center[2] );
		const idVec3 normal( rec->normal[0], rec->normal[1], rec->normal[2] );
		const float dist = ( center - viewOrg ).Length();
		const float fade = rec->isWeapon ? 1.0f : openq4::EmissiveFill_DistanceFade( dist, maxDist );
		if ( fade <= 1e-4f ) {
			continue;
		}
		int areaNum = world->PointInArea( center + normal * 2.0f );
		if ( areaNum < 0 && rec->hostSurf != NULL && rec->hostSurf->area != NULL && world->portalAreas != NULL ) {
			areaNum = static_cast<int>( rec->hostSurf->area - world->portalAreas );
		}
		openq4::EmissiveFillCandidate_t &cand = candidates[numCandidates++];
		memcpy( cand.center, rec->center, sizeof( cand.center ) );
		memcpy( cand.normal, rec->normal, sizeof( cand.normal ) );
		memcpy( cand.right, rec->right, sizeof( cand.right ) );
		memcpy( cand.up, rec->up, sizeof( cand.up ) );
		cand.halfWidth = rec->halfWidth;
		cand.halfHeight = rec->halfHeight;
		cand.surfaceArea = rec->surfaceArea;
		memcpy( cand.rawRgb, rec->rawRgb, sizeof( cand.rawRgb ) );
		cand.areaNum = areaNum;
		cand.category = rec->isWeapon ? openq4::EMISSIVE_FILL_CAT_WEAPON : openq4::EMISSIVE_FILL_CAT_GUI;
		cand.distanceToCamera = dist;
		cand.score = 0.0f;
		cand.fadeFactor = fade;
		if ( rec->isWeapon ) {
			weaponCount++;
		} else {
			guiCount++;
		}
	}

	// 2. Collect emissive world, prop, and view-weapon surfaces from visible
	// viewEntitys so panels slightly off-screen inside a visible portal area
	// still keep their light cone active without popping on camera rotation.
	if ( wantSurfaces || wantWeapon ) {
		const int viewID = viewDef->renderView.viewID;
		for ( const viewEntity_t *vEntity = viewDef->viewEntitys;
				vEntity != NULL && numCandidates < EMISSIVE_FILL_MAX_CANDIDATES; vEntity = vEntity->next ) {
			const idRenderEntityLocal *def = vEntity->entityDef;
			if ( def == NULL || vEntity->scissorRect.IsEmpty() ) {
				continue;
			}
			const bool isWeapon = vEntity->weaponDepthHack
				|| ( def->parms.allowSurfaceInViewID != 0 && def->parms.allowSurfaceInViewID == viewID );
			if ( isWeapon && !wantWeapon ) {
				continue;
			}
			if ( !isWeapon && !wantSurfaces ) {
				continue;
			}
			// Never emit light from the player's own first-person suppressed body.
			if ( !isWeapon && def->parms.suppressSurfaceInViewID != 0
				&& def->parms.suppressSurfaceInViewID == viewID ) {
				continue;
			}

			const idRenderModel *model = ( def->dynamicModel != NULL ) ? def->dynamicModel : def->parms.hModel;
			if ( model == NULL ) {
				continue;
			}
			const bool isStaticModel = ( model->IsDynamicModel() == DM_STATIC && def->dynamicModel == NULL );
			const bool reflected = R_SpaceWindsReflected( vEntity );

			const int numSurfaces = model->NumSurfaces();
			for ( int s = 0; s < numSurfaces && numCandidates < EMISSIVE_FILL_MAX_CANDIDATES; ++s ) {
				const modelSurface_t *surf = model->Surface( s );
				if ( surf == NULL || surf->geometry == NULL || surf->geometry->numIndexes < 3 ) {
					continue;
				}
				if ( surf->id >= 0 && surf->id < static_cast<int>( sizeof( unsigned int ) * 8 )
					&& ( static_cast<unsigned int>( def->parms.suppressSurfaceMask ) & ( 1u << surf->id ) ) != 0 ) {
					continue;
				}
				const idMaterial *shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
				R_GlobalShaderOverride( &shader );
				if ( !R_EmissiveFill_MaterialPotentiallyEmissive( shader ) ) {
					continue;
				}

				const float *regs = R_SetupDrawSurfShaderRegisters( vEntity, &def->parms, shader );
				float rawRgb[3] = { 0.0f, 0.0f, 0.0f };
				if ( !R_EmissiveFill_ExtractMaterialEmission( shader, regs, rawRgb ) ) {
					continue;
				}

				// Broad-phase check: skip static world surfaces whose bounds sit completely
				// outside view frustum expanded by radiusCap.
				if ( !isWeapon && !surf->geometry->bounds.IsCleared() ) {
					idBounds expanded = surf->geometry->bounds;
					expanded.ExpandSelf( radiusCap );
					if ( R_CullLocalBox( expanded, vEntity->modelMatrix, 5, viewDef->frustum ) ) {
						continue;
					}
				}

				openq4::EmissiveSurfaceCluster_t clusters[openq4::EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE];
				const int clusterCount = R_EmissiveFill_ExtractClustersFromTri(
					surf->geometry, isStaticModel, clusters, openq4::EMISSIVE_FILL_MAX_CLUSTERS_PER_SURFACE );
				for ( int ci = 0; ci < clusterCount && numCandidates < EMISSIVE_FILL_MAX_CANDIDATES; ++ci ) {
					const openq4::EmissiveSurfaceCluster_t &cl = clusters[ci];
					idVec3 worldCenter, worldNormal, worldRight, worldUp;
					R_LocalPointToGlobal( vEntity->modelMatrix, idVec3( cl.center[0], cl.center[1], cl.center[2] ), worldCenter );
					R_LocalVectorToGlobal( vEntity->modelMatrix, idVec3( cl.normal[0], cl.normal[1], cl.normal[2] ), worldNormal );
					R_LocalVectorToGlobal( vEntity->modelMatrix, idVec3( cl.right[0], cl.right[1], cl.right[2] ), worldRight );
					R_LocalVectorToGlobal( vEntity->modelMatrix, idVec3( cl.up[0], cl.up[1], cl.up[2] ), worldUp );
					if ( reflected ) {
						worldNormal = -worldNormal;
					}
					if ( worldNormal.Normalize() <= 1e-5f ) {
						continue;
					}
					const float rScale = Max( 0.01f, worldRight.Normalize() );
					const float uScale = Max( 0.01f, worldUp.Normalize() );

					// For view weapons, aim the fill light gently along the player's
					// forward view vector so glowing side coils/sights wash onto nearby
					// corridors/consoles ahead of the player rather than sideways off-screen.
					if ( isWeapon ) {
						idVec3 blendDir = worldNormal * 0.35f + viewDef->renderView.viewaxis[0] * 0.65f;
						if ( blendDir.Normalize() > 1e-5f ) {
							worldNormal = blendDir;
							worldNormal.NormalVectors( worldRight, worldUp );
						}
					}

					const float dist = ( worldCenter - viewOrg ).Length();
					const float fade = isWeapon ? 1.0f : openq4::EmissiveFill_DistanceFade( dist, maxDist );
					if ( fade <= 1e-4f ) {
						continue;
					}

					int areaNum = world->PointInArea( worldCenter + worldNormal * 2.0f );
					if ( areaNum < 0 && def->entityRefs != NULL && def->entityRefs->area != NULL && world->portalAreas != NULL ) {
						areaNum = static_cast<int>( def->entityRefs->area - world->portalAreas );
					}
					// Skip emitters in portal areas the camera cannot reach through open portals.
					if ( !isWeapon && areaNum >= 0 && areaNum < world->numPortalAreas
						&& viewDef->connectedAreas != NULL && !viewDef->connectedAreas[areaNum] ) {
						continue;
					}

					// Quick bounding-sphere frustum test for the candidate's light reach.
					if ( !isWeapon ) {
						idBounds lightSphereBounds( worldCenter );
						lightSphereBounds.ExpandSelf( radiusCap );
						if ( !R_EmissiveFill_FrustumIntersectsView( viewDef, lightSphereBounds ) ) {
							continue;
						}
					}

					openq4::EmissiveFillCandidate_t &cand = candidates[numCandidates++];
					cand.center[0] = worldCenter.x; cand.center[1] = worldCenter.y; cand.center[2] = worldCenter.z;
					cand.normal[0] = worldNormal.x; cand.normal[1] = worldNormal.y; cand.normal[2] = worldNormal.z;
					cand.right[0] = worldRight.x;   cand.right[1] = worldRight.y;   cand.right[2] = worldRight.z;
					cand.up[0] = worldUp.x;         cand.up[1] = worldUp.y;         cand.up[2] = worldUp.z;
					cand.halfWidth = cl.halfWidth * rScale;
					cand.halfHeight = cl.halfHeight * uScale;
					cand.surfaceArea = cl.surfaceArea * rScale * uScale;
					cand.rawRgb[0] = rawRgb[0];
					cand.rawRgb[1] = rawRgb[1];
					cand.rawRgb[2] = rawRgb[2];
					cand.areaNum = areaNum;
					cand.category = isWeapon ? openq4::EMISSIVE_FILL_CAT_WEAPON : openq4::EMISSIVE_FILL_CAT_SURFACE;
					cand.distanceToCamera = dist;
					cand.score = 0.0f;
					cand.fadeFactor = fade;
					if ( isWeapon ) {
						weaponCount++;
					} else {
						surfaceCount++;
					}
				}
			}
		}
	}

	// 3. Merge adjacent coplanar emitters (e.g. GUI screen + glowing console bezel).
	const int mergedCount = openq4::EmissiveFill_MergeCandidates( candidates, numCandidates, 32.0f, 0.70f );

	// 4. Gently dampen emitters that sit directly under an authored map light.
	existingDirectLightInfo_t existingLights[64];
	const int numExistingLights = R_EmissiveFill_CollectExistingDirectLights( viewDef, existingLights, 64 );
	if ( numExistingLights > 0 ) {
		for ( int i = 0; i < mergedCount; ++i ) {
			if ( candidates[i].category == openq4::EMISSIVE_FILL_CAT_WEAPON ) {
				continue;
			}
			const idVec3 pos( candidates[i].center[0], candidates[i].center[1], candidates[i].center[2] );
			float nearestDistSq = 1.0e30f;
			float nearestLuma = 0.0f;
			for ( int li = 0; li < numExistingLights; ++li ) {
				const float dSq = ( existingLights[li].origin - pos ).LengthSqr();
				if ( dSq < nearestDistSq ) {
					nearestDistSq = dSq;
					nearestLuma = existingLights[li].luma;
				}
			}
			const float dampenRadius = ( candidates[i].category == openq4::EMISSIVE_FILL_CAT_GUI ) ? 24.0f : 48.0f;
			if ( nearestDistSq < dampenRadius * dampenRadius ) {
				const float damp = openq4::EmissiveFill_ExistingLightDampening(
					idMath::Sqrt( nearestDistSq ), nearestLuma, dampenRadius );
				candidates[i].fadeFactor *= damp;
			}
		}
	}

	// 5. Rank by proximity, area visibility, and flux; cap to maxLights.
	const int selectedCount = openq4::EmissiveFill_RankAndSelect( candidates, mergedCount, cameraArea, maxLights );

	int synthesizedCount = 0;
	int totalReceivers = 0;
	const bool showDebug = r_showEmissiveFillLights.GetBool();
	const int fillNumRegs = fillMaterial->GetNumRegisters();

	// 6. Build bounded projected viewLight_t entries and link visible receivers.
	for ( int ci = 0; ci < selectedCount; ++ci ) {
		const openq4::EmissiveFillCandidate_t &cand = candidates[ci];
		const bool isWeapon = ( cand.category == openq4::EMISSIVE_FILL_CAT_WEAPON );
		float rawRgb[3] = { cand.rawRgb[0], cand.rawRgb[1], cand.rawRgb[2] };
		if ( isWeapon ) {
			// Small glowing view-weapon LEDs/coils occupy a tiny fraction of their
			// texture UV sheet; normalize dim weapon flux mildly so nearby dark
			// corridor walls receive a plausible short-range colored tint.
			const float wLuma = openq4::detail::EmissiveRec709Luma( rawRgb[0], rawRgb[1], rawRgb[2] );
			if ( wLuma > 0.01f && wLuma < 0.25f ) {
				const float boost = Min( 3.2f, 0.25f / wLuma );
				rawRgb[0] *= boost;
				rawRgb[1] *= boost;
				rawRgb[2] *= boost;
			}
		}
		const float effectiveIntensity = intensityScale * cand.fadeFactor * ( isWeapon ? 0.90f : 1.0f );
		float shapedRgb[3] = { 0.0f, 0.0f, 0.0f };
		const float shapedLuma = openq4::EmissiveFill_ShapeColor(
			rawRgb, effectiveIntensity, saturation, 1.25f, shapedRgb );
		if ( shapedLuma <= 0.015f ) {
			continue;
		}

		const float candReachCap = isWeapon ? weaponRadiusCap : radiusCap;
		const idVec3 candCenter( cand.center[0], cand.center[1], cand.center[2] );
		const idVec3 candNormal( cand.normal[0], cand.normal[1], cand.normal[2] );

		// Trace one fast BSP ray along the emitter normal to clamp reach against
		// solid facing walls so fill light never leaks through opposite room walls.
		float tracedWallDist = -1.0f;
		if ( world->areaNodes != NULL ) {
			modelTrace_t hit;
			const idVec3 traceStart = candCenter + candNormal * 2.0f;
			const idVec3 traceEnd = candCenter + candNormal * candReachCap;
			if ( world->FastWorldTrace( hit, traceStart, traceEnd ) && hit.fraction < 1.0f ) {
				tracedWallDist = 2.0f + hit.fraction * ( candReachCap - 2.0f );
			}
		}

		openq4::EmissiveFillProjectedParams_t projParams;
		if ( !openq4::EmissiveFill_BuildProjectedLightParams(
				cand, candReachCap, isWeapon ? Max( coneDeg, 130.0f ) : coneDeg, tracedWallDist, projParams ) ) {
			continue;
		}

		srfTriangles_t *frustumTris = R_EmissiveFill_BuildFrameFrustumTris( projParams );
		if ( !R_EmissiveFill_FrustumIntersectsView( viewDef, frustumTris->bounds ) ) {
			continue;
		}

		idScreenRect lightScissor = R_EmissiveFill_CalcFrustumScissor( viewDef, projParams );
		if ( lightScissor.IsEmpty() ) {
			continue;
		}

		idRenderLightLocal *lightDef = new ( R_FrameAlloc( sizeof( idRenderLightLocal ) ) ) idRenderLightLocal();
		lightDef->world = world;
		lightDef->index = -1;
		lightDef->areaNum = cand.areaNum;
		lightDef->parms.axis.Identity();
		lightDef->parms.origin.Set( projParams.apex[0], projParams.apex[1], projParams.apex[2] );
		lightDef->parms.pointLight = false;
		lightDef->parms.parallel = false;
		lightDef->parms.noShadows = true;
		lightDef->parms.noDynamicShadows = true;
		lightDef->parms.noSpecular = !allowSpecular;
		lightDef->parms.target.Set( projParams.target[0], projParams.target[1], projParams.target[2] );
		lightDef->parms.right.Set( projParams.right[0], projParams.right[1], projParams.right[2] );
		lightDef->parms.up.Set( projParams.up[0], projParams.up[1], projParams.up[2] );
		lightDef->parms.start.Set( projParams.start[0], projParams.start[1], projParams.start[2] );
		lightDef->parms.end.Set( projParams.end[0], projParams.end[1], projParams.end[2] );
		lightDef->parms.lightCenter.Set( projParams.lightCenter[0], projParams.lightCenter[1], projParams.lightCenter[2] );
		lightDef->parms.shader = fillMaterial;
		lightDef->parms.detailLevel = DEFAULT_LIGHT_DETAIL_LEVEL;
		lightDef->parms.shaderParms[SHADERPARM_RED] = shapedRgb[0];
		lightDef->parms.shaderParms[SHADERPARM_GREEN] = shapedRgb[1];
		lightDef->parms.shaderParms[SHADERPARM_BLUE] = shapedRgb[2];
		lightDef->parms.shaderParms[SHADERPARM_ALPHA] = 1.0f;

		lightDef->lightShader = fillMaterial;
		lightDef->falloffImage = globalImages->emissiveFillFalloffImage;
		lightDef->globalLightOrigin.Set(
			projParams.globalLightOrigin[0], projParams.globalLightOrigin[1], projParams.globalLightOrigin[2] );
		R_AxisToModelMatrix( lightDef->parms.axis, lightDef->parms.origin, lightDef->modelMatrix );

		R_SetLightProject( lightDef->lightProject, vec3_origin,
			lightDef->parms.target, lightDef->parms.right, lightDef->parms.up,
			lightDef->parms.start, lightDef->parms.end );
		R_SetLightFrustum( lightDef->lightProject, lightDef->frustum );
		for ( int p = 0; p < 6; ++p ) {
			idPlane temp = lightDef->frustum[p];
			R_LocalPlaneToGlobal( lightDef->modelMatrix, temp, lightDef->frustum[p] );
		}
		for ( int p = 0; p < 4; ++p ) {
			idPlane temp = lightDef->lightProject[p];
			R_LocalPlaneToGlobal( lightDef->modelMatrix, temp, lightDef->lightProject[p] );
		}
		lightDef->frustumTris = frustumTris;

		viewLight_t *vLight = (viewLight_t *)R_ClearedFrameAlloc( sizeof( *vLight ) );
		vLight->lightDef = lightDef;
		vLight->scissorRect = lightScissor;
		vLight->viewInsideLight = true;
		vLight->viewSeesGlobalLightOrigin = true;
		vLight->viewSeesShadowPlaneBits = 63;
		vLight->globalLightOrigin = lightDef->globalLightOrigin;
		vLight->pointLight = false;
		vLight->parallel = false;
		vLight->lightRadius.Set( projParams.effectiveReach, projParams.effectiveReach, projParams.effectiveReach );
		vLight->lightAxis.Identity();
		for ( int p = 0; p < 4; ++p ) {
			vLight->lightProject[p] = lightDef->lightProject[p];
		}
		vLight->fogPlane = lightDef->frustum[5];
		vLight->frustumTris = frustumTris;
		vLight->falloffImage = lightDef->falloffImage;
		vLight->lightShader = fillMaterial;
		vLight->noSpecular = !allowSpecular;
		vLight->isEmissiveFillLight = true;

		float *lightRegs = (float *)R_FrameAlloc( fillNumRegs * sizeof( float ) );
		fillMaterial->EvaluateRegisters( lightRegs, lightDef->parms.shaderParms, viewDef, NULL );
		vLight->shaderRegisters = lightRegs;
		lightDef->viewLight = vLight;

		int allowedAreas[16];
		const int numAllowedAreas = isWeapon
			? 0
			: R_EmissiveFill_BuildAllowedAreas( world, cand.areaNum, lightDef->frustum, allowedAreas );

		int linkedCount = 0;
		const int numDrawSurfs = viewDef->numDrawSurfs;
		for ( int si = 0; si < numDrawSurfs; ++si ) {
			const drawSurf_t *surf = viewDef->drawSurfs[si];
			if ( surf == NULL || surf->geo == NULL || surf->material == NULL || surf->space == NULL ) {
				continue;
			}
			if ( ( surf->dsFlags & ( DSF_IN_WORLD_GUI | DSF_BSE_EFFECT | DSF_OUTLINE_ONLY ) ) != 0 ) {
				continue;
			}
			if ( !surf->material->ReceivesLighting() ) {
				continue;
			}
			if ( surf->material->Spectrum() != 0 || surf->material->IsPortalSky()
				|| surf->material->GetSort() >= SS_POST_PROCESS ) {
				continue;
			}
			if ( surf->geo->ambientCache == NULL && !R_TriHasPrimBatchMesh( surf->geo ) ) {
				continue;
			}
			if ( numAllowedAreas > 0 && !surf->space->weaponDepthHack
				&& !R_EmissiveFill_SurfaceInAllowedAreas( world, surf, allowedAreas, numAllowedAreas ) ) {
				continue;
			}
			if ( R_CullLocalBox( surf->geo->bounds, surf->space->modelMatrix, 6, lightDef->frustum ) ) {
				continue;
			}
			idScreenRect surfScissor = vLight->scissorRect;
			surfScissor.Intersect( surf->scissorRect );
			if ( surfScissor.IsEmpty() ) {
				continue;
			}
			const drawSurf_t **chain = ( surf->material->Coverage() == MC_TRANSLUCENT )
				? &vLight->translucentInteractions
				: &vLight->globalInteractions;
			if ( R_LinkLightSurf( chain, surf->geo, surf->space, lightDef, surf->material, surfScissor, false ) ) {
				linkedCount++;
			}
		}

		if ( linkedCount <= 0 ) {
			continue;
		}

		vLight->next = viewDef->viewLights;
		viewDef->viewLights = vLight;
		tr.pc.c_viewLights++;
		totalReceivers += linkedCount;

		if ( showDebug ) {
			const idVec4 dbgColor( shapedRgb[0], shapedRgb[1], shapedRgb[2], 1.0f );
			world->DebugLine( dbgColor, candCenter, candCenter + candNormal * projParams.effectiveReach );
			world->DebugBounds( dbgColor, frustumTris->bounds );
		}

		if ( mainView && synthesizedCount < openq4::EMISSIVE_FILL_MAX_LIGHTS_CAP ) {
			emissiveFillLightDiag_t &diag = g_lastEmissiveFillStats.lights[synthesizedCount];
			diag.center = candCenter;
			diag.normal = candNormal;
			diag.color.Set( shapedRgb[0], shapedRgb[1], shapedRgb[2] );
			diag.reach = projParams.effectiveReach;
			diag.score = cand.score;
			diag.areaNum = cand.areaNum;
			diag.category = cand.category;
			diag.receivers = linkedCount;
		}
		synthesizedCount++;
	}

	if ( mainView ) {
		g_lastEmissiveFillStats.frameCount = tr.frameCount;
		g_lastEmissiveFillStats.enabled = true;
		g_lastEmissiveFillStats.bypassedByRT = false;
		g_lastEmissiveFillStats.guiCandidates = guiCount;
		g_lastEmissiveFillStats.surfaceCandidates = surfaceCount;
		g_lastEmissiveFillStats.weaponCandidates = weaponCount;
		g_lastEmissiveFillStats.mergedCandidates = mergedCount;
		g_lastEmissiveFillStats.synthesizedLights = synthesizedCount;
		g_lastEmissiveFillStats.linkedReceivers = totalReceivers;
		g_lastEmissiveFillStats.cpuUsec = static_cast<double>( R_RendererMetrics_CpuClock() - startClock );
	}
}

void R_EmissiveFill_Status_f( const idCmdArgs &args ) {
	const bool verbose = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "verbose" ) == 0 );
	const bool enabled = r_emissiveFillLights.GetBool();
	const emissiveFillViewStats_t emptyStats = {};
	const emissiveFillViewStats_t &st = enabled ? g_lastEmissiveFillStats : emptyStats;
	common->Printf(
		"emissiveFill: enabled=%d rtBypass=%d maxLights=%d radius=%.1f weaponRadius=%.1f cone=%.1f falloff=%.2f "
		"intensity=%.2f saturation=%.2f specular=%d gui=%d surfaces=%d weapon=%d maxDist=%.1f "
		"frame=%d candGui=%d candSurf=%d candWeapon=%d merged=%d lights=%d receivers=%d cacheEntries=%d cpuUs=%.1f\n",
		enabled ? 1 : 0,
		st.bypassedByRT ? 1 : 0,
		r_emissiveFillMaxLights.GetInteger(),
		r_emissiveFillRadius.GetFloat(),
		r_emissiveFillWeaponRadius.GetFloat(),
		r_emissiveFillCone.GetFloat(),
		r_emissiveFillFalloff.GetFloat(),
		r_emissiveFillIntensity.GetFloat(),
		r_emissiveFillSaturation.GetFloat(),
		r_emissiveFillSpecular.GetBool() ? 1 : 0,
		r_emissiveFillGui.GetBool() ? 1 : 0,
		r_emissiveFillSurfaces.GetBool() ? 1 : 0,
		r_emissiveFillWeapon.GetBool() ? 1 : 0,
		r_emissiveFillMaxDist.GetFloat(),
		st.frameCount,
		st.guiCandidates,
		st.surfaceCandidates,
		st.weaponCandidates,
		st.mergedCandidates,
		st.synthesizedLights,
		st.linkedReceivers,
		static_cast<int>( g_emissiveClusterCache.size() ),
		st.cpuUsec );
	if ( verbose && enabled ) {
		for ( int i = 0; i < st.synthesizedLights; ++i ) {
			const emissiveFillLightDiag_t &l = st.lights[i];
			common->Printf(
				"  [%d] cat=%s area=%d pos=(%.1f,%.1f,%.1f) norm=(%.2f,%.2f,%.2f) rgb=(%.2f,%.2f,%.2f) reach=%.1f score=%.2f recv=%d\n",
				i,
				R_EmissiveFill_CategoryName( l.category ),
				l.areaNum,
				l.center.x, l.center.y, l.center.z,
				l.normal.x, l.normal.y, l.normal.z,
				l.color.x, l.color.y, l.color.z,
				l.reach,
				l.score,
				l.receivers );
		}
	}
}
