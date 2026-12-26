
#ifndef __MATH_SIMD_BLENDJOINTS_H__
#define __MATH_SIMD_BLENDJOINTS_H__

/*
===============================================================================

	Quadratic counter-warped NLERP kernels for idSIMDProcessor::BlendJoints

	Shared by idSIMD_SSE2, idSIMD_NEON, and standalone native verification
	tests so x86-64 and ARM64 execute the exact same algorithm and constants.

	Layout contract (matches idJointQuat in JointTransform.h):
	  offset  0: q (4 floats: x, y, z, w)
	  offset 16: t (3 floats: x, y, z)
	  offset 28: w (1 float, preserved untouched)
	  sizeof == 32 bytes

===============================================================================
*/

#if !defined( _XENON ) && ( defined( _M_X64 ) || defined( __x86_64__ ) || defined( _M_IX86 ) || defined( __i386__ ) )
#include <emmintrin.h>

static inline void OpenQ4_BlendJoints_StoreVec3_SSE2( float *dst, __m128 v ) {
	_mm_storel_pi( reinterpret_cast<__m64 *>( dst ), v );
	_mm_store_ss( dst + 2, _mm_movehl_ps( v, v ) );
}

static inline __m128 OpenQ4_BlendJoints_Dot4_SSE2( __m128 a, __m128 b ) {
	__m128 p = _mm_mul_ps( a, b );
	p = _mm_add_ps( p, _mm_shuffle_ps( p, p, _MM_SHUFFLE( 2, 3, 0, 1 ) ) );
	p = _mm_add_ps( p, _mm_shuffle_ps( p, p, _MM_SHUFFLE( 1, 0, 3, 2 ) ) );
	return p;
}

template <typename JointQuatT>
static inline void OpenQ4_BlendJoints_SSE2( JointQuatT *joints, const JointQuatT *blendJoints, const float lerp, const int *index, const int numJoints ) {
	static_assert( sizeof( JointQuatT ) == 32, "JointQuatT must match 32-byte idJointQuat layout" );

	if ( numJoints <= 0 || lerp <= 0.0f ) {
		return;
	}

	if ( lerp >= 1.0f ) {
		for ( int i = 0; i < numJoints; i++ ) {
			const int j = index[i];
			float *dstF = reinterpret_cast<float *>( &joints[j] );
			const float *srcF = reinterpret_cast<const float *>( &blendJoints[j] );
			_mm_storeu_ps( dstF + 0, _mm_loadu_ps( srcF + 0 ) );
			OpenQ4_BlendJoints_StoreVec3_SSE2( dstF + 4, _mm_loadu_ps( srcF + 4 ) );
		}
		return;
	}

	const __m128 vLerp = _mm_set1_ps( lerp );
	const __m128 vTu = _mm_set1_ps( lerp * ( 1.0f - lerp ) * ( 1.0f - 2.0f * lerp ) );
	const __m128 vOne = _mm_set1_ps( 1.0f );
	const __m128 vHalf = _mm_set1_ps( 0.5f );
	const __m128 vThreeHalves = _mm_set1_ps( 1.5f );
	const __m128 vWarpC0 = _mm_set1_ps( 0.301952f );
	const __m128 vWarpC1 = _mm_set1_ps( 0.170000f );
	const __m128 vMinLenSq = _mm_set1_ps( 1e-20f );
	const __m128 vSignMask = _mm_set1_ps( -0.0f );

	for ( int i = 0; i < numJoints; i++ ) {
		const int j = index[i];
		float *dstF = reinterpret_cast<float *>( &joints[j] );
		const float *srcF = reinterpret_cast<const float *>( &blendJoints[j] );

		const __m128 q0 = _mm_loadu_ps( dstF + 0 );
		const __m128 q1Raw = _mm_loadu_ps( srcF + 0 );

		const __m128 dot = OpenQ4_BlendJoints_Dot4_SSE2( q0, q1Raw );
		const __m128 flipSign = _mm_and_ps( dot, vSignMask );
		const __m128 absDot = _mm_min_ps( _mm_andnot_ps( vSignMask, dot ), vOne );
		const __m128 q1 = _mm_xor_ps( q1Raw, flipSign );

		const __m128 omc = _mm_sub_ps( vOne, absDot );
		const __m128 warp = _mm_mul_ps( omc, _mm_add_ps( vWarpC0, _mm_mul_ps( vWarpC1, omc ) ) );
		const __m128 tp = _mm_add_ps( vLerp, _mm_mul_ps( vTu, warp ) );

		const __m128 qBlend = _mm_add_ps( q0, _mm_mul_ps( tp, _mm_sub_ps( q1, q0 ) ) );
		const __m128 lenSq = _mm_max_ps( OpenQ4_BlendJoints_Dot4_SSE2( qBlend, qBlend ), vMinLenSq );

		// Single Newton-Raphson refinement on rsqrtps gives ~23-bit fp32 precision.
		__m128 invLen = _mm_rsqrt_ps( lenSq );
		const __m128 nr = _mm_sub_ps( vThreeHalves, _mm_mul_ps( _mm_mul_ps( vHalf, lenSq ), _mm_mul_ps( invLen, invLen ) ) );
		invLen = _mm_mul_ps( invLen, nr );

		_mm_storeu_ps( dstF + 0, _mm_mul_ps( qBlend, invLen ) );

		const __m128 t0 = _mm_loadu_ps( dstF + 4 );
		const __m128 t1 = _mm_loadu_ps( srcF + 4 );
		const __m128 tBlend = _mm_add_ps( t0, _mm_mul_ps( vLerp, _mm_sub_ps( t1, t0 ) ) );
		OpenQ4_BlendJoints_StoreVec3_SSE2( dstF + 4, tBlend );
	}
}
#endif

#if !defined( _XENON ) && ( defined( __aarch64__ ) || defined( _M_ARM64 ) )
#include <arm_neon.h>

static inline void OpenQ4_BlendJoints_StoreVec3_NEON( float *dst, float32x4_t v ) {
	vst1_f32( dst, vget_low_f32( v ) );
	dst[2] = vgetq_lane_f32( v, 2 );
}

static inline float32x4_t OpenQ4_BlendJoints_Dot4_NEON( float32x4_t a, float32x4_t b ) {
	const float32x4_t p = vmulq_f32( a, b );
	const float32x4_t s1 = vpaddq_f32( p, p );
	return vpaddq_f32( s1, s1 );
}

template <typename JointQuatT>
static inline void OpenQ4_BlendJoints_NEON( JointQuatT *joints, const JointQuatT *blendJoints, const float lerp, const int *index, const int numJoints ) {
	static_assert( sizeof( JointQuatT ) == 32, "JointQuatT must match 32-byte idJointQuat layout" );

	if ( numJoints <= 0 || lerp <= 0.0f ) {
		return;
	}

	if ( lerp >= 1.0f ) {
		for ( int i = 0; i < numJoints; i++ ) {
			const int j = index[i];
			float *dstF = reinterpret_cast<float *>( &joints[j] );
			const float *srcF = reinterpret_cast<const float *>( &blendJoints[j] );
			vst1q_f32( dstF + 0, vld1q_f32( srcF + 0 ) );
			OpenQ4_BlendJoints_StoreVec3_NEON( dstF + 4, vld1q_f32( srcF + 4 ) );
		}
		return;
	}

	const float32x4_t vLerp = vdupq_n_f32( lerp );
	const float32x4_t vTu = vdupq_n_f32( lerp * ( 1.0f - lerp ) * ( 1.0f - 2.0f * lerp ) );
	const float32x4_t vOne = vdupq_n_f32( 1.0f );
	const float32x4_t vWarpC0 = vdupq_n_f32( 0.301952f );
	const float32x4_t vWarpC1 = vdupq_n_f32( 0.170000f );
	const float32x4_t vMinLenSq = vdupq_n_f32( 1e-20f );
	const uint32x4_t vSignBit = vdupq_n_u32( 0x80000000u );

	for ( int i = 0; i < numJoints; i++ ) {
		const int j = index[i];
		float *dstF = reinterpret_cast<float *>( &joints[j] );
		const float *srcF = reinterpret_cast<const float *>( &blendJoints[j] );

		const float32x4_t q0 = vld1q_f32( dstF + 0 );
		const float32x4_t q1Raw = vld1q_f32( srcF + 0 );

		const float32x4_t dot = OpenQ4_BlendJoints_Dot4_NEON( q0, q1Raw );
		const uint32x4_t flipSign = vandq_u32( vreinterpretq_u32_f32( dot ), vSignBit );
		const float32x4_t absDot = vminq_f32( vabsq_f32( dot ), vOne );
		const float32x4_t q1 = vreinterpretq_f32_u32( veorq_u32( vreinterpretq_u32_f32( q1Raw ), flipSign ) );

		const float32x4_t omc = vsubq_f32( vOne, absDot );
		const float32x4_t warp = vmulq_f32( omc, vmlaq_f32( vWarpC0, vWarpC1, omc ) );
		const float32x4_t tp = vmlaq_f32( vLerp, vTu, warp );

		const float32x4_t qBlend = vmlaq_f32( q0, tp, vsubq_f32( q1, q0 ) );
		const float32x4_t lenSq = vmaxq_f32( OpenQ4_BlendJoints_Dot4_NEON( qBlend, qBlend ), vMinLenSq );

		// Two Newton-Raphson steps on vrsqrteq_f32 reach full fp32 precision.
		float32x4_t invLen = vrsqrteq_f32( lenSq );
		invLen = vmulq_f32( invLen, vrsqrtsq_f32( vmulq_f32( lenSq, invLen ), invLen ) );
		invLen = vmulq_f32( invLen, vrsqrtsq_f32( vmulq_f32( lenSq, invLen ), invLen ) );

		vst1q_f32( dstF + 0, vmulq_f32( qBlend, invLen ) );

		const float32x4_t t0 = vld1q_f32( dstF + 4 );
		const float32x4_t t1 = vld1q_f32( srcF + 4 );
		const float32x4_t tBlend = vmlaq_f32( t0, vLerp, vsubq_f32( t1, t0 ) );
		OpenQ4_BlendJoints_StoreVec3_NEON( dstF + 4, tBlend );
	}
}
#endif

#endif /* !__MATH_SIMD_BLENDJOINTS_H__ */
