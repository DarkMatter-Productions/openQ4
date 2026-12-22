// Exercise the real sampler and mixer with checked, synthetic MD5 tracks.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _MSC_VER
#include <malloc.h>
#define _alloca16 _alloca
#else
#define _alloca16 __builtin_alloca
#endif
#undef INT_MAX
namespace idMath {
	constexpr int INT_MAX = 0x7fffffff;
	int ClampInt( int low, int high, int value ) { return value < low ? low : value > high ? high : value; }
}

static void Check( bool condition, const char *what ) {
	if ( !condition ) {
		std::fprintf( stderr, "Animation frame test failed: %s\n", what );
		std::exit( 1 );
	}
}

template<typename T> struct List : std::vector<T> {
	int Num() const { return static_cast<int>( this->size() ); }
	const T *Ptr() const { return this->data(); }
	const T &operator[]( int i ) const { return this->at( i ); }
};

enum { ANIM_TX = 1, ANIM_TY = 2, ANIM_TZ = 4, ANIM_QX = 8, ANIM_QY = 16, ANIM_QZ = 32 };
constexpr int ANIMCHANNEL_ALL = 0;
struct frameBlend_t { int cycleCount, frame1, frame2; float frontlerp, backlerp; };
struct jointAnimInfo_t { int animBits, firstComponent; };
struct Vec {
	float x, y, z;
	void Zero() { x = y = z = 0; }
	Vec operator*( float f ) const { return { x * f, y * f, z * f }; }
	void operator+=( Vec v ) { x += v.x; y += v.y; z += v.z; }
};
struct Quat {
	float x, y, z, w;
	float CalcW() const { return std::sqrt( 1 - x*x - y*y - z*z ); }
	void Set( float a, float b, float c, float d ) { *this = { a, b, c, d }; }
};
struct idJointQuat { Quat q; Vec t; };
struct Processor {
	int blends = 0;
	void Memcpy( void *out, const void *in, size_t bytes ) { std::memcpy( out, in, bytes ); }
	// Only the translation tracks in the mixed-rate tests use interpolation.
	void BlendJoints( idJointQuat *a, const idJointQuat *b, float f, const int *index, int n ) {
		++blends;
		for ( int i = 0; i < n; ++i ) {
			const int j = index[i];
			a[j].t.x += f * ( b[j].t.x - a[j].t.x );
		}
	}
} processor;
static Processor *SIMDProcessor = &processor;
struct { void Printf( const char *, ... ) const {} } gameLocal;
const char *channelNames[] = { "all" };

struct idMD5Anim {
	int numFrames = 2, frameRate = 24, numAnimatedComponents = 1;
	List<idJointQuat> baseFrame;
	List<jointAnimInfo_t> jointInfo;
	List<float> componentFrames;
	Vec totaldelta = {};
	int NumJoints() const { return baseFrame.Num(); }
	bool HasSameFrameTimes( const idMD5Anim &b ) const { return numFrames == b.numFrames && frameRate == b.frameRate; }
	void ConvertTimeToFrame( int, int, frameBlend_t & ) const;
	void ApplyFrameComponents( int, idJointQuat *, const int *, int ) const;
	void GetSingleFrame( int, idJointQuat *, const int *, int ) const;
	void GetInterpolatedFrame( const frameBlend_t &, idJointQuat *, const int *, int ) const;
};
struct idAnim {
	const idMD5Anim *anims[3] = {};
	int numAnims = 0;
	struct Flags { bool anim_turn; };
	Flags GetAnimFlags() const { return { false }; }
	const char *FullName() const { return "test"; }
	int NumAnims() const { return numAnims; }
	const idMD5Anim *MD5Anim( int ) const;
};
struct Model {
	int root = 0;
	const int *GetChannelJoints( int ) const { return &root; }
	int NumJointsOnChannel( int ) const { return 1; }
};
struct idAnimBlend {
	idAnim animData;
	Model model;
	const Model *modelDef = &model;
	float animWeights[3] = { 1, 1, 0 };
	frameBlend_t frameBlend = {};
	bool useFrameBlend = false, allowMove = true;
	int cycle = 1, endtime = -1;
	int AnimTime( int t ) const { return t; }
	float GetWeight( int ) const { return 1; }
	const idAnim *Anim() const { return &animData; }
	bool BlendAnim( int, int, int, idJointQuat *, float &, bool, bool, bool ) const;
};

#include "AnimFrameUnderTest.inc"

static void CheckKeyframes() {
	const int index[] = { 1 }; // A partial channel leaves the root at its base pose plus cycle motion.
	idJointQuat pose[2];
	for ( int bits = 0; bits < 64; ++bits ) {
		idMD5Anim clip;
		clip.totaldelta = { 2, 0, 0 };
		clip.baseFrame.resize( 2 );
		clip.jointInfo.push_back( { ANIM_TX, 0 } );
		clip.jointInfo.push_back( { bits, 1 } );
		for ( int frame = 0; frame < 2; ++frame ) {
			clip.componentFrames.push_back( 90 );
			for ( int bit = 1; bit <= 32; bit *= 2 ) {
				if ( bits & bit ) { clip.componentFrames.push_back( ( frame + 1 ) * bit / 128.0f ); }
			}
		}
		clip.numAnimatedComponents = clip.componentFrames.Num() / 2;
		clip.GetSingleFrame( 0, pose, index, 1 );
		Check( pose[1].t.x == 0 && pose[1].q.z == 0, "AF pose uses unmodified base" );
		for ( int endpoint = 0; endpoint < 2; ++endpoint ) {
			const float f = static_cast<float>( endpoint );
			clip.GetInterpolatedFrame( { 3, 0, 1, 1-f, f }, pose, index, 1 );
			const float unit = ( endpoint + 1 ) / 128.0f;
			Check( pose[0].t.x == 6, "cycle motion applied once" );
			Check( pose[1].t.x == unit * (bits & 1) && pose[1].t.y == unit * (bits & 2) &&
				pose[1].t.z == unit * (bits & 4), "translation mask" );
			const Quat &q = pose[1].q;
			Check( q.x == unit * (bits & 8) && q.y == unit * (bits & 16) && q.z == unit * (bits & 32) &&
				q.w == ( (bits & 56) ? q.CalcW() : 0 ), "rotation mask" );
		}
	}
	Check( processor.blends == 0, "exact endpoints skip the interpolation pass" );
}

static idMD5Anim Track( int rate, int offset ) {
	idMD5Anim clip;
	clip.frameRate = rate;
	clip.numFrames = rate + 1;
	clip.baseFrame.resize( 1 );
	clip.jointInfo.push_back( { ANIM_TX, 0 } );
	for ( int i = 0; i <= rate; ++i ) { clip.componentFrames.push_back( static_cast<float>( offset + i ) ); }
	return clip;
}

int main() {
	CheckKeyframes();
	const idMD5Anim a = Track( 24, 0 ), b = Track( 12, 100 );
	idAnimBlend blend;
	blend.animData = { { &a, &b, &a }, 2 };
	Check( !blend.animData.MD5Anim( -1 ) && !blend.animData.MD5Anim( 2 ), "reject invalid synced indices" );
	idJointQuat pose;
	auto sample = [&]( int t ) {
		float weight = 0;
		Check( blend.BlendAnim( t, 0, 1, &pose, weight, false, false, false ), "sample succeeds" );
		return pose.t.x;
	};
	Check( sample( 750 ) == 63.5f, "24 Hz frame 18 mixes with 12 Hz frame 9" );
	Check( sample( 1000 ) == 68, "clamp each clip at its own endpoint" );
	blend.animWeights[0] = 0;
	Check( sample( 625 ) == 107.5f, "fractional sample with inactive primary" );
	blend.useFrameBlend = true;
	blend.frameBlend = { 0, 17, 18, 0.5f, 0.5f };
	Check( sample( 0 ) == 112, "explicit frame beyond shorter clip" );
	blend.animData.numAnims = 1;
	blend.frameBlend = { 0, 2, 3, 0.5f, 0.5f };
	Check( sample( 0 ) == 2.5f, "explicit fractional sample" );
	float weight = 0;
	Check( !blend.BlendAnim( 0, 0, 2, &pose, weight, false, false, false ), "skip a changed skeleton" );
	return 0;
}
