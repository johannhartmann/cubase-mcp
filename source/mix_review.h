// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Mix findings (issue #59): measurements turned into a short, bounded list of places to listen to. Clipping and
// stereo cancellation risk come from the full mix per bar; competition in a band comes from compare_tracks (each
// track rendered on its own, with the ranges where two tracks sound in the band at the same time, issue #47). Each
// finding keeps what was measured apart from what is suggested, says how sure it is, and offers one reversible
// experiment where a track to change is known. No Cubase here: the caller renders and adds listening ranges.
#pragma once

#include "audio_analysis.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace CubaseMcp::MixReview {

using json = nlohmann::json;

struct Bar
{
	std::string from, to; // project positions of the segment
	Audio::SegmentStats st;
};

struct Options
{
	size_t maxFindings = 8;
	std::string focus;   // track id (or name) to make room for; "" = none
	double dipDb = -2;   // the level change an experiment tries
};

inline double r1 (double v) { return std::round (v * 10.0) / 10.0; }
inline double r2 (double v) { return std::round (v * 100.0) / 100.0; }

/** consecutive bars for which 'hit' holds, as [first, last] index ranges */
template <typename F>
std::vector<std::pair<size_t, size_t>> runs (const std::vector<Bar>& bars, F hit)
{
	std::vector<std::pair<size_t, size_t>> out;
	for (size_t i = 0; i < bars.size (); ++i)
		if (hit (bars[i]))
		{
			if (!out.empty () && out.back ().second + 1 == i)
				out.back ().second = i;
			else
				out.push_back ({i, i});
		}
	return out;
}

/** The findings. 'cmp' is compare_tracks' answer (or null with fewer than two tracks); 'ids' maps its track names to
 *  ids (compare_tracks names them; the ids are what tools take). */
inline json findings (const std::vector<Bar>& bars, const json& cmp, const std::map<std::string, std::string>& ids, const Options& o)
{
	struct F { double score; json j; };
	std::vector<F> all;
	auto idOf = [&] (const std::string& name) {
		auto it = ids.find (name);
		return it == ids.end () ? name : it->second;
	};
	// the loudest of the reviewed tracks (for a clipping experiment)
	std::string loudest;
	double loudestL = -INFINITY;
	if (cmp.is_object ())
		for (auto& t : cmp.value ("tracks", json::array ()))
			if (t.value ("integrated_lufs", json ()).is_number () && t["integrated_lufs"].get<double> () > loudestL)
				loudestL = t["integrated_lufs"], loudest = t.value ("track", std::string ());
	// --- clipping -------------------------------------------------------------------------------------------
	for (auto [a, b] : runs (bars, [] (const Bar& x) { return x.st.clipped > 0; }))
	{
		long n = 0;
		double peak = -INFINITY;
		for (size_t i = a; i <= b; ++i)
			n += bars[i].st.clipped, peak = std::max (peak, bars[i].st.peakDb);
		json f = {{"kind", "clipping"},
		          {"range", {{"from", bars[a].from}, {"to", bars[b].to}}},
		          {"measured", {{"clipped_samples", n}, {"peak_dbfs", r2 (peak)}}},
		          {"certainty", "measured: samples at full scale in the rendered mix"},
		          {"uncertainty", "the render is the output after the master inserts: a limiter there can hide clipping before it, and "
		                          "a few clipped samples are often inaudible"},
		          {"suggestion", "lower what is loudest in this passage, or the mix level, until it stops (a judgment call)"}};
		if (!loudest.empty ())
			f["tracks"] = json::array ({{{"id", idOf (loudest)}, {"name", loudest}}}),
			f["experiment"] = {{"kind", "dip"}, {"track", idOf (loudest)}, {"amount", -3.0}, {"from", bars[a].from}, {"to", bars[b].to},
			                   {"why", "the loudest of the reviewed tracks, 3 dB down only in this passage"}};
		all.push_back ({1000.0 + (double)n, f});
	}
	// --- stereo cancellation risk ---------------------------------------------------------------------------
	for (auto [a, b] : runs (bars, [] (const Bar& x) { return std::isfinite (x.st.correlation) && x.st.correlation < 0 && x.st.rmsDb > -50; }))
	{
		double worst = 1, side = -INFINITY;
		for (size_t i = a; i <= b; ++i)
		{
			worst = std::min (worst, bars[i].st.correlation);
			if (std::isfinite (bars[i].st.sideToMidDb))
				side = std::max (side, bars[i].st.sideToMidDb);
		}
		json f = {{"kind", "stereo_cancellation_risk"},
		          {"range", {{"from", bars[a].from}, {"to", bars[b].to}}},
		          {"measured", {{"correlation", r2 (worst)}, {"side_to_mid_db", std::isfinite (side) ? json (r1 (side)) : json (nullptr)}}},
		          {"certainty", "measured: left and right are out of phase more than in phase in this passage"},
		          {"uncertainty", "a wide effect can do this on purpose; how much is lost depends on the mono playback. The mix "
		                          "render does not say which track causes it"},
		          {"suggestion", "listen to the passage in mono; if something disappears, narrow or re-phase that track"},
		          {"experiment", nullptr},
		          {"why_no_experiment", "no single track is measured as the cause; solo the wide tracks to find it"}};
		all.push_back ({500.0 - worst * 100, f});
	}
	// --- competition in a band, where both sound at the same time -------------------------------------------
	if (cmp.is_object ())
		for (auto& c : cmp.value ("conflicts", json::array ()))
			for (auto& p : c.value ("overlap", json::array ()))
			{
				auto ranges = p.value ("strongest_ranges", json::array ());
				if (ranges.empty () || !p.contains ("tracks") || p["tracks"].size () != 2)
					continue;
				const json& rg = ranges[0];
				std::string n0 = p["tracks"][0], n1 = p["tracks"][1];
				json levels = c.value ("levels_db", json::object ());
				double l0 = levels.value (n0, -INFINITY), l1 = levels.value (n1, -INFINITY);
				// whom to turn down: the one that is not the focus; without a focus, the louder one in this band
				std::string down;
				if (!o.focus.empty () && (idOf (n0) == o.focus || n0 == o.focus))
					down = n1;
				else if (!o.focus.empty () && (idOf (n1) == o.focus || n1 == o.focus))
					down = n0;
				else
					down = l0 >= l1 ? n0 : n1;
				std::string keep = down == n0 ? n1 : n0;
				std::string band = c.value ("band", std::string ());
				json f = {{"kind", "band_competition"},
				          {"band", band},
				          {"hz", c.value ("hz", json ())},
				          {"tracks", json::array ({{{"id", idOf (n0)}, {"name", n0}}, {{"id", idOf (n1)}, {"name", n1}}})},
				          {"range", {{"from", rg.value ("from", std::string ())}, {"to", rg.value ("to", std::string ())}}},
				          {"measured", {{"levels_db", levels}, {"overlap_fraction", p.value ("overlap_fraction", json ())}, {"overlap_s", p.value ("overlap_s", json ())},
				                        {"range_level_db", rg.value ("level_db", json ())}}},
				          {"certainty", "measured: both are strong in " + band + " and sound there at the same time in this range"},
				          {"uncertainty", "possible masking, not proof: each track was rendered on its own, so side-chains and bus "
				                          "processing can make the mix sound different; whether it matters is a listening decision"},
				          {"suggestion", "make room for " + keep + ": " + down + " a little lower in this passage (or an EQ dip in " + band +
				                             " on " + down + ")"},
				          {"experiment", {{"kind", "dip"}, {"track", idOf (down)}, {"amount", o.dipDb}, {"from", rg.value ("from", std::string ())},
				                          {"to", rg.value ("to", std::string ())},
				                          {"why", down + " " + json (r1 (o.dipDb)).dump () + " dB only in this passage (section-local automation)"}}},
				          {"alternative", {{"kind", "eq_cut"}, {"track", idOf (down)}, {"band", band}, {"amount", -3.0},
				                           {"scope", "whole track: a channel EQ change is not limited to this passage"}}}};
				double score = 100.0 * p.value ("overlap_fraction", 0.0) + rg.value ("level_db", -100.0) / 10.0;
				all.push_back ({score, f});
			}
	std::stable_sort (all.begin (), all.end (), [] (const F& x, const F& y) { return x.score > y.score; });
	json out = json::array ();
	for (size_t i = 0; i < all.size () && i < o.maxFindings; ++i)
	{
		json f = all[i].j;
		f["id"] = "f" + std::to_string (i + 1);
		out.push_back (f);
	}
	return {{"findings", out}, {"more", all.size () > o.maxFindings ? (int)(all.size () - o.maxFindings) : 0}};
}

/** the centre of a band's [lo, hi] Hz (geometric), for an EQ experiment */
inline double bandCentre (const json& hz)
{
	if (hz.is_array () && hz.size () == 2 && hz[0].is_number () && hz[1].is_number () && hz[0].get<double> () > 0)
		return std::round (std::sqrt (hz[0].get<double> () * hz[1].get<double> ()));
	return 1000;
}

} // namespace CubaseMcp::MixReview
