// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Which notes a call means: pure logic, no Cubase (tested in tests/unit_test.cpp).
#pragma once
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp::NoteSelection {

/** An explicit list of note ids, or none. An empty list given on purpose selects nothing: it never means "all". */
struct Filter
{
	bool given = false;
	std::set<std::string> ids;
};

struct Note
{
	std::string id;
	double start = 0; // beats
	int pitch = 0;
};

struct Result
{
	std::vector<size_t> selected; // indexes into the notes, in their order
	std::vector<std::string> missing; // ids of the filter not found among the notes in range (stale or elsewhere)
};

/** Notes in [fromB, toB) with one of 'pitches' (empty: any) and, if the filter was given, with one of its ids.
 *  Throws if the filter was given but empty, or if any of its ids is not among the notes that pass range and pitch:
 *  a selection never silently grows to the whole track and never quietly shrinks. */
inline Result select (const std::vector<Note>& notes, const Filter& f, double fromB, double toB, const std::set<int>& pitches)
{
	if (f.given && f.ids.empty ())
		throw std::runtime_error ("notes: [] selects no notes (leave 'notes' out for all notes of the track or range)");
	Result r;
	std::set<std::string> found;
	for (size_t i = 0; i < notes.size (); ++i)
	{
		const Note& n = notes[i];
		if (n.start < fromB - 1e-9 || n.start >= toB - 1e-9 || (!pitches.empty () && !pitches.count (n.pitch)))
			continue;
		if (f.given && !f.ids.count (n.id))
			continue;
		r.selected.push_back (i);
		found.insert (n.id);
	}
	for (auto& id : f.ids)
		if (!found.count (id))
			r.missing.push_back (id);
	if (!r.missing.empty ())
		throw std::runtime_error (std::to_string (r.missing.size ()) + " of the " + std::to_string (f.ids.size ()) +
		                          " given notes are not on this track (or not in the range or pitches) any more, e.g. " +
		                          r.missing.front () + ". Nothing was changed; read get_selection or get_notes again.");
	return r;
}

/** A track reference resolved against the tracks (id, exact name or 1-based index). A name two tracks share is
 *  ambiguous and refused, naming their ids. Returns the index into 'ids'. */
inline size_t track (const std::vector<std::string>& ids, const std::vector<std::string>& names, const std::vector<long>& indexes,
                     const std::string& refString, bool refIsString, long refIndex, bool refIsIndex, const std::string& refShown)
{
	std::vector<size_t> byName;
	for (size_t i = 0; i < ids.size (); ++i)
	{
		if (refIsString && ids[i] == refString)
			return i;
		if (refIsIndex && indexes[i] == refIndex)
			return i;
		if (refIsString && names[i] == refString)
			byName.push_back (i);
	}
	if (byName.size () == 1)
		return byName[0];
	if (byName.size () > 1)
	{
		std::string list;
		for (size_t i : byName)
			list += (list.empty () ? "" : ", ") + ids[i];
		throw std::runtime_error (std::to_string (byName.size ()) + " tracks are named " + refShown + " (" + list + "): give the track's id");
	}
	throw std::runtime_error ("unknown track " + refShown);
}

} // namespace CubaseMcp::NoteSelection
