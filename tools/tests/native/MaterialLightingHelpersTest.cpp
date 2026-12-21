// Copyright (C) 2026 DarkMatter Productions
//

#include "src/renderer/MaterialLightingHelpers.h"

#include <cmath>
#include <cstdio>

namespace ml = openq4::material_lighting;

static int g_failures = 0;

static void Expect( bool cond, const char *msg ) {
	if ( !cond ) {
		std::fprintf( stderr, "FAIL: %s\n", msg );
		++g_failures;
	}
}

static void TestDecalLitHighlightClassifier( void ) {
	constexpr int kBlendAdd = 0x0011; // arbitrary non-zero SRC_ONE | DST_ONE test bits
	constexpr int kBlendFilter = 0x0022;

	// Retail Quake 4 bullet holes & cracked glass rim decals MUST match.
	Expect( ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/wallbullets1_add.tga", "textures/decals/wallbullets1" ),
		"wallbullets1_add matches lit highlight blend" );
	Expect( ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/wallbullets4_add", "textures/decals/wallbullets4" ),
		"wallbullets4_add matches without extension" );
	Expect( ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/glass/cracked_add.tga", "textures/glass/cracked" ),
		"cracked_add matches lit highlight blend" );

	// Genuinely glowing decals MUST keep additive glow.
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/blasterscorch_embers.tga", "textures/decals/blasterscorch" ),
		"blasterscorch_embers stays additive" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/scorch_emb1.tga", "textures/decals/scorch" ),
		"scorch_emb1 stays additive" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/scorchstrip_g.tga", "textures/decals/scorchstrip" ),
		"scorchstrip_g stays additive" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/plasma_burn_add.tga", "textures/decals/plasma_burn" ),
		"emissive plasma_burn_add stays additive" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendAdd, kBlendAdd,
		"textures/decals/mp_arrows.tga", "textures/decals/mp_arrows" ),
		"mp_arrows stays additive" );

	// Non-decal sort, non-add blend, or non-explicit texgen MUST NOT match.
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( false, true, true, kBlendAdd, kBlendAdd,
		"textures/glass/cracked_add2.tga", "textures/glass/black_cracked" ),
		"non-decal glass pane does not match" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, true, kBlendFilter, kBlendAdd,
		"textures/decals/wallbullets1_add.tga", "textures/decals/wallbullets1" ),
		"non-additive blend does not match" );
	Expect( !ml::DecalStageUsesLitHighlightBlendSpec( true, true, false, kBlendAdd, kBlendAdd,
		"textures/decals/wallbullets1_add.tga", "textures/decals/wallbullets1" ),
		"non-explicit texgen does not match" );
}

static void TestSkinSubsurfaceClassifier( void ) {
	// Marine heads, tube marines, autopsy flesh, Strogg heads -> eligible.
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/kane6", "flesh", true, true, false, false ),
		"kane6 marine head is eligible" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/sledge", "flesh", false, true, false, false ),
		"sledge head with materialType flesh is eligible" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/bodies_parts/autopsy", "flesh", false, true, false, false ),
		"autopsy flesh is eligible" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/tube_marine/tm_head_base", "flesh", false, true, false, false ),
		"tube marine head is eligible" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/monsters/gladiator/glad_head_lo", nullptr, false, true, false, false ),
		"gladiator organic head is eligible" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/monsters/gunner_head_base", nullptr, false, true, false, false ),
		"gunner head is not falsely excluded by gun substring" );
	Expect( ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/monsters/failed_transfer/slimy_low", "flesh", false, true, false, false ),
		"failed transfer flesh is eligible" );

	// Eyes, teeth, hair, helmets, armored marine torsos, fatigues, decals, cannons -> excluded.
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/sledgeeye", "flesh", true, true, false, false ),
		"eyes are excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/tube_marine/tm_teeth_base", "flesh", true, true, false, false ),
		"teeth are excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/hhair_lo", "flesh", true, true, false, false ),
		"hair is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine/m_helmet", "flesh", true, true, false, false ),
		"helmets tagged flesh are excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine/body", "flesh", true, true, false, false ),
		"armored marine body is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine/fatigues5", "flesh", true, true, false, false ),
		"marine fatigues uniform is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/monsters/air_defense_cannon/skin_to_smolder", nullptr, false, true, false, false ),
		"cannon skin_to_smolder is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/head_collision", "flesh", true, true, false, false ),
		"collision hull is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/kane6", "flesh", true, true, true, false ),
		"translucent material is excluded" );
	Expect( !ml::MaterialEligibleForSkinSubsurfaceSpec(
		"models/characters/marine_heads/kane6", "flesh", true, true, false, true ),
		"decal/subview material is excluded" );
}

static void TestContactShadowsProjectionAndPacking( void ) {
	float proj[16] = {};
	proj[0] = 1.0f;
	proj[5] = 1.3333f;
	proj[8] = 0.08f; // VR off-axis stereo offset MUST be supported
	proj[9] = -0.02f;
	proj[10] = -0.999f;
	proj[11] = -1.0f;
	proj[14] = -6.0f;
	proj[15] = 0.0f;

	Expect( ml::ContactShadowsProjectionSupported( proj, false, false, false, false ),
		"off-axis VR perspective projection is supported" );
	Expect( !ml::ContactShadowsProjectionSupported( proj, true, false, false, false ),
		"oblique near plane mirror view is rejected" );
	Expect( !ml::ContactShadowsProjectionSupported( proj, false, true, false, false ),
		"subview is rejected" );

	float oblique[16] = {};
	for ( int i = 0; i < 16; ++i ) oblique[i] = proj[i];
	oblique[2] = 0.15f;
	Expect( !ml::ContactShadowsProjectionSupported( oblique, false, false, false, false ),
		"oblique matrix row-2 tilt is rejected even without flag" );

	float ortho[16] = {};
	ortho[0] = 0.01f;
	ortho[5] = 0.01f;
	ortho[10] = -0.001f;
	ortho[15] = 1.0f;
	Expect( !ml::ContactShadowsProjectionSupported( ortho, false, false, false, false ),
		"orthographic projection is rejected" );

	// Identity modelView -> point light passes through with w=1; parallel normalizes with w=0.
	float identity[16] = {
		1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 1, 0,
		0, 0, 0, 1
	};
	float pt[3] = { 10.0f, -20.0f, -50.0f };
	float packed[4] = {};
	ml::ContactShadowsPackViewLight( identity, pt, false, packed );
	Expect( std::fabs( packed[0] - 10.0f ) < 1e-5f && std::fabs( packed[2] + 50.0f ) < 1e-5f && packed[3] == 1.0f,
		"point light packs view-space position with w=1" );

	float sun[3] = { 0.0f, 3.0f, 4.0f };
	ml::ContactShadowsPackViewLight( identity, sun, true, packed );
	Expect( std::fabs( packed[1] - 0.6f ) < 1e-5f && std::fabs( packed[2] - 0.8f ) < 1e-5f && packed[3] == 0.0f,
		"parallel light packs normalized view-space direction with w=0" );
}

static void TestShadowDensityPackingAndSkinSSS( void ) {
	// Default density 1.0 is bit-identical to unpacked mode 1.
	Expect( ml::ShadowMapPackAlphaDensityMode( 1, 1.0f ) == 1.0f,
		"density 1.0 preserves exact alphaMode 1" );
	Expect( ml::ShadowMapPackAlphaDensityMode( 0, 0.5f ) == 0.0f,
		"non-cutout mode 0 ignores density" );

	const float packed = ml::ShadowMapPackAlphaDensityMode( 1, 0.45f );
	int mode = 0;
	float density = 0.0f;
	ml::ShadowMapUnpackAlphaDensityMode( packed, mode, density );
	Expect( mode == 1 && std::fabs( density - 0.45f ) < 1e-4f,
		"density 0.45 round-trips accurately" );

	// Analytical SSS identity at strength=0.
	float rgb[3] = {};
	ml::SkinSubsurfaceEvaluateDiffuse( 0.5f, 0.0f, 0.42f, 0.35f, rgb );
	Expect( rgb[0] == 0.5f && rgb[1] == 0.5f && rgb[2] == 0.5f,
		"SSS diffuse at strength 0 equals exact scalar NdotL" );

	// At terminator (NdotL = 0), red > green > blue > 0!
	ml::SkinSubsurfaceEvaluateDiffuse( 0.0f, 1.0f, 0.42f, 0.35f, rgb );
	Expect( rgb[0] > rgb[1] && rgb[1] > rgb[2] && rgb[2] > 0.0f,
		"SSS terminator exhibits warm R > G > B wrap/scatter" );

	// Deep back-facing (-1.0) stays 0 (no light wrap around back of skull).
	ml::SkinSubsurfaceEvaluateDiffuse( -1.0f, 1.0f, 0.42f, 0.35f, rgb );
	Expect( rgb[0] == 0.0f && rgb[1] == 0.0f && rgb[2] == 0.0f,
		"SSS deep back-face stays zero" );

	// Shadow penumbra tint: exact 0 at 0, exact 1 at 1, warm R > G > B at 0.5.
	ml::SkinSubsurfaceEvaluateShadow( 0.0f, 1.0f, 0.45f, rgb );
	Expect( rgb[0] == 0.0f && rgb[1] == 0.0f && rgb[2] == 0.0f,
		"SSS shadow stays exact 0 in full umbra" );
	ml::SkinSubsurfaceEvaluateShadow( 1.0f, 1.0f, 0.45f, rgb );
	Expect( rgb[0] == 1.0f && rgb[1] == 1.0f && rgb[2] == 1.0f,
		"SSS shadow stays exact 1 in full light" );
	ml::SkinSubsurfaceEvaluateShadow( 0.5f, 1.0f, 0.45f, rgb );
	Expect( rgb[0] > rgb[1] && rgb[1] > rgb[2] && rgb[0] > 0.5f,
		"SSS shadow penumbra shifts warm R > G > B" );
}

static void TestDecalSurfaceResponseClassifier( void ) {
	using C = ml::DecalSurfaceClass;

	// Retail Quake 4 wet blood / slime / wet stain decals -> WetBlood.
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/splat2", true, true, true, false ) == C::WetBlood,
		"splat2 with CONTENTS_BLOOD classifies as WetBlood" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/dsplat11", true, true, true, false ) == C::WetBlood,
		"dsplat11 classifies as WetBlood" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/blood_drip1", true, false, true, false ) == C::WetBlood,
		"blood_drip1 classifies as WetBlood by name" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/bloodspread2", true, true, true, false ) == C::WetBlood,
		"bloodspread2 classifies as WetBlood" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/slime", true, false, true, false ) == C::WetBlood,
		"slime decal classifies as WetBlood" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/stain01bwet", true, false, true, false ) == C::WetBlood,
		"stain01bwet classifies as WetBlood" );

	// Retail Quake 4 scorch / bullet / grime / dirt / dry stain / skid decals -> MatteGrime.
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/scorch1", true, false, true, false ) == C::MatteGrime,
		"scorch1 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/blasterscorch", true, false, true, false ) == C::MatteGrime,
		"blasterscorch classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/wallbullets1", true, false, true, false ) == C::MatteGrime,
		"wallbullets1 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/grunge1", true, false, true, false ) == C::MatteGrime,
		"grunge1 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/grunge5", true, false, true, false ) == C::MatteGrime,
		"grunge5 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/sdirt2", true, false, true, false ) == C::MatteGrime,
		"sdirt2 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/stain01b", true, false, true, false ) == C::MatteGrime,
		"stain01b classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/skid1", true, false, true, false ) == C::MatteGrime,
		"skid1 classifies as MatteGrime" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/dust1", true, false, true, false ) == C::MatteGrime,
		"dust1 classifies as MatteGrime" );

	// Painted signs, arrows, logos, cracked glass, blob shadows, HUD overlays -> None.
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/_marine/caution1", true, false, true, false ) == C::None,
		"marine caution decal stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/_strogg/sign_01", true, false, true, false ) == C::None,
		"strogg sign decal stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/painted_concrete1", true, false, true, false ) == C::None,
		"painted concrete stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/mp_arrows", true, false, true, false ) == C::None,
		"mp_arrows stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/glasscrack1", true, false, true, false ) == C::None,
		"glasscrack1 stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/BlobShadow", true, false, true, false ) == C::None,
		"BlobShadow stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/bloodspray", true, true, true, false ) == C::None,
		"HUD bloodspray stays None even if blood contents set" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/splat2", false, true, true, false ) == C::None,
		"non-decal candidate stays None" );
	Expect( ml::ClassifyDecalSurfaceResponseSpec( "textures/decals/splat2", true, true, true, true ) == C::None,
		"overlay/subview decal stays None" );

	// Stage coverage mode classification.
	constexpr int kSrcAlpha = 1, kDstInvSrcAlpha = 2, kSrcZero = 3, kDstInvSrcCol = 4;
	constexpr int kSrcDstCol = 5, kDstZero = 6, kDstSrcCol = 7, kSrcOne = 8, kDstOne = 9;
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcAlpha, kDstInvSrcAlpha,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/bloodpool01_jim.tga" ) == 0, "alpha blend -> mode 0" );
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcZero, kDstInvSrcCol,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/splat2.tga" ) == 1, "inverse color blend -> mode 1" );
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcDstCol, kDstZero,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/blood_drip1.tga" ) == 2, "filter blend -> mode 2" );
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcDstCol, kDstSrcCol,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/scorch1.tga" ) == 3, "mod2x blend -> mode 3" );
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcOne, kDstOne,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/blasterscorch_embers.tga" ) == -1, "additive embers stage skipped" );
	Expect( ml::DecalStageSurfaceCoverageModeSpec( true, true, kSrcOne, kDstOne,
		kSrcAlpha, kDstInvSrcAlpha, kSrcZero, kDstInvSrcCol, kSrcDstCol, kDstZero, kDstSrcCol, kSrcOne, kDstOne,
		"textures/decals/wallbullets1_add.tga" ) == -1, "additive bullet highlight stage skipped" );

	// RGBA8 neutral-centered signed encoding round-trip & exact zero check.
	float wet = -1.0f, matte = -1.0f;
	ml::DecodeDecalSurfaceClassR( 128.0f / 255.0f, wet, matte );
	Expect( wet == 0.0f && matte == 0.0f, "128/255 decodes to exact zero wet & matte" );

	const float encWet = ml::EncodeDecalSurfaceClassR( C::WetBlood, 0.80f );
	ml::DecodeDecalSurfaceClassR( encWet, wet, matte );
	Expect( std::fabs( wet - 0.80f ) < 1e-4f && matte == 0.0f, "WetBlood 0.80 round-trips cleanly" );

	const float encMatte = ml::EncodeDecalSurfaceClassR( C::MatteGrime, 0.65f );
	ml::DecodeDecalSurfaceClassR( encMatte, wet, matte );
	Expect( std::fabs( matte - 0.65f ) < 1e-4f && wet == 0.0f, "MatteGrime 0.65 round-trips cleanly" );
}

int main( void ) {
	TestDecalLitHighlightClassifier();
	TestSkinSubsurfaceClassifier();
	TestContactShadowsProjectionAndPacking();
	TestShadowDensityPackingAndSkinSSS();
	TestDecalSurfaceResponseClassifier();
	if ( g_failures != 0 ) {
		std::fprintf( stderr, "MaterialLightingHelpersTest: %d failure(s)\n", g_failures );
		return 1;
	}
	std::printf( "MaterialLightingHelpersTest: PASS\n" );
	return 0;
}
