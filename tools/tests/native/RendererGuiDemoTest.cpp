// renderer_gui_demo.py supplies the actual reader and model operations.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

#define ID_INLINE inline
#include "src/idlib/containers/List.h"

using byte = unsigned char;
using glIndex_t = int;
struct idVec2 {
	float v[2];
	float operator[]( int i ) const { return v[i]; }
};
struct idVec3 {
	float v[3];
	float operator[]( int i ) const { return v[i]; }
	void Set( float x, float y, float z ) { v[0] = x; v[1] = y; v[2] = z; }
};
struct idDrawVert {
	idVec3 xyz, normal, tangents[2];
	idVec2 st;
	byte color[4], color2[4];
};
struct idMaterial {} material;
struct { const idMaterial *defaultMaterial = nullptr; } tr;
struct Decls {
	const idMaterial *FindMaterial( const char * ) { return &material; }
} declarations, *declManager = &declarations;
struct Common {
	void Warning( const char *, const char * ) {}
} messages, *common = &messages;
static const char *va( const char *format, int ) { return format; }
static int Max( int a, int b ) { return a > b ? a : b; }

// The stream stands in for idDemoFile's typed reads, including short reads.
struct idDemoFile {
	std::vector<byte> bytes;
	size_t pos = 0;
	bool open = true;
	explicit idDemoFile( int count ) { Put( count ); }
	template<class T> void Put( T value ) {
		const auto p = reinterpret_cast<const byte *>( &value );
		bytes.insert( bytes.end(), p, p + sizeof( value ) );
	}
	template<class T> int Read( T &value ) {
		if ( bytes.size() - pos < sizeof( value ) ) return 0;
		memcpy( &value, bytes.data() + pos, sizeof( value ) );
		pos += sizeof( value );
		return sizeof( value );
	}
	int ReadInt( int &v ) { return Read( v ); }
	int ReadUnsignedChar( byte &v ) { return Read( v ); }
	int ReadUnsignedShort( unsigned short &v ) { return Read( v ); }
	int ReadBool( bool &v ) { return Read( v ); }
	int ReadFloat( float &v ) { return Read( v ); }
	int ReadVec3( idVec3 &v ) { return Read( v ); }
	int ReadVec2( idVec2 &v ) { return Read( v ); }
	const char *ReadHashString() { return "hud"; }
	bool IsOpen() const { return open; }
	void Close() { open = false; }
};

#define private public
#include "src/renderer/GuiModel.h"
#undef private
#include "GuiDemo.inc"

struct Surface { int id, verts, indexes; };
static void Literal( idDemoFile &file, Surface s ) {
	file.Put<byte>( 1 );
	file.Put<bool>( s.id % 2 != 0 );
	for ( int c = 0; c < 4; ++c ) file.Put<float>( s.id + c );
	file.Put( s.verts );
	for ( int i = 0; i < s.verts; ++i ) {
		file.Put<byte>( i % 2 );
		file.Put( idVec3{ { float( s.id ), float( i ), 7 } } );
		file.Put( idVec2{ { 1, 2 } } );
		if ( i % 2 ) {
			file.Put( idVec3{ { 3, 4, 5 } } );
			file.Put( idVec3{ { 6, 7, 8 } } );
			file.Put( idVec3{ { 9, 10, 11 } } );
		}
		for ( int c = 0; c < 4; ++c ) file.Put<byte>( s.id + i + c );
	}
	file.Put( s.indexes );
	for ( int i = 0; i < s.indexes; ++i ) file.Put<unsigned short>( ( i + s.id ) % s.verts );
}

static void Decode( idGuiModel &model, idDemoFile file, std::initializer_list<Surface> expected ) {
	assert( model.ReadSurfacesFromDemo( &file ) );
	assert( file.IsOpen() && file.pos == file.bytes.size() );
	assert( model.surfaces.Num() == int( expected.size() ) );
	assert( model.surf == ( expected.size() ? &model.surfaces[model.surfaces.Num()-1] : nullptr ) );
	int j = 0, vert = 0, index = 0;
	for ( Surface s : expected ) {
		const auto &surface = model.surfaces[j++];
		assert( surface.firstVert == vert && surface.numVerts == s.verts );
		assert( surface.firstIndex == index && surface.numIndexes == s.indexes );
		assert( surface.material == ( s.id % 2 ? &material : nullptr ) );
		for ( int c = 0; c < 4; ++c ) assert( surface.color[c] == s.id + c );
		for ( int i = 0; i < s.verts; ++i ) {
			const auto &v = model.verts[vert++];
			assert( v.xyz[0] == s.id && v.xyz[1] == i && v.st[1] == 2 );
			assert( v.normal[2] == ( i % 2 ? 5 : 1 ) );
			assert( v.tangents[0][0] == ( i % 2 ? 6 : 1 ) && v.tangents[1][1] == ( i % 2 ? 10 : 1 ) );
			for ( int c = 0; c < 4; ++c ) assert( v.color[c] == s.id + i + c && v.color2[c] == 255 );
		}
		for ( int i = 0; i < s.indexes; ++i ) assert( model.indexes[index++] == ( i + s.id ) % s.verts );
	}
	assert( model.verts.Num() == vert && model.indexes.Num() == index );
}

static void Reject( idGuiModel &model, idDemoFile file ) {
	assert( !model.ReadSurfacesFromDemo( &file ) && !file.IsOpen() );
	assert( model.surfaces.Num() == 1 && model.surf == &model.surfaces[0] );
	assert( !model.verts.Num() && !model.indexes.Num() && !model.surf->numVerts && !model.surf->numIndexes );
}

static idDemoFile Repeats( int count ) {
	idDemoFile file( count );
	for ( int i = 0; i < count; ++i ) file.Put<byte>( 0 );
	return file;
}

int main() {
	idList<int> source, dest;
	R_AppendGuiRange( dest, source, 0, 0 );
	assert( !dest.Num() && !dest.Ptr() );
	for ( int i = 0; i < 20; ++i ) source.Append( i );
	dest.Resize( 6 );
	dest.Append( -1 );
	int *reserved = dest.Ptr();
	R_AppendGuiRange( dest, source, 4, 5 );
	assert( dest.Num() == 6 && dest.Ptr() == reserved && dest[0] == -1 );
	R_AppendGuiRange( dest, source, 9, 11 );
	assert( dest.Num() == 17 && dest[0] == -1 );
	for ( int i = 1; i < dest.Num(); ++i ) assert( dest[i] == i + 3 );

	idGuiModel model;
	Reject( model, Repeats( 1 ) );
	const Surface a{ 1, 2, 3 }, b{ 2, 2, 3 }, c{ 3, 3, 6 }, empty{ 4, 0, 0 };
	idDemoFile base( 4 );
	for ( auto s : { a, b, c, empty } ) Literal( base, s );
	Decode( model, base, { a, b, c, empty } );
	const auto *surfaces = model.surfaces.Ptr();
	const auto *verts = model.verts.Ptr();
	const auto *indexes = model.indexes.Ptr();
	Decode( model, Repeats( 4 ), { a, b, c, empty } );
	assert( model.surfaces.Ptr() == surfaces && model.verts.Ptr() == verts && model.indexes.Ptr() == indexes );

	// A larger middle surface shifts both offsets of c to the exact test limits.
	const Surface changed{ 5, 7, 15 };
	idDemoFile mixed( 4 );
	mixed.Put<byte>( 0 );
	Literal( mixed, changed );
	mixed.Put<byte>( 0 );
	mixed.Put<byte>( 0 );
	Decode( model, mixed, { a, changed, c, empty } );
	Decode( model, Repeats( 2 ), { a, changed } );
	Reject( model, Repeats( 3 ) );
	Decode( model, base, { a, b, c, empty } );
	Decode( model, Repeats( 0 ), {} );
	Reject( model, Repeats( 1 ) );

	// Independently overflow the vertex and index limits on a final repeat or literal.
	for ( Surface oversized : { Surface{ 6, 8, 15 }, Surface{ 6, 7, 16 } } ) {
		for ( bool repeat : { false, true } ) {
			Decode( model, base, { a, b, c, empty } );
			idDemoFile file( 3 );
			file.Put<byte>( 0 );
			Literal( file, oversized );
			if ( repeat ) file.Put<byte>( 0 );
			else Literal( file, c );
			Reject( model, file );
		}
	}

	idDemoFile badTag( 1 );
	badTag.Put<byte>( 2 );
	Reject( model, badTag );
	idDemoFile badTail( 2 );
	Literal( badTail, a );
	badTail.Put<byte>( 255 );
	Reject( model, badTail );
	idDemoFile missing( 2 );
	Literal( missing, b );
	missing.Put<byte>( 0 );
	Reject( model, missing );

	for ( size_t length = 0; length < mixed.bytes.size(); ++length ) {
		Decode( model, base, { a, b, c, empty } );
		auto truncated = mixed;
		truncated.bytes.resize( length );
		Reject( model, truncated );
	}
	std::puts( "GUI demo literals, repeats, storage reuse, range offsets, geometry limits and truncation passed" );
}
