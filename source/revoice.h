// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Revoicing MIDI chords (issue #53): a create_variations candidate that keeps the outer voices (the top line and the
// bass) and locked notes exactly as played and gives the inner voices new chord tones, close or open, within pitch
// limits and with as little movement as possible from chord to chord. Timing, velocity, length and channel of every
// note stay; only inner pitches change. The harmony is a list of readings (authored chord track, a reading the
// producer chose, or an estimate); an ambiguous estimate leaves its chords unchanged. No Cubase types.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "music_analysis.h"
#include "variations.h"

namespace CubaseMcp::Variations {

/** one harmony reading over [start, end) (beats from the part start) */
struct Reading
{
	double start = 0, end = 0;
	std::string name;           // "Am7/C"
	int root = -1, bass = -1;   // pitch classes; bass -1: not given
	std::vector<int> tones;     // intervals above the root: root, third, fifth, then seventh/sixth and extensions
	std::string source;         // "authored" (chord track), "chosen" (by the producer), "inferred" (estimate)
	bool ambiguous = false;     // an estimate with readings that fit nearly as well
	bool readable = true;       // an authored event that could not be decoded
	std::vector<std::string> alternatives;
	std::string estimate;       // for authored and chosen readings: the estimate where it differs
	double confidence = 1;
};

/** chord suffixes and their intervals above the root: root, third, fifth, then seventh/sixth and extensions */
inline const std::map<std::string, std::vector<int>>& chordTable ()
{
	static const std::map<std::string, std::vector<int>> table = {
	    {"", {0, 4, 7}},           {"maj", {0, 4, 7}},          {"M", {0, 4, 7}},           {"m", {0, 3, 7}},
	    {"min", {0, 3, 7}},        {"-", {0, 3, 7}},            {"dim", {0, 3, 6}},         {"aug", {0, 4, 8}},
	    {"+", {0, 4, 8}},          {"sus4", {0, 5, 7}},         {"sus", {0, 5, 7}},         {"sus2", {0, 2, 7}},
	    {"7", {0, 4, 7, 10}},      {"maj7", {0, 4, 7, 11}},     {"M7", {0, 4, 7, 11}},      {"m7", {0, 3, 7, 10}},
	    {"min7", {0, 3, 7, 10}},   {"-7", {0, 3, 7, 10}},       {"m7b5", {0, 3, 6, 10}},    {"ø", {0, 3, 6, 10}},
	    {"dim7", {0, 3, 6, 9}},    {"6", {0, 4, 7, 9}},         {"m6", {0, 3, 7, 9}},       {"9", {0, 4, 7, 10, 14}},
	    {"maj9", {0, 4, 7, 11, 14}}, {"m9", {0, 3, 7, 10, 14}}, {"add9", {0, 4, 7, 14}},    {"madd9", {0, 3, 7, 14}},
	    {"7sus4", {0, 5, 7, 10}},  {"mmaj7", {0, 3, 7, 11}},
	};
	return table;
}

/** "C", "Am7", "F#m7b5", "Bb/D", "C6", "Am7/C" (also min, maj7, M7, sus, add9, 9, ø, +) */
inline bool parseChord (const std::string& text, Reading& r)
{
	std::string s;
	for (char ch : text)
		if (!std::isspace ((unsigned char)ch))
			s += ch;
	auto pc = [] (const std::string& t, size_t& i) {
		static const int base[7] = {9, 11, 0, 2, 4, 5, 7}; // A..G
		if (i >= t.size ())
			return -1;
		char L = (char)std::toupper ((unsigned char)t[i]);
		if (L < 'A' || L > 'G')
			return -1;
		int v = base[L - 'A'];
		++i;
		while (i < t.size () && (t[i] == '#' || t[i] == 'b'))
			v += t[i++] == '#' ? 1 : -1;
		return ((v % 12) + 12) % 12;
	};
	size_t i = 0;
	int root = pc (s, i);
	if (root < 0)
		return false;
	std::string rest = s.substr (i), suffix = rest, bassText;
	if (auto slash = rest.find ('/'); slash != std::string::npos)
	{
		suffix = rest.substr (0, slash);
		bassText = rest.substr (slash + 1);
	}
	const auto& table = chordTable ();
	auto t = table.find (suffix);
	if (t == table.end ())
		return false;
	int bass = -1;
	if (!bassText.empty ())
	{
		size_t j = 0;
		bass = pc (bassText, j);
		if (bass < 0 || j != bassText.size ())
			return false;
	}
	r.root = root;
	r.bass = bass;
	r.tones = t->second;
	r.name = Music::pitchClassName (root) + suffix + (bass >= 0 && bass != root ? "/" + Music::pitchClassName (bass) : "");
	return true;
}

/** an estimate (Music::chordIn) as a reading; alternatives that fit nearly as well make it ambiguous */
inline Reading inferred (const Music::Chord& c, double start, double end)
{
	Reading r;
	r.start = start;
	r.end = end;
	r.source = "inferred";
	if (!c.known || !parseChord (c.name, r))
	{
		r.readable = false;
		r.name = c.known ? c.name : "";
		r.estimate = c.why;
		return r;
	}
	r.alternatives = c.alternatives;
	r.ambiguous = !c.alternatives.empty ();
	r.confidence = c.confidence;
	return r;
}

/** the readings a revoice uses: chosen and authored ones say where the estimate differs (estimate) */
inline std::vector<Reading> mergeReadings (std::vector<Reading> chosen, std::vector<Reading> authored, const std::vector<Reading>& inferredOnes)
{
	std::vector<Reading> out;
	for (auto* list : {&chosen, &authored})
		for (auto& r : *list)
		{
			for (auto& e : inferredOnes)
				if (e.start <= r.start + kEps && r.start < e.end - kEps && e.readable && !e.name.empty () && e.name != r.name)
					r.estimate = e.name;
			out.push_back (r);
		}
	out.insert (out.end (), inferredOnes.begin (), inferredOnes.end ());
	return out;
}

struct RevoiceSpec
{
	std::string voicing = "close"; // close: the moved voices within an octave below the top; open: spread wider
	bool keepTop = true, keepBass = true;
	int low = 0, high = 127;       // where moved voices may go
};

namespace detail {

inline int toneWeight (size_t index) // what a voicing must not leave out: third, seventh/sixth, root, extension, fifth
{
	static const int w[] = {6, 10, 2, 8, 4};
	return index < 5 ? w[index] : 3;
}

struct Choice
{
	std::vector<int> pitches;
	double score = 1e18;
};

/** the best k pitches out of 'cand' for the free voices; fixed: the pitches that stay (outer voices, locked) */
inline Choice choose (const std::vector<int>& cand, size_t k, const std::vector<int>& fixed, const Reading& rd, const RevoiceSpec& sp,
                      const std::vector<int>& ref, const std::vector<int>& original, int ceilingPitch)
{
	Choice best;
	std::vector<int> pick;
	std::function<void (size_t)> rec = [&] (size_t from) {
		if (pick.size () == k)
		{
			std::vector<int> all = fixed;
			all.insert (all.end (), pick.begin (), pick.end ());
			std::sort (all.begin (), all.end ());
			std::map<int, int> count;
			for (int p : all)
				++count[p % 12];
			double s = 0;
			for (size_t i = 0; i < rd.tones.size (); ++i) // missing chord tones
				if (!count.count ((rd.root + rd.tones[i]) % 12))
					s += toneWeight (i);
			for (auto& [pc, n] : count) // doublings
				if (n > 1)
					s += 2.0 * (n - 1);
			// the voices above the bass: close keeps them within an octave below the top, open spreads them
			std::vector<int> upper (pick.begin (), pick.end ());
			if (ceilingPitch >= 0)
				upper.push_back (ceilingPitch);
			std::sort (upper.begin (), upper.end ());
			int span = upper.empty () ? 0 : upper.back () - upper.front ();
			if (sp.voicing == "open")
				s += span <= 12 && upper.size () > 2 ? (13 - span) * 0.8 : 0;
			else
				s += span > 12 ? (span - 12) * 1.0 : 0;
			for (size_t i = 1; i < all.size (); ++i)
			{
				int iv = all[i] - all[i - 1];
				if (iv == 1)
					s += 3; // a semitone cluster
				else if (iv == 2 && sp.voicing == "open")
					s += 1;
				if (all[i - 1] < 52 && iv < 7)
					s += 2; // close intervals low down get muddy (below E2)
			}
			std::vector<int> sorted = pick;
			std::sort (sorted.begin (), sorted.end ());
			double move = 0, orig = 0;
			for (size_t i = 0; i < sorted.size (); ++i)
			{
				move += std::abs (sorted[i] - (i < ref.size () ? ref[i] : ref.empty () ? sorted[i] : ref.back ()));
				orig += std::abs (sorted[i] - (i < original.size () ? original[i] : original.back ()));
			}
			s += 0.15 * move + 0.01 * orig;
			if (s < best.score - 1e-9)
				best = {sorted, s};
			return;
		}
		for (size_t i = from; i < cand.size (); ++i)
		{
			pick.push_back (cand[i]);
			rec (i + 1);
			pick.pop_back ();
		}
	};
	rec (0);
	return best;
}

} // namespace detail

/** the reading at a position: chosen before authored before inferred */
inline const Reading* readingAt (const std::vector<Reading>& rs, double pos)
{
	const Reading* best = nullptr;
	auto rank = [] (const Reading& r) { return r.source == "chosen" ? 3 : r.source == "authored" ? 2 : 1; };
	for (auto& r : rs)
		if (r.start <= pos + kEps && pos < r.end - kEps && (!best || rank (r) > rank (*best)))
			best = &r;
	return best;
}

/** The revoiced candidate. 'detail' explains each bar: the reading and where it came from, moved voices, retained
 *  outer voices, unsatisfied constraints and chords left as they are (with why). */
inline Candidate revoice (const RevoiceSpec& sp, const std::vector<Note>& src, const std::vector<Bar>& bars, const Constraints& c,
                          const std::vector<Reading>& readings, const std::function<std::string (double)>& pos)
{
	using nlohmann::json;
	Candidate out;
	out.notes = src;
	if (sp.voicing != "close" && sp.voicing != "open")
	{
		out.refused.push_back ("voicing is 'close' or 'open'");
		return out;
	}
	if (sp.low > sp.high)
	{
		out.refused.push_back ("range: low " + pitchLabel (sp.low) + " is above high " + pitchLabel (sp.high));
		return out;
	}
	auto locked = lockedNotes (src, bars, c);
	auto gs = groups (src);
	std::map<double, json> perBar; // bar start -> {bar, chords: [...]}
	int movedVoices = 0, revoiced = 0, unchanged = 0, unsatisfied = 0, retainedTop = 0, retainedBass = 0;
	std::vector<int> prevFree; // the last revoiced chord's moved voices: the next one moves as little as it can from there
	for (auto& g : gs)
	{
		if (g.size () < 2)
			continue; // a single note: a line, not a chord
		const double t = src[g.front ()].start;
		const Bar* bar = barAt (bars, t);
		json row = {{"pos", pos (t)}};
		auto finish = [&] (json r) {
			double key = bar ? bar->start : 0;
			if (!perBar.count (key))
				perBar[key] = {{"bar", pos (key)}, {"chords", json::array ()}};
			perBar[key]["chords"].push_back (r);
		};
		// everything sounding at t: this onset's notes and notes held from before
		std::vector<size_t> sounding (g.begin (), g.end ());
		for (size_t i = 0; i < src.size (); ++i)
			if (src[i].start < t - kEps && src[i].start + src[i].length > t + kEps)
				sounding.push_back (i);
		size_t top = sounding.front (), bot = sounding.front ();
		for (size_t i : sounding)
		{
			if (src[i].pitch > src[top].pitch)
				top = i;
			if (src[i].pitch < src[bot].pitch)
				bot = i;
		}
		const Reading* rd = readingAt (readings, t);
		if (!rd || !rd->readable || rd->tones.empty ())
		{
			row["unchanged"] = !rd ? "no chord reading here" : rd->source == "authored" ? "the chord track's chord here could not be read: choose a reading"
			                                                                           : "no chord could be estimated here: " + rd->estimate;
			++unchanged;
			finish (row);
			prevFree.clear ();
			continue;
		}
		row["chord"] = rd->name;
		row["source"] = rd->source;
		if (!rd->estimate.empty ())
			row["estimate"] = rd->estimate;
		if (rd->ambiguous && rd->source == "inferred")
		{
			json alts = json::array ({rd->name});
			for (auto& a : rd->alternatives)
				alts.push_back (a);
			row["unchanged"] = "ambiguous: the notes fit several readings; choose one (chords) to revoice here";
			row["readings"] = alts;
			++unchanged;
			finish (row);
			prevFree.clear ();
			continue;
		}
		std::set<size_t> member (g.begin (), g.end ());
		std::vector<size_t> fixedIdx, freeIdx;
		for (size_t i : g)
		{
			bool fixed = locked.count (i) || (sp.keepTop && i == top) || (sp.keepBass && i == bot);
			(fixed ? fixedIdx : freeIdx).push_back (i);
		}
		std::vector<int> fixedP;
		for (size_t i : sounding)
			if (!member.count (i) || std::find (fixedIdx.begin (), fixedIdx.end (), i) != fixedIdx.end ())
				fixedP.push_back (src[i].pitch);
		json kept = json::array ();
		if (sp.keepTop)
		{
			kept.push_back (pitchLabel (src[top].pitch) + (member.count (top) ? " (top)" : " (top, held from before)"));
			retainedTop += member.count (top) ? 1 : 0;
		}
		if (sp.keepBass && bot != top)
		{
			kept.push_back (pitchLabel (src[bot].pitch) + (member.count (bot) ? " (bass)" : " (bass, held from before)"));
			retainedBass += member.count (bot) ? 1 : 0;
		}
		row["kept"] = kept;
		if (freeIdx.empty ())
		{
			row["unchanged"] = "every note of this chord is an outer voice or locked";
			++unchanged;
			finish (row);
			continue;
		}
		// the room for the moved voices: between the kept outer voices, within the range
		int ceil = sp.keepTop ? src[top].pitch : (member.count (top) ? 128 : src[top].pitch);
		int floor = sp.keepBass ? src[bot].pitch : (member.count (bot) ? -1 : src[bot].pitch);
		int lo = std::max ({floor + 1, sp.low, c.low}), hi = std::min ({ceil - 1, sp.high, c.high});
		std::set<int> tonePcs;
		for (int iv : rd->tones)
			tonePcs.insert ((rd->root + iv) % 12);
		std::vector<int> cand;
		for (int p = std::max (lo, 0); p <= std::min (hi, 127); ++p)
			if (tonePcs.count (p % 12) && std::find (fixedP.begin (), fixedP.end (), p) == fixedP.end ())
				cand.push_back (p);
		std::vector<int> original;
		for (size_t i : freeIdx)
			original.push_back (src[i].pitch);
		std::sort (original.begin (), original.end ());
		if (cand.size () < freeIdx.size ())
		{
			row["unchanged"] = "unsatisfied: no room for " + std::to_string (freeIdx.size ()) + " voice(s) of " + rd->name + " between " +
			                   (lo <= hi ? pitchLabel (lo) + " and " + pitchLabel (hi) : std::string ("the limits (none left)")) +
			                   " (outer voices and range)";
			++unsatisfied;
			++unchanged;
			finish (row);
			prevFree.clear ();
			continue;
		}
		if (cand.size () > 16)
		{ // the nearest to the voices as played: enough choice, a bounded search
			double mid = 0;
			for (int p : original)
				mid += p;
			mid /= original.size ();
			std::stable_sort (cand.begin (), cand.end (), [&] (int a, int b) { return std::fabs (a - mid) < std::fabs (b - mid); });
			cand.resize (16);
			std::sort (cand.begin (), cand.end ());
		}
		auto best = detail::choose (cand, freeIdx.size (), fixedP, *rd, sp, prevFree.empty () ? original : prevFree, original,
		                            sp.keepTop ? src[top].pitch : -1);
		// assign the new pitches to the free notes in pitch order: the lowest stays the lowest
		std::vector<size_t> order = freeIdx;
		std::sort (order.begin (), order.end (), [&] (size_t a, size_t b) { return src[a].pitch < src[b].pitch; });
		json moved = json::array ();
		for (size_t j = 0; j < order.size (); ++j)
		{
			int np = best.pitches[j];
			if (np != src[order[j]].pitch)
			{
				moved.push_back ({{"from", pitchLabel (src[order[j]].pitch)}, {"to", pitchLabel (np)}});
				++movedVoices;
			}
			out.notes[order[j]].pitch = np;
		}
		// what the voicing could not cover
		std::set<int> have;
		for (int p : fixedP)
			have.insert (p % 12);
		for (int p : best.pitches)
			have.insert (p % 12);
		json missing = json::array ();
		for (size_t i = 0; i < rd->tones.size (); ++i)
			if (!have.count ((rd->root + rd->tones[i]) % 12) && i != 2)
				missing.push_back (Music::pitchClassName ((rd->root + rd->tones[i]) % 12));
		if (!missing.empty ())
		{
			row["unsatisfied"] = json::array ({"not every chord tone fits between the outer voices: missing " + missing.dump ()});
			++unsatisfied;
		}
		row["moved"] = moved;
		if (moved.empty ())
			row["note"] = "the voicing as played already fits best";
		else
			++revoiced;
		prevFree = best.pitches;
		finish (row);
	}
	json barsOut = json::array ();
	for (auto& [k, v] : perBar)
		barsOut.push_back (v);
	out.detail = {{"chords_revoiced", revoiced},
	              {"chords_unchanged", unchanged},
	              {"voices_moved", movedVoices},
	              {"unsatisfied", unsatisfied},
	              {"retained", {{"top_notes", retainedTop}, {"bass_notes", retainedBass}, {"locked_notes", locked.size ()}}},
	              {"bars", barsOut}};
	if (revoiced == 0)
		out.notes_.push_back ("no chord was revoiced: see detail.bars for why");
	return out;
}

} // namespace CubaseMcp::Variations
