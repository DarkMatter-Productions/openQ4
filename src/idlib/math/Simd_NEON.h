
#ifndef __MATH_SIMD_NEON_H__
#define __MATH_SIMD_NEON_H__

/*
===============================================================================

	ARM64 NEON implementation of idSIMDProcessor

	Intrinsics-based ARMv8/AArch64 SIMD backend specializing the animation
	and skinning hot paths (BlendJoints warped NLERP, joint matrix composition,
	MD5 vertex skinning, and vertex bounds). All other routines fall through to
	idSIMD_Generic.

===============================================================================
*/

#include "Simd_generic.h"

#if !defined( _XENON ) && ( defined( __aarch64__ ) || defined( _M_ARM64 ) )

#define ID_SIMD_NEON_AVAILABLE 1

class idSIMD_NEON : public idSIMD_Generic {
public:
	virtual const char * VPCALL GetName( void ) const;

	using idSIMD_Generic::MinMax;

	virtual void VPCALL MinMax( idVec3 &min, idVec3 &max, const idDrawVert * RESTRICT src, const int count );
	virtual void VPCALL MinMax( idVec3 &min, idVec3 &max, const idDrawVert * RESTRICT src, const int *indexes, const int count );

	virtual void VPCALL BlendJoints( idJointQuat * RESTRICT joints, const idJointQuat * RESTRICT blendJoints, const float lerp, const int * RESTRICT index, const int numJoints );
	virtual void VPCALL ConvertJointQuatsToJointMats( idJointMat * RESTRICT jointMats, const idJointQuat * RESTRICT jointQuats, const int numJoints );
	virtual void VPCALL TransformJoints( idJointMat * RESTRICT jointMats, const int * RESTRICT parents, const int firstJoint, const int lastJoint );
	virtual void VPCALL MultiplyJoints( idJointMat * RESTRICT result, const idJointMat * RESTRICT joints1, const idJointMat * RESTRICT joints2, const int numJoints );

	virtual void VPCALL TransformVertsNew( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights );
	virtual void VPCALL TransformVertsAndTangents( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights );
	virtual void VPCALL TransformVertsAndTangentsFast( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights );
};

#endif /* ARM64 */

#endif /* !__MATH_SIMD_NEON_H__ */
