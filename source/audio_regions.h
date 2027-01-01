// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "audio_comp.h"

namespace CubaseMcp::Comp {

// One contiguous event per microphone. All cuts use project frames, while
// clip offsets, linear gains and the two outside fades remain per-event.
inline json regionPlan (const json& inventory, const json& args)
{
	checkRevision (inventory, args);
	const auto& tracks = inventory.at ("tracks");
	const auto& events = inventory.at ("events");
	const auto& sources = args.at ("sources");
	const auto& regions = args.at ("regions");
	if (!sources.is_array () || sources.size () != tracks.size () || sources.empty ())
		throw std::runtime_error ("give exactly one source event per linked track, in track order");
	if (!regions.is_array () || regions.size () > 128)
		throw std::runtime_error ("give at most 128 ordered regions");
	if (regions.empty () && !args.contains ("trim_start") && !args.contains ("trim_end"))
		return {{"applied", false}, {"unchanged", true}, {"slices", json::array ()},
		        {"project_id", inventory.at ("project_id")}, {"after_revision", inventory.at ("revision")}};
	auto fade = position (args.value ("crossfade_samples", json (0)));
	if (fade && (fade < 2 || fade > inventory.at ("sample_rate").get<int> () ||
	             args.value ("curve", "") != "cubase_default"))
		throw std::runtime_error ("crossfades need 2 samples to 1 second and curve cubase_default");
	json slices = json::array ();
	for (size_t n = 0; n < sources.size (); ++n)
	{
		auto source = std::find_if (events.begin (), events.end (), [&] (const json& ev) {
			return ev.at ("track_id") == tracks.at (n) && ev.at ("id") == sources.at (n);
		});
		if (source == events.end () || source->at ("muted") != false)
			throw std::runtime_error ("missing, muted or changed linked event");
		const auto& ev = *source;
		checkMapping (ev);
		auto start = position (ev.at ("start")), end = position (ev.at ("end"));
		auto left = position (args.value ("trim_start", ev.at ("start")));
		auto right = position (args.value ("trim_end", ev.at ("end")));
		if (left < start || right > end || left >= right)
			throw std::runtime_error ("trim exceeds visible event handles");
		for (auto& other : events)
			if (other.at ("track_id") == tracks.at (n) && other.at ("id") != ev.at ("id") &&
			    other.at ("start") < end && other.at ("end") > start)
				throw std::runtime_error ("overlapping source events require an isolated take");
		auto firstFade = position (ev.at ("fade_in")), lastFade = position (ev.at ("fade_out"));
		if ((firstFade && left != start) || (lastFade && right != end))
			throw std::runtime_error ("trim would move an existing fade");
		auto append = [&] (Sample a, Sample b, const json& edit) {
			bool first = a == left, last = b == right;
			Sample in = first ? firstFade : fade, out = last ? lastFade : fade;
			if (edit.contains ("fade_in") || edit.contains ("fade_out"))
			{
				if (fade || (first && firstFade && edit.contains ("fade_in")) ||
				    (last && lastFade && edit.contains ("fade_out")))
					throw std::runtime_error ("a fade conflicts with an existing fade or crossfade");
				in = position (edit.value ("fade_in", json (in)));
				out = position (edit.value ("fade_out", json (out)));
			}
			auto muted = edit.value ("mute", false);
			auto db = edit.value ("gain_db", 0.0);
			if (!std::isfinite (db) || db > 0 || db < -120 || (muted && (fade || db != 0)))
				throw std::runtime_error ("use attenuation from -120 to 0 dB or a mute without crossfade");
			Sample from = a - (first ? 0 : fade / 2), to = b + (last ? 0 : fade - fade / 2);
			if (a >= b || from < left || to > right || in + out >= to - from || b - a <= fade)
				throw std::runtime_error ("insufficient room for the cut, existing fade or overlap");
			slices.push_back ({{"event", ev.at ("id")}, {"track_id", tracks.at (n)}, {"start", from}, {"end", to},
			                   {"offset", position (ev.at ("offset")) + from - start}, {"muted", muted},
			                   {"gain", float (ev.at ("gain").get<double> () * std::pow (10.0, db / 20.0))},
			                   {"fade_in", in}, {"fade_out", out}, {"keep_in", first && firstFade > 0},
			                   {"keep_out", last && lastFade > 0}});
		};
		Sample cursor = left;
		auto unchanged = json::object ();
		for (auto& region : regions)
		{
			auto a = position (region.at ("start")), b = position (region.at ("end"));
			if (a < cursor || a >= b || b > right)
				throw std::runtime_error ("regions must be ordered, disjoint and inside every linked event");
			if (cursor < a) append (cursor, a, unchanged);
			append (a, b, region);
			cursor = b;
		}
		if (cursor < right) append (cursor, right, unchanged);
	}
	if (slices.size () + events.size () - sources.size () > 1024)
		throw std::runtime_error ("more than 1024 resulting events, split the request");
	if (fade && slices.size () == sources.size ())
		throw std::runtime_error ("crossfade needs an interior cut");
	return {{"slices", slices}, {"replace", sources}, {"mute_sources", json::array ()},
	        {"project_id", inventory.at ("project_id")}, {"sample_rate", inventory.at ("sample_rate")},
	        {"crossfade_samples", fade}, {"curve", fade ? "cubase_default" : "none"}};
}
} // namespace CubaseMcp::Comp
