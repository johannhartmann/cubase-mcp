// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp::Comp {
using json = nlohmann::json;
using Sample = int64_t;
inline Sample sample (double seconds, int rate)
{
	if (!std::isfinite (seconds) || std::abs (seconds) > 1e8 || rate < 8000 || rate > 384000)
		throw std::runtime_error ("invalid sample position or project rate");
	return std::llround (seconds * rate);
}

inline Sample position (const json& value)
{
	if (!value.is_number_integer () || value < 0 || value > 100000000000000LL)
		throw std::runtime_error ("expected a nonnegative project sample index");
	return value.get<Sample> ();
}

// The inventory, including track order, is the optimistic edit precondition.
inline std::string revision (const json& inventory)
{
	uint64_t hash = 14695981039346656037ull;
	for (unsigned char c : inventory.dump ())
		hash = (hash ^ c) * 1099511628211ull;
	return std::to_string (hash);
}

// Sweep half-open intervals independently per track. Tied priority after a
// split is host-dependent. Never claim that vertical position breaks a tie.
inline json intervals (const json& events)
{
	using Ids = std::set<std::string>;
	struct Edges { Ids start, end; };
	std::map<std::string, std::map<Sample, Edges>> edges;
	std::map<std::string, int> priority;
	for (auto& ev : events)
	{
		auto id = ev.at ("id").get<std::string> ();
		if (!priority.emplace (id, ev.at ("priority").get<int> ()).second)
			throw std::runtime_error ("ambiguous audio event ID");
		if (ev.at ("muted") == true) continue;
		auto& track = edges[ev.at ("track_id").get<std::string> ()];
		track[position (ev.at ("start"))].start.insert (id);
		track[position (ev.at ("end"))].end.insert (id);
	}
	json out = json::array ();
	for (auto& [track, cuts] : edges)
	{
		Ids playing;
		Sample last = 0;
		for (auto& [at, edge] : cuts)
		{
			if (!playing.empty ())
			{
				if (playing.size () > 64) throw std::runtime_error ("too many overlapping takes");
				int best = priority.at (*playing.begin ());
				for (auto& id : playing) best = std::max (best, priority.at (id));
				json winner = nullptr;
				for (auto& id : playing)
					if (priority.at (id) == best)
					{
						if (!winner.is_null ()) { winner = nullptr; break; }
						winner = id;
					}
				out.push_back ({{"track_id", track}, {"start", last}, {"end", at},
				                {"candidates", playing}, {"active", winner}});
			}
			for (auto& id : edge.end) playing.erase (id);
			playing.insert (edge.start.begin (), edge.start.end ());
			last = at;
		}
	}
	return out;
}

inline void checkRevision (const json& inventory, const json& args)
{
	if (inventory.at ("project_id") != args.at ("project_id")) throw std::runtime_error ("active project changed");
	if (inventory.at ("revision") != args.at ("revision")) throw std::runtime_error ("stale takes, read get_audio_takes again");
}

inline void checkMapping (const json& event)
{
	if (event.at ("stretch").is_null () || event.at ("pitch_cents").is_null ())
		throw std::runtime_error ("cannot verify time stretch and pitch on this source");
	if (event.at ("stretch") != 1.0 || event.at ("pitch_cents") != 0)
		throw std::runtime_error ("render stretched or pitch-shifted takes before editing");
}

inline json plan (const json& inventory, const json& args, bool audition = false)
{
	checkRevision (inventory, args);
	auto& events = inventory.at ("events");
	auto& tracks = inventory.at ("tracks");
	auto& spans = args.at ("segments");
	const auto rate = inventory.at ("sample_rate").get<int> ();
	if (!spans.is_array () || spans.empty () || spans.size () > 64 || (audition && spans.size () != 1))
		throw std::runtime_error ("give 1 to 64 segments or one audition segment");
	auto fade = position (args.value ("crossfade_samples", json (0)));
	if (fade > rate || (fade && (spans.size () < 2 || fade < 2))) throw std::runtime_error ("invalid overlap length");
	json slices = json::array (), silence = json::array ();
	Sample first = position (spans.front ().at ("start")), cursor = first;
	for (auto& span : spans)
	{
		auto a = position (span.at ("start")), b = position (span.at ("end"));
		if (a != cursor || b - a <= fade || b - a < rate / 1000)
			throw std::runtime_error ("segments must be ordered, contiguous and longer than their fades");
		cursor = b;
		auto it = std::find_if (events.begin (), events.end (), [&] (const json& r) { return r.at ("id") == span.at ("event"); });
		if (it == events.end ()) throw std::runtime_error ("missing audio source");
		if (!slices.empty () && slices.back ().at ("event") == span.at ("event"))
			throw std::runtime_error ("merge adjacent segments of the same take");
		const Sample in = slices.empty () ? 0 : fade, out = slices.size () + 1 == spans.size () ? 0 : fade;
		const Sample left = a - in / 2, right = b + out - out / 2;
		const auto start = position (it->at ("start")), end = position (it->at ("end"));
		if (left < start || right > end) throw std::runtime_error ("insufficient recorded handles within source event");
		checkMapping (*it);
		auto fi = position (it->at ("fade_in")), fo = position (it->at ("fade_out"));
		if ((fi && left < start + fi && (left != start || in)) ||
		    (fo && right > end - fo && (right != end || out)))
			throw std::runtime_error ("source fade intersects a cut");
		slices.push_back ({{"event", span.at ("event")}, {"start", left}, {"end", right},
		                   {"offset", position (it->at ("offset")) + left - start},
		                   {"fade_in", left == start && !in ? fi : in}, {"fade_out", right == end && !out ? fo : out},
		                   {"reason", span.value ("reason", "")}});
	}
	if (audition && cursor - first > rate * 30LL) throw std::runtime_error ("audition at most 30 seconds");
	int priority = 0;
	for (auto& ev : events)
	{
		auto left = position (ev.at ("start")), right = position (ev.at ("end"));
		if (left >= cursor || right <= first) continue;
		if (ev.at ("track_id") == tracks.front ())
		{
			if (!audition && tracks.size () > 1)
				throw std::runtime_error ("use an empty duplicate as the first track for separate takes");
			int p = ev.at ("priority").get<int> ();
			if (p >= 1000000) throw std::runtime_error ("no safe priority above existing takes");
			priority = std::max (priority, p + 1);
		}
		else if (!audition && ev.at ("muted") == false)
		{
			if (left < first || right > cursor)
				throw std::runtime_error ("a separate source extends beyond the comp, include its full range");
			silence.push_back (ev.at ("id"));
		}
	}
	return {{"slices", slices}, {"mute_sources", silence}, {"priority", priority}, {"destination", tracks.front ()},
	        {"project_id", inventory.at ("project_id")}, {"sample_rate", rate}, {"crossfade_samples", fade}};
}
} // namespace CubaseMcp::Comp
