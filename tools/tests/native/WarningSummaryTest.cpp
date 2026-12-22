// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#include "src/framework/WarningSummary.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
	using Summary = openq4::WarningSummary;
	auto byName = []( const Summary::Entry &a, const Summary::Entry &b ) { return a.message < b.message; };
	Summary summary;
	CHECK( summary.Empty() && summary.Omitted() == 0 );
	std::string buffer( 4095, 'z' );
	summary.Record( buffer.c_str() );
	summary.Record( "a" );
	summary.Record( "A" );
	summary.Record( buffer.c_str() );
	buffer.clear();
	auto first = summary.Sorted( byName );
	CHECK( first.size() == 3 && first[0].message == "A" && first[1].message == "a" );
	CHECK( first[2].message.size() == 4095 && first[2].count == 2 );
	for ( size_t i = 3; i < Summary::Capacity; ++i ) {
		summary.Record( std::to_string( i ).c_str() );
	}
	CHECK( !summary.Empty() && summary.Omitted() == 0 );
	summary.Record( "extra" );
	summary.Record( "extra" );
	for ( int i = 0; i < 10000; ++i ) {
		summary.Record( "a" );
	}
	CHECK( summary.Omitted() == 2 );
	const auto full = summary.Sorted( byName );
	CHECK( full.size() == Summary::Capacity && full[full.size() - 2].message == "a" );
	CHECK( full[full.size() - 2].count == 10001 && first[1].count == 1 );
	summary.Clear();
	CHECK( summary.Empty() && summary.Omitted() == 0 && summary.Sorted( byName ).empty() );
	summary.Record( "a" );
	CHECK( summary.Sorted( byName ).front().count == 1 && first[2].count == 2 );
	std::puts( "Warning summary passed" );
}
