#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#define ID_INLINE inline
#include "src/idlib/containers/List.h"

static int failures = 0;

static void Check( bool condition, const char *label ) {
	if ( !condition ) {
		std::fprintf( stderr, "%s\n", label );
		++failures;
	}
}

static void CheckHeap( const std::vector<int> &values ) {
	idList<int> heap;
	for ( int value : values ) {
		heap.HeapAdd( value );
	}
	std::vector<int> expected = values;
	std::sort( expected.rbegin(), expected.rend() );
	for ( int value : expected ) {
		if ( heap[0] != value ) {
			Check( false, "HeapPop did not preserve priority order" );
			return;
		}
		heap.HeapPop();
	}
	Check( heap.Num() == 0, "drained heap must be empty" );
}

struct Counted {
	static int assignments;
	int value = 0;
	bool operator!() const { return value == 0; }
	Counted &operator=( const Counted &other ) {
		value = other.value;
		++assignments;
		return *this;
	}
};
int Counted::assignments = 0;

static void CheckGrowth() {
	const int count = 4096;
	idList<Counted> entries;
	Counted::assignments = 0;
	int allocations = 0;
	for ( int i = 0; i < count; ++i ) {
		const int capacity = entries.NumAllocated();
		Counted item;
		item.value = i;
		Check( entries.Append( item ) == i, "append returned the wrong index" );
		if ( entries.NumAllocated() != capacity ) {
			++allocations;
			Check( entries.NumAllocated() % entries.GetGranularity() == 0, "growth ignored granularity" );
		}
	}
	std::printf( "%d appends: %d allocations, %d assignments, %d slots\n",
		count, allocations, Counted::assignments, entries.NumAllocated() );
	Check( Counted::assignments < 5 * count, "appends repeatedly copied the growing prefix" );
	Check( entries.NumAllocated() <= 2 * count, "appends reserved excessive spare capacity" );
	for ( int i = 0; i < count; ++i ) {
		Check( entries[i].value == i, "growth changed element order" );
	}

	// Exercise each incremental growth path with a non-power-of-two step.
	idList<Counted> mixed( 3 ), single;
	single.SetNum( 1 );
	Counted::assignments = 0;
	for ( int i = 0; i < count; ++i ) {
		single[0].value = i;
		switch ( ( i / 1024 ) % 3 ) {
			case 0: mixed.Alloc().value = i; break;
			case 1: mixed.Insert( single[0], mixed.Num() ); break;
			case 2: mixed.Append( single ); break;
		}
	}
	Check( Counted::assignments < 5 * count, "incremental growth exceeded the copy budget" );
	Check( mixed.Num() == count && mixed.NumAllocated() % 3 == 0, "incorrect mixed growth size" );
	for ( int i = 0; i < mixed.Num(); ++i ) {
		Check( mixed[i].value == i, "incremental growth changed values" );
	}
	mixed.Condense();
	Check( mixed.NumAllocated() == count, "Condense retained growth padding" );
	mixed.SetNum( 17 );
	Check( mixed.NumAllocated() == 17 && mixed.Num() == 17, "explicit SetNum must remain exact" );
	mixed.SetGranularity( 5 );
	Check( mixed.NumAllocated() == 20, "SetGranularity must round up once" );
}

static void CheckNullCompaction() {
	idList<Counted> sparse;
	sparse.RemoveNull();
	sparse.SetNum( 1024 );
	for ( int i = 1; i < sparse.Num(); i += 2 ) { sparse[i].value = i; }
	Counted::assignments = 0;
	sparse.RemoveNull();
	Check( sparse.Num() == 512, "RemoveNull kept empty slots" );
	Check( Counted::assignments <= sparse.Num(), "RemoveNull shifted survivors multiple times" );
	for ( int i = 0; i < sparse.Num(); ++i ) {
		Check( sparse[i].value == 2 * i + 1, "RemoveNull changed survivor order" );
	}
	Counted::assignments = 0;
	sparse.RemoveNull();
	Check( Counted::assignments == 0, "RemoveNull rewrote a dense list" );
}

static void CheckOrdering() {
	idList<int> values;
	Check( values.FindBinary( 1 ) == -1, "empty list should not match" );
	const int low = std::numeric_limits<int>::min();
	const int high = std::numeric_limits<int>::max();
	values.Append( high );
	values.Append( low );
	values.Append( 0 );
	values.Sort();
	Check( values[0] == low && values[1] == 0 && values[2] == high, "integer ordering overflowed" );
	Check( values.FindBinary( high ) == 2 && values.FindBinary( low ) == 0, "integer search overflowed" );
	idList<float> fractions;
	fractions.Append( 0.9f );
	fractions.Append( 0.2f );
	fractions.Append( 0.6f );
	fractions.Sort();
	Check( fractions[0] == 0.2f && fractions[1] == 0.6f && fractions[2] == 0.9f,
		"sort treated distinct fractions as equal" );
	Check( fractions.FindBinary( 0.4f ) == -1, "search matched a different fraction" );
}

int main( int argc, char **argv ) {
	// Keep the heap reproduction separate from the alias tests so an ASan
	// failure in the latter does not hide the priority-order regression.
	CheckHeap( { 9, 5, 8, 1, 2, 7, 6 } );
	std::vector<int> permutation = { 0, 1, 2, 3, 4, 5, 6 };
	do {
		CheckHeap( permutation );
		if ( failures ) { break; }
	} while ( std::next_permutation( permutation.begin(), permutation.end() ) );
	CheckHeap( { 4, 4, -1, 2, -1, 4, 0, 2 } );
	if ( argc > 1 && std::strcmp( argv[1], "heap" ) == 0 ) {
		return failures ? 1 : 0;
	}

	CheckGrowth();
	CheckNullCompaction();
	CheckOrdering();

	idList<std::string> initialized( 3 );
	const std::string seed( 128, 's' );
	initialized.Append( seed );
	initialized.AssureSize( 5, initialized[0] );
	Check( initialized.Num() == 5 && initialized.NumAllocated() == 6 &&
		initialized[3] == seed && initialized[4] == seed, "AssureSize lost its aliased initializer" );
	initialized.AssureSize( 6, std::string( "replacement" ) );
	Check( initialized[5] == seed, "AssureSize lost the preinitialized spare slot" );
	initialized.AssureSize( -1 );
	initialized.AssureSize( -1, seed );
#ifdef NDEBUG
	initialized.SetNum( -1 );
#endif
	Check( initialized.Num() == 6 && initialized[0] == seed, "negative size corrupted the list" );

	idList<std::string> strings( 1 );
	strings.Append( std::string( 128, 'a' ) );
	strings.Append( strings[0] );
	Check( strings.Num() == 2 && strings[1] == std::string( 128, 'a' ), "Append lost an aliased element on growth" );
	strings.Insert( strings[1], 0 );
	Check( strings.Num() == 3 && strings[0] == strings[2], "Insert lost an aliased element on growth" );
	strings.Resize( 16 );
	strings[0] = "first";
	strings[1] = "second";
	strings[2] = "third";
	strings.Insert( strings[2], 0 );
	Check( strings[0] == "third" && strings[1] == "first" && strings[3] == "third", "Insert overwrote its source while shifting" );
	strings.Append( strings );
	Check( strings.Num() == 8, "self-append must double the list" );
	for ( int i = 0; i < 4; ++i ) {
		Check( strings[i] == strings[i + 4], "self-append changed values" );
	}
	strings.Condense();
	strings.Append( strings );
	Check( strings.Num() == 16, "self-append with growth must double the list" );
	for ( int i = 0; i < 8; ++i ) {
		Check( strings[i] == strings[i + 8], "self-append with growth changed values" );
	}

	idList<Counted> source;
	source.SetNum( 4096 );
	for ( int i = 0; i < source.Num(); ++i ) { source[i].value = i; }
	idList<Counted> destination;
	Counted::assignments = 0;
	destination.Append( source );
	Check( destination.Num() == source.Num(), "bulk append has the wrong length" );
	Check( Counted::assignments <= 2 * source.Num(), "bulk append repeatedly copied its growing prefix" );
	for ( int i = 0; i < source.Num(); ++i ) {
		Check( destination[i].value == i, "bulk append changed order" );
	}

	// Self-assignment must be a no-op instead of clearing the list before copying.
	const int prevNum = strings.Num();
	const std::string prevFirst = strings[0];
	const std::string prevLast = strings[prevNum - 1];
	idList<std::string> &sameStrings = strings;
	strings = sameStrings;
	Check( strings.Num() == prevNum && strings[0] == prevFirst && strings[prevNum - 1] == prevLast,
		"self-assignment corrupted list contents" );

	// DeleteContents(false) must safely handle empty lists (NULL buffer) and null out slots.
	idList<int *> ptrs;
	ptrs.DeleteContents( false );
	Check( ptrs.Num() == 0, "DeleteContents(false) on empty list changed count" );
	ptrs.Append( new int( 42 ) );
	ptrs.Append( new int( 99 ) );
	ptrs.DeleteContents( false );
	Check( ptrs.Num() == 2 && ptrs[0] == nullptr && ptrs[1] == nullptr,
		"DeleteContents(false) did not null remaining pointer slots" );

	if ( !failures ) { std::puts( "idList priority, ordering, aliasing, growth and compaction tests passed" ); }
	return failures ? 1 : 0;
}
