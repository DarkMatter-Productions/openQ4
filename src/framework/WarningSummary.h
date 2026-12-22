// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#ifndef OPENQ4_WARNING_SUMMARY_H
#define OPENQ4_WARNING_SUMMARY_H

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace openq4 {

// Owned by the main thread. Off-thread warnings reach it through the usual
// console queue. Retain the first 256 distinct messages and keep counting
// those messages even after the table fills.
class WarningSummary {
public:
	static constexpr size_t Capacity = 256;
	struct Entry {
		std::string message;
		uint64_t count;
	};

	void Record( const char *message ) {
		auto found = counts.find( message );
		if ( found != counts.end() ) {
			++found->second;
		} else if ( counts.size() < Capacity ) {
			counts.emplace( message, 1 );
		} else {
			++omitted;
		}
	}

	// Output can itself trigger a warning. Take a value snapshot before
	// calling the console or filesystem and leave the lookup table intact.
	template<class Less>
	std::vector<Entry> Sorted( Less less ) const {
		std::vector<Entry> entries;
		entries.reserve( counts.size() );
		for ( const auto &item : counts ) {
			entries.push_back( { item.first, item.second } );
		}
		std::sort( entries.begin(), entries.end(), less );
		return entries;
	}

	bool Empty() const { return counts.empty(); }
	uint64_t Omitted() const { return omitted; }
	void Clear() {
		counts.clear();
		omitted = 0;
	}

private:
	// Heterogeneous lookup avoids allocating a temporary string on repeats.
	struct Hash {
		using is_transparent = void;
		size_t operator()( std::string_view text ) const noexcept {
			return std::hash<std::string_view>{}( text );
		}
	};
	std::unordered_map<std::string, uint64_t, Hash, std::equal_to<>> counts;
	uint64_t omitted = 0;
};

} // namespace openq4

#endif
