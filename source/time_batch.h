// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#pragma once
// map_project_time (issue #78): many times converted against ONE tempo and signature snapshot, read-only.
// Templated on the map so the batch logic is tested without Cubase: M needs secondsToBeats, beatsToSeconds,
// format (seconds -> "bar.beat.sixteenth.tick") and parsePosition (json -> seconds; throws on bad input).
#include "nlohmann/json.hpp"

#include <algorithm>

#include <cmath>
#include <stdexcept>
#include <string>

namespace CubaseMcp::TimeBatch {

using nlohmann::json;
constexpr size_t kMaxItems = 2000;

inline double round6 (double v) { return std::round (v * 1e6) / 1e6; }

/** One time in the given unit, as project seconds. unit: seconds | samples | beats | position. */
template <class M>
double toSeconds (const M& tm, const json& v, const std::string& unit, double originS, double rate)
{
	if (unit == "position")
		return tm.parsePosition (v);
	if (!v.is_number ())
		throw std::runtime_error ("a number in " + unit + (unit == "beats" ? "" : " after the origin") + ", got " + v.dump ());
	double x = v.get<double> ();
	double s = unit == "seconds" ? originS + x : unit == "samples" ? originS + x / rate : tm.beatsToSeconds (x);
	if (s < -1e-9)
		throw std::runtime_error ("before the project start (" + std::to_string (round6 (s)) + " s)");
	return std::max (0.0, s);
}

template <class M>
json describe (const M& tm, double s, double relBeats, bool hasRel)
{
	double b = tm.secondsToBeats (s);
	json o = {{"seconds", round6 (s)}, {"beats", round6 (b)}, {"pos", tm.format (s)}};
	if (hasRel)
		o["beats_after"] = round6 (b - relBeats);
	return o;
}

/** The whole batch: items in input order, an error per item instead of failing the call. */
template <class M>
json map (const M& tm, const json& a)
{
	if (!a.contains ("items") || !a["items"].is_array () || a["items"].empty () || a["items"].size () > kMaxItems)
		throw std::runtime_error ("'items': 1 to " + std::to_string (kMaxItems) + " times, or {start, end} pairs for notes");
	std::string unit = a.value ("unit", std::string ("seconds"));
	if (unit != "seconds" && unit != "samples" && unit != "beats" && unit != "position")
		throw std::runtime_error ("unit: seconds, samples, beats (quarter notes from the project start) or position");
	double rate = 0;
	if (unit == "samples")
	{
		if (!a.contains ("sample_rate") || !a["sample_rate"].is_number () || a["sample_rate"].get<double> () < 8000 ||
		    a["sample_rate"].get<double> () > 384000)
			throw std::runtime_error ("unit samples needs sample_rate (8000 to 384000)");
		rate = a["sample_rate"].get<double> ();
	}
	else if (a.contains ("sample_rate"))
		throw std::runtime_error ("sample_rate is only for unit samples");
	double origin = 0;
	if (a.contains ("origin"))
	{
		if (unit != "seconds" && unit != "samples")
			throw std::runtime_error ("origin is only for seconds or samples (times in a clip that starts there)");
		origin = tm.parsePosition (a["origin"]);
	}
	bool hasRel = a.contains ("relative_to");
	double relBeats = hasRel ? tm.secondsToBeats (tm.parsePosition (a["relative_to"])) : 0;
	json out = json::array ();
	int errors = 0;
	for (auto& it : a["items"])
	{
		try
		{
			if (it.is_object ())
			{
				if (it.contains ("segment") || it.contains ("occurrence"))
					throw std::runtime_error ("arranger chain positions are not project times: map the segment's project range "
					                          "(source_from, source_to of the chain render) instead");
				if (!it.contains ("start") || !it.contains ("end"))
					throw std::runtime_error ("a pair is {start, end}");
				double s0 = toSeconds (tm, it["start"], unit, origin, rate), s1 = toSeconds (tm, it["end"], unit, origin, rate);
				if (s1 < s0)
					throw std::runtime_error ("end before start");
				json st = describe (tm, s0, relBeats, hasRel), en = describe (tm, s1, relBeats, hasRel);
				out.push_back ({{"start", st}, {"end", en}, {"length_beats", round6 (en["beats"].get<double> () - st["beats"].get<double> ())},
				                {"length_s", round6 (s1 - s0)}});
			}
			else
				out.push_back (describe (tm, toSeconds (tm, it, unit, origin, rate), relBeats, hasRel));
		}
		catch (const std::exception& e)
		{
			out.push_back ({{"error", e.what ()}});
			++errors;
		}
	}
	json r = {{"items", out}, {"unit", unit}};
	if (errors)
		r["errors"] = errors;
	if (a.contains ("origin"))
		r["origin"] = tm.format (origin);
	if (hasRel)
		r["relative_to"] = tm.format (tm.parsePosition (a["relative_to"]));
	r["rounding"] = "seconds and beats to 1e-6; pos to the tick (120 per sixteenth). A pair's start and end are converted "
	                "separately, so a note's length in beats follows the tempo across a change or a ramp.";
	return r;
}

} // namespace CubaseMcp::TimeBatch
