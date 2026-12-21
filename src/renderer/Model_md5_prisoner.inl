// openQ4, GPL-2.0-or-later. Included by Model_md5.cpp.
//
// Retail's intact medical patient wears the marine shorts. His rig has
// surgery joints instead of the squad's weapon joints, and his head is
// baked in. Fit the installed body to the squad rig so the usual marine
// animation channels, attached talking heads and marine3 AF all work.
static bool R_AssemblePrisoner( const idRenderModelMD5 &rig, const idJointMat *squadBind, const idJointMat *inverseBind,
		md5ParsedMesh_s *sides, idList<idVec3> *normals ) {
	idLexer src( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS );
	if ( rig.NumJoints() != 62 || !src.LoadFile( "models/characters/choppable_marine/choppable_marine.md5mesh" ) ) {
		return false;
	}
	src.ExpectTokenString( MD5_VERSION_STRING );
	if ( src.ParseInt() != MD5_VERSION ) {
		return false;
	}
	idToken token;
	src.ExpectTokenString( "commandline" );
	src.ReadToken( &token );
	src.ExpectTokenString( "numJoints" );
	const int count = src.ParseInt();
	src.ExpectTokenString( "numMeshes" );
	if ( count != 64 || src.ParseInt() != 3 ) {
		return false;
	}

	// In the intact pose both short surgery bones move with the upper
	// limb. Their origins differ, so rebase their weights via model space.
	static const char *const limb[][2] = {
		{ "l_upArm_stump", "l_up_arm" }, { "l_loArm_stump", "l_up_arm" },
		{ "r_upArm_stump", "r_up_arm" }, { "r_loArm_stump", "r_up_arm" },
		{ "l_upLeg_stump", "l_upleg" }, { "l_loleg_stump", "l_upleg" },
		{ "r_upLeg_stump", "r_upleg" }, { "r_loleg_stump", "r_upleg" }
	};
	idJointMat bind[64];
	int remap[64];
	bool rebase[64] = {};
	src.ExpectTokenString( "joints" );
	src.ExpectTokenString( "{" );
	for ( int i = 0; i < count; ++i ) {
		src.ReadToken( &token );
		src.ParseInt(); // MD5 mesh bind transforms are absolute.
		idJointQuat pose;
		src.Parse1DMatrix( 3, pose.t.ToFloatPtr() );
		src.Parse1DMatrix( 3, pose.q.ToFloatPtr() );
		pose.q.w = pose.q.CalcW();
		bind[i].SetRotation( pose.q.ToMat3() );
		bind[i].SetTranslation( pose.t );
		for ( const auto &pair : limb ) {
			if ( !token.Icmp( pair[0] ) ) {
				token = pair[1];
				rebase[i] = true;
				break;
			}
		}
		remap[i] = rig.GetJointHandle( token );
		// The squad rig pronates both hands by a quarter turn. For joints
		// that keep their local offsets, derive positions and normals in
		// that pose too. Only the stump weights need the old bind space.
		if ( !rebase[i] && remap[i] != INVALID_JOINT ) {
			bind[i] = squadBind[remap[i]];
		}
	}
	src.ExpectTokenString( "}" );
	for ( int i = 0; i < 2; ++i ) {
		src.ExpectTokenString( "mesh" );
		src.SkipBracedSection(); // teeth, eyes
	}
	src.ExpectTokenString( "mesh" );
	md5ParsedMesh_s body;
	R_ParseMD5MeshData( src, count, body );
	if ( body.texCoords.Num() != 2024 || body.numTris != 3682 || body.tempWeights.Num() != 3372 ) {
		return false;
	}

	// Cut at the collar under the attached head. Split along the existing
	// mirrored UV seam so injuries need not appear on both sides.
	std::vector<md5RefinementVec3_t> points( body.texCoords.Num() );
	for ( int v = 0; v < body.texCoords.Num(); ++v ) {
		idVec3 p = vec3_origin;
		for ( int k = 0; k < body.numWeightsForVertex[v]; ++k ) {
			const vertexWeight_t &w = body.tempWeights[body.firstWeightForVertex[v] + k];
			p += ( bind[w.joint] * w.offset + bind[w.joint].ToVec3() ) * w.jointWeight;
		}
		points[v] = Md5RefinementCoreDetail::MakeVec3( p.x, p.y, p.z );
	}
	// The back of the neck ends higher than the chin. Keep the last
	// complete ring, taper it under the head and exclude the jaw weights.
	auto aboveNeck = []( const md5RefinementVec3_t &p ) {
		return p.z > 69.45f || ( p.z > 67.0f && p.x > 2.1f );
	};
	// Derive normals on the intact torso before separating the two skins.
	std::vector<md5RefinementVec3_t> smooth;
	R_DeriveUnrefinedBindPoseNormals( body, points, smooth );
	for ( int side = 0; side < 2; ++side ) {
		md5ParsedMesh_s &out = sides[side];
		out.shader = declManager->FindMaterial( side ? "models/openq4/prisoner/right" : "models/openq4/prisoner/left" );
		std::vector<int> indices( points.size(), -1 );
		for ( int i = 0; i < body.tris.Num(); i += 3 ) {
			const auto &a = points[body.tris[i]], &b = points[body.tris[i+1]], &c = points[body.tris[i+2]];
			if ( aboveNeck( a ) || aboveNeck( b ) || aboveNeck( c ) || ( a.y + b.y + c.y < 0 ) != ( side == 1 ) ) {
				continue;
			}
			for ( int j = 0; j < 3; ++j ) {
				const int v = body.tris[i+j];
				if ( indices[v] < 0 ) {
					indices[v] = out.texCoords.Append( body.texCoords[v] );
					normals[side].Append( idVec3( smooth[v].x, smooth[v].y, smooth[v].z ) );
					const float taper = idMath::Fabs( points[v].y ) < 4.0f
						? idMath::ClampFloat( 0, 0.45f, ( points[v].z - 65.0f ) * 0.13f ) : 0.0f;
					out.firstWeightForVertex.Append( out.tempWeights.Num() );
					out.numWeightsForVertex.Append( body.numWeightsForVertex[v] );
					for ( int k = 0; k < body.numWeightsForVertex[v]; ++k ) {
						const vertexWeight_t &source = body.tempWeights[body.firstWeightForVertex[v] + k];
						vertexWeight_t w = { indices[v], remap[source.joint], source.offset, source.jointWeight };
						if ( w.joint == INVALID_JOINT ) {
							return false;
						}
						if ( rebase[source.joint] || taper > 0 ) {
							idVec3 p = bind[source.joint] * source.offset + bind[source.joint].ToVec3();
							p.x -= ( p.x + 1.0f ) * taper;
							p.y *= 1.0f - taper;
							w.offset = inverseBind[w.joint] * idVec4( p.x, p.y, p.z, 1 );
						}
						out.tempWeights.Append( w );
					}
				}
				out.tris.Append( indices[v] );
			}
		}
		out.numWeights = out.tempWeights.Num();
		out.numTris = out.tris.Num() / 3;
		if ( !out.numTris ) {
			return false;
		}
	}
	return true;
}
