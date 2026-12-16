// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Variations of one MIDI part (issue #49): repeatable transformations (sparse, anticipate, dynamics) and candidates a
// client writes itself, checked against locks and limits, with a compact musical diff. No Cubase types: the tool
// reads the part and its bars, this computes; the portable tests run it on any platform.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "nlohmann/json.hpp"

namespace CubaseMcp::Variations {

struct Note
{
	std::string id; // the source note's id (kept by the transformations; empty for a note a client wrote)
	int pitch = 60;
	double start = 0, length = 1; // beats (quarter notes) from the part start
	int velocity = 100, channel = 1;
};

/** a bar of the part: start and length in beats from the part start, the beat unit (1 for x/4, 0.5 for x/8) */
struct Bar
{
	double start, length, beat;
};

struct Constraints
{
	bool lockFirstOfBar = false; // the first note(s) of every bar
	bool lockDownbeats = false;  // notes on the first beat of a bar
	std::set<std::string> lockIds;
	std::vector<double> lockPositions; // beats from the part start: notes starting there
	int low = 0, high = 127;           // register
	double minLength = 0, maxLength = 1e9;
	double partLength = 0; // notes must start in [0, partLength)
};

struct Spec
{
	std::string kind;          // original, sparse, anticipate, dynamics, notes
	double amount = 0.5;       // 0..1
	uint64_t seed = 1;         // the same seed gives the same result
	double step = 0.5;         // anticipate: how much earlier (beats); sparse: the space kept around focus notes
	std::set<int> focus;       // sparse: pitches to make space around (a snare); never removed themselves
	std::vector<Note> notes;   // kind notes: the candidate as the client wrote it
};

struct Candidate
{
	std::vector<Note> notes;
	std::vector<std::string> refused; // why it cannot be used (empty: usable)
	std::vector<std::string> notes_;  // remarks that do not refuse it
	nlohmann::json detail;            // what a kind explains on top of the diff (revoice: per bar; combine: sources, joins)
};

constexpr double kEps = 1e-4;

inline uint64_t mix (uint64_t x)
{ // splitmix64: the same seed gives the same sequence everywhere
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

struct Rng
{
	uint64_t s;
	double next () { return (s = mix (s)) / 18446744073709551616.0; }
};

inline uint64_t fnv (const std::string& s)
{
	uint64_t h = 1469598103934665603ULL;
	for (unsigned char c : s)
		h = (h ^ c) * 1099511628211ULL;
	return h;
}

inline std::string hex (uint64_t h, int digits = 12)
{
	static const char* d = "0123456789abcdef";
	std::string out;
	for (int i = digits - 1; i >= 0; --i)
		out += d[(h >> (4 * i)) & 15];
	return out;
}

/** a pitch as Cubase names it: 60 = C3 */
inline std::string pitchLabel (int p)
{
	static const char* n[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
	return n[((p % 12) + 12) % 12] + std::to_string (p / 12 - 2);
}

inline long ticks (double beats) { return std::lround (beats * 480); } // Cubase's resolution: 480 per quarter

/** the bar a position falls in (the last bar when after all of them) */
inline const Bar* barAt (const std::vector<Bar>& bars, double pos)
{
	const Bar* found = bars.empty () ? nullptr : &bars.front ();
	for (auto& b : bars)
		if (b.start <= pos + kEps)
			found = &b;
	return found;
}

/** how strong a position is: 4 bar start, 3 beat, 2 half beat, 1 quarter beat, 0 anything else */
inline int weight (const std::vector<Bar>& bars, double pos)
{
	const Bar* b = barAt (bars, pos);
	if (!b)
		return 0;
	double rel = pos - b->start;
	auto on = [&] (double unit) {
		double q = rel / unit;
		return std::fabs (q - std::round (q)) * unit < kEps;
	};
	if (std::fabs (rel) < kEps)
		return 4;
	if (on (b->beat))
		return 3;
	if (on (b->beat / 2))
		return 2;
	if (on (b->beat / 4))
		return 1;
	return 0;
}

/** onset groups: indexes of notes that start together, in time order */
inline std::vector<std::vector<size_t>> groups (const std::vector<Note>& n)
{
	std::vector<size_t> order (n.size ());
	for (size_t i = 0; i < n.size (); ++i)
		order[i] = i;
	std::stable_sort (order.begin (), order.end (), [&] (size_t a, size_t b) { return n[a].start < n[b].start; });
	std::vector<std::vector<size_t>> out;
	for (size_t i : order)
		if (!out.empty () && std::fabs (n[out.back ().front ()].start - n[i].start) < kEps)
			out.back ().push_back (i);
		else
			out.push_back ({i});
	return out;
}

/** the source notes the constraints lock */
inline std::set<size_t> lockedNotes (const std::vector<Note>& src, const std::vector<Bar>& bars, const Constraints& c)
{
	std::set<size_t> out;
	std::map<const Bar*, double> first;
	for (auto& n : src)
		if (auto b = barAt (bars, n.start))
			if (!first.count (b) || n.start < first[b])
				first[b] = n.start;
	for (size_t i = 0; i < src.size (); ++i)
	{
		const Bar* b = barAt (bars, src[i].start);
		bool l = c.lockIds.count (src[i].id) > 0;
		l = l || (c.lockFirstOfBar && b && std::fabs (first[b] - src[i].start) < kEps);
		l = l || (c.lockDownbeats && weight (bars, src[i].start) == 4);
		for (double p : c.lockPositions)
			l = l || std::fabs (p - src[i].start) < kEps;
		if (l)
			out.insert (i);
	}
	return out;
}

/** constraints that cannot be met with this source (the request is refused before any candidate is made) */
inline std::vector<std::string> impossible (const std::vector<Note>& src, const std::vector<Bar>& bars, const Constraints& c,
                                            const std::function<std::string (double)>& pos)
{
	std::vector<std::string> out;
	if (c.low > c.high)
		out.push_back ("register: low " + std::to_string (c.low) + " is above high " + std::to_string (c.high));
	if (c.minLength > c.maxLength)
		out.push_back ("min_length is longer than max_length");
	std::set<std::string> ids;
	for (auto& n : src)
		ids.insert (n.id);
	for (auto& id : c.lockIds)
		if (!ids.count (id))
			out.push_back ("lock: note " + id + " is not in this part (stale or another part's note)");
	for (double p : c.lockPositions)
	{
		bool any = false;
		for (auto& n : src)
			any = any || std::fabs (n.start - p) < kEps;
		if (!any)
			out.push_back ("lock: no note starts at " + pos (p));
		if (p < -kEps || p >= c.partLength - kEps)
			out.push_back ("lock: " + pos (p) + " is outside the part");
	}
	for (size_t i : lockedNotes (src, bars, c))
	{
		auto& n = src[i];
		if (n.pitch < c.low || n.pitch > c.high)
			out.push_back ("a locked note (" + n.id + " at " + pos (n.start) + ", pitch " + std::to_string (n.pitch) + ") is outside the register");
		if (n.length < c.minLength - kEps || n.length > c.maxLength + kEps)
			out.push_back ("a locked note (" + n.id + " at " + pos (n.start) + ") is outside min_length/max_length");
	}
	return out;
}

/** a candidate against the constraints: notes outside the part, the register or the lengths refuse it, and so does
 *  a locked note that is missing or changed */
inline void check (Candidate& cand, const std::vector<Note>& src, const std::vector<Bar>& bars, const Constraints& c,
                   const std::function<std::string (double)>& pos)
{
	int outside = 0, reg = 0, len = 0;
	for (auto& n : cand.notes)
	{
		if (n.start < -kEps || n.start >= c.partLength - kEps)
			++outside;
		if (n.pitch < c.low || n.pitch > c.high || n.pitch < 0 || n.pitch > 127)
			++reg;
		if (n.length <= 0 || n.length < c.minLength - kEps || n.length > c.maxLength + kEps)
			++len;
		if (n.velocity < 1 || n.velocity > 127 || n.channel < 1 || n.channel > 16)
			cand.refused.push_back ("a note has velocity " + std::to_string (n.velocity) + " or channel " + std::to_string (n.channel) + " (1-127, 1-16)");
	}
	if (outside)
		cand.refused.push_back (std::to_string (outside) + " note(s) start outside the part");
	if (reg)
		cand.refused.push_back (std::to_string (reg) + " note(s) outside the register " + std::to_string (c.low) + "-" + std::to_string (c.high));
	if (len)
		cand.refused.push_back (std::to_string (len) + " note(s) shorter or longer than allowed");
	for (size_t i : lockedNotes (src, bars, c))
	{
		auto& l = src[i];
		bool kept = false;
		for (auto& n : cand.notes)
			kept = kept || (n.pitch == l.pitch && n.channel == l.channel && std::fabs (n.start - l.start) < kEps &&
			                std::fabs (n.length - l.length) < kEps && n.velocity == l.velocity);
		if (!kept)
			cand.refused.push_back ("the locked note at " + pos (l.start) + " (pitch " + std::to_string (l.pitch) + ") is missing or changed");
	}
}

inline Candidate transform (const Spec& s, const std::vector<Note>& src, const std::vector<Bar>& bars, const Constraints& c)
{
	Candidate out;
	out.notes = src;
	auto locked = lockedNotes (src, bars, c);
	auto gs = groups (src);
	auto isLocked = [&] (const std::vector<size_t>& g) {
		for (size_t i : g)
			if (locked.count (i))
				return true;
		return false;
	};
	Rng rng {mix (s.seed ^ fnv (s.kind))};
	const double amount = std::clamp (s.amount, 0.0, 1.0);
	if (s.kind == "original")
		return out;
	if (s.kind == "notes")
	{
		out.notes = s.notes;
		return out;
	}
	if (s.kind == "sparse")
	{ // leave out the weakest onsets first; around the focus pitches first of all
		std::vector<double> focus;
		for (auto& n : src)
			if (s.focus.count (n.pitch))
				focus.push_back (n.start);
		std::vector<std::pair<double, size_t>> cand;
		for (size_t gi = 0; gi < gs.size (); ++gi)
		{
			bool hasFocus = false;
			for (size_t i : gs[gi])
				hasFocus = hasFocus || s.focus.count (src[i].pitch);
			if (isLocked (gs[gi]) || hasFocus)
				continue;
			double st = src[gs[gi].front ()].start, near = 0;
			for (double f : focus)
				if (std::fabs (f - st) <= s.step + kEps)
					near = 3;
			cand.push_back ({(4 - weight (bars, st)) + near + rng.next () * 1.5, gi});
		}
		std::sort (cand.begin (), cand.end (), [] (auto& a, auto& b) { return a.first > b.first; });
		size_t k = (size_t)std::lround (amount * cand.size ());
		if (!s.focus.empty () && focus.empty ())
			out.notes_.push_back ("none of the focus pitches plays in this part: the sparse version ignores them");
		std::set<size_t> drop;
		for (size_t j = 0; j < k; ++j)
			for (size_t i : gs[cand[j].second])
				drop.insert (i);
		std::vector<Note> kept;
		for (size_t i = 0; i < src.size (); ++i)
			if (!drop.count (i))
				kept.push_back (src[i]);
		out.notes = kept;
		if (cand.empty ())
			out.notes_.push_back ("every onset is locked or a focus note: nothing could be left out");
		return out;
	}
	if (s.kind == "anticipate")
	{ // move onsets on a beat (bar starts and chord changes first) earlier by 'step', keeping where they end
		if (s.step <= 0)
		{
			out.refused.push_back ("step must be more than 0 beats");
			return out;
		}
		std::vector<std::pair<double, size_t>> cand;
		std::set<int> prev;
		for (size_t gi = 0; gi < gs.size (); ++gi)
		{
			std::set<int> pitches;
			for (size_t i : gs[gi])
				pitches.insert (src[i].pitch);
			double st = src[gs[gi].front ()].start;
			int w = weight (bars, st);
			bool change = gi > 0 && pitches != prev;
			prev = pitches;
			if (isLocked (gs[gi]) || w < 3 || st - s.step < -kEps)
				continue;
			cand.push_back ({w + (change ? 2 : 0) + rng.next () * 0.5, gi});
		}
		std::sort (cand.begin (), cand.end (), [] (auto& a, auto& b) { return a.first > b.first; });
		size_t k = (size_t)std::lround (amount * cand.size ());
		std::vector<size_t> chosen; // the strongest k, then in time order: a note shortened for a later one stays shortened
		for (size_t j = 0; j < k; ++j)
			chosen.push_back (cand[j].second);
		std::sort (chosen.begin (), chosen.end ());
		int skipped = 0;
		for (size_t gi : chosen)
		{
			double st = src[gs[gi].front ()].start, to = st - s.step;
			// not onto or before the onset before it: the order of the onsets stays
			bool ok = gi == 0 || out.notes[gs[gi - 1].front ()].start < to - kEps;
			if (!ok)
			{
				++skipped;
				continue;
			}
			for (size_t i : gs[gi])
			{
				out.notes[i].start = to;
				out.notes[i].length = std::min (out.notes[i].length + s.step, c.maxLength);
			}
			// a note of the same pitch still sounding there ends where the anticipated one starts
			for (size_t i = 0; i < out.notes.size (); ++i)
				for (size_t m : gs[gi])
					if (std::find (gs[gi].begin (), gs[gi].end (), i) == gs[gi].end () && out.notes[i].pitch == out.notes[m].pitch && out.notes[i].channel == out.notes[m].channel &&
					    out.notes[i].start < to - kEps && out.notes[i].start + out.notes[i].length > to + kEps && !locked.count (i))
						out.notes[i].length = std::max (to - out.notes[i].start, std::max (c.minLength, 1.0 / 480));
		}
		if (skipped)
			out.notes_.push_back (std::to_string (skipped) + " onset(s) were not anticipated: the onset before them is too close");
		if (cand.empty ())
			out.notes_.push_back ("no unlocked onset on a beat: nothing to anticipate");
		return out;
	}
	if (s.kind == "dynamics")
	{ // accents on strong positions, softer weak ones; the rhythm stays (an intentional dynamics-only take)
		for (size_t i = 0; i < out.notes.size (); ++i)
		{
			if (locked.count (i))
				continue;
			double d = amount * (12.0 * (weight (bars, src[i].start) - 2) + (rng.next () - 0.5) * 12.0);
			out.notes[i].velocity = std::clamp ((int)std::lround (src[i].velocity + d), 1, 127);
		}
		return out;
	}
	out.refused.push_back ("unknown kind '" + s.kind + "' (original, sparse, anticipate, dynamics, notes)");
	return out;
}

/** onsets in ticks: what makes two takes rhythmically identical (velocity and which drum or pitch do not count) */
inline std::vector<long> rhythm (const std::vector<Note>& n)
{
	std::set<long> s;
	for (auto& x : n)
		s.insert (ticks (x.start));
	return {s.begin (), s.end ()};
}

/** the notes in a stable text form: the same candidate gives the same id */
inline std::string canonical (std::vector<Note> n)
{
	std::sort (n.begin (), n.end (), [] (const Note& a, const Note& b) {
		return std::tie (a.start, a.pitch, a.channel, a.length, a.velocity) < std::tie (b.start, b.pitch, b.channel, b.length, b.velocity);
	});
	std::string out;
	for (auto& x : n)
		out += std::to_string (ticks (x.start)) + ":" + std::to_string (x.pitch) + ":" + std::to_string (x.channel) + ":" +
		       std::to_string (ticks (x.length)) + ":" + std::to_string (x.velocity) + ";";
	return out;
}

/** the musical difference of a candidate from the source */
inline nlohmann::json diff (const std::vector<Note>& src, const std::vector<Note>& cand, size_t bars,
                            const std::function<std::string (double)>& pos)
{
	using nlohmann::json;
	std::vector<bool> used (src.size (), false), matched (cand.size (), false);
	int same = 0, moved = 0, velocity = 0, length = 0;
	for (size_t j = 0; j < cand.size (); ++j) // the same note where it was
		for (size_t i = 0; i < src.size (); ++i)
			if (!used[i] && src[i].pitch == cand[j].pitch && src[i].channel == cand[j].channel && ticks (src[i].start) == ticks (cand[j].start))
			{
				used[i] = matched[j] = true;
				++same;
				velocity += src[i].velocity != cand[j].velocity;
				length += ticks (src[i].length) != ticks (cand[j].length);
				break;
			}
	for (size_t j = 0; j < cand.size (); ++j) // moved: the same pitch within a beat
	{
		if (matched[j])
			continue;
		size_t best = src.size ();
		for (size_t i = 0; i < src.size (); ++i)
			if (!used[i] && src[i].pitch == cand[j].pitch && src[i].channel == cand[j].channel && std::fabs (src[i].start - cand[j].start) <= 1 + kEps &&
			    (best == src.size () || std::fabs (src[i].start - cand[j].start) < std::fabs (src[best].start - cand[j].start)))
				best = i;
		if (best < src.size ())
			used[best] = matched[j] = true, ++moved;
	}
	int added = 0, removed = 0;
	for (bool m : matched)
		added += !m;
	for (bool u : used)
		removed += !u;
	std::set<int> ps, pc;
	for (auto& n : src)
		ps.insert (n.pitch);
	for (auto& n : cand)
		pc.insert (n.pitch);
	json padd = json::array (), prem = json::array ();
	for (int p : pc)
		if (!ps.count (p))
			padd.push_back (p);
	for (int p : ps)
		if (!pc.count (p))
			prem.push_back (p);
	auto ra = rhythm (src), rb = rhythm (cand);
	json oadd = json::array (), orem = json::array ();
	int nadd = 0, nrem = 0;
	for (long t : rb)
		if (!std::binary_search (ra.begin (), ra.end (), t) && ++nadd <= 16)
			oadd.push_back (pos (t / 480.0));
	for (long t : ra)
		if (!std::binary_search (rb.begin (), rb.end (), t) && ++nrem <= 16)
			orem.push_back (pos (t / 480.0));
	auto dyn = [] (const std::vector<Note>& n) {
		if (n.empty ())
			return json {{"mean", nullptr}, {"min", nullptr}, {"max", nullptr}};
		double sum = 0;
		int lo = 127, hi = 1;
		for (auto& x : n)
			sum += x.velocity, lo = std::min (lo, x.velocity), hi = std::max (hi, x.velocity);
		return json {{"mean", std::round (sum / n.size () * 10) / 10}, {"min", lo}, {"max", hi}};
	};
	double perBar = std::max<size_t> (bars, 1);
	return {{"notes", {{"before", src.size ()}, {"after", cand.size ()}, {"unchanged_place", same}, {"moved", moved}, {"added", added},
	                   {"removed", removed}, {"velocity_changed", velocity}, {"length_changed", length}}},
	        {"pitches", {{"added", padd}, {"removed", prem}}},
	        {"onsets", {{"before", ra.size ()}, {"after", rb.size ()}, {"added", oadd}, {"removed", orem}, {"added_count", nadd}, {"removed_count", nrem}}},
	        {"density_per_bar", {{"before", std::round (src.size () / perBar * 100) / 100}, {"after", std::round (cand.size () / perBar * 100) / 100}}},
	        {"velocity", {{"before", dyn (src)}, {"after", dyn (cand)}}}};
}

} // namespace CubaseMcp::Variations
