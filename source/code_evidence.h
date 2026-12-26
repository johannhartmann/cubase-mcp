// SPDX-License-Identifier: Apache-2.0
// Portable matching used by the Windows adapter and its simulated-update tests.
// Build identity is deliberately not an input. Addresses belong to the supplied image.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace CubaseMcp::CodeEvidence {
struct Pattern
{
	std::vector<uint8_t> bytes, mask;
	bool valid () const { return !bytes.empty () && bytes.size () == mask.size (); }
	/** False for a lone A64 jump: only its opcode is left, and any other jump has that too. */
	bool distinctive () const { return std::find (mask.begin (), mask.end (), uint8_t (255)) != mask.end (); }
	bool matches (const uint8_t* data, size_t size) const
	{
		if (!valid () || !data || size < bytes.size ()) return false;
		for (size_t i = 0; i < bytes.size (); ++i)
			if ((data[i] & mask[i]) != (bytes[i] & mask[i])) return false;
		return true;
	}
};
struct Range { const uint8_t* data; size_t size; uintptr_t address; };
struct Match
{
	enum State { Missing, Unique, Ambiguous } state = Missing;
	uintptr_t address = 0;
};

/** align: 1 for x64; 4 for A64, whose instructions start at multiples of 4 */
inline Match locate (const std::vector<Range>& ranges, const Pattern& pattern,
                     const std::function<bool (uintptr_t)>& accept = {}, size_t align = 1)
{
	if (!pattern.valid () || !align) return {};
	// An exact byte run is a fast prefilter; every remaining masked byte is checked.
	size_t anchor = 0, length = 0;
	for (size_t i = 0; i < pattern.mask.size ();)
	{
		if (pattern.mask[i] != 255) { ++i; continue; }
		size_t begin = i;
		while (i < pattern.mask.size () && pattern.mask[i] == 255) ++i;
		if (i - begin > length) { anchor = begin; length = i - begin; }
	}
	if (!length) return {};
	Match result;
	for (const auto& range : ranges)
	{
		if (!range.data || range.size < pattern.bytes.size ()) continue;
		const uint8_t* end = range.data + range.size;
		const uint8_t* at = range.data;
		while ((at = std::search (at, end, pattern.bytes.data () + anchor,
		                         pattern.bytes.data () + anchor + length)) != end)
		{
			size_t position = size_t (at - range.data);
			if (position >= anchor && (range.address + position - anchor) % align == 0 && range.size - (position - anchor) >= pattern.bytes.size () &&
			    pattern.matches (at - anchor, range.size - (position - anchor)))
			{
				uintptr_t found = range.address + position - anchor;
				if (accept && !accept (found)) { ++at; continue; }
				if (result.state == Match::Unique && result.address != found) return {Match::Ambiguous, 0};
				result = {Match::Unique, found};
			}
			++at;
		}
	}
	return result;
}

inline std::optional<int64_t> integer (const uint8_t* data, size_t size, size_t at, size_t width, bool sign)
{
	if (!width || width > 8 || at > size || width > size - at) return {};
	uint64_t value = 0;
	for (size_t i = 0; i < width; ++i) value |= uint64_t (data[at + i]) << (8 * i);
	if (sign && width < 8 && (value & (uint64_t (1) << (width * 8 - 1))))
		value |= (~uint64_t (0)) << (width * 8);
	return static_cast<int64_t> (value);
}

struct Anchor { int delta; Pattern pattern; };
using At = std::function<bool (int, const Pattern&)>;

/** A unique body, or a body positioned by two independently unique neighbours. A lone jump always needs these.
 *  No preference for the old slot when the evidence is ambiguous. */
inline std::optional<int> method (int original, const Pattern& body, const std::vector<Anchor>& anchors,
                                  const At& matches, int window = 24)
{
	if (original < 0 || !body.valid ()) return {};
	int first = std::max (0, original - window), last = original + window;
	std::vector<int> candidates;
	for (int slot = first; slot <= last; ++slot) if (matches (slot, body)) candidates.push_back (slot);
	if (candidates.size () == 1 && body.distinctive ()) return candidates.front ();
	if (candidates.empty () || anchors.size () < 2) return {};
	std::optional<int> predicted;
	int agreeing = 0;
	for (const auto& anchor : anchors)
	{
		std::vector<int> found;
		for (int slot = std::max (0, original + anchor.delta - window);
		     slot <= original + anchor.delta + window; ++slot)
			if (matches (slot, anchor.pattern)) found.push_back (slot - anchor.delta);
		if (found.size () != 1) continue;
		if (predicted && *predicted != found.front ()) return {};
		predicted = found.front ();
		++agreeing;
	}
	if (agreeing >= 2 && predicted && std::find (candidates.begin (), candidates.end (), *predicted) != candidates.end ())
		return predicted;
	return {};
}
} // namespace CubaseMcp::CodeEvidence
