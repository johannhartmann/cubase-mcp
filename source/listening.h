// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Listening comparisons without Cubase (tested in tests/unit_test.cpp):
//  - a render baseline's validity (issue #54): what must stay the same for normal render variation to apply;
//  - watched plug-in parameters (issue #64): what changed, and whether it has settled;
//  - blind auditions of several takes (issue #51): level matching, compatibility, a shuffle fixed per comparison.
#pragma once
#include "nlohmann/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace CubaseMcp::Listening {

//------------------------------------------------------------------------
// Render baselines (issue #54)
//------------------------------------------------------------------------
/** What a render baseline was measured on. Empty fields are unknown (not compared). */
struct BaselineKey
{
	std::string project;   // project id
	double from = 0, to = 0; // project seconds
	std::string tracks;    // the tracks heard (canonical JSON), "" = the whole mix
	std::string routing;   // inserts (plug-ins, bypass), sends, strip modules of every channel, without parameter values
	std::string content;   // notes, parts, tempo (ProjectApi::fingerprint) and every parameter value: changes during a run
	unsigned long long handEdits = 0; // Watch::handEdits: edits by hand in Cubase
};

/** Why a baseline does not apply to a render of 'now' (empty: it applies). Content edits are what a comparison
 *  judges, so they do not invalidate it; another project, range, set of tracks or routing does. */
inline std::string staleReason (const BaselineKey& b, const BaselineKey& now)
{
	if (!b.project.empty () && !now.project.empty () && b.project != now.project)
		return "another project is open";
	if (std::fabs (b.from - now.from) > 0.001 || std::fabs (b.to - now.to) > 0.001)
		return "another range (the baseline covers other positions)";
	if (b.tracks != now.tracks)
		return b.tracks.empty () ? "the baseline is of the whole mix, this render of single tracks" : "other tracks than the baseline";
	if (!b.routing.empty () && !now.routing.empty () && b.routing != now.routing)
		return "plug-ins, bypass or sends changed since the baseline (another sound needs its own baseline)";
	return "";
}

/** Whether the project changed while the passes were rendered (they must all hear the same state). */
inline std::string changedDuring (const BaselineKey& start, const BaselineKey& end)
{
	if (start.project != end.project)
		return "another project became active during the passes";
	if (end.handEdits > start.handEdits)
		return "the project was edited by hand in Cubase during the passes";
	if (start.routing != end.routing)
		return "plug-ins, bypass or sends changed during the passes";
	if (start.content != end.content)
		return "notes, parts, tempo or plug-in parameter values changed during the passes";
	return "";
}

/** routing of a channel-state snapshot (ProjectApi::channelState): every number except slot numbers and every
 *  parameter list dropped, so a fader or knob does not count, a plug-in loaded, removed, bypassed or a send added
 *  does. */
inline nlohmann::json routingOf (const nlohmann::json& v)
{
	if (v.is_object ())
	{
		nlohmann::json o = nlohmann::json::object ();
		for (auto& [k, x] : v.items ())
		{
			if (k == "params" || k == "eq" || (x.is_number () && k != "slot"))
				continue;
			o[k] = routingOf (x);
		}
		return o;
	}
	if (v.is_array ())
	{
		nlohmann::json a = nlohmann::json::array ();
		for (auto& x : v)
			a.push_back (routingOf (x));
		return a;
	}
	return v;
}

//------------------------------------------------------------------------
// Watched plug-in parameters (issue #64)
//------------------------------------------------------------------------
struct Param
{
	int index = 0;
	std::string name, value; // value as the plug-in shows it, with its unit
	double normalized = 0;
};

/** the parameters of a get_plugin_params answer */
inline std::vector<Param> paramsOf (const nlohmann::json& r)
{
	std::vector<Param> out;
	if (!r.contains ("params") || !r["params"].is_array ())
		return out;
	for (auto& p : r["params"])
	{
		Param x;
		x.index = p.value ("index", 0);
		x.name = p.value ("name", std::string ());
		x.value = p.contains ("value") && p["value"].is_string () ? p["value"].get<std::string> () : (p.contains ("value") ? p["value"].dump () : "");
		x.normalized = p.contains ("normalized") && p["normalized"].is_number () ? p["normalized"].get<double> () : 0;
		out.push_back (x);
	}
	return out;
}

/** Parameters that differ (by index): before and now in the plug-in's units, and the normalized change. Matching
 *  is by index; a name that differs at the same index means another plug-in. */
inline nlohmann::json paramChanges (const std::vector<Param>& before, const std::vector<Param>& now, size_t max = 40)
{
	nlohmann::json list = nlohmann::json::array ();
	size_t total = 0;
	for (auto& n : now)
		for (auto& b : before)
			if (b.index == n.index && (std::fabs (b.normalized - n.normalized) > 1e-6 || b.value != n.value))
			{
				if (++total <= max)
					list.push_back ({{"name", n.name},
					                 {"index", n.index},
					                 {"before", b.value},
					                 {"now", n.value},
					                 {"normalized_change", std::round ((n.normalized - b.normalized) * 1000.0) / 1000.0}});
				break;
			}
	nlohmann::json out = {{"changed", list}, {"count", total}};
	if (total > max)
		out["more"] = total - max;
	return out;
}

/** whether the parameter list belongs to the same plug-in (same names at the same indexes) */
inline bool samePlugin (const std::vector<Param>& a, const std::vector<Param>& b)
{
	if (a.size () != b.size ())
		return false;
	for (size_t i = 0; i < a.size (); ++i)
		if (a[i].index != b[i].index || a[i].name != b[i].name)
			return false;
	return true;
}

/** Settled: two reads some time apart agree. Moving: they differ (somebody turns a knob, or automation plays). */
enum class Motion { Settled, Moving };
inline Motion motion (const std::vector<Param>& first, const std::vector<Param>& second)
{
	return paramChanges (first, second)["count"].get<size_t> () == 0 ? Motion::Settled : Motion::Moving;
}

//------------------------------------------------------------------------
// Auditions of several takes (issue #51)
//------------------------------------------------------------------------
struct Take
{
	std::string label;              // what the take is ("original", a variation id, a file name)
	std::optional<double> lufs;     // integrated loudness; none = silent or too short
	std::optional<double> truePeak; // dBTP
	double seconds = 0, sampleRate = 0;
	int channels = 0;
};

struct Matching
{
	std::vector<double> gainDb; // per take, never above 0 (nothing gets louder, nothing clips that did not)
	bool matched = false;
	std::string note;
};

/** Every take turned down to the quietest one that has a loudness; silent takes play unchanged. */
inline Matching matchLevels (const std::vector<Take>& takes, bool enabled = true)
{
	Matching m;
	m.gainDb.assign (takes.size (), 0.0);
	if (!enabled)
	{
		m.note = "Level matching is off: every take plays as rendered.";
		return m;
	}
	std::optional<double> target;
	int measured = 0;
	for (auto& t : takes)
		if (t.lufs)
			target = target ? std::min (*target, *t.lufs) : *t.lufs, ++measured;
	if (measured < 2)
	{
		m.note = measured == 0 ? "No take has a measurable loudness (silent or too short): nothing to match."
		                       : "Only one take has a measurable loudness: nothing to match it with.";
		return m;
	}
	double spread = 0;
	for (size_t i = 0; i < takes.size (); ++i)
		if (takes[i].lufs)
		{
			m.gainDb[i] = std::round ((*target - *takes[i].lufs) * 10.0) / 10.0;
			spread = std::max (spread, -m.gainDb[i]);
		}
	m.matched = true;
	char buf[200];
	snprintf (buf, sizeof buf, "Matched to the quietest take (%.1f LUFS); the loudest is turned down by %.1f dB while playing. The files stay as they are.",
	          *target, spread);
	m.note = buf;
	if (measured < (int)takes.size ())
		m.note += " Silent takes play unchanged.";
	return m;
}

/** What limits a comparison of the takes: sample rates, lengths (looping uses the shortest), channels, silence. */
inline std::vector<std::string> compatibility (const std::vector<Take>& takes)
{
	std::vector<std::string> notes;
	if (takes.empty ())
		return notes;
	double shortest = takes[0].seconds, longest = takes[0].seconds;
	bool rates = true, channels = true;
	for (auto& t : takes)
	{
		shortest = std::min (shortest, t.seconds), longest = std::max (longest, t.seconds);
		rates = rates && t.sampleRate == takes[0].sampleRate;
		channels = channels && t.channels == takes[0].channels;
	}
	if (!rates)
		notes.push_back ("The takes have different sample rates: switching may not land on the same musical position.");
	if (longest - shortest > 0.002)
	{
		char buf[160];
		snprintf (buf, sizeof buf, "The takes differ in length (%.3f s to %.3f s): the loop uses the shortest, the end of the longer ones is not heard.",
		          shortest, longest);
		notes.push_back (buf);
	}
	if (!channels)
		notes.push_back ("The takes have different channel counts (mono and stereo): stereo width cannot be compared fairly.");
	for (size_t i = 0; i < takes.size (); ++i)
		if (!takes[i].lufs)
			notes.push_back ("Take '" + takes[i].label + "' is silent or too short to measure: check its tracks, mute and instrument.");
	return notes;
}

/** A permutation of 0..n-1 from a seed (xorshift, Fisher-Yates): the order heard in a blind audition. Fixed per
 *  comparison: the same seed always gives the same order. */
inline std::vector<int> shuffle (size_t n, uint64_t seed)
{
	std::vector<int> p (n);
	for (size_t i = 0; i < n; ++i)
		p[i] = (int)i;
	uint64_t x = seed ? seed : 0x9E3779B97F4A7C15ull;
	for (size_t i = n; i > 1; --i)
	{
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		std::swap (p[i - 1], p[(size_t)(x % i)]);
	}
	return p;
}

} // namespace CubaseMcp::Listening
