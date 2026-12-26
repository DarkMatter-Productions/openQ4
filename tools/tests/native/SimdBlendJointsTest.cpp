// Standalone native verification for SSE2 & ARM64 NEON warped-NLERP BlendJoints.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "src/idlib/math/Simd_BlendJoints.h"

namespace {

struct TestJointQuat {
	float qx, qy, qz, qw;
	float tx, ty, tz;
	float w;
};
static_assert( sizeof( TestJointQuat ) == 32, "TestJointQuat must be 32 bytes" );

void Check( bool cond, const char *msg ) {
	if ( !cond ) {
		std::fprintf( stderr, "SimdBlendJointsTest FAILED: %s\n", msg );
		std::exit( 1 );
	}
}

void ReferenceSlerpJoints( TestJointQuat *joints, const TestJointQuat *blendJoints, float lerp, const int *index, int count ) {
	for ( int i = 0; i < count; ++i ) {
		const int j = index[i];
		TestJointQuat &dst = joints[j];
		const TestJointQuat &src = blendJoints[j];

		if ( lerp <= 0.0f ) {
			continue;
		}
		if ( lerp >= 1.0f ) {
			dst.qx = src.qx;
			dst.qy = src.qy;
			dst.qz = src.qz;
			dst.qw = src.qw;
			dst.tx = src.tx;
			dst.ty = src.ty;
			dst.tz = src.tz;
			continue;
		}

		float cosom = dst.qx * src.qx + dst.qy * src.qy + dst.qz * src.qz + dst.qw * src.qw;
		float sx = src.qx, sy = src.qy, sz = src.qz, sw = src.qw;
		if ( cosom < 0.0f ) {
			cosom = -cosom;
			sx = -sx;
			sy = -sy;
			sz = -sz;
			sw = -sw;
		}

		float scale0, scale1;
		if ( ( 1.0f - cosom ) > 1e-6f ) {
			const float omega = std::acos( cosom > 1.0f ? 1.0f : cosom );
			const float invSin = 1.0f / std::sin( omega );
			scale0 = std::sin( ( 1.0f - lerp ) * omega ) * invSin;
			scale1 = std::sin( lerp * omega ) * invSin;
		} else {
			scale0 = 1.0f - lerp;
			scale1 = lerp;
		}

		dst.qx = scale0 * dst.qx + scale1 * sx;
		dst.qy = scale0 * dst.qy + scale1 * sy;
		dst.qz = scale0 * dst.qz + scale1 * sz;
		dst.qw = scale0 * dst.qw + scale1 * sw;

		dst.tx = dst.tx + lerp * ( src.tx - dst.tx );
		dst.ty = dst.ty + lerp * ( src.ty - dst.ty );
		dst.tz = dst.tz + lerp * ( src.tz - dst.tz );
	}
}

void RunSimdBlend( TestJointQuat *joints, const TestJointQuat *blendJoints, float lerp, const int *index, int count ) {
#if !defined( _XENON ) && ( defined( _M_X64 ) || defined( __x86_64__ ) || defined( _M_IX86 ) || defined( __i386__ ) )
	OpenQ4_BlendJoints_SSE2( joints, blendJoints, lerp, index, count );
#elif !defined( _XENON ) && ( defined( __aarch64__ ) || defined( _M_ARM64 ) )
	OpenQ4_BlendJoints_NEON( joints, blendJoints, lerp, index, count );
#else
	ReferenceSlerpJoints( joints, blendJoints, lerp, index, count );
#endif
}

TestJointQuat MakeAxisAngleJoint( float ax, float ay, float az, float angleRad, float tx, float ty, float tz, float sentinelW ) {
	const float len = std::sqrt( ax * ax + ay * ay + az * az );
	const float inv = len > 0.0f ? ( 1.0f / len ) : 0.0f;
	const float half = 0.5f * angleRad;
	const float s = std::sin( half ) * inv;
	TestJointQuat jq;
	jq.qx = ax * s;
	jq.qy = ay * s;
	jq.qz = az * s;
	jq.qw = std::cos( half );
	jq.tx = tx;
	jq.ty = ty;
	jq.tz = tz;
	jq.w = sentinelW;
	return jq;
}

uint32_t NextRand( uint32_t &state ) {
	state = state * 1664525u + 1013904223u;
	return state;
}

float RandUnit( uint32_t &state ) {
	return static_cast<float>( NextRand( state ) & 0x00FFFFFFu ) / static_cast<float>( 0x01000000u );
}

void TestAngleSweepAndAccuracy() {
	constexpr int kAngles = 91;
	constexpr int kLerps = 41;
	float maxQuatErr = 0.0f;
	float maxTransErr = 0.0f;
	float maxNormErr = 0.0f;

	for ( int ai = 0; ai <= kAngles; ++ai ) {
		const float angle = ( static_cast<float>( ai ) / static_cast<float>( kAngles ) ) * 3.14159265f;
		for ( int sign = 0; sign < 2; ++sign ) {
			const float flip = sign == 0 ? 1.0f : -1.0f;
			for ( int li = 0; li <= kLerps; ++li ) {
				const float lerp = static_cast<float>( li ) / static_cast<float>( kLerps );
				TestJointQuat ref[2], simd[2], src[2];
				ref[0] = MakeAxisAngleJoint( 0.0f, 0.0f, 1.0f, 0.0f, -12.5f, 3.25f, 99.0f, 42.125f );
				ref[1] = MakeAxisAngleJoint( 1.0f, 2.0f, 3.0f, 0.75f, 10.0f, -20.0f, 30.0f, -77.5f );
				src[0] = MakeAxisAngleJoint( 0.0f, 0.0f, 1.0f, angle, 27.5f, -15.75f, -4.0f, 1234.0f );
				src[1] = MakeAxisAngleJoint( -3.0f, 1.0f, 2.0f, angle, -8.0f, 64.0f, -12.0f, -999.0f );
				src[0].qx *= flip; src[0].qy *= flip; src[0].qz *= flip; src[0].qw *= flip;
				src[1].qx *= flip; src[1].qy *= flip; src[1].qz *= flip; src[1].qw *= flip;

				simd[0] = ref[0];
				simd[1] = ref[1];
				const int idx[2] = { 0, 1 };

				ReferenceSlerpJoints( ref, src, lerp, idx, 2 );
				RunSimdBlend( simd, src, lerp, idx, 2 );

				for ( int k = 0; k < 2; ++k ) {
					Check( simd[k].w == ref[k].w, "w padding lane must be preserved untouched" );
					const float norm = std::sqrt( simd[k].qx * simd[k].qx + simd[k].qy * simd[k].qy
						+ simd[k].qz * simd[k].qz + simd[k].qw * simd[k].qw );
					const float normErr = std::fabs( norm - 1.0f );
					if ( normErr > maxNormErr ) maxNormErr = normErr;

					// Account for equivalent quaternion sign q == -q.
					const float dPos = std::fmax( std::fmax( std::fabs( simd[k].qx - ref[k].qx ), std::fabs( simd[k].qy - ref[k].qy ) ),
						std::fmax( std::fabs( simd[k].qz - ref[k].qz ), std::fabs( simd[k].qw - ref[k].qw ) ) );
					const float dNeg = std::fmax( std::fmax( std::fabs( simd[k].qx + ref[k].qx ), std::fabs( simd[k].qy + ref[k].qy ) ),
						std::fmax( std::fabs( simd[k].qz + ref[k].qz ), std::fabs( simd[k].qw + ref[k].qw ) ) );
					const float qErr = std::fmin( dPos, dNeg );
					if ( qErr > maxQuatErr ) maxQuatErr = qErr;

					const float tErr = std::fmax( std::fabs( simd[k].tx - ref[k].tx ),
						std::fmax( std::fabs( simd[k].ty - ref[k].ty ), std::fabs( simd[k].tz - ref[k].tz ) ) );
					if ( tErr > maxTransErr ) maxTransErr = tErr;
				}
			}
		}
	}

	std::printf( "Angle sweep: maxQuatErr=%.6f maxTransErr=%.7f maxNormErr=%.7f\n",
		maxQuatErr, maxTransErr, maxNormErr );
	Check( maxQuatErr < 0.0045f, "quaternion error must stay well below 1e-2f TestBlendJoints bound" );
	Check( maxTransErr < 1e-4f, "translation error must stay below 1e-4f" );
	Check( maxNormErr < 1e-5f, "output quaternions must remain unit length" );
}

void TestRandomizedAndEdgeCases() {
	uint32_t rng = 0x51A7BEEFu;
	constexpr int kJoints = 128;
	std::vector<TestJointQuat> ref( kJoints ), simd( kJoints ), src( kJoints );
	std::vector<int> idx;
	for ( int i = 0; i < kJoints; ++i ) {
		const float ax0 = RandUnit( rng ) * 2.0f - 1.0f;
		const float ay0 = RandUnit( rng ) * 2.0f - 1.0f;
		const float az0 = RandUnit( rng ) * 2.0f - 1.0f;
		const float ax1 = RandUnit( rng ) * 2.0f - 1.0f;
		const float ay1 = RandUnit( rng ) * 2.0f - 1.0f;
		const float az1 = RandUnit( rng ) * 2.0f - 1.0f;
		ref[i] = MakeAxisAngleJoint( ax0, ay0, az0, RandUnit( rng ) * 6.2831853f,
			( RandUnit( rng ) - 0.5f ) * 200.0f, ( RandUnit( rng ) - 0.5f ) * 200.0f, ( RandUnit( rng ) - 0.5f ) * 200.0f,
			static_cast<float>( i * 3 + 1 ) );
		src[i] = MakeAxisAngleJoint( ax1, ay1, az1, RandUnit( rng ) * 6.2831853f,
			( RandUnit( rng ) - 0.5f ) * 200.0f, ( RandUnit( rng ) - 0.5f ) * 200.0f, ( RandUnit( rng ) - 0.5f ) * 200.0f,
			-static_cast<float>( i * 5 + 7 ) );
		simd[i] = ref[i];
		if ( ( i % 3 ) != 0 ) {
			idx.push_back( i );
		}
	}
	// Duplicate index entry (tests sequential read-after-write semantics).
	idx.push_back( 5 );
	idx.push_back( 5 );

	const float lerps[] = { -0.5f, 0.0f, 0.0001f, 0.25f, 0.5f, 0.73f, 1.0f, 1.5f };
	for ( float lerp : lerps ) {
		std::vector<TestJointQuat> a = ref;
		std::vector<TestJointQuat> b = simd;
		ReferenceSlerpJoints( a.data(), src.data(), lerp, idx.data(), static_cast<int>( idx.size() ) );
		RunSimdBlend( b.data(), src.data(), lerp, idx.data(), static_cast<int>( idx.size() ) );
		for ( int i = 0; i < kJoints; ++i ) {
			Check( b[i].w == a[i].w, "w lane corrupted in randomized/duplicate index test" );
			const float dPos = std::fmax( std::fmax( std::fabs( b[i].qx - a[i].qx ), std::fabs( b[i].qy - a[i].qy ) ),
				std::fmax( std::fabs( b[i].qz - a[i].qz ), std::fabs( b[i].qw - a[i].qw ) ) );
			const float dNeg = std::fmax( std::fmax( std::fabs( b[i].qx + a[i].qx ), std::fabs( b[i].qy + a[i].qy ) ),
				std::fmax( std::fabs( b[i].qz + a[i].qz ), std::fabs( b[i].qw + a[i].qw ) ) );
			Check( std::fmin( dPos, dNeg ) < 0.008f, "randomized/duplicate index quaternion divergence" );
			Check( std::fabs( b[i].tx - a[i].tx ) < 1e-3f
				&& std::fabs( b[i].ty - a[i].ty ) < 1e-3f
				&& std::fabs( b[i].tz - a[i].tz ) < 1e-3f, "randomized translation divergence" );
		}
	}

	// Degenerate zero quaternions and zero count must produce finite outputs and no crash.
	TestJointQuat zeroDst = { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 3.0f, 99.0f };
	TestJointQuat zeroSrc = { 0.0f, 0.0f, 0.0f, 0.0f, 4.0f, 5.0f, 6.0f, -99.0f };
	const int zeroIdx[1] = { 0 };
	RunSimdBlend( &zeroDst, &zeroSrc, 0.5f, zeroIdx, 0 );
	Check( zeroDst.tx == 1.0f && zeroDst.w == 99.0f, "numJoints == 0 must be a no-op" );
	RunSimdBlend( &zeroDst, &zeroSrc, 0.5f, zeroIdx, 1 );
	Check( std::isfinite( zeroDst.qx ) && std::isfinite( zeroDst.qy )
		&& std::isfinite( zeroDst.qz ) && std::isfinite( zeroDst.qw ), "zero quaternion must stay finite" );
	Check( std::fabs( zeroDst.tx - 2.5f ) < 1e-5f && zeroDst.w == 99.0f, "zero quaternion translation/w check" );
}

} // namespace

int main() {
	TestAngleSweepAndAccuracy();
	TestRandomizedAndEdgeCases();
	std::printf( "SimdBlendJointsTest PASS\n" );
	return 0;
}
