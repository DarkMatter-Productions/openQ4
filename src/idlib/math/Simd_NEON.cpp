
#include "Simd_NEON.h"
#include "Simd_BlendJoints.h"

#ifdef ID_SIMD_NEON_AVAILABLE

#include <arm_neon.h>

//===============================================================
//
//	ARM64 NEON implementation of idSIMDProcessor
//
//===============================================================

/*
============
idSIMD_NEON::GetName
============
*/
const char * VPCALL idSIMD_NEON::GetName( void ) const {
	return "NEON";
}

/*
============
NEON_StoreVec3

	stores the low three lanes without touching the 4th float of memory
============
*/
ID_INLINE static void NEON_StoreVec3( float *dst, float32x4_t v ) {
	vst1_f32( dst, vget_low_f32( v ) );
	dst[2] = vgetq_lane_f32( v, 2 );
}

/*
============
NEON_Dot4Broadcast

	returns ( a . b ) replicated across all four lanes
============
*/
ID_INLINE static float32x4_t NEON_Dot4Broadcast( float32x4_t a, float32x4_t b ) {
	const float32x4_t p = vmulq_f32( a, b );
	const float32x4_t s1 = vpaddq_f32( p, p );
	return vpaddq_f32( s1, s1 );
}

/*
============
NEON_JointMatMulVec4

	returns ( row0 . v, row1 . v, row2 . v, 0 ) for a row-major 3x4 joint matrix
============
*/
ID_INLINE static float32x4_t NEON_JointMatMulVec4( const float *mat, float32x4_t v ) {
	const float32x4_t p0 = vmulq_f32( vld1q_f32( mat + 0 ), v );
	const float32x4_t p1 = vmulq_f32( vld1q_f32( mat + 4 ), v );
	const float32x4_t p2 = vmulq_f32( vld1q_f32( mat + 8 ), v );
	const float32x4_t zero = vdupq_n_f32( 0.0f );
	const float32x4_t s01 = vpaddq_f32( p0, p1 );
	const float32x4_t s23 = vpaddq_f32( p2, zero );
	return vpaddq_f32( s01, s23 );
}

/*
============
NEON_ComposeJointMat

	dst = a * t for row-major 3x4 affine joint matrices
============
*/
ID_INLINE static void NEON_ComposeJointMat( float *dst, const float *a, float32x4_t t0, float32x4_t t1, float32x4_t t2 ) {
	for ( int row = 0; row < 3; row++ ) {
		float32x4_t n = vmulq_n_f32( t0, a[row * 4 + 0] );
		n = vmlaq_n_f32( n, t1, a[row * 4 + 1] );
		n = vmlaq_n_f32( n, t2, a[row * 4 + 2] );
		n = vsetq_lane_f32( vgetq_lane_f32( n, 3 ) + a[row * 4 + 3], n, 3 );
		vst1q_f32( dst + row * 4, n );
	}
}

/*
============
NEON_TransformByRows

	returns ( m0 . v, m1 . v, m2 . v, 0 ) for blended 3x4 matrix rows
============
*/
ID_INLINE static float32x4_t NEON_TransformByRows( float32x4_t m0, float32x4_t m1, float32x4_t m2, float32x4_t v ) {
	const float32x4_t p0 = vmulq_f32( m0, v );
	const float32x4_t p1 = vmulq_f32( m1, v );
	const float32x4_t p2 = vmulq_f32( m2, v );
	const float32x4_t zero = vdupq_n_f32( 0.0f );
	const float32x4_t s01 = vpaddq_f32( p0, p1 );
	const float32x4_t s23 = vpaddq_f32( p2, zero );
	return vpaddq_f32( s01, s23 );
}

/*
============
idSIMD_NEON::MinMax
============
*/
void VPCALL idSIMD_NEON::MinMax( idVec3 &min, idVec3 &max, const idDrawVert * RESTRICT src, const int count ) {
	float32x4_t minAcc = vdupq_n_f32( idMath::INFINITY );
	float32x4_t maxAcc = vdupq_n_f32( -idMath::INFINITY );

	for ( int i = 0; i < count; i++ ) {
		const float32x4_t v = vld1q_f32( src[i].xyz.ToFloatPtr() );
		minAcc = vminq_f32( minAcc, v );
		maxAcc = vmaxq_f32( maxAcc, v );
	}

	NEON_StoreVec3( min.ToFloatPtr(), minAcc );
	NEON_StoreVec3( max.ToFloatPtr(), maxAcc );
}

/*
============
idSIMD_NEON::MinMax
============
*/
void VPCALL idSIMD_NEON::MinMax( idVec3 &min, idVec3 &max, const idDrawVert * RESTRICT src, const int *indexes, const int count ) {
	float32x4_t minAcc = vdupq_n_f32( idMath::INFINITY );
	float32x4_t maxAcc = vdupq_n_f32( -idMath::INFINITY );

	for ( int i = 0; i < count; i++ ) {
		const float32x4_t v = vld1q_f32( src[indexes[i]].xyz.ToFloatPtr() );
		minAcc = vminq_f32( minAcc, v );
		maxAcc = vmaxq_f32( maxAcc, v );
	}

	NEON_StoreVec3( min.ToFloatPtr(), minAcc );
	NEON_StoreVec3( max.ToFloatPtr(), maxAcc );
}

/*
============
idSIMD_NEON::BlendJoints

	Quadratic counter-warped NLERP matching idSIMD_SSE2::BlendJoints and
	idQuat::Slerp within < 0.0037 across [0, pi/2].
============
*/
void VPCALL idSIMD_NEON::BlendJoints( idJointQuat * RESTRICT joints, const idJointQuat * RESTRICT blendJoints, const float lerp, const int * RESTRICT index, const int numJoints ) {
	OpenQ4_BlendJoints_NEON( joints, blendJoints, lerp, index, numJoints );
}

/*
============
idSIMD_NEON::ConvertJointQuatsToJointMats
============
*/
void VPCALL idSIMD_NEON::ConvertJointQuatsToJointMats( idJointMat * RESTRICT jointMats, const idJointQuat * RESTRICT jointQuats, const int numJoints ) {
	for ( int i = 0; i < numJoints; i++ ) {
		const idJointQuat &jq = jointQuats[i];
		float *m = jointMats[i].ToFloatPtr();

		const float x = jq.q.x;
		const float y = jq.q.y;
		const float z = jq.q.z;
		const float w = jq.q.w;

		const float x2 = x + x;
		const float y2 = y + y;
		const float z2 = z + z;

		const float xx = x * x2;
		const float xy = x * y2;
		const float xz = x * z2;

		const float yy = y * y2;
		const float yz = y * z2;
		const float zz = z * z2;

		const float wx = w * x2;
		const float wy = w * y2;
		const float wz = w * z2;

		m[0 * 4 + 0] = 1.0f - ( yy + zz );
		m[0 * 4 + 1] = xy + wz;
		m[0 * 4 + 2] = xz - wy;
		m[0 * 4 + 3] = jq.t[0];

		m[1 * 4 + 0] = xy - wz;
		m[1 * 4 + 1] = 1.0f - ( xx + zz );
		m[1 * 4 + 2] = yz + wx;
		m[1 * 4 + 3] = jq.t[1];

		m[2 * 4 + 0] = xz + wy;
		m[2 * 4 + 1] = yz - wx;
		m[2 * 4 + 2] = 1.0f - ( xx + yy );
		m[2 * 4 + 3] = jq.t[2];
	}
}

/*
============
idSIMD_NEON::TransformJoints
============
*/
void VPCALL idSIMD_NEON::TransformJoints( idJointMat * RESTRICT jointMats, const int * RESTRICT parents, const int firstJoint, const int lastJoint ) {
	for ( int i = firstJoint; i <= lastJoint; i++ ) {
		assert( parents[i] < i );
		float *m = jointMats[i].ToFloatPtr();
		const float *p = jointMats[parents[i]].ToFloatPtr();

		const float32x4_t t0 = vld1q_f32( m + 0 );
		const float32x4_t t1 = vld1q_f32( m + 4 );
		const float32x4_t t2 = vld1q_f32( m + 8 );

		NEON_ComposeJointMat( m, p, t0, t1, t2 );
	}
}

/*
============
idSIMD_NEON::MultiplyJoints
============
*/
void VPCALL idSIMD_NEON::MultiplyJoints( idJointMat * RESTRICT result, const idJointMat * RESTRICT joints1, const idJointMat * RESTRICT joints2, const int numJoints ) {
	for ( int i = 0; i < numJoints; i++ ) {
		const float *m2 = joints2[i].ToFloatPtr();

		const float32x4_t t0 = vld1q_f32( m2 + 0 );
		const float32x4_t t1 = vld1q_f32( m2 + 4 );
		const float32x4_t t2 = vld1q_f32( m2 + 8 );

		NEON_ComposeJointMat( result[i].ToFloatPtr(), joints1[i].ToFloatPtr(), t0, t1, t2 );
	}
}

/*
============
idSIMD_NEON::TransformVertsNew
============
*/
void VPCALL idSIMD_NEON::TransformVertsNew( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights ) {
	const byte * RESTRICT jointsPtr = (const byte * RESTRICT)joints;

	float32x4_t minAcc = vdupq_n_f32( 0.0f );
	float32x4_t maxAcc = vdupq_n_f32( 0.0f );

	for ( int j = 0, i = 0; i < numVerts; i++, j++ ) {
		float32x4_t v = NEON_JointMatMulVec4(
			(const float *)( jointsPtr + weights[j].jointMatOffset ), vld1q_f32( base[j].ToFloatPtr() ) );
		while ( weights[j].nextVertexOffset != JOINTWEIGHT_SIZE ) {
			j++;
			v = vaddq_f32( v, NEON_JointMatMulVec4(
				(const float *)( jointsPtr + weights[j].jointMatOffset ), vld1q_f32( base[j].ToFloatPtr() ) ) );
		}

		NEON_StoreVec3( verts[i].xyz.ToFloatPtr(), v );
		minAcc = vminq_f32( minAcc, v );
		maxAcc = vmaxq_f32( maxAcc, v );
	}

	NEON_StoreVec3( bounds[0].ToFloatPtr(), minAcc );
	NEON_StoreVec3( bounds[1].ToFloatPtr(), maxAcc );
}

/*
============
idSIMD_NEON::TransformVertsAndTangents
============
*/
void VPCALL idSIMD_NEON::TransformVertsAndTangents( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights ) {
	const byte * RESTRICT jointsPtr = (const byte * RESTRICT)joints;

	float32x4_t minAcc = vdupq_n_f32( 0.0f );
	float32x4_t maxAcc = vdupq_n_f32( 0.0f );

	for ( int j = 0, i = 0; i < numVerts; i++, j++ ) {
		const float *m = (const float *)( jointsPtr + weights[j].jointMatOffset );
		float w = weights[j].weight;
		float32x4_t m0 = vmulq_n_f32( vld1q_f32( m + 0 ), w );
		float32x4_t m1 = vmulq_n_f32( vld1q_f32( m + 4 ), w );
		float32x4_t m2 = vmulq_n_f32( vld1q_f32( m + 8 ), w );
		while ( weights[j].nextVertexOffset != JOINTWEIGHT_SIZE ) {
			j++;
			m = (const float *)( jointsPtr + weights[j].jointMatOffset );
			w = weights[j].weight;
			m0 = vmlaq_n_f32( m0, vld1q_f32( m + 0 ), w );
			m1 = vmlaq_n_f32( m1, vld1q_f32( m + 4 ), w );
			m2 = vmlaq_n_f32( m2, vld1q_f32( m + 8 ), w );
		}

		const float *bp = base[i * 4].ToFloatPtr();
		const float32x4_t pos = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 0 ) );
		const float32x4_t nrm = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 4 ) );
		const float32x4_t tan0 = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 8 ) );
		const float32x4_t tan1 = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 12 ) );

		NEON_StoreVec3( verts[i].xyz.ToFloatPtr(), pos );
		NEON_StoreVec3( verts[i].normal.ToFloatPtr(), nrm );
		NEON_StoreVec3( verts[i].tangents[0].ToFloatPtr(), tan0 );
		NEON_StoreVec3( verts[i].tangents[1].ToFloatPtr(), tan1 );

		minAcc = vminq_f32( minAcc, pos );
		maxAcc = vmaxq_f32( maxAcc, pos );
	}

	NEON_StoreVec3( bounds[0].ToFloatPtr(), minAcc );
	NEON_StoreVec3( bounds[1].ToFloatPtr(), maxAcc );
}

/*
============
idSIMD_NEON::TransformVertsAndTangentsFast
============
*/
void VPCALL idSIMD_NEON::TransformVertsAndTangentsFast( idDrawVert * RESTRICT verts, const int numVerts, idBounds &bounds, const idJointMat * RESTRICT joints, const idVec4 * RESTRICT base, const jointWeight_t * RESTRICT weights, const int numWeights ) {
	const byte * RESTRICT jointsPtr = (const byte * RESTRICT)joints;
	const byte * RESTRICT weightsPtr = (const byte * RESTRICT)weights;

	float32x4_t minAcc = vdupq_n_f32( 0.0f );
	float32x4_t maxAcc = vdupq_n_f32( 0.0f );

	for ( int i = 0; i < numVerts; i++ ) {
		const jointWeight_t *weight = (const jointWeight_t *)weightsPtr;
		const float *m = (const float *)( jointsPtr + weight->jointMatOffset );
		weightsPtr += weight->nextVertexOffset;

		const float32x4_t m0 = vld1q_f32( m + 0 );
		const float32x4_t m1 = vld1q_f32( m + 4 );
		const float32x4_t m2 = vld1q_f32( m + 8 );

		const float *bp = base[i * 4].ToFloatPtr();
		const float32x4_t pos = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 0 ) );
		const float32x4_t nrm = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 4 ) );
		const float32x4_t tan0 = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 8 ) );
		const float32x4_t tan1 = NEON_TransformByRows( m0, m1, m2, vld1q_f32( bp + 12 ) );

		NEON_StoreVec3( verts[i].xyz.ToFloatPtr(), pos );
		NEON_StoreVec3( verts[i].normal.ToFloatPtr(), nrm );
		NEON_StoreVec3( verts[i].tangents[0].ToFloatPtr(), tan0 );
		NEON_StoreVec3( verts[i].tangents[1].ToFloatPtr(), tan1 );

		minAcc = vminq_f32( minAcc, pos );
		maxAcc = vmaxq_f32( maxAcc, pos );
	}

	NEON_StoreVec3( bounds[0].ToFloatPtr(), minAcc );
	NEON_StoreVec3( bounds[1].ToFloatPtr(), maxAcc );
}

#endif /* ID_SIMD_NEON_AVAILABLE */
