// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#ifndef OPENQ4_WARNING_SUMMARY_H
#define OPENQ4_WARNING_SUMMARY_H

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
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
	struct TopEntryView {
		const char *message;
		uint64_t count;
	};
	struct Snapshot {
		size_t distinctCount = 0;
		size_t matchedCount = 0;
		uint64_t totalOccurrences = 0;
		uint64_t matchedOccurrences = 0;
		uint64_t omittedCount = 0;
		size_t topCount = 0;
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

	// Allocation-free snapshot for developer profiler overlays (TOOL-06 / CORE-17).
	// Populates up to maxTop entries sorted by highest occurrence count (tie-broken
	// lexicographically), applying an optional case-insensitive substring filter.
	Snapshot CaptureSnapshot( const char *filter, TopEntryView *outTop, size_t maxTop ) const {
		Snapshot snap;
		snap.distinctCount = counts.size();
		snap.omittedCount = omitted;

		const std::string_view filterView( filter != nullptr ? filter : "" );
		const size_t filterLen = filterView.size();
		auto matchesFilter = [&]( const std::string &text ) -> bool {
			if ( filterLen == 0 ) {
				return true;
			}
			if ( filterLen > text.size() ) {
				return false;
			}
			const size_t limit = text.size() - filterLen;
			for ( size_t i = 0; i <= limit; ++i ) {
				bool eq = true;
				for ( size_t j = 0; j < filterLen; ++j ) {
					const unsigned char a = static_cast<unsigned char>( text[ i + j ] );
					const unsigned char b = static_cast<unsigned char>( filter[ j ] );
					if ( std::tolower( a ) != std::tolower( b ) ) {
						eq = false;
						break;
					}
				}
				if ( eq ) {
					return true;
				}
			}
			return false;
		};

		for ( const auto &item : counts ) {
			snap.totalOccurrences += item.second;
			if ( !matchesFilter( item.first ) ) {
				continue;
			}
			snap.matchedCount++;
			snap.matchedOccurrences += item.second;
			if ( outTop == nullptr || maxTop == 0 ) {
				continue;
			}

			size_t insertPos = snap.topCount;
			while ( insertPos > 0 ) {
				const TopEntryView &prev = outTop[ insertPos - 1 ];
				const std::string_view prevMsg( prev.message != nullptr ? prev.message : "" );
				const bool better = ( item.second > prev.count ) ||
					( item.second == prev.count && std::string_view( item.first ) < prevMsg );
				if ( !better ) {
					break;
				}
				if ( insertPos < maxTop ) {
					outTop[ insertPos ] = prev;
				}
				--insertPos;
			}
			if ( insertPos < maxTop ) {
				outTop[ insertPos ].message = item.first.c_str();
				outTop[ insertPos ].count = item.second;
				if ( snap.topCount < maxTop ) {
					snap.topCount++;
				}
			}
		}
		return snap;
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
