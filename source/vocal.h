// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The words of a sung line, without Cubase (tested in tests/unit_test.cpp): lyrics into syllables, one per note.
#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace CubaseMcp::Vocal {

struct Note
{
	double start = 0, length = 0; // beats from the project start
	int pitch = 60;
	std::string lyric;
	int velocity = 100;
};

/** Syllables of a lyric: words split at spaces, a word split at hyphens ("ne-ver"); a lone "-" holds the
    previous syllable over the next note (a melisma). A syllable whose word goes on keeps its hyphen ("ne-", "ver"), as
    write_notes takes it, so the singer knows the whole word. Empty parts are dropped. */
inline std::vector<std::string> syllables (const std::string& lyrics)
{
	std::vector<std::string> out;
	std::string word;
	auto flushWord = [&] {
		if (word.empty ())
			return;
		if (word == "-")
		{
			out.push_back ("-");
			word.clear ();
			return;
		}
		std::vector<std::string> parts (1);
		for (char c : word)
			if (c != '-')
				parts.back () += c;
			else if (!parts.back ().empty ())
				parts.emplace_back ();
		if (parts.back ().empty ())
			parts.pop_back ();
		for (size_t i = 0; i < parts.size (); ++i)
			out.push_back (parts[i] + (i + 1 < parts.size () ? "-" : ""));
		word.clear ();
	};
	for (char c : lyrics)
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || c == '.' || c == ';' || c == '!' || c == '?')
			flushWord ();
		else
			word += c;
	flushWord ();
	return out;
}

/** A held syllable ("-") goes on without a break: the note before is held up to it. Notes sorted by start; returns how
    many were made longer. */
inline int holdSyllables (std::vector<Note>& notes)
{
	int held = 0;
	for (size_t i = 1; i < notes.size (); ++i)
		if (notes[i].lyric == "-" && notes[i].start > notes[i - 1].start + notes[i - 1].length)
		{
			notes[i - 1].length = notes[i].start - notes[i - 1].start;
			++held;
		}
	return held;
}

/** One voice: no two notes at the same time. Returns the index of the first note that overlaps its
    predecessor (notes sorted by start), or -1. */
inline int firstOverlap (const std::vector<Note>& notes, double tolerance = 1.0 / 64)
{
	for (size_t i = 1; i < notes.size (); ++i)
		if (notes[i].start < notes[i - 1].start + notes[i - 1].length - tolerance)
			return (int)i;
	return -1;
}

} // namespace CubaseMcp::Vocal
