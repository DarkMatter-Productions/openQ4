// Permanent real-src/cm concurrent TSan / ASan+UBSan stress test (CORE-20 / CORE-16).
//
// Links the REAL production src/cm/CollisionModel_{trace,translate,rotate,contents,contacts,debug}.cpp
// and src/cm/CollisionModel.cpp alongside src/framework/ParallelJobSystem.cpp and exercises
// Translation (ray + box + octagon + cylinder), Rotation, Contents, PointContents, and Contacts
// concurrently across 8 idJobSystem workers, verifying 100% bit-exact parity against a deterministic
// single-threaded reference pass with zero data races and zero sanitizer errors.

#include "src/idlib/precompiled.h"
#include "src/cm/CollisionModel_local.h"
#include "src/framework/ParallelJobSystem.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define TEST_REQUIRE( cond ) \
	do { \
		if ( !( cond ) ) { \
			std::fprintf( stderr, "TEST_REQUIRE FAILED (%s:%d): %s\n", __FILE__, __LINE__, #cond ); \
			std::exit( 1 ); \
		} \
	} while ( 0 )

// ---------------------------------------------------------------------------
// Minimal engine/idLib harness globals required by real src/cm + idLib TUs
// ---------------------------------------------------------------------------
namespace {

class StubCommon final : public idCommon {
public:
	void Init( int, const char **, const char * ) override {}
	void Shutdown( void ) override {}
	void Quit( void ) override {}
	bool IsInitialized( void ) const override { return true; }
	void Frame( void ) override {}
	void GUIFrame( bool, bool ) override {}
	void Async( void ) override {}
	void StartupVariable( const char *, bool ) override {}
	int GetUserCmdHz( void ) const override { return 60; }
	int GetUserCmdMSec( void ) const override { return 16; }
	void SetGameTimeScale( float ) override {}
	float GetGameTimeScale( void ) const override { return 1.0f; }
	int GetFrameTime( void ) const override { return 0; }
	bool IsRenderableGameFrame( void ) const override { return false; }
	void SetRenderableGameFrame( bool ) override {}
	const char *GetErrorMessage( void ) const override { return ""; }
	void InitTool( const int, const idDict * ) override {}
	bool IsToolActive( void ) const override { return false; }
	rvISourceControl *GetSourceControl( void ) override { return nullptr; }
	void ActivateTool( bool ) override {}
	void WriteConfigToFile( const char * ) override {}
	void WriteFlaggedCVarsToFile( const char *, int, const char * ) override {}
	void ModViewThink( void ) override {}
	void RunAlwaysThinkGUIs( int ) override {}
	void DebuggerCheckBreakpoint( idInterpreter *, idProgram *, int ) override {}
	bool DoingDeclValidation( void ) override { return false; }
	void SetCrashReportAutoSendString( const char * ) override {}
	void LoadToolsDLL( void ) override {}
	void UnloadToolsDLL( void ) override {}
	void BeginRedirect( char *, int, void ( * )( const char * ) ) override {}
	void EndRedirect( void ) override {}
	void SetRefreshOnPrint( bool ) override {}
	void Printf( const char *fmt, ... ) override {
		va_list ap;
		va_start( ap, fmt );
		std::vfprintf( stdout, fmt, ap );
		va_end( ap );
	}
	void VPrintf( const char *fmt, va_list arg ) override { std::vfprintf( stdout, fmt, arg ); }
	void PrintFramePacingSnapshot( const char * ) override {}
	void DPrintf( const char *, ... ) override {}
	void Warning( const char *fmt, ... ) override {
		va_list ap;
		va_start( ap, fmt );
		std::fprintf( stderr, "CM WARNING: " );
		std::vfprintf( stderr, fmt, ap );
		std::fprintf( stderr, "\n" );
		va_end( ap );
	}
	void DWarning( const char *, ... ) override {}
	void PrintWarnings( void ) override {}
	void ClearWarnings( const char * ) override {}
	void Error( const char *fmt, ... ) override {
		va_list ap;
		va_start( ap, fmt );
		std::fprintf( stderr, "CM ERROR: " );
		std::vfprintf( stderr, fmt, ap );
		std::fprintf( stderr, "\n" );
		va_end( ap );
		std::exit( 2 );
	}
	void FatalError( const char *fmt, ... ) override {
		va_list ap;
		va_start( ap, fmt );
		std::fprintf( stderr, "CM FATAL: " );
		std::vfprintf( stderr, fmt, ap );
		std::fprintf( stderr, "\n" );
		va_end( ap );
		std::exit( 3 );
	}
	const idLangDict *GetLanguageDict( void ) override { return nullptr; }
	const char *KeysFromBinding( const char * ) override { return ""; }
	const char *KeysFromBindingForPrompt( const char * ) override { return ""; }
	const char *BindingFromKey( const char * ) override { return ""; }
	int ButtonState( int ) override { return 0; }
	int KeyState( int ) override { return 0; }
	void LoadingCheckpoint( void ) override {}
	void StartupCheckpoint( void ) override {}
	int GetParallelWorkerCount( void ) const override { return 0; }
	void RunParallelFor( int, void ( * )( int, void * ), void *, int, bool ) override {}
	int GetParallelWorkerCountForLane( jobLane_t ) const override { return 0; }
	unsigned int GetMaxJobWorkerSlots( void ) const override { return 1; }
	unsigned int GetCurrentJobWorkerIndex( void ) const override { return 0; }
	jobCounter_t SubmitFrameJobs( const jobFrameDesc_t *, int, jobLane_t ) override { return { 0 }; }
	jobCounter_t SubmitFrameJobsAfter( jobCounter_t, const jobFrameDesc_t *, int, jobLane_t ) override { return { 0 }; }
	void WaitForJobCounter( jobCounter_t, bool ) override {}
	bool IsJobCounterComplete( jobCounter_t ) const override { return true; }
	void ReleaseJobCounter( jobCounter_t ) override {}
	void RunFrameParallelFor( int, jobFrameFunction_t, void *, int, jobLane_t ) override {}
	void *AllocJobFrameScratch( size_t, size_t ) override { return nullptr; }
	void ResetJobFrameScratch( void ) override {}
	bool IsJobTimelineEnabled( void ) const override { return false; }
	uint64_t GetJobTimelineClockMicroseconds( void ) const override { return 0; }
	void RecordJobTimelineSpan( const char *, uint8_t, uint64_t, uint64_t, uint8_t ) override {}
	void SetCurrentThreadTimelineName( const char * ) override {}
	void RunFrameParallelForNamed( int, jobFrameFunction_t, void *, int, jobLane_t, const char *, uint8_t ) override {}
};

class StubSys final : public idSys {
public:
	void DebugPrintf( const char *, ... ) override {}
	void DebugVPrintf( const char *, va_list ) override {}
	double GetClockTicks( void ) override { return 0.0; }
	double ClockTicksPerSecond( void ) override { return 1e6; }
	cpuid_t GetProcessorId( void ) override { return CPUID_GENERIC; }
	const char *GetProcessorString( void ) override { return "test"; }
	const char *FPU_GetState( void ) override { return ""; }
	bool FPU_StackIsEmpty( void ) override { return true; }
	void FPU_SetFTZ( bool ) override {}
	void FPU_SetDAZ( bool ) override {}
	void FPU_EnableExceptions( int ) override {}
	bool LockMemory( void *, int ) override { return false; }
	bool UnlockMemory( void *, int ) override { return false; }
	void GetCallStack( address_t *, const int ) override {}
	const char *GetCallStackStr( const address_t *, const int ) override { return ""; }
	const char *GetCallStackCurStr( int ) override { return ""; }
	void ShutdownSymbols( void ) override {}
	intptr_t DLL_Load( const char * ) override { return 0; }
	void *DLL_GetProcAddress( intptr_t, const char * ) override { return nullptr; }
	void DLL_Unload( intptr_t ) override {}
	void DLL_GetFileName( const char *, char *, int ) override {}
	sysEvent_t GenerateMouseButtonEvent( int, bool ) override { sysEvent_t e = {}; return e; }
	sysEvent_t GenerateMouseMoveEvent( int, int ) override { sysEvent_t e = {}; return e; }
	void OpenURL( const char *, bool ) override {}
	void StartProcess( const char *, bool ) override {}
	int Milliseconds( void ) override { return 0; }
	bool SecureRandomBytes( void *, int ) override { return false; }
	void ControllerRumblePulse( float, float, int ) override {}
	void ControllerTriggerPulse( float, int ) override {}
	void ControllerDirectionalPulse( float, float, int ) override {}
	void ControllerSetPlayerState( int, int, int ) override {}
	void ControllerRumblePulseForSeat( int, float, float, int ) override {}
	void ControllerTriggerPulseForSeat( int, float, int ) override {}
	void ControllerDirectionalPulseForSeat( int, float, float, int ) override {}
	void ControllerSetPlayerStateForSeat( int, int, int, int ) override {}
} g_stubSys;

StubCommon g_stubCommon;

} // namespace

idCommon *common = &g_stubCommon;
idSys *sys = &g_stubSys;
idCVarSystem *cvarSystem = nullptr;
idSession *session = nullptr;
idCVar *idCVar::staticVars = nullptr;

int Sys_Milliseconds( void ) { return 0; }

// Stubs for CollisionModel_load.cpp / CollisionModel_files.cpp methods referenced
// by idCollisionModelManagerLocal's vtable (unused during pure query execution).
idCollisionModelManagerLocal collisionModelManagerLocal;
idCollisionModelManager *collisionModelManager = &collisionModelManagerLocal;

void idCollisionModelManagerLocal::Init( void ) {}
void idCollisionModelManagerLocal::Shutdown( void ) {}
void idCollisionModelManagerLocal::LoadMap( const idMapFile *, bool ) {}
void idCollisionModelManagerLocal::FreeMap( const char * ) {}
void idCollisionModelManagerLocal::AdvanceCheckCount( void ) { checkCount++; }
idCollisionModel *idCollisionModelManagerLocal::LoadModel( const char *, const char *, const bool ) { return nullptr; }
idCollisionModel *idCollisionModelManagerLocal::ExtractCollisionModel( idRenderModel *, const char * ) { return nullptr; }
void idCollisionModelManagerLocal::PreCacheModel( const char *, const char * ) {}
void idCollisionModelManagerLocal::FreeModel( idCollisionModel * ) {}
void idCollisionModelManagerLocal::PurgeModels( void ) {}
idCollisionModel *idCollisionModelManagerLocal::ModelFromTrm( const char *, const char *, const idTraceModel &, const idMaterial * ) { return nullptr; }
bool idCollisionModelManagerLocal::TrmFromModel( const char *, const char *, idTraceModel & ) { return false; }
int idCollisionModelManagerLocal::CompoundTrmFromModel( const char *, const char *, idTraceModel *, int ) { return 0; }
void idCollisionModelManagerLocal::ListModels( void ) {}
void idCollisionModelManagerLocal::ModelInfo( int ) {}
void idCollisionModelManagerLocal::PrintMemInfo( MemInfo * ) {}
bool idCollisionModelManagerLocal::WriteCollisionModelForMapEntity( const idMapEntity *, const char *, const bool ) { return false; }
bool idCollisionModelManagerLocal::LoadProcBSP( const char *, unsigned int ) { return false; }
void idCollisionModelManagerLocal::FreeProcClipModels( void ) {}
int idCollisionModelManagerLocal::PurgeGeneratedCacheModels( void ) { return 0; }
void idCollisionModelManagerLocal::Clear( void ) {}
void idCollisionModelManagerLocal::PrintModelInfo( const idCollisionModelLocal * ) {}
void idCollisionModelManagerLocal::AccumulateModelInfo( idCollisionModelLocal * ) {}
void idCollisionModelManagerLocal::AdvanceFrame( void ) {}
void idCollisionModelManagerLocal::FlushDeferredTrmModels( void ) {}
uint64_t idCollisionModelManagerLocal::GetDeferredTrmFreeCount( void ) const { return 0; }
uint64_t idCollisionModelManagerLocal::GetDeferredTrmReclaimedCount( void ) const { return 0; }

// ---------------------------------------------------------------------------
// Synthetic multi-box + multi-polygon axial BSP idCollisionModelLocal builder
// ---------------------------------------------------------------------------
namespace {

struct SyntheticBox {
	idBounds bounds;
	int contents;
};

struct BuiltTestModel {
	idCollisionModelLocal model;
	std::vector<cm_vertex_t> vertices;
	std::vector<cm_edge_t> edges;
	std::vector<std::vector<uint8_t>> polyStorage;
	std::vector<std::vector<uint8_t>> brushStorage;
	std::vector<cm_polygonRef_t> polyRefs;
	std::vector<cm_brushRef_t> brushRefs;
	std::vector<cm_node_t> nodes;

	int AddVertex( const idVec3 &p ) {
		cm_vertex_t v = {};
		v.p = p;
		vertices.push_back( v );
		return static_cast<int>( vertices.size() ) - 1;
	}

	int AddEdge( int v0, int v1, const idVec3 &normal ) {
		cm_edge_t e = {};
		e.vertexNum[0] = v0;
		e.vertexNum[1] = v1;
		e.internal = 0;
		e.numUsers = 2;
		e.normal = normal;
		edges.push_back( e );
		return static_cast<int>( edges.size() ) - 1;
	}

	void BuildFromBoxes( const std::vector<SyntheticBox> &boxes ) {
		// Index 0 edge is unused in Doom 3 / Q4 collision models (edges are signed 1-based).
		edges.push_back( cm_edge_t{} );

		std::vector<cm_polygon_t *> allPolys;
		std::vector<cm_brush_t *> allBrushes;
		int featureIdx = 1;

		idBounds totalBounds;
		totalBounds.Clear();

		for ( size_t bi = 0; bi < boxes.size(); ++bi ) {
			const idBounds &b = boxes[bi].bounds;
			const int contents = boxes[bi].contents;
			totalBounds.AddBounds( b );

			const idVec3 lo = b[0];
			const idVec3 hi = b[1];

			// 8 corners
			const int c[8] = {
				AddVertex( idVec3( lo.x, lo.y, lo.z ) ), // 0
				AddVertex( idVec3( hi.x, lo.y, lo.z ) ), // 1
				AddVertex( idVec3( hi.x, hi.y, lo.z ) ), // 2
				AddVertex( idVec3( lo.x, hi.y, lo.z ) ), // 3
				AddVertex( idVec3( lo.x, lo.y, hi.z ) ), // 4
				AddVertex( idVec3( hi.x, lo.y, hi.z ) ), // 5
				AddVertex( idVec3( hi.x, hi.y, hi.z ) ), // 6
				AddVertex( idVec3( lo.x, hi.y, hi.z ) ), // 7
			};

			// 6 outward faces with counter-clockwise winding when viewed from outside
			struct FaceDef {
				int v[4];
				idVec3 n;
			};
			const FaceDef faces[6] = {
				{ { c[4], c[5], c[6], c[7] }, idVec3( 0, 0, 1 ) },   // +Z
				{ { c[0], c[3], c[2], c[1] }, idVec3( 0, 0, -1 ) },  // -Z
				{ { c[1], c[2], c[6], c[5] }, idVec3( 1, 0, 0 ) },   // +X
				{ { c[0], c[4], c[7], c[3] }, idVec3( -1, 0, 0 ) },  // -X
				{ { c[3], c[7], c[6], c[2] }, idVec3( 0, 1, 0 ) },   // +Y
				{ { c[0], c[1], c[5], c[4] }, idVec3( 0, -1, 0 ) },  // -Y
			};

			for ( int fi = 0; fi < 6; ++fi ) {
				const FaceDef &f = faces[fi];
				int eidx[4];
				for ( int k = 0; k < 4; ++k ) {
					const int vA = f.v[k];
					const int vB = f.v[( k + 1 ) & 3];
					eidx[k] = AddEdge( vA, vB, f.n );
				}

				const size_t sz = static_cast<size_t>( CM_AlignedPolygonSize( 4 ) );
				polyStorage.emplace_back( sz, 0 );
				cm_polygon_t *poly = reinterpret_cast<cm_polygon_t *>( polyStorage.back().data() );
				poly->bounds.Clear();
				for ( int k = 0; k < 4; ++k ) {
					poly->bounds.AddPoint( vertices[f.v[k]].p );
				}
				poly->checkcount = 0;
				poly->contents = contents;
				poly->material = nullptr;
				poly->primitiveNum = static_cast<int>( bi );
				poly->featureIndex = featureIdx++;
				poly->plane.SetNormal( f.n );
				poly->plane.FitThroughPoint( vertices[f.v[0]].p );
				poly->numEdges = 4;
				for ( int k = 0; k < 4; ++k ) {
					poly->edges[k] = eidx[k];
				}
				allPolys.push_back( poly );
			}

			// Matching 6-plane convex brush for Contents / PointContents tests
			const size_t bsz = static_cast<size_t>( CM_AlignedBrushSize( 6 ) );
			brushStorage.emplace_back( bsz, 0 );
			cm_brush_t *br = reinterpret_cast<cm_brush_t *>( brushStorage.back().data() );
			br->checkcount = 0;
			br->bounds = b;
			br->contents = contents;
			br->material = nullptr;
			br->primitiveNum = static_cast<int>( bi );
			br->numPlanes = 6;
			br->planes[0] = idPlane( 1, 0, 0, -hi.x );
			br->planes[1] = idPlane( -1, 0, 0, lo.x );
			br->planes[2] = idPlane( 0, 1, 0, -hi.y );
			br->planes[3] = idPlane( 0, -1, 0, lo.y );
			br->planes[4] = idPlane( 0, 0, 1, -hi.z );
			br->planes[5] = idPlane( 0, 0, -1, lo.z );
			allBrushes.push_back( br );
		}

		// Build a 2-level axial BSP tree (split X=0, then Y=0 -> 4 leaves) so
		// TraceThroughAxialBSPTree_r traverses real internal nodes and leaves,
		// and objects straddling planes are referenced in multiple leaves (testing
		// per-thread visited/sidedness deduplication under concurrent workers!).
		nodes.resize( 7 );
		for ( auto &n : nodes ) {
			std::memset( &n, 0, sizeof( n ) );
			n.planeType = -1;
		}
		// Root node 0: split X = 0
		nodes[0].planeType = 0;
		nodes[0].planeDist = 0.0f;
		nodes[0].children[0] = &nodes[1]; // X >= 0
		nodes[0].children[1] = &nodes[2]; // X < 0
		// Node 1 (X >= 0): split Y = 0
		nodes[1].parent = &nodes[0];
		nodes[1].planeType = 1;
		nodes[1].planeDist = 0.0f;
		nodes[1].children[0] = &nodes[3]; // X>=0, Y>=0
		nodes[1].children[1] = &nodes[4]; // X>=0, Y<0
		// Node 2 (X < 0): split Y = 0
		nodes[2].parent = &nodes[0];
		nodes[2].planeType = 1;
		nodes[2].planeDist = 0.0f;
		nodes[2].children[0] = &nodes[5]; // X<0, Y>=0
		nodes[2].children[1] = &nodes[6]; // X<0, Y<0
		nodes[3].parent = &nodes[1];
		nodes[4].parent = &nodes[1];
		nodes[5].parent = &nodes[2];
		nodes[6].parent = &nodes[2];

		polyRefs.reserve( allPolys.size() * 4 );
		brushRefs.reserve( allBrushes.size() * 4 );

		auto addPolyToLeaves = [&]( cm_polygon_t *p ) {
			const bool posX = p->bounds[1].x >= -1.0f;
			const bool negX = p->bounds[0].x <= 1.0f;
			const bool posY = p->bounds[1].y >= -1.0f;
			const bool negY = p->bounds[0].y <= 1.0f;
			const int leaves[4] = {
				( posX && posY ) ? 3 : -1,
				( posX && negY ) ? 4 : -1,
				( negX && posY ) ? 5 : -1,
				( negX && negY ) ? 6 : -1,
			};
			for ( int li : leaves ) {
				if ( li < 0 ) continue;
				polyRefs.push_back( cm_polygonRef_t{ p, nodes[li].polygons } );
				nodes[li].polygons = &polyRefs.back();
			}
		};
		auto addBrushToLeaves = [&]( cm_brush_t *b ) {
			const bool posX = b->bounds[1].x >= -1.0f;
			const bool negX = b->bounds[0].x <= 1.0f;
			const bool posY = b->bounds[1].y >= -1.0f;
			const bool negY = b->bounds[0].y <= 1.0f;
			const int leaves[4] = {
				( posX && posY ) ? 3 : -1,
				( posX && negY ) ? 4 : -1,
				( negX && posY ) ? 5 : -1,
				( negX && negY ) ? 6 : -1,
			};
			for ( int li : leaves ) {
				if ( li < 0 ) continue;
				brushRefs.push_back( cm_brushRef_t{ b, nodes[li].brushes } );
				nodes[li].brushes = &brushRefs.back();
			}
		};

		for ( cm_polygon_t *p : allPolys ) addPolyToLeaves( p );
		for ( cm_brush_t *b : allBrushes ) addBrushToLeaves( b );

		model.name = "synthetic_cm_world";
		model.refCount = 1;
		model.bounds = totalBounds;
		model.contents = CONTENTS_SOLID;
		model.isConvex = false;
		model.maxVertices = static_cast<int>( vertices.size() );
		model.numVertices = static_cast<int>( vertices.size() );
		model.vertices = vertices.data();
		model.maxEdges = static_cast<int>( edges.size() );
		model.numEdges = static_cast<int>( edges.size() );
		model.edges = edges.data();
		model.node = &nodes[0];
		model.numPolygons = static_cast<int>( allPolys.size() );
		model.numBrushes = static_cast<int>( allBrushes.size() );
		model.numNodes = static_cast<int>( nodes.size() );
		model.numPolygonRefs = static_cast<int>( polyRefs.size() );
		model.numBrushRefs = static_cast<int>( brushRefs.size() );
		model.isTrmModel = false;
	}
};

struct QueryCase {
	int kind; // 0=ray Translation, 1=box Translation, 2=octagon Translation, 3=Rotation, 4=Contents, 5=Contacts
	idVec3 start;
	idVec3 end;
	idMat3 trmAxis;
	idRotation rotation;
	idVec6 contactDir;
	float depth;
	int trmIndex;
};

struct QueryOutcome {
	float fraction;
	idVec3 endpos;
	idVec3 normal;
	idVec3 point;
	int contents;
	int numContacts;
	float contactDistSum;
};

static bool FloatBitsEq( float a, float b ) {
	uint32_t ua = 0, ub = 0;
	std::memcpy( &ua, &a, sizeof( ua ) );
	std::memcpy( &ub, &b, sizeof( ub ) );
	return ua == ub;
}

static bool Vec3BitsEq( const idVec3 &a, const idVec3 &b ) {
	return FloatBitsEq( a.x, b.x ) && FloatBitsEq( a.y, b.y ) && FloatBitsEq( a.z, b.z );
}

static bool OutcomesBitExact( const QueryOutcome &a, const QueryOutcome &b ) {
	return FloatBitsEq( a.fraction, b.fraction ) &&
		Vec3BitsEq( a.endpos, b.endpos ) &&
		Vec3BitsEq( a.normal, b.normal ) &&
		Vec3BitsEq( a.point, b.point ) &&
		a.contents == b.contents &&
		a.numContacts == b.numContacts &&
		FloatBitsEq( a.contactDistSum, b.contactDistSum );
}

static uint32_t NextRng( uint32_t &state ) {
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

static float RandRange( uint32_t &state, float lo, float hi ) {
	const float u = static_cast<float>( NextRng( state ) & 0xFFFFu ) / 65535.0f;
	return lo + u * ( hi - lo );
}

static QueryOutcome ExecuteQuery( const QueryCase &q, const idTraceModel *trms, idCollisionModel *model ) {
	QueryOutcome out;
	std::memset( &out, 0, sizeof( out ) );
	const idTraceModel *trm = ( q.trmIndex >= 0 ) ? &trms[ q.trmIndex ] : nullptr;
	if ( q.kind == 0 || q.kind == 1 || q.kind == 2 ) {
		trace_t tr;
		std::memset( &tr, 0, sizeof( tr ) );
		collisionModelManager->Translation( &tr, q.start, q.end, trm, q.trmAxis,
			CONTENTS_SOLID, model, vec3_origin, mat3_identity );
		out.fraction = tr.fraction;
		out.endpos = tr.endpos;
		out.normal = tr.c.normal;
		out.point = tr.c.point;
		out.contents = tr.c.contents;
	} else if ( q.kind == 3 ) {
		trace_t tr;
		std::memset( &tr, 0, sizeof( tr ) );
		collisionModelManager->Rotation( &tr, q.start, q.rotation, trm, q.trmAxis,
			CONTENTS_SOLID, model, vec3_origin, mat3_identity );
		out.fraction = tr.fraction;
		out.endpos = tr.endpos;
		out.normal = tr.c.normal;
		out.point = tr.c.point;
		out.contents = tr.c.contents;
	} else if ( q.kind == 4 ) {
		out.contents = collisionModelManager->Contents( q.start, trm, q.trmAxis,
			CONTENTS_SOLID, model, vec3_origin, mat3_identity );
		const int ptC = collisionModelManager->PointContents( q.start, model );
		out.numContacts = ptC;
	} else {
		contactInfo_t contacts[16];
		std::memset( contacts, 0, sizeof( contacts ) );
		const int n = collisionModelManager->Contacts( contacts, 16, q.start, q.contactDir, q.depth,
			trm, q.trmAxis, CONTENTS_SOLID, model, vec3_origin, mat3_identity );
		out.numContacts = n;
		float distSum = 0.0f;
		for ( int i = 0; i < n && i < 16; ++i ) {
			distSum += contacts[i].dist;
		}
		out.contactDistSum = distSum;
	}
	return out;
}

} // namespace

int main() {
	idLib::sys = &g_stubSys;
	idLib::common = &g_stubCommon;
	idLib::Init();

	// Build a realistic 10-brush multi-leaf collision world with floor, walls,
	// straddling central pillar, and obstacles in all 4 quadrants.
	std::vector<SyntheticBox> boxes = {
		{ idBounds( idVec3( -256, -256, -32 ), idVec3( 256, 256, 0 ) ), CONTENTS_SOLID },     // Floor
		{ idBounds( idVec3( -32, -32, 0 ), idVec3( 32, 32, 128 ) ), CONTENTS_SOLID },          // Central straddling pillar
		{ idBounds( idVec3( 80, 60, 0 ), idVec3( 140, 120, 96 ) ), CONTENTS_SOLID },           // +X +Y crate
		{ idBounds( idVec3( 90, -140, 0 ), idVec3( 160, -70, 64 ) ), CONTENTS_SOLID },         // +X -Y crate
		{ idBounds( idVec3( -150, 70, 0 ), idVec3( -80, 140, 80 ) ), CONTENTS_SOLID },         // -X +Y crate
		{ idBounds( idVec3( -140, -130, 0 ), idVec3( -60, -50, 110 ) ), CONTENTS_SOLID },      // -X -Y crate
		{ idBounds( idVec3( -256, 240, 0 ), idVec3( 256, 256, 160 ) ), CONTENTS_SOLID },       // North wall
		{ idBounds( idVec3( -256, -256, 0 ), idVec3( 256, -240, 160 ) ), CONTENTS_SOLID },     // South wall
		{ idBounds( idVec3( 240, -256, 0 ), idVec3( 256, 256, 160 ) ), CONTENTS_SOLID },       // East wall
		{ idBounds( idVec3( -256, -256, 0 ), idVec3( -240, 256, 160 ) ), CONTENTS_SOLID },     // West wall
	};

	BuiltTestModel world;
	world.BuildFromBoxes( boxes );

	// Real idTraceModels (box, octagon, cylinder)
	idTraceModel trms[3];
	trms[0].SetupBox( idBounds( idVec3( -12, -12, -12 ), idVec3( 12, 12, 12 ) ) );
	trms[1].SetupOctahedron( idBounds( idVec3( -10, -10, -10 ), idVec3( 10, 10, 10 ) ) );
	trms[2].SetupCylinder( idBounds( idVec3( -10, -10, -16 ), idVec3( 10, 10, 16 ) ), 6 );

	// Generate 1,800 deterministic mixed collision queries covering all 6 paths.
	constexpr int NUM_QUERIES = 1800;
	std::vector<QueryCase> queries( NUM_QUERIES );
	uint32_t rng = 0xC0111510u;

	for ( int i = 0; i < NUM_QUERIES; ++i ) {
		QueryCase &q = queries[i];
		q.kind = i % 6;
		q.start = idVec3( RandRange( rng, -210.0f, 210.0f ), RandRange( rng, -210.0f, 210.0f ), RandRange( rng, 4.0f, 120.0f ) );
		q.end = idVec3( RandRange( rng, -210.0f, 210.0f ), RandRange( rng, -210.0f, 210.0f ), RandRange( rng, -16.0f, 130.0f ) );
		if ( q.kind == 0 ) {
			q.trmIndex = -1;
			q.trmAxis = mat3_identity;
		} else if ( q.kind == 1 ) {
			q.trmIndex = 0;
			q.trmAxis = idAngles( RandRange( rng, -25.0f, 25.0f ), RandRange( rng, 0.0f, 360.0f ), 0.0f ).ToMat3();
		} else if ( q.kind == 2 ) {
			q.trmIndex = ( i & 1 ) ? 1 : 2;
			q.trmAxis = idAngles( 0.0f, RandRange( rng, 0.0f, 360.0f ), RandRange( rng, -15.0f, 15.0f ) ).ToMat3();
		} else if ( q.kind == 3 ) {
			q.trmIndex = 0;
			q.trmAxis = mat3_identity;
			idVec3 axis( RandRange( rng, -1.0f, 1.0f ), RandRange( rng, -1.0f, 1.0f ), 1.0f );
			axis.Normalize();
			q.rotation.Set( q.start + idVec3( 8.0f, 0.0f, 0.0f ), axis, RandRange( rng, 10.0f, 55.0f ) );
		} else if ( q.kind == 4 ) {
			q.trmIndex = ( i % 3 == 0 ) ? -1 : 0;
			q.trmAxis = mat3_identity;
			// Place some probes inside solid brushes to ensure real solid hits!
			if ( ( i % 12 ) == 4 ) {
				q.start = idVec3( 0.0f, 0.0f, 40.0f );
			}
		} else {
			// Contacts downward onto floor / obstacles
			q.trmIndex = 0;
			q.trmAxis = mat3_identity;
			q.start.z = 13.0f; // resting just above z=0 floor with half-height 12
			q.contactDir = idVec6( 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f );
			q.depth = 4.0f;
		}
	}

	// 1. Single-threaded deterministic reference pass.
	std::vector<QueryOutcome> refOutcomes( NUM_QUERIES );
	int refHits = 0;
	int refSolidContents = 0;
	int refTotalContacts = 0;
	for ( int i = 0; i < NUM_QUERIES; ++i ) {
		refOutcomes[i] = ExecuteQuery( queries[i], trms, &world.model );
		if ( queries[i].kind <= 3 && refOutcomes[i].fraction < 1.0f ) {
			refHits++;
		}
		if ( queries[i].kind == 4 && ( refOutcomes[i].contents & CONTENTS_SOLID ) != 0 ) {
			refSolidContents++;
		}
		if ( queries[i].kind == 5 ) {
			refTotalContacts += refOutcomes[i].numContacts;
		}
	}

	// Ensure our synthetic world actually produces substantial real hits, contents, and contacts!
	TEST_REQUIRE( refHits > 200 );
	TEST_REQUIRE( refSolidContents > 20 );
	TEST_REQUIRE( refTotalContacts > 100 );

	// 2. Multi-threaded stress pass across 8 idJobSystem workers x 4 passes.
	idJobSystem jobs;
	idJobSystemConfig cfg;
	cfg.workerThreads = 8;
	cfg.foregroundWorkers = 8;
	cfg.backgroundWorkers = 0;
	cfg.frameSpinMicroseconds = 25;
	TEST_REQUIRE( jobs.Initialize( cfg ) );

	struct ParallelBatch {
		const QueryCase *queries;
		const idTraceModel *trms;
		idCollisionModel *model;
		QueryOutcome *out;
	};

	std::vector<QueryOutcome> parOutcomes( NUM_QUERIES );
	ParallelBatch batch = { queries.data(), trms, &world.model, parOutcomes.data() };

	constexpr int NUM_PASSES = 4;
	for ( int pass = 0; pass < NUM_PASSES; ++pass ) {
		std::memset( parOutcomes.data(), 0, parOutcomes.size() * sizeof( QueryOutcome ) );
		jobs.ParallelForFrame( NUM_QUERIES, []( const idFrameJobContext &ctx ) {
			const ParallelBatch *b = static_cast<const ParallelBatch *>( ctx.data );
			for ( int i = ctx.rangeStart; i < ctx.rangeEnd; ++i ) {
				b->out[i] = ExecuteQuery( b->queries[i], b->trms, b->model );
			}
		}, &batch, 16, idJobLane::FOREGROUND, "RealCmStress", JOB_TRACE_CAT_SIM );

		for ( int i = 0; i < NUM_QUERIES; ++i ) {
			if ( !OutcomesBitExact( refOutcomes[i], parOutcomes[i] ) ) {
				std::fprintf( stderr,
					"BIT-EXACT MISMATCH pass=%d query=%d kind=%d: ref(frac=%.6f cont=%d n=%d) par(frac=%.6f cont=%d n=%d)\n",
					pass, i, queries[i].kind,
					refOutcomes[i].fraction, refOutcomes[i].contents, refOutcomes[i].numContacts,
					parOutcomes[i].fraction, parOutcomes[i].contents, parOutcomes[i].numContacts );
				std::exit( 1 );
			}
		}
	}

	jobs.Shutdown( idJobShutdownMode::DRAIN );
	idLib::ShutDown();

	std::printf( "openq4-cm-real-parallel: PASS (%d queries x %d passes x 8 workers; hits=%d solidContents=%d contacts=%d, 100%% bit-exact)\n",
		NUM_QUERIES, NUM_PASSES, refHits, refSolidContents, refTotalContacts );
	return 0;
}
