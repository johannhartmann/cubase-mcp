// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Mix findings (issue #59): measurements turned into a short, bounded list of places to listen to. From the full mix
// per bar: clipping, stereo cancellation risk, level spikes and jumps, a band building up (low end, harshness,
// sibilance) or the low end dropping out, the stereo image collapsing, and dynamics squashed against the rest of the
// range. Competition in a band comes from compare_tracks (each track rendered on its own, with the ranges where two
// tracks sound in the band at the same time, issue #47); with those per-track renders a finding of the mix can also
// name the track that carries it. Each finding keeps what was measured apart from what is suggested, says how sure it
// is, what to listen for, and offers reversible experiments where a track to change is known, each with a preview of
// what it would touch and for how long. No Cubase here: the caller renders and adds listening ranges.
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

//------------------------------------------------------------------------
// Thresholds. All "more than elsewhere" findings compare a bar with the median of the reviewed range itself, not
// with a genre norm: a mix is its own baseline, and a passage that differs on purpose is still worth one listen.
//------------------------------------------------------------------------
/** bars quieter than this (RMS dBFS) are silence, tails or count-ins: no tonal, width, dynamics or level finding */
constexpr double kQuietBarDb = -50.0;
/** a median needs a few bars: with fewer loud bars "more than elsewhere" would compare a bar with itself */
constexpr size_t kMinBarsForBaseline = 4;
/** correlation below 0: left and right more out of phase than in phase, so a mono fold loses more than 3 dB */
constexpr double kCancelCorrelation = 0.0;
/** a bar (or two) this much louder (RMS) than the bars on both sides: far beyond the 1-2 dB of normal movement */
constexpr double kSpikeDb = 6.0;
constexpr size_t kSpikeMaxBars = 2; // longer than that is a section, not a spike
/** a step this large between two neighbouring bars that both sound: a section change or a mistake */
constexpr double kJumpDb = 8.0;
/** a band group's share of the total power this much above its median: a clear tonal shift (about 2.5x the power) */
constexpr double kBuildupDb = 4.0;
/** and the group holds at least this share (dB, about 0.3 %): a rise in a nearly empty band is not audible */
constexpr double kBuildupMinShareDb = -25.0;
/** the low end this much below its median share while the bar is not quieter than the median: the bottom drops out */
constexpr double kThinDb = 8.0;
/** width collapse only where the range is otherwise wide (side within this of mid) ... */
constexpr double kWideMedianDb = -15.0;
/** ... and side-to-mid falls this much below its median: close to mono */
constexpr double kWidthDropDb = 10.0;
/** exact mono (no side at all, -inf) counts as this side-to-mid, so mono bars take part in the median */
constexpr double kMonoFloorDb = -60.0;
/** peak-to-RMS this much below its median in a bar at least as loud as the median: heavier limiting or compression
 *  here (or a denser arrangement); 4 dB is beyond what a change of instrumentation alone usually does */
constexpr double kCrestDropDb = 4.0;
/** a track counts as the likely carrier of a band finding when it holds at least this share of the reviewed tracks'
 *  power in the band there (below that, several tracks share it and dipping one says little) */
constexpr double kCarrierShare = 0.4;
/** at most this many findings of one kind: a condition all over the song gets three spots, the rest is counted */
constexpr size_t kMaxPerKind = 3;

struct Bar
{
	std::string from, to; // project positions of the segment
	Audio::SegmentStats st;
	std::map<std::string, double> bands; // band -> mean power dBFS (empty: not measured)
};

/** one reviewed track over the same bars (its own render), to name the track behind a finding of the mix */
struct TrackBars
{
	std::string name, id;
	std::vector<Audio::SegmentStats> st;
	std::vector<std::map<std::string, double>> bands;
};

struct Options
{
	size_t maxFindings = 8;
	std::string focus;   // track id (or name) to make room for; "" = none
	double dipDb = -2;   // the level change an experiment tries
};

inline double r1 (double v) { return std::round (v * 10.0) / 10.0; }
inline double r2 (double v) { return std::round (v * 100.0) / 100.0; }
inline json num1 (double v) { return std::isfinite (v) ? json (r1 (v)) : json (nullptr); }

/** consecutive indexes in [0, n) for which 'hit' holds, as [first, last] ranges */
template <typename F>
std::vector<std::pair<size_t, size_t>> runsIdx (size_t n, F hit)
{
	std::vector<std::pair<size_t, size_t>> out;
	for (size_t i = 0; i < n; ++i)
		if (hit (i))
		{
			if (!out.empty () && out.back ().second + 1 == i)
				out.back ().second = i;
			else
				out.push_back ({i, i});
		}
	return out;
}

/** consecutive bars for which 'hit' holds, as [first, last] index ranges */
template <typename F>
std::vector<std::pair<size_t, size_t>> runs (const std::vector<Bar>& bars, F hit)
{
	return runsIdx (bars.size (), [&] (size_t i) { return hit (bars[i]); });
}

inline double median (std::vector<double> v)
{
	v.erase (std::remove_if (v.begin (), v.end (), [] (double x) { return !std::isfinite (x); }), v.end ());
	if (v.empty ())
		return NAN;
	std::sort (v.begin (), v.end ());
	return v.size () % 2 ? v[v.size () / 2] : (v[v.size () / 2 - 1] + v[v.size () / 2]) / 2;
}

inline double toPow (double db) { return std::isfinite (db) ? std::pow (10.0, db / 10.0) : 0.0; }
inline double toDb (double p) { return p > 0 ? 10.0 * std::log10 (p) : -INFINITY; }

/** power of a group of bands (dB), and its share of all bands (dB, 0 = all of it) */
inline double groupDb (const std::map<std::string, double>& bands, const std::vector<std::string>& group)
{
	double p = 0;
	for (auto& g : group)
		if (auto it = bands.find (g); it != bands.end ())
			p += toPow (it->second);
	return toDb (p);
}
inline double shareDb (const std::map<std::string, double>& bands, const std::vector<std::string>& group)
{
	double all = 0;
	for (auto& [k, v] : bands)
		all += toPow (v);
	return all > 0 ? groupDb (bands, group) - toDb (all) : -INFINITY;
}

/** the centre (Hz) for an EQ cut in a band: geometric centre; brilliance at 8 kHz, where sibilance sits */
inline double cutHz (const std::string& band)
{
	if (band == "brilliance")
		return 8000;
	double lo = 0, hi = 0;
	if (Audio::bandRange (band, lo, hi) && lo > 0)
		return std::round (std::sqrt (lo * hi));
	return 1000;
}

/** the centre of a band's [lo, hi] Hz (geometric), for an EQ experiment */
inline double bandCentre (const json& hz)
{
	if (hz.is_array () && hz.size () == 2 && hz[0].is_number () && hz[1].is_number () && hz[0].get<double> () > 0)
		return std::round (std::sqrt (hz[0].get<double> () * hz[1].get<double> ()));
	return 1000;
}

inline json trackRef (const std::string& id, const std::string& name) { return {{"id", id}, {"name", name}}; }

/** a section-local level dip: the preview says what it touches and that it stays inside the range */
inline json dipExperiment (const std::string& id, const std::string& name, double amount, const std::string& from, const std::string& to,
                           const std::string& why, const std::string& band = "")
{
	json e = {{"kind", "dip"}, {"track", id}, {"amount", amount}, {"from", from}, {"to", to}, {"why", why},
	          {"preview", {{"tracks", json::array ({trackRef (id, name)})},
	                       {"parameters", {{"volume_automation_db", amount}}},
	                       {"scope", "only " + from + " to " + to + ": volume automation, the lane is kept outside the range"},
	                       {"whole_track", false}}}};
	if (!band.empty ())
		e["band"] = band;
	return e;
}

/** a channel EQ cut (a free band, else the one doing least): whole track, so the preview says so and the call needs confirm_whole_track */
inline json eqCutExperiment (const std::string& id, const std::string& name, const std::string& band, double hz, double amount,
                             const std::string& from, const std::string& to, const std::string& why)
{
	return {{"kind", "eq_cut"}, {"track", id}, {"band", band}, {"freq_hz", hz}, {"amount", amount}, {"from", from}, {"to", to}, {"why", why},
	        {"preview", {{"tracks", json::array ({trackRef (id, name)})},
	                     {"parameters", {{"eq", "a free band of the channel EQ (else the one doing least, put back by the revert), Parametric II, " + json (hz).dump () + " Hz, " + json (r1 (amount)).dump () + " dB, Q 1.4"}}},
	                     {"scope", "WHOLE TRACK: a channel EQ is not limited to " + from + " to " + to + "; only that range is measured"},
	                     {"whole_track", true},
	                     {"needs", "confirm_whole_track: true (without it, try_mix_experiment only shows this preview)"}}}};
}

/** The findings. 'cmp' is compare_tracks' answer (or null with fewer than two tracks); 'ids' maps its track names to
 *  ids (compare_tracks names them; the ids are what tools take). 'tracks': the same tracks per bar (optional). */
inline json findings (const std::vector<Bar>& bars, const json& cmp, const std::map<std::string, std::string>& ids, const Options& o,
                      const std::vector<TrackBars>& tracks = {})
{
	struct F { double score; json j; };
	std::vector<F> all;
	auto idOf = [&] (const std::string& name) {
		auto it = ids.find (name);
		return it == ids.end () ? name : it->second;
	};
	auto rangeOf = [&] (size_t a, size_t b) { return json {{"from", bars[a].from}, {"to", bars[b].to}}; };
	const bool perTrack = !tracks.empty () && std::all_of (tracks.begin (), tracks.end (), [&] (const TrackBars& t) { return t.st.size () == bars.size (); });
	auto isFocus = [&] (const TrackBars& t) { return !o.focus.empty () && (t.id == o.focus || t.name == o.focus); };

	// the baseline of the range: medians over the bars that sound
	std::vector<size_t> loud;
	for (size_t i = 0; i < bars.size (); ++i)
		if (bars[i].st.rmsDb > kQuietBarDb)
			loud.push_back (i);
	const bool baseline = loud.size () >= kMinBarsForBaseline;
	auto medianOf = [&] (auto value) {
		std::vector<double> v;
		for (size_t i : loud)
			v.push_back (value (bars[i]));
		return median (v);
	};
	const double medRms = medianOf ([] (const Bar& b) { return b.st.rmsDb; });
	auto isLoud = [&] (size_t i) { return bars[i].st.rmsDb > kQuietBarDb; };

	// the loudest of the reviewed tracks (for a clipping experiment without per-bar evidence)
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
		          {"range", rangeOf (a, b)},
		          {"measured", {{"clipped_samples", n}, {"peak_dbfs", r2 (peak)}}},
		          {"certainty", "measured: samples at full scale in the rendered mix"},
		          {"uncertainty", "the render is the output after the master inserts: a limiter there can hide clipping before it, and "
		                          "a few clipped samples are often inaudible"},
		          {"listen_for", "crackle or a hard edge on the loudest hits"},
		          {"suggestion", "lower what is loudest in this passage, or the mix level, until it stops (a judgment call)"}};
		// the track with the highest peak in these bars, else the loudest overall
		std::string who, whoName;
		double best = -INFINITY;
		if (perTrack)
			for (auto& t : tracks)
				for (size_t i = a; i <= b; ++i)
					if (t.st[i].peakDb > best)
						best = t.st[i].peakDb, who = t.id, whoName = t.name;
		if (who.empty () && !loudest.empty ())
			who = idOf (loudest), whoName = loudest;
		if (!who.empty ())
		{
			f["tracks"] = json::array ({trackRef (who, whoName)});
			if (std::isfinite (best))
				f["measured"]["track_peak_dbfs"] = r2 (best);
			f["experiment"] = dipExperiment (who, whoName, -3.0, bars[a].from, bars[b].to,
			                                 std::isfinite (best) ? "the track with the highest peak here, 3 dB down only in this passage"
			                                                      : "the loudest of the reviewed tracks, 3 dB down only in this passage");
		}
		else
			f["experiment"] = nullptr, f["why_no_experiment"] = "no track measured: pass 'tracks' to find the loudest one here";
		all.push_back ({1000.0 + (double)n, f});
	}

	// --- stereo cancellation risk ---------------------------------------------------------------------------
	for (auto [a, b] : runs (bars, [] (const Bar& x) { return std::isfinite (x.st.correlation) && x.st.correlation < kCancelCorrelation && x.st.rmsDb > kQuietBarDb; }))
	{
		double worst = 1, side = -INFINITY;
		for (size_t i = a; i <= b; ++i)
		{
			worst = std::min (worst, bars[i].st.correlation);
			if (std::isfinite (bars[i].st.sideToMidDb))
				side = std::max (side, bars[i].st.sideToMidDb);
		}
		// what a mono fold keeps: mid / (mid + side)
		double monoLoss = std::isfinite (side) ? -10.0 * std::log10 (1.0 + std::pow (10.0, side / 10.0)) : NAN;
		json f = {{"kind", "stereo_cancellation_risk"},
		          {"range", rangeOf (a, b)},
		          {"measured", {{"correlation", r2 (worst)}, {"side_to_mid_db", num1 (side)}, {"mono_level_change_db", num1 (monoLoss)}}},
		          {"certainty", "measured: left and right are out of phase more than in phase in this passage"},
		          {"uncertainty", "a wide effect can do this on purpose; how much is lost depends on the mono playback (phone, club)"},
		          {"listen_for", "switch the Control Room to mono: does something get thin or disappear?"},
		          {"suggestion", "listen to the passage in mono; if something disappears, narrow or re-phase that track"}};
		// the reviewed track that is itself out of phase here
		std::string who, whoName;
		double tc = 1;
		if (perTrack)
			for (auto& t : tracks)
				for (size_t i = a; i <= b; ++i)
					if (t.st[i].rmsDb > kQuietBarDb && std::isfinite (t.st[i].correlation) && t.st[i].correlation < tc)
						tc = t.st[i].correlation, who = t.id, whoName = t.name;
		if (!who.empty () && tc < kCancelCorrelation)
		{
			f["tracks"] = json::array ({trackRef (who, whoName)});
			f["measured"]["track_correlation"] = r2 (tc);
			f["certainty"] = "measured: left and right are out of phase more than in phase in this passage, and " + whoName + " is on its own";
			f["experiment"] = dipExperiment (who, whoName, -6.0, bars[a].from, bars[b].to,
			                                 whoName + " 6 dB down in this passage: if the mono loss shrinks, it is the cause (a dip does not fix the phase)");
		}
		else
			f["experiment"] = nullptr,
			f["why_no_experiment"] = perTrack ? "none of the reviewed tracks is out of phase on its own: the cancellation comes from how they add up, or from a bus"
			                                  : "the mix render does not say which track causes it: pass 'tracks' (the wide ones) to find it";
		all.push_back ({500.0 - worst * 100, f});
	}

	// --- level spikes and jumps -----------------------------------------------------------------------------
	std::vector<bool> inSpike (bars.size (), false);
	if (bars.size () >= 3)
		for (size_t a = 1; a + 1 < bars.size (); ++a)
			for (size_t len = 1; len <= kSpikeMaxBars && a + len < bars.size (); ++len)
			{
				size_t b = a + len - 1;
				double lo = std::min (bars[a].st.rmsDb, bars[b].st.rmsDb);
				double before = bars[a - 1].st.rmsDb, after = bars[b + 1].st.rmsDb;
				if (!isLoud (a) || !std::isfinite (before) || !std::isfinite (after) || lo - std::max (before, after) < kSpikeDb)
					continue;
				if (std::any_of (inSpike.begin () + a, inSpike.begin () + b + 1, [] (bool x) { return x; }))
					break;
				double over = lo - std::max (before, after);
				for (size_t i = a; i <= b; ++i)
					inSpike[i] = true;
				json f = {{"kind", "level_spike"},
				          {"range", rangeOf (a, b)},
				          {"measured", {{"rms_dbfs", r1 (lo)}, {"above_neighbours_db", r1 (over)}, {"before_rms_dbfs", num1 (before)}, {"after_rms_dbfs", num1 (after)}}},
				          {"certainty", "measured: this passage is much louder (RMS) than the bar before and the bar after"},
				          {"uncertainty", "possibly intentional (a hit, a fill, a riser); RMS per bar is not perceived loudness"},
				          {"listen_for", "does it jump out, or is it the accent it should be?"},
				          {"suggestion", "if it jumps out, bring the track that rises here down in this passage only"}};
				std::string who, whoName;
				double rise = 0;
				if (perTrack)
					for (auto& t : tracks)
					{
						double in = 0, out = (toPow (t.st[a - 1].rmsDb) + toPow (t.st[b + 1].rmsDb)) / 2;
						for (size_t i = a; i <= b; ++i)
							in += toPow (t.st[i].rmsDb) / (double)(b - a + 1);
						if (in - out > rise)
							rise = in - out, who = t.id, whoName = t.name;
					}
				if (!who.empty ())
				{
					f["tracks"] = json::array ({trackRef (who, whoName)});
					f["experiment"] = dipExperiment (who, whoName, -std::min (6.0, std::round (over / 2)), bars[a].from, bars[b].to,
					                                 whoName + " rises most here; down only in this passage");
				}
				else
					f["experiment"] = nullptr, f["why_no_experiment"] = "no track measured: pass 'tracks' to find the one that rises here";
				all.push_back ({300.0 + over * 10, f});
				break;
			}
	for (size_t i = 0; i + 1 < bars.size (); ++i)
	{
		double x = bars[i].st.rmsDb, y = bars[i + 1].st.rmsDb;
		if (!isLoud (i) || !isLoud (i + 1) || inSpike[i] || inSpike[i + 1] || std::fabs (y - x) < kJumpDb)
			continue;
		json f = {{"kind", "level_jump"},
		          {"range", rangeOf (i, i + 1)},
		          {"measured", {{"from_rms_dbfs", r1 (x)}, {"to_rms_dbfs", r1 (y)}, {"change_db", r1 (y - x)}}},
		          {"certainty", "measured: the RMS level changes this much from one bar to the next"},
		          {"uncertainty", "most likely a new section on purpose; worth one listen to the transition"},
		          {"listen_for", "is the change of level the one you want, or does the transition feel abrupt?"},
		          {"suggestion", "if abrupt: a short ramp on the tracks that enter or leave (automation_gesture)"},
		          {"experiment", nullptr},
		          {"why_no_experiment", "a section change is an arrangement decision, not one track's level"}};
		all.push_back ({60.0 + std::fabs (y - x), f});
	}

	// --- tonal build-up and a low end that drops out ---------------------------------------------------------
	struct Tonal { const char* kind; const char* label; std::vector<std::string> bands; const char* listenFor; const char* suggestion; };
	const Tonal tonal[] = {
	    {"low_end_buildup", "20-250 Hz", {"sub", "bass"}, "boom or mud: does the low end blur kick and bass, or swell?",
	     "less low end from the track that carries it here"},
	    {"harshness_buildup", "2-6 kHz", {"high_mid", "presence"}, "harshness or fatigue: do vocals, guitars or cymbals get piercing?",
	     "less 2-6 kHz from the track that carries it here"},
	    {"sibilance_buildup", "6-20 kHz", {"brilliance"}, "sibilance or hiss: are S and T sounds or hi-hats sharp?",
	     "less top end (or a de-esser) on the track that carries it here"}};
	const bool haveBands = baseline && std::all_of (loud.begin (), loud.end (), [&] (size_t i) { return !bars[i].bands.empty (); });
	for (auto& tg : tonal)
	{
		if (!haveBands)
			break;
		double med = medianOf ([&] (const Bar& b) { return shareDb (b.bands, tg.bands); });
		if (!std::isfinite (med))
			continue;
		auto share = [&] (size_t i) { return shareDb (bars[i].bands, tg.bands); };
		size_t kept = 0;
		for (auto [a, b] : runsIdx (bars.size (), [&] (size_t i) { return isLoud (i) && share (i) >= med + kBuildupDb && share (i) >= kBuildupMinShareDb; }))
		{
			double top = -INFINITY;
			for (size_t i = a; i <= b; ++i)
				top = std::max (top, share (i));
			if (2 * (b - a + 1) > loud.size ())
				continue; // most of the range: that is the mix's balance, not a build-up in a passage
			json f = {{"kind", tg.kind},
			          {"range", rangeOf (a, b)},
			          {"measured", {{"band_hz", tg.label}, {"share_db", r1 (top)}, {"median_share_db", r1 (med)}, {"above_median_db", r1 (top - med)}}},
			          {"certainty", std::string ("measured: ") + tg.label + " takes a clearly larger part of the mix's power here than in the rest of the range"},
			          {"uncertainty", "compared with this range's own median, not with a reference or a genre: possibly intentional "
			                          "(a drop, a brighter chorus). Band power is not loudness as heard"},
			          {"listen_for", tg.listenFor},
			          {"suggestion", tg.suggestion}};
			// the carrier: the reviewed track with most of the group's power in these bars
			std::string who, whoName;
			double bestP = 0, total = 0;
			std::string bestBand = tg.bands.back ();
			if (perTrack)
				for (auto& t : tracks)
				{
					if (t.bands.size () != bars.size ())
						continue;
					double p = 0;
					std::map<std::string, double> per;
					for (size_t i = a; i <= b; ++i)
						for (auto& g : tg.bands)
							if (auto it = t.bands[i].find (g); it != t.bands[i].end ())
								p += toPow (it->second), per[g] += toPow (it->second);
					total += p;
					if (p > bestP)
					{
						bestP = p, who = t.id, whoName = t.name;
						double bp = -1;
						for (auto& [g, v] : per)
							if (v > bp)
								bp = v, bestBand = g;
					}
				}
			if (!who.empty () && total > 0 && bestP / total >= kCarrierShare)
			{
				f["tracks"] = json::array ({trackRef (who, whoName)});
				f["measured"]["carrier_share"] = r2 (bestP / total);
				f["experiment"] = dipExperiment (who, whoName, o.dipDb, bars[a].from, bars[b].to,
				                                 whoName + " carries " + std::to_string ((int)std::round (100 * bestP / total)) + " % of the reviewed tracks' " +
				                                     tg.label + " here; down only in this passage", bestBand);
				f["alternatives"] = json::array ({eqCutExperiment (who, whoName, bestBand, cutHz (bestBand), -3.0, bars[a].from, bars[b].to,
				                                                   "a cut where " + whoName + " is strongest in " + tg.label + "; it changes the whole track")});
			}
			else
				f["experiment"] = nullptr,
				f["why_no_experiment"] = perTrack ? "no single reviewed track carries most of it here" : "no track measured: pass 'tracks' to find the one that carries it";
			all.push_back ({200.0 + (top - med) * 10, f});
			if (++kept >= kMaxPerKind)
				break;
		}
	}
	if (haveBands)
	{
		const std::vector<std::string> low = {"sub", "bass"};
		double med = medianOf ([&] (const Bar& b) { return shareDb (b.bands, low); });
		auto share = [&] (size_t i) { return shareDb (bars[i].bands, low); };
		if (std::isfinite (med) && med >= kBuildupMinShareDb)
			for (auto [a, b] : runsIdx (bars.size (), [&] (size_t i) { return isLoud (i) && bars[i].st.rmsDb >= medRms && share (i) <= med - kThinDb; }))
			{
				double lowest = INFINITY;
				for (size_t i = a; i <= b; ++i)
					lowest = std::min (lowest, share (i));
				all.push_back ({80.0 + (med - lowest), {{"kind", "thin_low_end"},
				                                         {"range", rangeOf (a, b)},
				                                         {"measured", {{"band_hz", "20-250 Hz"}, {"share_db", num1 (lowest)}, {"median_share_db", r1 (med)}}},
				                                         {"certainty", "measured: the low end drops out while the passage stays as loud as the rest"},
				                                         {"uncertainty", "often intentional (a breakdown, a filter sweep)"},
				                                         {"listen_for", "does the passage feel thin or small compared with what comes before?"},
				                                         {"suggestion", "if unintended: check what plays the bass here"},
				                                         {"experiment", nullptr},
				                                         {"why_no_experiment", "nothing to turn down: the experiments only take away"}}});
			}
	}

	// --- width collapse ---------------------------------------------------------------------------------------
	if (baseline)
	{
		auto width = [] (const Bar& b) { return std::isnan (b.st.sideToMidDb) ? NAN : std::max (b.st.sideToMidDb, kMonoFloorDb); };
		double med = medianOf (width);
		if (std::isfinite (med) && med >= kWideMedianDb)
		{
			size_t kept = 0;
			for (auto [a, b] : runsIdx (bars.size (), [&] (size_t i) {
				     double s = width (bars[i]);
				     return isLoud (i) && !std::isnan (s) && s <= med - kWidthDropDb;
			     }))
			{
				double narrow = INFINITY;
				for (size_t i = a; i <= b; ++i)
					narrow = std::min (narrow, width (bars[i]));
				all.push_back ({150.0 + std::min (40.0, med - narrow) * 2,
				                {{"kind", "width_collapse"},
				                 {"range", rangeOf (a, b)},
				                 {"measured", {{"side_to_mid_db", num1 (narrow)}, {"median_side_to_mid_db", r1 (med)}}},
				                 {"certainty", "measured: the stereo image is much narrower here than in the rest of the range"},
				                 {"uncertainty", "often intentional (a mono verse, a focused intro)"},
				                 {"listen_for", "does the passage collapse to the centre when it should stay wide?"},
				                 {"suggestion", "if unintended: check which wide parts are missing or panned to the centre here"},
				                 {"experiment", nullptr},
				                 {"why_no_experiment", "width is not changed by these experiments (they only dip a level or cut a band)"}}});
				if (++kept >= kMaxPerKind)
					break;
			}
		}
	}

	// --- dynamics squashed against the rest -----------------------------------------------------------------
	if (baseline)
	{
		auto crest = [&] (size_t i) { return bars[i].st.peakDb - bars[i].st.rmsDb; };
		double med = medianOf ([] (const Bar& b) { return b.st.peakDb - b.st.rmsDb; });
		size_t kept = 0;
		if (std::isfinite (med))
			for (auto [a, b] : runsIdx (bars.size (), [&] (size_t i) { return isLoud (i) && bars[i].st.rmsDb >= medRms && crest (i) <= med - kCrestDropDb; }))
			{
				double lowest = INFINITY;
				for (size_t i = a; i <= b; ++i)
					lowest = std::min (lowest, crest (i));
				all.push_back ({140.0 + (med - lowest) * 5,
				                {{"kind", "dynamics_squashed"},
				                 {"range", rangeOf (a, b)},
				                 {"measured", {{"crest_db", r1 (lowest)}, {"median_crest_db", r1 (med)}}},
				                 {"certainty", "measured: peak-to-RMS (sample peak per bar) is clearly lower here than elsewhere, at least as loud"},
				                 {"uncertainty", "possibly heavier compression or limiting here, or simply a denser arrangement; sample peaks, not true peaks"},
				                 {"listen_for", "do the drums lose their punch, or does the passage pump or feel flat?"},
				                 {"suggestion", "if it sounds flat: less gain into the bus or master compressor or limiter"},
				                 {"experiment", nullptr},
				                 {"why_no_experiment", "master and bus dynamics are not changed by these experiments"}}});
				if (++kept >= kMaxPerKind)
					break;
			}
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
				std::string from = rg.value ("from", std::string ()), to = rg.value ("to", std::string ());
				json f = {{"kind", "band_competition"},
				          {"band", band},
				          {"hz", c.value ("hz", json ())},
				          {"tracks", json::array ({trackRef (idOf (n0), n0), trackRef (idOf (n1), n1)})},
				          {"range", {{"from", from}, {"to", to}}},
				          {"measured", {{"levels_db", levels}, {"overlap_fraction", p.value ("overlap_fraction", json ())}, {"overlap_s", p.value ("overlap_s", json ())},
				                        {"range_level_db", rg.value ("level_db", json ())}}},
				          {"certainty", "measured: both are strong in " + band + " and sound there at the same time in this range"},
				          {"uncertainty", "possible masking, not proof: each track was rendered on its own, so side-chains and bus "
				                          "processing can make the mix sound different; whether it matters is a listening decision"},
				          {"listen_for", "is " + keep + " still clear while " + down + " plays, or do they blur into one?"},
				          {"suggestion", "make room for " + keep + ": " + down + " a little lower in this passage (or an EQ dip in " + band +
				                             " on " + down + ")"},
				          {"experiment", dipExperiment (idOf (down), down, o.dipDb, from, to,
				                                        down + " " + json (r1 (o.dipDb)).dump () + " dB only in this passage (section-local automation)", band)},
				          {"alternatives", json::array ({eqCutExperiment (idOf (down), down, band, bandCentre (c.value ("hz", json ())), -3.0, from, to,
				                                                          "an EQ dip in " + band + " on " + down + " instead of a level change; it changes the whole track")})}};
				double score = 100.0 * p.value ("overlap_fraction", 0.0) + rg.value ("level_db", -100.0) / 10.0;
				all.push_back ({score, f});
			}

	// rank, at most kMaxPerKind per kind, then the overall cap
	std::stable_sort (all.begin (), all.end (), [] (const F& x, const F& y) { return x.score > y.score; });
	std::map<std::string, size_t> perKind;
	std::vector<F> kept;
	size_t dropped = 0;
	for (auto& f : all)
		if (perKind[f.j["kind"].get<std::string> ()]++ < kMaxPerKind)
			kept.push_back (f);
		else
			++dropped;
	json out = json::array ();
	for (size_t i = 0; i < kept.size () && i < o.maxFindings; ++i)
	{
		json f = kept[i].j;
		f["id"] = "f" + std::to_string (i + 1);
		if (!f.contains ("experiment"))
			f["experiment"] = nullptr;
		out.push_back (f);
	}
	size_t more = dropped + (kept.size () > o.maxFindings ? kept.size () - o.maxFindings : 0);
	return {{"findings", out}, {"more", (int)more}};
}

} // namespace CubaseMcp::MixReview
