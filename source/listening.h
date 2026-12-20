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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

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
	// kept across restarts (the ids above are per session):
	std::string projectName; // the project's name: the same project after Cubase restarted
	std::string state;       // notes, parts, markers, tempo without session ids (ProjectApi::fingerprint, stable): "" = unknown
};

/** Why a baseline does not apply to a render of 'now' (empty: it applies). Content edits are what a comparison
 *  judges, so they do not invalidate it; another project, range, set of tracks or routing does. */
inline std::string staleReason (const BaselineKey& b, const BaselineKey& now, bool strict = false)
{
	if (!b.project.empty () && !now.project.empty () && b.project != now.project)
	{ // another session id: another project, or the same one reopened (a restart of Cubase gives new ids)
		if (b.projectName.empty () || now.projectName.empty ())
			return "another project is open";
		if (b.projectName != now.projectName)
			return "another project is open (the baseline is of '" + b.projectName + "', now '" + now.projectName + "' is open)";
		if (b.routing.empty () || now.routing.empty ())
			return "'" + now.projectName + "' was reopened (or another project of that name is open) and the baseline does not record the "
			       "plug-in routing that would confirm the same sound";
	}
	if (std::fabs (b.from - now.from) > 0.001 || std::fabs (b.to - now.to) > 0.001)
		return "another range (the baseline covers other positions)";
	if (b.tracks != now.tracks)
		return b.tracks.empty () ? "the baseline is of the whole mix, this render of single tracks" : "other tracks than the baseline";
	if (!b.routing.empty () && !now.routing.empty () && b.routing != now.routing)
		return "plug-ins, bypass or sends changed since the baseline (another sound needs its own baseline)";
	if (strict)
	{ // reused without being asked for: the exact project state must match, not only the passage
		if (b.routing.empty ())
			return "the baseline does not record the plug-in routing (it was built from files)";
		if (b.state.empty ())
			return "the baseline does not record the project state (it was built from files)";
		if (!now.state.empty () && b.state != now.state)
			return "notes, parts, markers or tempo changed since the baseline";
	}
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
			if (k == "params" || k == "eq" || k == "volume_db" || (x.is_number () && k != "slot"))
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

/** The routing of a channel-state snapshot that survives a restart: the channels' routingOf without their session ids
 *  (the keys), in an order that does not depend on them. Hash it for BaselineKey::routing. */
inline std::string routingKey (const nlohmann::json& channelState)
{
	std::vector<std::string> ch;
	if (channelState.is_object ())
		for (auto& [k, v] : channelState.items ())
			ch.push_back (routingOf (v).dump ());
	else
		ch.push_back (routingOf (channelState).dump ());
	std::sort (ch.begin (), ch.end ());
	std::string out;
	for (auto& c : ch)
		out += c + "\n";
	return out;
}

inline nlohmann::json keyJson (const BaselineKey& k)
{
	return {{"project", k.project}, {"project_name", k.projectName}, {"from_s", k.from}, {"to_s", k.to}, {"tracks", k.tracks},
	        {"routing", k.routing}, {"state", k.state}};
}

/** a stored key (session-only fields, content and hand edits, are not stored: they only matter during the passes) */
inline BaselineKey keyFromJson (const nlohmann::json& j)
{
	BaselineKey k;
	if (!j.is_object ())
		return k;
	k.project = j.value ("project", std::string ());
	k.projectName = j.value ("project_name", std::string ());
	k.from = j.value ("from_s", 0.0), k.to = j.value ("to_s", 0.0);
	k.tracks = j.value ("tracks", std::string ());
	k.routing = j.value ("routing", std::string ());
	k.state = j.value ("state", std::string ());
	return k;
}

/** Stored baselines: ~/Library/Application Support/cubase-mcp/render_baselines.json, {"version": 1, "baselines": [...]},
 *  oldest first, at most kKeepStored entries and kMaxStoreBytes. */
constexpr size_t kKeepStored = 20;
constexpr size_t kMaxStoreBytes = 1 << 20;

inline long processId ()
{
#ifdef _WIN32
	return _getpid ();
#else
	return getpid ();
#endif
}

#ifdef _WIN32
inline std::string storePath (const char* home = std::getenv ("LOCALAPPDATA"))
{
	if (!home || !*home)
		throw std::runtime_error ("LOCALAPPDATA is not set");
	return std::string (home) + "/cubase-mcp/render_baselines.json";
}
#else
inline std::string storePath (const char* home = std::getenv ("HOME"))
{
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/render_baselines.json";
}
#endif

/** The newest entries that fit: at most 'keep', and at most 'maxBytes' as JSON (the oldest go first). */
inline nlohmann::json trimStore (nlohmann::json list, size_t keep = kKeepStored, size_t maxBytes = kMaxStoreBytes)
{
	if (!list.is_array ())
		return nlohmann::json::array ();
	while (list.size () > keep)
		list.erase (list.begin ());
	while (!list.empty () && list.dump ().size () > maxBytes)
		list.erase (list.begin ());
	return list;
}

/** The stored list (oldest first); a missing file is empty. An unreadable file is moved aside (…json.corrupt) and
 *  reported in 'problem', so one bad write never blocks new baselines. */
inline nlohmann::json loadStore (const std::string& path, std::string* problem = nullptr)
{
	std::ifstream in (path);
	if (!in)
		return nlohmann::json::array ();
	nlohmann::json j = nlohmann::json::parse (in, nullptr, false);
	in.close ();
	if (j.is_object () && j["baselines"].is_array ())
		return j["baselines"];
	std::error_code ec;
	std::filesystem::rename (path, path + ".corrupt", ec);
	if (problem)
		*problem = "the stored baselines could not be read (" + path + (ec ? "" : ", moved to " + path + ".corrupt") + "): starting empty";
	return nlohmann::json::array ();
}

/** Writes the list atomically (a temporary file in the same folder, then renamed over the old one), trimmed. */
inline void saveStore (const std::string& path, const nlohmann::json& list)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::create_directories (fs::path (path).parent_path (), ec);
	std::string tmp = path + ".tmp." + std::to_string (processId ());
	{
		std::ofstream out (tmp, std::ios::trunc);
		out << nlohmann::json ({{"version", 1}, {"baselines", trimStore (list)}}).dump (1);
		out.flush ();
		if (!out)
		{
			out.close ();
			fs::remove (tmp, ec);
			throw std::runtime_error ("cannot write " + path);
		}
	}
	fs::rename (tmp, path, ec);
	if (ec)
	{
		std::error_code ignore;
		fs::remove (tmp, ignore);
		throw std::runtime_error ("cannot write " + path + ": " + ec.message ());
	}
}

/** The newest stored baseline that applies to 'now' (index into 'list', -1: none) and the newer ones of the same
 *  passage (same range and tracks, the project of the same id or name) that were passed over, with why. */
struct Pick
{
	int index = -1;
	nlohmann::json ignored = nlohmann::json::array (); // [{baseline, created, why}]
};
inline Pick pickStored (const nlohmann::json& list, const BaselineKey& now, bool strict, size_t maxIgnored = 3)
{
	Pick p;
	if (!list.is_array ())
		return p;
	for (int i = (int)list.size () - 1; i >= 0; --i)
	{
		const nlohmann::json& e = list[(size_t)i];
		if (!e.is_object () || !e.value ("bound", false))
			continue;
		BaselineKey k = keyFromJson (e.value ("key", nlohmann::json ()));
		bool sameProject = (!k.project.empty () && k.project == now.project) || (!k.projectName.empty () && k.projectName == now.projectName);
		if (!sameProject || std::fabs (k.from - now.from) > 0.001 || std::fabs (k.to - now.to) > 0.001 || k.tracks != now.tracks)
			continue; // another passage: not a candidate at all
		std::string why = staleReason (k, now, strict);
		if (why.empty ())
		{
			p.index = i;
			break;
		}
		if (p.ignored.size () < maxIgnored)
			p.ignored.push_back ({{"baseline", e.value ("id", std::string ())}, {"created", e.value ("created", std::string ())}, {"why", why}});
	}
	return p;
}

/** The spread of one metric of a stored baseline's variation (nullopt: not measured or unavailable) */
inline std::optional<double> metricSpread (const nlohmann::json& variation, const std::string& metric)
{
	if (!variation.is_object () || !variation.contains ("metrics") || !variation["metrics"].contains (metric))
		return std::nullopt;
	const nlohmann::json& s = variation["metrics"][metric]["spread"];
	return s.is_number () ? std::optional<double> (s.get<double> ()) : std::nullopt;
}

//------------------------------------------------------------------------
// Watched plug-in parameters (issue #64)
//------------------------------------------------------------------------
struct Param
{
	int index = 0;
	std::string name, value; // value as the plug-in shows it, with its unit
	double normalized = 0;
	bool automated = false;  // it has an automation lane on the track (get_plugin_params "automated")
};

/** the parameters of a get_plugin_params answer */
inline std::vector<Param> paramsOf (const nlohmann::json& r)
{
	std::vector<Param> out;
	if (!r.contains ("params") || !r["params"].is_array ())
		return out;
	for (auto& p : r["params"])
	{
		if (p.value ("read_only", false) || p.value ("display_only", false))
			continue; // a meter (DJ-Eq's OutVu) moves with the audio; a display switch does not change the sound
		Param x;
		x.index = p.value ("index", 0);
		x.name = p.value ("name", std::string ());
		x.value = p.contains ("value") && p["value"].is_string () ? p["value"].get<std::string> () : (p.contains ("value") ? p["value"].dump () : "");
		x.normalized = p.contains ("normalized") && p["normalized"].is_number () ? p["normalized"].get<double> () : 0;
		x.automated = p.value ("automated", false);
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
				{
					nlohmann::json c = {{"name", n.name},
					                    {"index", n.index},
					                    {"before", b.value},
					                    {"now", n.value},
					                    {"normalized_change", std::round ((n.normalized - b.normalized) * 1000.0) / 1000.0}};
					if (n.automated)
						c["automated"] = true;
					list.push_back (c);
				}
				break;
			}
	nlohmann::json out = {{"changed", list}, {"count", total}};
	if (total > max)
		out["more"] = total - max;
	return out;
}

/** The note for changed parameters that have an automation lane while the track reads automation: their value may
 *  come from the lane (the last point after a stop), not from a hand turn. Empty when none. */
inline std::string automatedNote (const nlohmann::json& changes, bool reading)
{
	std::string names;
	for (auto& c : changes.value ("changed", nlohmann::json::array ()))
		if (c.value ("automated", false))
			names += (names.empty () ? "" : ", ") + c.value ("name", std::string ());
	if (names.empty () || !reading)
		return {};
	return names + " " + (names.find (',') != std::string::npos ? "have" : "has") +
	       " an automation lane and the track reads automation (R on): the value may come from the lane, not from a hand "
	       "change. get_automation with target kind plugin shows the lane.";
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

/** The order of another round of the same audition: no take is heard at the place it had in 'previous' (two takes
 *  swap), so a preference that follows the place and not the take shows. From a seed, like shuffle. */
inline std::vector<int> reorder (const std::vector<int>& previous, uint64_t seed)
{
	const size_t n = previous.size ();
	if (n < 2)
		return previous;
	for (int attempt = 0; attempt < 1000; ++attempt)
	{
		std::vector<int> s = shuffle (n, seed + (uint64_t)attempt * 0x9E3779B97F4A7C15ull);
		std::vector<int> p (n);
		for (size_t i = 0; i < n; ++i)
			p[i] = previous[(size_t)s[i]];
		bool moved = true;
		for (size_t i = 0; i < n && moved; ++i)
			moved = p[i] != previous[i];
		if (moved)
			return p;
	}
	std::vector<int> p (n); // a rotation by one always moves every take
	for (size_t i = 0; i < n; ++i)
		p[i] = previous[(i + 1) % n];
	return p;
}

/** The take a vote's preference belongs to: a control counts for the take it copies. */
inline int sourceTake (int take, const std::vector<int>& controlOf)
{
	return take >= 0 && (size_t)take < controlOf.size () && controlOf[(size_t)take] >= 0 ? controlOf[(size_t)take] : take;
}

/** The take most votes went to, by source (controls count for what they copy); -1 for no votes or a tie. */
inline int preferredSource (const std::vector<int>& votedTakes, const std::vector<int>& controlOf)
{
	std::vector<int> count;
	for (int t : votedTakes)
	{
		int s = sourceTake (t, controlOf);
		if (s < 0)
			continue;
		if ((size_t)s >= count.size ())
			count.resize ((size_t)s + 1, 0);
		++count[(size_t)s];
	}
	int best = -1, bestN = 0;
	bool tie = false;
	for (size_t i = 0; i < count.size (); ++i)
		if (count[i] > bestN)
			best = (int)i, bestN = count[i], tie = false;
		else if (count[i] == bestN && bestN > 0)
			tie = true;
	return tie ? -1 : best;
}

/** Whether rounds of one audition prefer the same take: "stable", "unstable" or "too_few" (fewer than two rounds
 *  with a clear preference). */
inline std::string roundsVerdict (const std::vector<int>& preferredPerRound)
{
	int first = -1, rounds = 0;
	bool same = true;
	for (int p : preferredPerRound)
	{
		if (p < 0)
			continue;
		if (rounds++ == 0)
			first = p;
		else
			same = same && p == first;
	}
	return rounds < 2 ? "too_few" : same ? "stable" : "unstable";
}

} // namespace CubaseMcp::Listening
