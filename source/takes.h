// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Combining MIDI takes (issue #52): a base take plus ordered ranges taken from donor takes (other candidates of the
// same part, or a part recorded over the same time), as a new create_variations candidate. A note belongs to the
// range its start is in; notes that cross a join keep sounding unless a note of the same pitch starts under them
// (then they end there: no double trigger, no overlap). Controllers are not combined: the part keeps its own, and
// the joins where they matter (sustain pedal down, pitch bend off centre) are flagged. No Cubase types.
#pragma once

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "variations.h"

namespace CubaseMcp::Variations {

/** a controller event of a part (beats from the part start): type "cc" (with controller) or "pitchbend" */
struct Control
{
	double start = 0;
	std::string type = "cc";
	int controller = 0;
	double value = 0; // cc 0-127; pitchbend -1..1 (0 = centre) or as read
};

struct Donor
{
	std::string label;
	std::vector<Note> notes;
	std::vector<Control> controls; // a donor part's own controllers (never copied; counted in the ranges it gives)
	double from = -1e18, to = 1e18; // where the donor has material (a part's span; candidates: the whole part)
	bool known = true;              // false: the reference did not resolve (why in 'problem')
	std::string problem;
};

struct TakeRange
{
	double from = 0, to = 0; // beats from the part start, [from, to)
	int donor = -1;          // index into the donors
	std::string label;       // as the request named it (for messages)
};

/** "the last beat of every fourth bar": ranges from a bar pattern. every: every n-th bar; first: the first such bar
 *  (1-based within the part); beat: 1-based beat in the bar's own beat unit, 0 = the last beat(s); beats: how many */
inline std::vector<std::pair<double, double>> barPattern (const std::vector<Bar>& bars, int every, int first, int beat, double beats)
{
	std::vector<std::pair<double, double>> out;
	if (every < 1 || first < 1 || beats <= 0)
		return out;
	for (size_t i = (size_t)first - 1; i < bars.size (); i += (size_t)every)
	{
		const Bar& b = bars[i];
		double len = beats * b.beat;
		double from = beat <= 0 ? b.start + b.length - len : b.start + (beat - 1) * b.beat;
		out.push_back ({std::max (from, b.start), std::min (from + len, b.start + b.length)});
	}
	return out;
}

/** what is wrong with the ranges, before anything is made: empty, outside the part or the donor, overlapping,
 *  an unknown donor */
inline std::vector<std::string> rangeProblems (std::vector<TakeRange> ranges, const std::vector<Donor>& donors, double partLength,
                                               const std::function<std::string (double)>& pos)
{
	std::vector<std::string> out;
	if (ranges.empty ())
		out.push_back ("no ranges: name at least one range and the take it comes from");
	for (auto& r : ranges)
	{
		std::string where = pos (r.from) + "-" + pos (r.to);
		if (r.donor < 0 || r.donor >= (int)donors.size () || !donors[(size_t)r.donor].known)
		{
			out.push_back ("range " + where + ": take '" + r.label + "' " +
			               (r.donor >= 0 && r.donor < (int)donors.size () ? donors[(size_t)r.donor].problem : std::string ("is not known")));
			continue;
		}
		if (!(r.to > r.from + kEps))
			out.push_back ("range " + where + " is empty ('to' must be after 'from')");
		if (r.from < -kEps || r.to > partLength + kEps)
			out.push_back ("range " + where + " is outside the part (0-" + pos (partLength) + ")");
		auto& d = donors[(size_t)r.donor];
		if (r.from < d.from - kEps || r.to > d.to + kEps)
			out.push_back ("range " + where + " is outside take '" + d.label + "' (" + pos (std::max (d.from, 0.0)) + "-" + pos (std::min (d.to, partLength)) + ")");
	}
	std::sort (ranges.begin (), ranges.end (), [] (auto& a, auto& b) { return a.from < b.from; });
	for (size_t i = 1; i < ranges.size (); ++i)
		if (ranges[i].from < ranges[i - 1].to - kEps)
			out.push_back ("ranges " + pos (ranges[i - 1].from) + "-" + pos (ranges[i - 1].to) + " (" + ranges[i - 1].label + ") and " + pos (ranges[i].from) + "-" +
			               pos (ranges[i].to) + " (" + ranges[i].label + ") overlap: each moment comes from one take");
	return out;
}

/** The combined take. base: the take everything outside the ranges comes from; controls: the part's controllers
 *  (they stay as they are; used to flag joins). detail: which take each bar came from, the joins with what happens at
 *  each (loop ranges to listen to them), and counts. */
inline Candidate combine (const Donor& base, const std::vector<Donor>& donors, std::vector<TakeRange> ranges, const std::vector<Bar>& bars,
                          double partLength, const std::vector<Control>& controls, const std::function<std::string (double)>& pos)
{
	using nlohmann::json;
	Candidate out;
	out.refused = rangeProblems (ranges, donors, partLength, pos);
	if (!out.refused.empty ())
	{
		out.notes = base.notes;
		return out;
	}
	std::sort (ranges.begin (), ranges.end (), [] (auto& a, auto& b) { return a.from < b.from; });
	auto owner = [&] (double t) {
		for (size_t i = 0; i < ranges.size (); ++i)
			if (ranges[i].from <= t + kEps && t < ranges[i].to - kEps)
				return (int)i;
		return -1;
	};
	struct Placed
	{
		Note n;
		int from; // -1 base, else the range
	};
	std::vector<Placed> placed;
	int baseKept = 0, baseRemoved = 0;
	for (auto& n : base.notes)
		if (owner (n.start) < 0)
			placed.push_back ({n, -1}), ++baseKept;
		else
			++baseRemoved;
	std::vector<int> fromRange (ranges.size (), 0);
	for (size_t r = 0; r < ranges.size (); ++r)
		for (auto& n : donors[(size_t)ranges[r].donor].notes)
			if (owner (n.start) == (int)r)
				placed.push_back ({n, (int)r}), ++fromRange[r];
	std::sort (placed.begin (), placed.end (), [] (const Placed& a, const Placed& b) { return std::tie (a.n.start, a.n.pitch) < std::tie (b.n.start, b.n.pitch); });
	// the same pitch twice: a note from one take ends where a note from another take starts under it
	std::vector<std::pair<double, std::string>> shortened;
	for (size_t i = 0; i < placed.size (); ++i)
		for (size_t j = 0; j < placed.size (); ++j)
		{
			auto& a = placed[i].n;
			auto& b = placed[j].n;
			if (i == j || placed[i].from == placed[j].from || a.pitch != b.pitch || a.channel != b.channel)
				continue;
			if (b.start > a.start + kEps && b.start < a.start + a.length - kEps)
			{
				a.length = std::max (b.start - a.start, 1.0 / 480);
				shortened.push_back ({b.start, pitchLabel (a.pitch)});
			}
		}
	// exact duplicates (same pitch, channel, start) cannot come from two takes (a start has one owner); drop any
	std::vector<Placed> unique;
	for (auto& p : placed)
	{
		bool dup = false;
		for (auto& u : unique)
			dup = dup || (u.n.pitch == p.n.pitch && u.n.channel == p.n.channel && ticks (u.n.start) == ticks (p.n.start));
		if (!dup)
			unique.push_back (p);
	}
	for (auto& p : unique)
		out.notes.push_back (p.n);

	// joins: where the source changes
	auto labelOf = [&] (int r) { return r < 0 ? base.label : donors[(size_t)ranges[(size_t)r].donor].label; };
	std::vector<std::pair<double, std::pair<int, int>>> joins; // position, (take before, take after)
	for (size_t r = 0; r < ranges.size (); ++r)
	{
		int before = owner (ranges[r].from - 2 * kEps);
		if (ranges[r].from > kEps && labelOf (before) != labelOf ((int)r))
			joins.push_back ({ranges[r].from, {before, (int)r}});
		if (ranges[r].to < partLength - kEps && owner (ranges[r].to + kEps) < 0 && labelOf ((int)r) != base.label)
			joins.push_back ({ranges[r].to, {(int)r, -1}}); // a range followed directly by another: that one lists the join
	}
	auto ccAt = [&] (double t, const std::string& type, int controller, double dflt) {
		double v = dflt, at = -1e18;
		for (auto& c : controls)
			if (c.type == type && (type != "cc" || c.controller == controller) && c.start <= t + kEps && c.start >= at)
				v = c.value, at = c.start;
		return v;
	};
	json joinsOut = json::array ();
	int ambiguous = 0;
	for (auto& [at, takes] : joins)
	{
		json flags = json::array ();
		for (auto& p : unique)
			if (p.n.start < at - kEps && p.n.start + p.n.length > at + kEps)
				flags.push_back (pitchLabel (p.n.pitch) + " from " + labelOf (p.from) + " (" + pos (p.n.start) + ") sounds across the join");
		for (auto& [t, name] : shortened)
			if (std::fabs (t - at) < 1 + kEps)
				flags.push_back (name + " ended at " + pos (t) + " where the same pitch starts again from the other take");
		if (ccAt (at, "cc", 64, 0) >= 64)
			flags.push_back ("sustain pedal down across the join: notes from both takes ring together");
		double bend = ccAt (at, "pitchbend", 0, 0);
		if (std::fabs (bend) > 1e-3)
			flags.push_back ("pitch bend is off centre at the join: the new take's notes start bent");
		// continuous controllers (expression CC11, modulation CC1, ...): the part keeps its own, so the donor's
		// notes play at the part's level there; a big difference to what the donor played with is a jump to hear
		int d = takes.second >= 0 ? takes.second : takes.first;
		if (d >= 0)
		{
			const auto& dc = donors[(size_t)ranges[(size_t)d].donor].controls;
			std::set<int> ccs;
			for (auto& c : dc)
				if (c.type == "cc" && c.controller != 64)
					ccs.insert (c.controller);
			for (int cc : ccs)
			{
				double donorV = -1, donorAt = -1e18;
				for (auto& c : dc)
					if (c.type == "cc" && c.controller == cc && c.start <= at + kEps && c.start >= donorAt)
						donorV = c.value, donorAt = c.start;
				if (donorV < 0)
					continue; // the donor sets it only later: nothing to compare at the join
				double partV = ccAt (at, "cc", cc, cc == 11 || cc == 7 ? 127 : 0);
				if (std::fabs (partV - donorV) >= 16)
					flags.push_back ((cc == 11 ? std::string ("expression (CC11)") : cc == 1 ? std::string ("modulation (CC1)") : "CC" + std::to_string (cc)) +
					                 " is " + std::to_string ((int)partV) + " here, " + labelOf (d) + " was played with " + std::to_string ((int)donorV) +
					                 ": the part keeps its controllers, so the level or colour jumps at the join");
			}
		}
		const Bar* b = barAt (bars, at - kEps);
		const Bar* b2 = barAt (bars, at);
		double loopFrom = b ? b->start : std::max (0.0, at - 4), loopTo = b2 ? b2->start + b2->length : std::min (partLength, at + 4);
		if (b2 && std::fabs (b2->start - at) > kEps)
			loopFrom = b2->start; // a join inside a bar: loop that bar
		json j = {{"pos", pos (at)}, {"from_take", labelOf (takes.first)}, {"to_take", labelOf (takes.second)}, {"loop", {pos (loopFrom), pos (loopTo)}}};
		if (!flags.empty ())
		{
			j["check"] = flags;
			++ambiguous;
		}
		joinsOut.push_back (j);
	}
	json rangesOut = json::array ();
	for (size_t r = 0; r < ranges.size (); ++r)
	{
		json x = {{"from", pos (ranges[r].from)}, {"to", pos (ranges[r].to)}, {"take", labelOf ((int)r)}, {"notes", fromRange[r]}};
		if (fromRange[r] == 0)
			x["empty"] = "the take has no notes starting here: this range becomes rests (apart from notes held into it)";
		int ctl = 0;
		for (auto& c : donors[(size_t)ranges[r].donor].controls)
			ctl += c.start >= ranges[r].from - kEps && c.start < ranges[r].to - kEps;
		if (ctl)
			x["controllers_not_taken"] = ctl;
		rangesOut.push_back (x);
	}
	json barsOut = json::array ();
	for (auto& b : bars)
	{
		json takes = json::array ();
		auto add = [&] (const std::string& l) {
			if (!takes.contains (l))
				takes.push_back (l);
		};
		double t = b.start;
		while (t < b.start + b.length - kEps)
		{
			int o = owner (t);
			add (labelOf (o));
			double next = b.start + b.length;
			for (auto& r : ranges)
			{
				if (r.from > t + kEps && r.from < next)
					next = r.from;
				if (r.to > t + kEps && r.to < next)
					next = r.to;
			}
			t = next;
		}
		if (takes.size () > 1 || (takes.size () == 1 && takes[0] != base.label))
			barsOut.push_back ({{"bar", pos (b.start)}, {"takes", takes}});
	}
	out.detail = {{"base", base.label},
	              {"ranges", rangesOut},
	              {"bars_from_other_takes", barsOut},
	              {"notes", {{"from_base", baseKept}, {"base_replaced", baseRemoved}, {"from_other_takes", (int)out.notes.size () - baseKept},
	                         {"shortened_at_joins", (int)shortened.size ()}}},
	              {"joins", joinsOut},
	              {"joins_to_check", ambiguous},
	              {"controllers", "the part keeps its own controllers; a donor part's controllers are not copied"}};
	if (ambiguous)
		out.notes_.push_back (std::to_string (ambiguous) + " join(s) to listen to: see detail.joins (loop)");
	if ((int)out.notes.size () == baseKept && baseRemoved == 0)
		out.notes_.push_back ("the same notes as " + base.label + ": no note of another take starts in these ranges (notes are taken "
		                      "by where they start; a held chord belongs to the take it starts in). Widen the ranges to a beat with note starts");
	return out;
}

} // namespace CubaseMcp::Variations
