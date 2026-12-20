// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// What a set_recording_setup call asks for, what is still missing before a recording, and the call that puts the old
// settings back. No Cubase.
#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp {
namespace RecordingSetup {

using json = nlohmann::json;

constexpr int kMaxCountIn = 16; // bars, as Cubase's Metronome Setup offers them

struct Track
{
	json track; // name, id or index
	std::optional<bool> armed, monitor;
	std::optional<json> input; // a name; null: not connected
};

struct Plan
{
	std::vector<Track> tracks;
	bool onlyThese = false; // disarm every other track
	std::optional<bool> metronome, duringRecording, duringPlayback, countIn;
	std::optional<int> countInBars;
	bool clicks () const { return metronome || duringRecording || duringPlayback || countIn || countInBars; }
};

inline std::optional<bool> flag (const json& o, const char* key)
{
	if (!o.contains (key))
		return {};
	if (!o[key].is_boolean ())
		throw std::runtime_error (std::string ("'") + key + "': true or false");
	return o[key].get<bool> ();
}

inline Plan parse (const json& a)
{
	Plan p;
	if (a.contains ("tracks"))
	{
		if (!a["tracks"].is_array ())
			throw std::runtime_error ("'tracks': a list of {track, armed, monitor, input}");
		for (auto& t : a["tracks"])
		{
			if (!t.is_object () || !t.contains ("track"))
				throw std::runtime_error ("'tracks': every entry needs 'track'");
			Track x;
			x.track = t["track"];
			x.armed = flag (t, "armed");
			x.monitor = flag (t, "monitor");
			if (t.contains ("input"))
			{
				if (!t["input"].is_string () && !t["input"].is_null ())
					throw std::runtime_error ("'input': the name of an input, or null for none");
				x.input = t["input"];
			}
			if (!x.armed && !x.monitor && !x.input)
				throw std::runtime_error ("'tracks': say what to set for " + t["track"].dump () + ": armed, monitor or input");
			p.tracks.push_back (x);
		}
	}
	p.onlyThese = flag (a, "disarm_others").value_or (false);
	p.metronome = flag (a, "metronome");
	p.duringRecording = flag (a, "click_while_recording");
	p.duringPlayback = flag (a, "click_while_playing");
	p.countIn = flag (a, "count_in");
	if (a.contains ("count_in_bars"))
	{
		if (!a["count_in_bars"].is_number_integer () || a["count_in_bars"].get<double> () < 1 || a["count_in_bars"].get<double> () > kMaxCountIn)
			throw std::runtime_error ("'count_in_bars': a whole number from 1 to " + std::to_string (kMaxCountIn) + " (count_in: false switches the count-in off)");
		p.countInBars = a["count_in_bars"].get<int> ();
		if (!p.countIn)
			p.countIn = true; // asking for a length means wanting the count-in
	}
	if (p.tracks.empty () && !p.onlyThese && !p.clicks ())
		throw std::runtime_error ("nothing to set: give 'tracks', 'disarm_others', 'metronome', 'click_while_recording', 'click_while_playing', 'count_in' or 'count_in_bars'");
	return p;
}

/** What would go wrong or surprise if recording started now; setup as get_recording_setup returns it. */
inline json notes (const json& setup)
{
	json out = json::array ();
	bool any = false;
	for (auto& t : setup.value ("tracks", json::array ()))
	{
		if (!t.value ("armed", false))
			continue;
		any = true;
		if (t.contains ("input") && t["input"].is_null ())
			out.push_back ("'" + t.value ("track", "") + "' is armed but has no input: nothing would be recorded on it");
	}
	if (!any)
		out.push_back ("no track is armed: a recording would capture nothing");
	const json m = setup.value ("metronome", json::object ());
	if (m.value ("on", false) && !m.value ("while_recording", true))
		out.push_back ("the metronome is on but set to be silent while recording (click_while_recording)");
	return out;
}

/** The arguments that bring back what this call changed: before and after as get_recording_setup returns them. */
inline json restoring (const json& before, const json& after)
{
	json args = json::object (), tracks = json::array ();
	for (auto& b : before.value ("tracks", json::array ()))
		for (auto& n : after.value ("tracks", json::array ()))
		{
			if (b.value ("id", "") != n.value ("id", "-"))
				continue;
			json t = {{"track", b["id"]}};
			for (const char* k : {"armed", "monitor", "input"})
				if (b.contains (k) && n.contains (k) && b[k] != n[k])
					t[k] = b[k];
			if (t.size () > 1)
				tracks.push_back (t);
		}
	if (!tracks.empty ())
		args["tracks"] = tracks;
	const json mb = before.value ("metronome", json::object ()), ma = after.value ("metronome", json::object ());
	static const char* const keys[][2] = {
	    {"on", "metronome"}, {"while_recording", "click_while_recording"}, {"while_playing", "click_while_playing"}, {"count_in", "count_in"}, {"count_in_bars", "count_in_bars"}};
	for (auto& k : keys)
		if (mb.contains (k[0]) && ma.contains (k[0]) && mb[k[0]] != ma[k[0]])
			args[k[1]] = mb[k[0]];
	if (args.contains ("count_in_bars") && mb.contains ("count_in"))
		args["count_in"] = mb["count_in"]; // the length alone would switch it on
	return args;
}

} // namespace RecordingSetup
} // namespace CubaseMcp
