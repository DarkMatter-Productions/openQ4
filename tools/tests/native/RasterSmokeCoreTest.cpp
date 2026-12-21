#include "src/renderer/RasterSmokeCore.h"

#include <cmath>
#include <cstdio>
#include <cstring>

static int g_failures = 0;

#define CHECK( cond, msg ) do { \
	if ( !( cond ) ) { \
		std::fprintf( stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg ); \
		g_failures++; \
	} \
} while ( 0 )

static void TestMaterialClassifier() {
	// Stock smoke, steam, dust, and debris clouds must classify as scatter smoke.
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/cloud_alpha", "gfx/effects/smoke/cloud_alpha.tga", false, false )
		== openq4::PARTICLE_CLASS_SCATTER_SMOKE, "cloud_alpha must classify as scatter smoke" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/cloud_add", "gfx/effects/smoke/cloud_add.tga", false, false )
		== openq4::PARTICLE_CLASS_SCATTER_SMOKE, "cloud_add must classify as scatter smoke" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/steam_alpha", "gfx/effects/smoke/steam_alpha.tga", false, false )
		== openq4::PARTICLE_CLASS_SCATTER_SMOKE, "steam_alpha must classify as scatter smoke" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/particles_shapes/debris_cloud", "gfx/effects/particles_shapes/debris_cloud.tga", false, false )
		== openq4::PARTICLE_CLASS_SCATTER_SMOKE, "debris_cloud must classify as scatter smoke" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/particles_shapes/dust", "gfx/effects/particles_shapes/dust.tga", false, false )
		== openq4::PARTICLE_CLASS_SCATTER_SMOKE, "dust must classify as scatter smoke" );

	// Dark soot / heavy impact smoke must classify as absorbing soot.
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/smoke_dark", "gfx/effects/smoke/smoke_dark.tga", false, false )
		== openq4::PARTICLE_CLASS_ABSORBING_SOOT, "smoke_dark must classify as absorbing soot" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/impact_smoke", "gfx/effects/smoke/impact_smoke.tga", false, false )
		== openq4::PARTICLE_CLASS_ABSORBING_SOOT, "impact_smoke must classify as absorbing soot" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/blacksmokepuff", "gfx/effects/smoke/blacksmokepuff.tga", false, false )
		== openq4::PARTICLE_CLASS_ABSORBING_SOOT, "blacksmokepuff must classify as absorbing soot" );

	// Flames, sparks, plasma, flashes, weapon FX, splashes, and decals MUST stay EMISSIVE (untouched).
	const char *const emissiveMaterials[] = {
		"gfx/effects/fire/fire01",
		"gfx/effects/fire/fireburst",
		"gfx/effects/energy_sparks/spark_line3_alpha",
		"gfx/effects/energy_sparks/launch_flash",
		"gfx/effects/weapons/rail_smoke",
		"gfx/effects/weapons/darkmatter_haze",
		"gfx/effects/weapons/muzzleflash",
		"gfx/effects/fluids_drips/splash_line_alpha",
		"gfx/effects/electricity/bolt1",
		"gfx/effects/testhaze",
		"gfx/effects/lightson",
	};
	for ( size_t i = 0; i < sizeof( emissiveMaterials ) / sizeof( emissiveMaterials[0] ); ++i ) {
		CHECK( openq4::RasterSmoke_ClassifyMaterial( emissiveMaterials[i], emissiveMaterials[i], false, false )
			== openq4::PARTICLE_CLASS_EMISSIVE, "emissive/weapon/flash FX must remain PARTICLE_CLASS_EMISSIVE" );
	}
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "gfx/effects/smoke/cloud_alpha", "gfx/effects/smoke/cloud_alpha.tga", true, false )
		== openq4::PARTICLE_CLASS_EMISSIVE, "lit world materials must not classify as raster smoke" );
	CHECK( openq4::RasterSmoke_ClassifyMaterial( "textures/decals/dust1", "textures/decals/dust1.tga", false, true )
		== openq4::PARTICLE_CLASS_EMISSIVE, "decals/post-process materials must not classify as raster smoke" );
}

static void TestAmbientCubeAndPrimeLight() {
	const float samplePos[3] = { 0.0f, 0.0f, 0.0f };
	const float camRight[3] = { 1.0f, 0.0f, 0.0f };
	const float camUp[3] = { 0.0f, 0.0f, 1.0f };
	const float camToward[3] = { 0.0f, -1.0f, 0.0f };
	const float baseAmb[3] = { 0.0f, 0.0f, 0.0f };

	// Two colored lights: strong red light to the right (+X), weaker blue light from behind (+Y = -camToward).
	openq4::RasterSmokeLightInput_t lights[2];
	std::memset( lights, 0, sizeof( lights ) );
	lights[0].origin[0] = 64.0f; lights[0].origin[1] = 0.0f; lights[0].origin[2] = 0.0f;
	lights[0].radius[0] = lights[0].radius[1] = lights[0].radius[2] = 256.0f;
	lights[0].color[0] = 1.6f; lights[0].color[1] = 0.1f; lights[0].color[2] = 0.05f;
	lights[0].isPointLight = true;

	lights[1].origin[0] = 0.0f; lights[1].origin[1] = 80.0f; lights[1].origin[2] = 0.0f;
	lights[1].radius[0] = lights[1].radius[1] = lights[1].radius[2] = 256.0f;
	lights[1].color[0] = 0.05f; lights[1].color[1] = 0.25f; lights[1].color[2] = 0.95f;
	lights[1].isPointLight = true;

	openq4::RasterSmokeLightingState_t st;
	openq4::RasterSmoke_EvaluateSceneLights( samplePos, 24.0f, camRight, camUp, camToward, baseAmb, lights, 2, st );

	CHECK( st.contributingLights == 2, "Both overlapping point lights should contribute" );
	CHECK( st.cube[0][0] > st.cube[1][0] * 1.5f, "+Right face must receive much more red radiance than -Right face" );
	CHECK( st.cube[5][2] > st.cube[4][2] * 1.5f, "-TowardCam (backlit) face must receive much more blue radiance than front face" );
	CHECK( st.primeWeight > 0.5f && st.primeDir[0] > 0.9f && st.primeColor[0] > st.primeColor[2],
		"Dominant prime light must track the stronger red light on +Right" );

	// Verify fast AABB early-reject excludes distant lights cleanly.
	openq4::RasterSmokeLightInput_t distant;
	std::memset( &distant, 0, sizeof( distant ) );
	distant.origin[0] = 2000.0f;
	distant.radius[0] = distant.radius[1] = distant.radius[2] = 200.0f;
	distant.color[0] = distant.color[1] = distant.color[2] = 2.0f;
	distant.boundsMin[0] = 1800.0f; distant.boundsMin[1] = -200.0f; distant.boundsMin[2] = -200.0f;
	distant.boundsMax[0] = 2200.0f; distant.boundsMax[1] = 200.0f; distant.boundsMax[2] = 200.0f;
	distant.hasBounds = true;
	distant.isPointLight = true;
	openq4::RasterSmokeLightingState_t culledSt;
	openq4::RasterSmoke_EvaluateSceneLights( samplePos, 24.0f, camRight, camUp, camToward, baseAmb, &distant, 1, culledSt );
	CHECK( culledSt.contributingLights == 0, "Distant light outside AABB must be rejected cleanly" );
}

static void TestDarknessFadeTintAndAbsorption() {
	const float uvCenter[2] = { 0.5f, 0.5f };
	const float uvRight[2] = { 0.9f, 0.5f };
	const float uvLeft[2] = { 0.1f, 0.5f };
	const float whiteSmoke[4] = { 0.8f, 0.8f, 0.8f, 0.6f };
	const float darkBg[3] = { 0.01f, 0.01f, 0.01f };
	const float brightBg[3] = { 0.65f, 0.65f, 0.65f };

	// 1. Master-off (PARTICLE_CLASS_EMISSIVE -> mode 0) must be bit-exact identity.
	openq4::RasterSmokeLightingState_t emptyState;
	std::memset( &emptyState, 0, sizeof( emptyState ) );
	openq4::RasterSmokeUniformData_t uOff;
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_EMISSIVE, emptyState, 0.75f, 0.18f, 1.0f, 0.65f, 0.35f, true, true, uOff );
	float outOff[4];
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, false, darkBg, uOff, outOff );
	CHECK( std::fabs( outOff[0] - whiteSmoke[0] ) < 1e-6f && std::fabs( outOff[3] - whiteSmoke[3] ) < 1e-6f,
		"Mode 0 (off / emissive) must leave particle RGBA untouched" );

	// 2. Dark corridor (no lights + dark background) must strongly dim glowing smoke vs bright room.
	openq4::RasterSmokeUniformData_t uDark;
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_SCATTER_SMOKE, emptyState, 0.75f, 0.18f, 1.0f, 0.65f, 0.35f, true, true, uDark );
	float outDark[4], outBrightBg[4];
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, true, darkBg, uDark, outDark );
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, true, brightBg, uDark, outBrightBg );
	CHECK( outDark[0] < whiteSmoke[0] * 0.45f && outDark[0] > 0.01f,
		"Dark-corridor smoke must dim significantly without vanishing completely" );
	CHECK( outBrightBg[0] > outDark[0] * 2.0f,
		"Bright background luminance must lift smoke brightness well above dark corridor" );

	// 3. Colored directional light must tint the lit side of a puff more strongly than the away side.
	openq4::RasterSmokeLightingState_t redState;
	std::memset( &redState, 0, sizeof( redState ) );
	for ( int f = 0; f < 6; ++f ) {
		redState.cube[f][0] = 0.15f; redState.cube[f][1] = 0.03f; redState.cube[f][2] = 0.02f;
	}
	redState.cube[0][0] = 1.2f; // +Right bright red
	redState.primeDir[0] = 1.0f; redState.primeDir[1] = 0.0f; redState.primeDir[2] = 0.0f;
	redState.primeWeight = 1.0f;
	redState.primeColor[0] = 1.1f; redState.primeColor[1] = 0.1f; redState.primeColor[2] = 0.05f;
	openq4::RasterSmokeUniformData_t uRed;
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_SCATTER_SMOKE, redState, 0.75f, 0.18f, 1.0f, 0.65f, 0.35f, true, true, uRed );
	float outRight[4], outLeft[4];
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvRight, false, darkBg, uRed, outRight );
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvLeft, false, darkBg, uRed, outLeft );
	CHECK( outRight[0] > outRight[2] * 2.0f, "Red local light must tint smoke strongly red" );
	CHECK( outRight[0] > outLeft[0] * 1.2f, "Directional ambient cube + prime light must brighten the light-facing side of the puff" );

	// 4. Absorbing soot class must darken albedo and increase optical opacity vs scatter smoke.
	openq4::RasterSmokeUniformData_t uSoot;
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_ABSORBING_SOOT, redState, 0.75f, 0.18f, 1.0f, 0.65f, 0.35f, true, true, uSoot );
	float outScatter[4], outSoot[4];
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, false, brightBg, uRed, outScatter );
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, false, brightBg, uSoot, outSoot );
	CHECK( outSoot[0] < outScatter[0] * 0.85f && outSoot[3] > outScatter[3],
		"Absorbing soot must darken color and increase alpha optical absorption" );

	// 5. Backlit Henyey-Greenstein forward scattering must brighten backlit smoke over front-lit smoke.
	openq4::RasterSmokeLightingState_t backState, frontState;
	std::memset( &backState, 0, sizeof( backState ) );
	std::memset( &frontState, 0, sizeof( frontState ) );
	backState.primeDir[2] = -1.0f; backState.primeWeight = 1.0f; backState.primeColor[0] = backState.primeColor[1] = backState.primeColor[2] = 0.8f;
	frontState.primeDir[2] = 1.0f; frontState.primeWeight = 1.0f; frontState.primeColor[0] = frontState.primeColor[1] = frontState.primeColor[2] = 0.8f;
	openq4::RasterSmokeUniformData_t uBack, uFront;
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_SCATTER_SMOKE, backState, 0.0f, 0.18f, 1.0f, 0.0f, 0.55f, true, false, uBack );
	openq4::RasterSmoke_PackUniforms( openq4::PARTICLE_CLASS_SCATTER_SMOKE, frontState, 0.0f, 0.18f, 1.0f, 0.0f, 0.55f, true, false, uFront );
	float outBack[4], outFront[4];
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, true, brightBg, uBack, outBack );
	openq4::RasterSmoke_ShadeReference( whiteSmoke, uvCenter, true, brightBg, uFront, outFront );
	CHECK( outBack[0] > outFront[0] * 1.05f, "Backlit smoke with forwardScatterG=0.55 must show Henyey-Greenstein backlit glow" );
}

int main() {
	TestMaterialClassifier();
	TestAmbientCubeAndPrimeLight();
	TestDarknessFadeTintAndAbsorption();
	if ( g_failures != 0 ) {
		std::fprintf( stderr, "RasterSmokeCoreTest: %d failure(s)\n", g_failures );
		return 1;
	}
	std::printf( "RasterSmokeCoreTest: all checks passed\n" );
	return 0;
}
