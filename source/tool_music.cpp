// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann

#include "tool_definition.h"
#include "tool_audio.h"
#include "project_api.h"
#include "atomic_file.h"
#include "project_safety.h"
#include "host_safety.h"
#include "tool_music.h"
#include "note_selection.h"
#include "introspect.h"
#include "takes.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

using json = nlohmann::json;

namespace CubaseMcp::Tools {
struct TrackNotes
{
	std::string id, name;
	std::vector<Music::Note> notes; // beats from the project start
	std::vector<std::string> noteIds;
	std::vector<std::pair<int, Music::Note>> muted; // left out because their part is muted (issue #48): part, note

	/** muted parts and their notes that lie in [fromB, toB) (toB < 0: to the end): a muted part elsewhere on the
	 *  track is not "left out" of an analysis of this range */
	void mutedIn (double fromB, double toB, int& parts, int& notes) const
	{
		std::set<int> ps;
		for (auto& [part, n] : muted)
			if (n.end > fromB && (toB < 0 || n.start < toB))
				ps.insert (part), ++notes;
		parts += (int)ps.size ();
	}
};
struct Harmony
{
	std::vector<Variations::Reading> context, part, authored;
	json report;
};

// Musical analysis of MIDI tracks (issues #16, #17): notes in beats for music_analysis.cpp
//------------------------------------------------------------------------


/** Which parts an analysis reads (issue #48): "unmuted" (default: what plays) or "all" (every written part). Part
 *  mute only; mixer mute, solo and routing are not looked at. */
static bool readAllParts (const json& a, const char* key = "parts")
{
	std::string v = a.value (key, std::string ("unmuted"));
	if (v != "unmuted" && v != "all")
		throw std::runtime_error (std::string (key) + ": 'unmuted' (default, the parts that play) or 'all' (muted parts too)");
	return v == "all";
}

/** The notes of the given tracks (default: every MIDI and instrument track that has notes). */
static std::vector<TrackNotes> midiNotes (const json& a, const P::TimeMap& tm)
{
	std::vector<json> wanted;
	if (a.contains ("tracks") && a["tracks"].is_array () && !a["tracks"].empty ())
		for (auto& t : a["tracks"])
			wanted.push_back (t);
	else if (a.contains ("track"))
		wanted.push_back (a["track"]);
	else
		for (auto& t : json (P::overview (tm)["tracks"])) // a copy: the overview is a temporary
		{
			std::string type = t.value ("type", "");
			if (type != "midi" && type != "instrument")
				continue;
			int notes = 0;
			for (auto& p : t.value ("parts", json::array ()))
				notes += p.value ("notes", 0);
			if (notes > 0)
				wanted.push_back (t["id"]);
		}
	std::vector<TrackNotes> out;
	const bool all = readAllParts (a);
	for (auto& w : wanted)
	{
		json r = P::getNotes ({{"track", w}}, tm);
		TrackNotes tn;
		tn.id = r.value ("track_id", r.value ("id", w.is_string () ? w.get<std::string> () : w.dump ()));
		tn.name = r.value ("track", "");
		int partIndex = 0;
		for (auto& p : r.value ("parts", json::array ()))
		{
			++partIndex;
			if (!all && p.value ("muted", false))
			{
				for (auto& n : p.value ("notes", json::array ()))
				{
					double st = n.value ("start", 0.0);
					tn.muted.push_back ({partIndex, {n.value ("pitch", 60), st, st + n.value ("length", 0.0), n.value ("velocity", 100), n.value ("channel", 1)}});
				}
				continue;
			}
			for (auto& n : p.value ("notes", json::array ()))
			{
				double st = n.value ("start", 0.0);
				tn.notes.push_back ({n.value ("pitch", 60), st, st + n.value ("length", 0.0), n.value ("velocity", 100), n.value ("channel", 1)});
				tn.noteIds.push_back (n.value ("id", ""));
			}
		}
		out.push_back (std::move (tn));
	}
	return out;
}

/** chord or key events the user wrote into Cubase's chord and key signature tracks, in [from, to) seconds */
static json authoredEvents (const char* type, double from, double to, const P::TimeMap& tm)
{
	json out = json::array ();
	// With no pitched notes and no explicit end, the inferred range
	// is empty. The host rejects a zero-duration GetMusicalTrack call.
	if (to <= from) return out;
	auto r = musicalTrack (type, from, to - from);
	if (r.contains ("response") && r["response"].contains ("track"))
		for (auto& trk : r["response"]["track"])
			for (auto e : trk.value ("events", json::array ()))
			{
				if (e.contains ("start_time") && e["start_time"].is_number ())
					e["pos"] = tm.format (e["start_time"].get<double> ());
				out.push_back (e);
			}
	return out;
}

json analyzeHarmony (const json& a)
{
	auto tm = timeMap ();
	auto pos = [&] (double beats) { return tm.format (tm.beatsToSeconds (beats)); };
	double fromB = a.contains ("from") ? tm.secondsToBeats (tm.parsePosition (a["from"])) : 0.0;
	double toB = a.contains ("to") ? tm.secondsToBeats (tm.parsePosition (a["to"])) : -1;
	if (toB >= 0 && toB <= fromB)
		throw std::runtime_error ("'to' must be after 'from'");

	std::vector<Music::Note> pitched;
	json used = json::array (), excluded = json::array ();
	const bool keepDrums = a.value ("include_unpitched", false);
	int mutedParts = 0, mutedNotes = 0;
	for (auto& t : midiNotes (a, tm))
	{
		t.mutedIn (fromB, toB, mutedParts, mutedNotes);
		std::vector<Music::Note> inRange;
		for (auto& n : t.notes)
			if (n.end > fromB && (toB < 0 || n.start < toB))
				inRange.push_back (n);
		if (inRange.empty ())
			continue;
		std::string why = Music::unpitched (inRange);
		if (!why.empty () && !keepDrums)
		{
			excluded.push_back ({{"track", t.id}, {"name", t.name}, {"why", why}});
			continue;
		}
		used.push_back ({{"track", t.id}, {"name", t.name}, {"notes", inRange.size ()}});
		pitched.insert (pitched.end (), inRange.begin (), inRange.end ());
	}
	double endB = toB;
	if (endB < 0)
	{
		endB = fromB;
		for (auto& n : pitched)
			endB = std::max (endB, n.end);
	}
	json out = {{"from", pos (fromB)}, {"to", pos (endB)}, {"tracks", used}};
	out["scope"] = {{"parts", readAllParts (a) ? "all" : "unmuted"}};
	if (mutedParts)
		out["scope"]["muted_parts_left_out"] = mutedParts, out["scope"]["muted_notes_left_out"] = mutedNotes;
	if (!excluded.empty ())
		out["excluded"] = excluded;
	out["authored"] = {{"chords", authoredEvents ("Chord", tm.beatsToSeconds (fromB), tm.beatsToSeconds (endB), tm)},
	                   {"keys", authoredEvents ("Key Signature", tm.beatsToSeconds (fromB), tm.beatsToSeconds (endB), tm)}};
	out["note"] = "Estimates from the notes, apart from what the chord and key signature tracks say ('authored', which wins "
	              "where both exist). Nothing in the project is changed.";
	if (pitched.empty ())
	{
		out["status"] = "insufficient_evidence";
		out["why"] = !excluded.empty () ? "only unpitched (drum) notes in this range"
		             : mutedParts ? "every part with notes here is muted (parts: 'all' reads them too)"
		                          : "no pitched notes in this range";
		return out;
	}

	// chords per window: a bar, half a bar, a beat or a number of beats
	json res = a.value ("resolution", json ("bar"));
	auto windowEnd = [&] (double b) {
		double bar = tm.barStartBeats (b + 1e-9), len = tm.barLengthBeats (b + 1e-9);
		double step = res.is_number () ? std::max (0.25, res.get<double> ()) : res == "beat" ? 1.0 : res == "half" ? len / 2 : len;
		if (!res.is_number ())
		{
			double k = std::floor ((b - bar) / step + 1e-9);
			return std::min (bar + len, bar + (k + 1) * step);
		}
		return b + step;
	};
	json chords = json::array ();
	int known = 0, windows = 0;
	for (double b = fromB; b < endB - 1e-9 && windows < 2000; ++windows)
	{
		double e = std::min (endB, windowEnd (b));
		Music::Chord c = Music::chordIn (pitched, b, e);
		json row = {{"pos", pos (b)}, {"end", pos (e)}};
		if (c.known)
		{
			++known;
			row["chord"] = c.name;
			row["root"] = Music::pitchClassName (c.root);
			row["quality"] = c.quality;
			if (c.bass >= 0 && c.bass != c.root)
				row["bass"] = Music::pitchClassName (c.bass);
			row["confidence"] = c.confidence;
			if (!c.alternatives.empty ())
				row["alternatives"] = c.alternatives;
		}
		else
		{
			row["chord"] = nullptr;
			row["why"] = c.why;
		}
		// one row for the same chord in a row
		if (!chords.empty () && chords.back ()["chord"] == row["chord"] && chords.back ().value ("bass", "") == row.value ("bass", ""))
		{
			auto& last = chords.back ();
			last["end"] = row["end"];
			if (row.contains ("confidence"))
				last["confidence"] = std::min (last["confidence"].get<double> (), row["confidence"].get<double> ());
		}
		else
			chords.push_back (row);
		b = e;
	}
	out["chords"] = chords;

	// key: the whole range, then windows of key_window_bars to find modulations
	std::string ev = Music::keyEvidence (pitched, fromB, endB);
	if (!ev.empty ())
		out["key"] = {{"known", false}, {"why", ev}};
	else
	{
		auto keys = Music::keysIn (pitched, fromB, endB);
		json cand = json::array ();
		for (size_t i = 0; i < 3; ++i)
			cand.push_back ({{"key", keys[i].name}, {"score", keys[i].score}});
		bool ambiguous = keys[0].score - keys[1].score < 0.05 || (Music::relativeKeys (keys[0], keys[1]) && keys[0].score - keys[1].score < 0.15);
		json k = {{"known", true}, {"key", keys[0].name}, {"score", keys[0].score}, {"candidates", cand}, {"ambiguous", ambiguous}};
		if (ambiguous)
			k["why_ambiguous"] = Music::relativeKeys (keys[0], keys[1]) ? "relative keys share their notes; the tonic decides (where phrases end, the bass)"
			                                                            : "two keys fit almost equally well";
		int wb = std::clamp (a.value ("key_window_bars", 4), 1, 64);
		json segs = json::array ();
		int segments = 0;
		for (double b = tm.barStartBeats (fromB + 1e-9); b < endB - 1e-9 && segments++ < 2000;)
		{
			throwIfCancelled ();
			double e = b;
			for (int i = 0; i < wb; ++i)
				e += tm.barLengthBeats (e + 1e-9);
			e = std::min (e, endB);
			if (Music::keyEvidence (pitched, b, e).empty ())
			{
				auto kk = Music::keysIn (pitched, b, e);
				if (!segs.empty () && segs.back ()["key"] == kk[0].name)
					segs.back ()["end"] = pos (e);
				else
					segs.push_back ({{"key", kk[0].name}, {"pos", pos (b)}, {"end", pos (e)}, {"score", kk[0].score}});
			}
			b = e;
		}
		if (segs.size () > 1)
		{
			k["modulates"] = true;
			k["segments"] = segs;
		}
		out["key"] = k;
	}
	out["status"] = known == 0 ? "insufficient_evidence" : "ok";
	if (known == 0)
		out["why"] = "no window has three or more pitch classes: single lines or intervals only";
	return out;
}

//------------------------------------------------------------------------
// Timing and groove (issue #16)
//------------------------------------------------------------------------
json findTrack (const json& ref, const P::TimeMap& tm)
{
	json tracks = P::overview (tm)["tracks"];
	std::vector<std::string> ids, names;
	std::vector<long> indexes;
	for (auto& t : tracks)
	{
		ids.push_back (t.value ("id", ""));
		names.push_back (t.value ("name", ""));
		indexes.push_back (t.value ("index", 0L));
	}
	size_t i = NoteSelection::track (ids, names, indexes, ref.is_string () ? ref.get<std::string> () : "", ref.is_string (),
	                                 ref.is_number_integer () ? ref.get<long> () : 0, ref.is_number_integer (), ref.dump ());
	return tracks[i];
}

/** hits of a track in [from, to): MIDI note starts with velocity, or the attacks found in an audio track's sound */
std::vector<Music::Hit> trackHits (const json& trackRef, const json& a, const char* fromKey, const char* toKey, const P::TimeMap& tm, std::string* kind, std::vector<std::string>* noteIds, int* mutedLeftOut)
{
	json t = findTrack (trackRef, tm);
	double fromB = a.contains (fromKey) ? tm.secondsToBeats (tm.parsePosition (a[fromKey])) : -1e18;
	double toB = a.contains (toKey) ? tm.secondsToBeats (tm.parsePosition (a[toKey])) : 1e18;
	std::vector<Music::Hit> hits;
	std::string type = t.value ("type", "");
	if (type == "audio")
	{
		if (a.contains ("notes") && !a["notes"].is_null ())
			throw std::runtime_error ("notes selects MIDI notes; '" + t.value ("name", "") + "' is an audio track (leave 'notes' out)");
		*kind = "audio attacks";
		json sa = {{"track", t["id"]}};
		if (a.contains (fromKey))
			sa["from"] = a[fromKey];
		if (a.contains (toKey))
			sa["to"] = a[toKey];
		json span = checked (P::audioSpan (sa, tm));
		json ra = {{"from", std::to_string (span["from_s"].get<double> ()) + "s"},
		           {"to", std::to_string (span["to_s"].get<double> ()) + "s"},
		           {"tracks", json::array ({span["track"]})}};
		auto r = renderMix (ra, tm, "wav");
		auto buf = Audio::read (r.file);
		for (auto& o : Audio::onsets (buf, std::clamp (a.value ("sensitivity", 0.5), 0.0, 1.0)))
			hits.push_back ({tm.secondsToBeats (r.from + o.at), 0});
		removeRender (r.file);
		return hits;
	}
	if (type != "midi" && type != "instrument")
		throw std::runtime_error ("track '" + t.value ("name", "") + "' is a " + type + " track: timing needs MIDI notes or audio");
	*kind = "midi notes";
	std::set<int> pitches;
	for (auto& p : a.value ("pitches", json::array ()))
		pitches.insert (P::parsePitch (p));
	NoteSelection::Filter only; // given (even empty) = exactly these notes; an empty list never means the whole track
	if (a.contains ("notes") && !a["notes"].is_null ())
	{
		if (!a["notes"].is_array ())
			throw std::runtime_error ("notes: a list of note ids (from get_selection or get_notes)");
		only.given = true;
		for (auto& n : a["notes"])
		{
			if (!n.is_string () || n.get<std::string> ().empty ())
				throw std::runtime_error ("notes: every entry is a note id string, got " + n.dump ());
			only.ids.insert (n.get<std::string> ());
		}
	}
	json r = P::getNotes ({{"track", t["id"]}, {"_exact", true}}, tm);
	std::vector<NoteSelection::Note> all;
	std::vector<int> velocities;
	// muted parts do not play: left out unless parts: 'all'; notes given by id are taken exactly as given, muted or
	// not (a selection is never narrowed or widened by this scope)
	const bool skipMuted = !readAllParts (a) && !only.given;
	for (auto& p : r.value ("parts", json::array ()))
	{
		if (skipMuted && p.value ("muted", false))
		{
			if (mutedLeftOut) // only what lies in the range: a muted part elsewhere is not left out of this one
				for (auto& n : p.value ("notes", json::array ()))
				{
					double st = n.value ("beat_exact", n.value ("start", 0.0));
					if (st >= fromB - 1e-9 && st < toB - 1e-9) // as NoteSelection::select reads the range
						++*mutedLeftOut;
				}
			continue;
		}
		for (auto& n : p.value ("notes", json::array ()))
		{
			all.push_back ({n.value ("id", ""), n.value ("beat_exact", n.value ("start", 0.0)), n.value ("pitch", -1)}); // not rounded to 0.001 beat
			velocities.push_back (n.value ("velocity", 0));
		}
	}
	for (size_t i : NoteSelection::select (all, only, fromB, toB, pitches).selected)
	{
		hits.push_back ({all[i].start, velocities[i]});
		if (noteIds)
			noteIds->push_back (all[i].id);
	}
	return hits;
}

double offsetMs (double pos, double off, const P::TimeMap& tm)
{
	return std::round ((tm.beatsToSeconds (pos + off) - tm.beatsToSeconds (pos)) * 10000.0) / 10.0;
}

static json grooveJson (const Music::Groove& g, const P::TimeMap& tm, double refBeat)
{
	json slots = json::array ();
	for (auto& s : g.slots)
	{
		double pos = refBeat + s.slot * g.grid; // for the ms value: the slot in the first analyzed bar
		json j = {{"slot", s.slot + 1}, {"at", s.slot * g.grid}, {"offset_ticks", std::lround (s.offset * 480.0)},
		          {"offset_ms", offsetMs (pos, s.offset, tm)}, {"spread_ticks", std::lround (s.spread * 480.0)}, {"hits", s.hits}};
		if (s.velocity > 0)
			j["velocity"] = std::round (s.velocity);
		slots.push_back (j);
	}
	json j = {{"grid_beats", g.grid}, {"hits", g.hits}, {"confidence", g.confidence}, {"slots", slots}};
	if (g.swingKnown)
		j["swing_percent"] = g.swingPercent;
	if (!g.why.empty ())
		j["why"] = g.why;
	return j;
}

static json analyzeTiming (const json& a)
{
	auto tm = timeMap ();
	Music::BarStart bars = [&tm] (double b) { return tm.barStartBeats (b); };
	double grid = P::gridBeats (a.value ("grid", json ("1/16")));
	std::string kind;
	int muted = 0;
	auto hits = trackHits (a.value ("track", json ()), a, "from", "to", tm, &kind, nullptr, &muted);
	json out = {{"source", kind}, {"grid", a.value ("grid", json ("1/16"))}, {"hits", hits.size ()}};
	if (kind == "midi notes")
	{
		out["scope"] = {{"parts", a.contains ("notes") ? "the given notes" : readAllParts (a) ? "all" : "unmuted"}};
		if (muted)
			out["scope"]["muted_notes_left_out"] = muted;
	}
	if (hits.size () < 4)
	{
		out["status"] = "insufficient_evidence";
		out["why"] = hits.empty () && muted ? "every part with notes here is muted (parts: 'all' reads them too)"
		                                    : "fewer than four notes or attacks in this range";
		return out;
	}
	auto g = Music::extractGroove (hits, grid, bars);
	int early = 0, late = 0, tight = 0;
	std::vector<int> vels;
	for (auto& h : hits)
	{
		double pos = Music::gridPosition (h.beat, grid, bars);
		double ms = offsetMs (pos, h.beat - pos, tm);
		(std::fabs (ms) <= 5 ? tight : ms < 0 ? early : late)++;
		if (h.velocity > 0)
			vels.push_back (h.velocity);
	}
	double ref = tm.barStartBeats (hits.front ().beat + 1e-9);
	out["timing"] = {{"mean_offset_ms", offsetMs (ref, g.meanOffset, tm)}, {"spread_ms", offsetMs (ref, g.spread, tm)},
	                 {"within_5ms", tight}, {"early", early}, {"late", late}};
	if (!vels.empty ())
	{
		double m = 0, m2 = 0;
		for (int v : vels)
			m += v, m2 += (double)v * v;
		m /= vels.size ();
		out["velocity"] = {{"min", *std::min_element (vels.begin (), vels.end ())}, {"max", *std::max_element (vels.begin (), vels.end ())},
		                   {"mean", std::round (m)}, {"spread", std::round (std::sqrt (std::max (0.0, m2 / vels.size () - m * m)))}};
	}
	out["groove"] = grooveJson (g, tm, ref);
	// a phrase that rushes or drags: offsets that move steadily across the range. The mean and the groove slots
	// average it away, so the trend (least squares over the bars) is reported on its own
	{
		std::vector<double> xs, ys;
		json far = json::array ();
		for (auto& h : hits)
		{
			double pos = Music::gridPosition (h.beat, grid, bars);
			double ms = offsetMs (pos, h.beat - pos, tm);
			// more than a third of the grid away: it may belong to the neighbouring grid line (a rush that reached it)
			if (std::fabs (h.beat - pos) > grid / 3)
				far.push_back ({{"pos", tm.format (tm.beatsToSeconds (h.beat))}, {"offset_ms", std::round (ms)},
				                {"grid_line", tm.format (tm.beatsToSeconds (pos))}});
			// for the trend, each hit is counted against the grid line that continues the offsets before it: a rush
			// that crosses the middle between two lines would otherwise flip its sign
			if (!ys.empty ())
			{
				double best = ms;
				for (int k : {-1, 1})
				{
					double alt = offsetMs (pos + k * grid, h.beat - (pos + k * grid), tm);
					if (std::fabs (alt - ys.back ()) < std::fabs (best - ys.back ()))
						best = alt;
				}
				ms = best;
			}
			xs.push_back (h.beat), ys.push_back (ms);
		}
		const size_t n = xs.size ();
		double mx = 0, my = 0;
		for (size_t i = 0; i < n; ++i)
			mx += xs[i], my += ys[i];
		if (n)
			mx /= n, my /= n;
		double sxx = 0, sxy = 0;
		for (size_t i = 0; i < n; ++i)
			sxx += (xs[i] - mx) * (xs[i] - mx), sxy += (xs[i] - mx) * (ys[i] - my);
		if (n >= 3 && sxx > 1e-9)
		{
			double slope = sxy / sxx; // ms per beat
			double res = 0;
			for (size_t i = 0; i < n; ++i)
			{
				double e = ys[i] - (my + slope * (xs[i] - mx));
				res += e * e;
			}
			res = std::sqrt (res / n);
			double across = slope * (xs.back () - xs.front ());
			json d = {{"ms_per_beat", std::round (slope * 10) / 10}, {"across_range_ms", std::round (across)},
			          {"residual_ms", std::round (res * 10) / 10}};
			if (std::fabs (across) >= 20 && std::fabs (across) >= 2 * res)
			{
				d["drifting"] = true;
				d["note"] = std::string (across < 0 ? "rushing" : "dragging") +
				            ": the offsets move steadily across the range; mean_offset_ms and the groove slots average that away "
				            "(the trend follows each hit from the grid line of the one before)";
			}
			else
				d["drifting"] = false;
			out["drift"] = d;
		}
		if (!far.empty ())
		{
			out["far_from_grid"] = far;
			out["far_from_grid_note"] = "more than a third of the grid from the nearest grid line: the offset may belong to the "
			                            "neighbouring line (a rush or drag that reached it); drift follows them across";
		}
	}
	if (kind != "midi notes")
	{ // audio attacks are level rises: breaths, noise and clicks count too
		out["attacks_note"] = "audio attacks are level rises: a breath, noise or a click before a note counts as an attack. "
		                      "Check early offsets against the pitched onsets (listen.py notes on a render of this track)";
	}
	out["status"] = "ok";
	return out;
}

static json transferGroove (const json& a)
{
	auto tm = timeMap ();
	Music::BarStart bars = [&tm] (double b) { return tm.barStartBeats (b); };
	const bool gridGiven = a.contains ("grid");
	double grid = P::gridBeats (a.value ("grid", json ("1/16")));
	double strength = std::clamp (a.value ("strength", 1.0), 0.0, 1.0);
	bool vel = a.value ("velocity", false);
	std::string kind, tkind;
	json src = {{"pitches", a.value ("source_pitches", json::array ())}};
	if (a.contains ("source_from"))
		src["from"] = a["source_from"];
	if (a.contains ("source_to"))
		src["to"] = a["source_to"];
	if (a.contains ("sensitivity"))
		src["sensitivity"] = a["sensitivity"];
	src["parts"] = a.value ("source_parts", std::string ("unmuted")); // the groove comes from what plays (issue #48)
	readAllParts (src);
	int sourceMuted = 0;
	auto hits = trackHits (a.value ("source", json ()), src, "from", "to", tm, &kind, nullptr, &sourceMuted);
	// the target is never narrowed by the source's scope: its notes in every part, or exactly the given ones
	json tgt = a.contains ("notes") ? json {{"notes", a["notes"]}} : json {{"parts", "all"}};
	if (a.contains ("from"))
		tgt["from"] = a["from"];
	if (a.contains ("to"))
		tgt["to"] = a["to"];
	std::vector<std::string> ids;
	auto targets = trackHits (a.value ("track", json ()), tgt, "from", "to", tm, &tkind, &ids);
	if (tkind != "midi notes")
		throw std::runtime_error ("the target must be a MIDI or instrument track");
	// no grid given: a swung source lands between sixteenths, so the eighth grid is taken when it gives more of the
	// target's notes a groove to follow (issue #40)
	std::vector<double> targetBeats;
	for (auto& t : targets)
		targetBeats.push_back (t.beat);
	auto g = gridGiven ? Music::extractGroove (hits, grid, bars) : Music::grooveForTargets (hits, targetBeats, bars);
	grid = g.grid;
	if (g.confidence <= 0)
		throw std::runtime_error ("the source has no usable groove here (" + (g.why.empty () ? std::string ("too few hits") : g.why) + "). Nothing was changed.");
	double meanVel = 0;
	int nv = 0;
	for (auto& s : g.slots)
		if (s.velocity > 0)
			meanVel += s.velocity * s.hits, nv += s.hits;
	meanVel = nv ? meanVel / nv : 0;
	json changes = json::array (), preview = json::array ();
	int noData = 0, exactHits = 0;
	for (size_t i = 0; i < targets.size (); ++i)
	{
		bool exact = false;
		double to = Music::grooveTarget (targets[i].beat, g, strength, bars, &exact);
		if (std::isnan (to))
		{
			++noData;
			continue;
		}
		exactHits += exact;
		json c = {{"id", ids[i]}};
		double move = to - targets[i].beat;
		if (std::fabs (move) > 1e-6)
			c["move"] = move;
		if (vel && meanVel > 0 && targets[i].velocity > 0)
		{
			int slot = 0;
			Music::gridPosition (targets[i].beat, grid, bars, &slot);
			for (auto& s : g.slots)
				if (s.slot == slot && s.velocity > 0)
				{
					int nvv = std::clamp ((int)std::lround (targets[i].velocity * (1 + strength * (s.velocity / meanVel - 1))), 1, 127);
					if (nvv != targets[i].velocity)
						c["velocity"] = nvv;
				}
		}
		if (c.size () > 1)
		{
			changes.push_back (c);
			if (preview.size () < 64)
				preview.push_back ({{"id", ids[i]}, {"from", tm.format (tm.beatsToSeconds (targets[i].beat))}, {"to", tm.format (tm.beatsToSeconds (to))},
				                    {"moved_ms", offsetMs (targets[i].beat, move, tm)}});
		}
	}
	json out = {{"source", kind}, {"groove", grooveJson (g, tm, tm.barStartBeats (hits.front ().beat + 1e-9))}, {"notes", targets.size ()},
	            {"changed", changes.size ()}, {"matched_source_hits", exactHits}, {"strength", strength},
	            {"grid", !gridGiven && grid == 0.5 ? json ("1/8") : a.value ("grid", json ("1/16"))}};
	if (!gridGiven && grid == 0.5)
		out["grid_chosen"] = "1/8: the source's off-beats are swung, so on a 1/16 grid fewer of the notes had a groove to follow";
	// which of the source's parts the groove came from (issue #48); the target always takes every part
	out["source_scope"] = {{"parts", readAllParts (src) ? "all" : "unmuted"}};
	if (sourceMuted)
		out["source_scope"]["muted_notes_left_out"] = sourceMuted;
	if (noData)
	{
		out["unchanged_no_groove_data"] = noData; // grid steps the source never plays
		if (grid < 0.49)
			out["hint"] = "some notes sit on grid steps the source never plays: a swung or triplet source often needs a coarser grid "
			              "(grid: \"1/8\")";
	}
	const bool dry = a.value ("dry_run", false);
	json r = checked (P::editNotes ({{"changes", changes}, {"_groove", true}, {"_dry_run", dry}}, tm));
	out["changed"] = r.at ("changed");
	auto kept = r.value ("protected", json::array ());
	if (!kept.empty ())
	{
		out["starts_kept_for_lyrics"] = kept.size ();
		json safe = json::array ();
		for (auto& row : preview)
			if (std::find (kept.begin (), kept.end (), row["id"]) == kept.end ())
				safe.push_back (row);
		preview = std::move (safe);
	}
	out["preview"] = preview;
	if (dry || r.at ("changed") == 0)
		out["dry_run"] = dry;
	else
	{
		out["undo_steps"] = r.value ("undo_steps", 1);
		out["note_ids_changed"] = !r.at ("replaced_ids").empty ();
	}
	return out;
}

//------------------------------------------------------------------------
// Variations of one MIDI part (issue #49): proposals change nothing; apply writes one of them back
//------------------------------------------------------------------------
/** A chord track event as a reading. Cubase's GetMusicalTrack gives root, mask and bassNote; how they are coded is
 *  assumed here (root and bassNote pitch classes, 0 = C; mask one bit per chord tone) and reported as such. */
static Variations::Reading authoredReading (const json& e)
{
	namespace V = Variations;
	V::Reading r;
	r.source = "authored";
	for (const char* k : {"name", "chord", "symbol", "text"})
		if (e.contains (k) && e[k].is_string () && V::parseChord (e[k].get<std::string> (), r))
			return r.source = "authored", r;
	auto intOf = [&] (const char* k) -> long {
		if (!e.contains (k))
			return -1;
		if (e[k].is_number ())
			return (long)e[k].get<double> ();
		if (e[k].is_string ())
			try
			{
				return std::stol (e[k].get<std::string> ());
			}
			catch (...)
			{
			}
		return -1;
	};
	long root = intOf ("keyNote"), bass = intOf ("bassNote");
	if (root < 0)
		root = intOf ("root");
	long mask = -1;
	if (e.contains ("mask") && e["mask"].is_string ())
		try
		{
			mask = std::stol (e["mask"].get<std::string> (), nullptr, 0); // "0x244"
		}
		catch (...)
		{
		}
	else
		mask = intOf ("mask");
	r.readable = false;
	r.name = utf8Prefix (e.dump (), 80);
	if (root < 0 || root > 11 || mask <= 0)
		return r;
	// Cubase's chord structure: bit k is the interval k+1 above the key note (checked live, issue #67)
	std::set<int> iv = {0};
	for (int b = 0; b < 11; ++b)
		if ((mask >> b) & 1)
			iv.insert (b + 1);
	if (bass >= 0)
		bass %= 12; // 24 + pitch class
	std::vector<int> tones = {0};
	for (auto group : {std::vector<int> {4, 3, 5, 2}, std::vector<int> {7, 6, 8}, std::vector<int> {10, 11, 9}})
		for (int x : group)
			if (iv.count (x))
			{
				tones.push_back (x);
				break;
			}
	for (int x : iv)
		if (std::find (tones.begin (), tones.end (), x) == tones.end ())
			tones.push_back (x);
	r.root = (int)root;
	r.tones = tones;
	r.bass = bass >= 0 && bass < 12 ? (int)bass : -1;
	std::string suffix = "(" + std::to_string (iv.size ()) + " tones)";
	for (auto& [sfx, ts] : V::chordTable ())
	{
		std::set<int> want;
		for (int x : ts)
			want.insert (x % 12);
		if (want == iv)
		{
			suffix = sfx;
			break;
		}
	}
	r.name = Music::pitchClassName ((int)root) + suffix + (r.bass >= 0 && r.bass != r.root ? "/" + Music::pitchClassName (r.bass) : "");
	r.readable = true;
	return r;
}

/** write_arranger (issue #69): sections from explicit ranges or cycle markers; overlaps are refused */
static json writeArrangerTool (const json& a)
{
	auto tm = timeMap ();
	struct Sec { std::string name; double start, end; };
	std::vector<Sec> adds;
	for (auto& x : a.value ("add", json::array ()))
	{
		Sec s {x.value ("name", ""), tm.parsePosition (x["from"]), tm.parsePosition (x["to"])};
		if (s.name.empty ())
			throw std::runtime_error ("each section needs a name");
		if (!(s.end > s.start))
			throw std::runtime_error ("section '" + s.name + "': 'to' must be after 'from'");
		adds.push_back (s);
	}
	if (a.value ("from_markers", false))
		for (auto& m : checked (P::getMarkers (tm)).value ("markers", json::array ()))
			if (m.value ("type", "") == "cycle")
				adds.push_back ({m.value ("name", ""), tm.parsePosition (m["pos"]), tm.parsePosition (m["end"])});
	json now = checked (P::arrangerSections ());
	std::set<std::string> del;
	json removed = json::array ();
	for (auto& id : a.value ("delete", json::array ()))
	{
		bool found = false;
		for (auto& x : now["sections"])
			if (x["id"] == id)
			{
				found = true;
				removed.push_back ({{"id", id}, {"name", x["name"]}, {"from", tm.format (x["start"].get<double> ())}, {"to", tm.format (x["end"].get<double> ())}});
			}
		if (!found)
			throw std::runtime_error ("no arranger section " + id.dump () + " (ids come from get_arranger); nothing was changed");
		del.insert (id.get<std::string> ());
	}
	if (adds.empty () && del.empty ())
		throw std::runtime_error ("nothing to write: give add, from_markers or delete");
	auto overlaps = [] (double a0, double a1, double b0, double b1) { return a0 < b1 - 1e-6 && b0 < a1 - 1e-6; };
	for (size_t i = 0; i < adds.size (); ++i)
	{
		for (auto& x : now["sections"])
			if (!del.count (x["id"].get<std::string> ()) && overlaps (adds[i].start, adds[i].end, x["start"].get<double> (), x["end"].get<double> ()))
				throw std::runtime_error ("section '" + adds[i].name + "' overlaps the arranger section '" + x["name"].get<std::string> () + "' (" +
				                          x["id"].get<std::string> () + "); nothing was changed");
		for (size_t j = 0; j < i; ++j)
			if (overlaps (adds[i].start, adds[i].end, adds[j].start, adds[j].end))
				throw std::runtime_error ("sections '" + adds[j].name + "' and '" + adds[i].name + "' overlap; nothing was changed");
	}
	json plan = json::array ();
	for (auto& x : adds)
		plan.push_back ({{"name", x.name}, {"from", tm.format (x.start)}, {"to", tm.format (x.end)}});
	if (a.value ("dry_run", false))
		return json {{"dry_run", true}, {"add", plan}, {"delete", removed},
		             {"arranger_track", now.value ("track", false) ? json ("present") : json ("would be created (an undo step of its own)")},
		             {"note", "Nothing was changed."}};
	json spec = {{"remove", json (std::vector<std::string> (del.begin (), del.end ()))}, {"add", json::array ()}};
	for (auto& x : adds)
		spec["add"].push_back ({{"name", x.name}, {"start", x.start}, {"end", x.end}});
	json w = checked (P::writeArrangerSections (spec));
	json written = json::array ();
	size_t bad = 0;
	for (size_t i = 0; i < adds.size () && i < w["added"].size (); ++i)
	{
		auto& g = w["added"][i];
		bool ok = g["name"] == adds[i].name && std::fabs (g["start"].get<double> () - adds[i].start) < 1e-4 && std::fabs (g["end"].get<double> () - adds[i].end) < 1e-4;
		bad += !ok;
		written.push_back ({{"id", g["id"]}, {"name", g["name"]}, {"from", tm.format (g["start"].get<double> ())}, {"to", tm.format (g["end"].get<double> ())}, {"verified", ok}});
	}
	json out = {{"added", written}, {"deleted", removed}, {"verified", bad == 0 && w["added"].size () == adds.size ()}, {"undo_steps", w["undo_steps"]}};
	if (w.value ("created_track", false))
		out["arranger_track_created"] = true;
	return out;
}

/** get_arranger's reading; arranger mode is waited for a moment when a new arranger track has no controller yet
 *  (Cubase attaches it on its next user interface pass, which this thread leaves time for) */
json arrangerReading ()
{
	json r = checked (P::arrangerSections ());
	for (int i = 0; i < 15 && r.value ("track", false) && !r.contains ("chains_error") && r.value ("arranger_mode", json ()).is_null (); ++i)
	{
		std::this_thread::sleep_for (std::chrono::milliseconds (100));
		r = checked (P::arrangerSections ());
	}
	return r;
}

/** The chain named (or the active one) of a get_arranger reading, or null */
static const json* chainIn (const json& arr, const std::string& name)
{
	if (!arr.contains ("chains") || !arr["chains"].is_array ())
		return nullptr;
	for (auto& c : arr["chains"]) // by reference: the pointer must point into arr, not into a copy
		if (name.empty () ? c.value ("active", false) : c.value ("name", "") == name)
			return &c;
	return nullptr;
}

/** export_mix with arranger_chain: Cubase's offline export plays the project linearly, also in arranger mode (checked
 *  live). So the sections the chain uses are rendered once, in one pass over their range, and the chain is assembled
 *  from that render in play order with the repeats. Jumps are hard cuts: a tail that would ring over a jump in real
 *  playback (reverb, delay) is cut there. */

json renderArrangerChain (const json& a)
{
	namespace fs = std::filesystem;
	if (a.contains ("from") || a.contains ("to"))
		throw std::runtime_error ("arranger_chain plays the chain's sections: leave out from and to");
	auto tm = timeMap ();
	json arr = checked (P::arrangerSections ());
	if (!arr.value ("track", false))
		throw std::runtime_error ("the project has no arranger track");
	if (arr.contains ("chains_error"))
		throw std::runtime_error ("arranger chains are not available in this Cubase build: " + arr["chains_error"].get<std::string> ());
	const std::string name = a["arranger_chain"].is_string () ? a["arranger_chain"].get<std::string> () : std::string ();
	const json* chain = chainIn (arr, name);
	if (!chain)
		throw std::runtime_error ("no chain '" + name + "' (get_arranger lists them)");
	struct Piece { std::string id, name; double start, end, repeats; };
	std::vector<Piece> pieces;
	double lo = 1e300, hi = -1e300, total = 0;
	for (auto& e : (*chain)["entries"])
	{
		const json* sec = nullptr;
		for (auto& x : arr["sections"])
			if (x["id"] == e["section"])
				sec = &x;
		if (!sec)
			throw std::runtime_error ("the chain has an entry whose section is not on the arranger track");
		Piece p {e["section"], e.value ("name", ""), (*sec)["start"].get<double> (), (*sec)["end"].get<double> (), e["repeats"].get<double> ()};
		lo = std::min (lo, p.start), hi = std::max (hi, p.end);
		total += (p.end - p.start) * p.repeats;
		pieces.push_back (p);
	}
	if (pieces.empty ())
		throw std::runtime_error ("chain '" + (*chain)["name"].get<std::string> () + "' has no entries");
	if (total > 4 * 3600)
		throw std::runtime_error ("the chain plays longer than four hours");
	json ra = {{"from", seconds (lo)}, {"to", seconds (hi)}, {"_match_project_rate", true}};
	if (a.contains ("tracks"))
		ra["tracks"] = a["tracks"];
	auto r = renderMix (ra, tm, "wav");
	Audio::Buffer in = Audio::read (r.file), out;
	out.sampleRate = in.sampleRate;
	out.channelMask = in.channelMask;
	out.channels.resize (in.channels.size ());
	const double sr = in.sampleRate;
	// every piece of the chain as it plays (issue #74): its own number (segment), the chain entry, the section, which
	// time this section plays in the chain (occurrence, so both A's of A-B-A are addressable), the repeat pass and
	// whether it is cut short; the file's seconds and the project's seconds it came from. Project time does not run
	// on across a jump: each segment maps on its own.
	json timeline = json::array (), chainBars = json::array ();
	std::map<std::string, int> occurrences;
	int entryNo = 0;
	for (auto& p : pieces)
	{
		++entryNo;
		size_t s0 = (size_t)std::llround ((p.start - lo) * sr), s1 = std::min ((size_t)std::llround ((p.end - lo) * sr), in.frames ());
		const int whole = (int)std::floor (p.repeats);
		const double frac = p.repeats - whole;
		for (int k = 0; k <= whole; ++k)
		{
			size_t e1 = k < whole ? s1 : s0 + (size_t)std::llround ((s1 - s0) * frac);
			if (e1 <= s0)
				continue;
			double at = out.frames () / sr;
			for (size_t c = 0; c < in.channels.size (); ++c)
				out.channels[c].insert (out.channels[c].end (), in.channels[c].begin () + s0, in.channels[c].begin () + e1);
			const double srcFrom = lo + s0 / sr, srcTo = lo + e1 / sr, end = out.frames () / sr;
			const int seg = (int)timeline.size () + 1;
			json t = {{"segment", seg}, {"entry", entryNo}, {"section", p.id}, {"name", p.name}, {"occurrence", ++occurrences[p.id]},
			          {"pass", k + 1}, {"partial", k == whole}, {"from_s", round3 (at)}, {"to_s", round3 (end)},
			          {"source_from_s", round3 (srcFrom)}, {"source_to_s", round3 (srcTo)}, {"source_from", tm.format (srcFrom)},
			          {"source_to", tm.format (srcTo)}};
			timeline.push_back (t);
			// the bar lines inside this segment, in the file's seconds (a meter change shows in their spacing)
			double b = tm.barStartBeats (std::round (tm.secondsToBeats (srcFrom) * 480.0) / 480.0);
			for (int guard = 0; guard < 4000; ++guard)
			{
				double bs = tm.beatsToSeconds (b);
				if (bs >= srcTo - 1e-6)
					break;
				if (bs >= srcFrom - 1e-6)
					chainBars.push_back ({{"at_s", round3 (at + bs - srcFrom)}, {"label", tm.format (bs)}, {"segment", seg}});
				b += tm.barLengthBeats (b);
			}
		}
	}
	std::string file = r.file;
	auto dot = file.rfind ('.');
	file = (dot == std::string::npos ? file : file.substr (0, dot)) + "-chain.wav";
	Audio::writeFloatWav (file, out);
	std::error_code ec;
	fs::remove (fs::u8path (r.file), ec); // the linear render was only the material
	fs::remove (fs::u8path (r.file + ".json"), ec);
	// the final file's own record (issue #74): revision, project, scope and the segments, so preview_audio takes it
	// like any render of the open project and can address each segment
	const std::string revision = fileRevision (file);
	json project = nullptr;
	try
	{
		json pb = P::projectBrief ();
		if (pb.value ("open", json ()) == true)
			project = {{"id", pb["id"]}, {"name", pb["name"]}};
	}
	catch (const std::exception&)
	{
	}
	json meta = {{"revision", revision}, {"project", project}, {"tracks", r.tracks}, {"rendered_at", nowIso ()}, {"arranger_chain", (*chain)["name"]},
	             {"sample_rate", sr}, {"length_s", round3 (out.seconds ())}, {"segments", timeline}, {"chain_bars", chainBars}};
	writeAtomic (fs::u8path (file + ".json"), meta.dump ());
	json res = {{"file", file}, {"revision", revision}, {"format", "WAV"}, {"length_s", round3 (out.seconds ())}, {"sample_rate", sr},
	            {"project_sample_rate", r.projectRate ? json (r.projectRate) : json (nullptr)}, {"host_sample_rate", r.hostRate},
	            {"resampled", r.hostRate != r.exportRate}, {"arranger_chain", (*chain)["name"]}, {"timeline", timeline},
	            {"note", "assembled from one render of the sections in play order with the repeats; jumps are hard cuts, so "
	                     "tails that would ring over a jump (reverb, delay) end there: a preview of the form, not of the real-time "
	                     "transition. preview_audio takes 'segment' (a timeline number) to hear one piece, e.g. the second A."}};
	if (!r.warnings.empty ()) res["warnings"] = r.warnings;
	if (!r.tracks.is_null ())
		res["tracks"] = r.tracks;
	return res;
}

/** Follow Chord Track (issue #67): names of Cubase's modes (its numbers 0..6) and of the single voices */
static const char* const kFollowModes[] = {"off", "chords", "scales", "root_notes", "chords_and_scales", "voicings", "single_voice"};
static const char* const kFollowVoices[] = {"soprano", "alto", "tenor", "bass"};

json followJson (const json& r)
{
	int m = r.value ("mode", 0), v = r.value ("voice", 0);
	json j = {{"mode", m >= 0 && m <= 6 ? json (kFollowModes[m]) : json (m)}};
	if (m == 6)
		j["voice"] = v >= 0 && v <= 3 ? json (kFollowVoices[v]) : json (v);
	return j;
}

static json followChordTrackTool (const json& a)
{
	// Cubase can leave a track locked to its chord pitches on a scale switch.
	// Use a checked baseline only for the same project, track and note identities.
	using Pitches = std::map<std::string, int>;
	struct Reference { Pitches original, last; int mode; };
	static std::map<std::pair<std::string, std::string>, Reference> references;
	static std::mutex followMutex;
	std::lock_guard<std::mutex> guard (followMutex);
	const auto project = P::projectId ();
	json items = a.value ("tracks", json::array ());
	if (!items.is_array () || items.empty ())
		throw std::runtime_error ("tracks: give at least one {track, mode}");
	if (items.size () > 32)
		throw std::runtime_error ("tracks: at most 32 per call");
	struct Want { json track; std::string id, name; int mode, voice; json now; };
	std::vector<Want> wants;
	bool anyOn = false;
	for (auto& it : items)
	{
		if (!it.is_object () || !it.contains ("track") || !it.contains ("mode"))
			throw std::runtime_error ("tracks: every entry needs track and mode");
		std::string mode = it.value ("mode", "");
		int m = -1;
		for (int k = 0; k < 7; ++k)
			if (mode == kFollowModes[k])
				m = k;
		if (m < 0)
			throw std::runtime_error ("mode '" + mode + "': off, chords, scales, root_notes, chords_and_scales, voicings or single_voice");
		int v = 0;
		if (it.contains ("voice"))
		{
			if (m != 6)
				throw std::runtime_error ("voice is only for mode single_voice");
			std::string voice = it.value ("voice", "");
			v = -1;
			for (int k = 0; k < 4; ++k)
				if (voice == kFollowVoices[k])
					v = k;
			if (v < 0)
				throw std::runtime_error ("voice '" + voice + "': soprano, alto, tenor or bass");
		}
		else if (m == 6)
			throw std::runtime_error ("mode single_voice needs a voice: soprano, alto, tenor or bass");
		json now = checked (P::chordFollow (it["track"]));
		for (auto& w : wants)
			if (w.id == now["track_id"])
				throw std::runtime_error ("track '" + w.name + "' is given twice");
		wants.push_back ({it["track"], now["track_id"], now["track"], m, v, now});
		anyOn = anyOn || m != 0;
	}
	if (anyOn && checked (P::chordEvents ()).value ("events", json::array ()).empty ())
		throw std::runtime_error ("the chord track has no chords to follow: write_chords first; nothing was changed");

	auto effect = [] (int from, int to) -> std::string {
		if (!from)
			return "Cubase transposes the track's notes to the chords now (an undo step when notes change) and again whenever "
			       "the chords change";
		if (!to)
			return "the notes stay as they are now; Cubase drops the notes it followed from (following again starts from "
			       "the current notes)";
		if (from >= 5 || to >= 5)
			return "Cubase stops following and starts again from the current notes (an undo step: undo gives these notes "
			       "back; voicings keep state of their own)";
		if (from == 2 || to == 2)
			return "Restore the original pitches before switching scale mode (undoable; requires an unchanged follow reference)";
		return "Cubase recomputes the notes from the ones the track had when it started following (no undo step; switching "
		       "back gives the same notes again)";
	};
	json plan = json::array ();
	for (auto& w : wants)
	{
		json p = {{"track", w.name}, {"track_id", w.id}, {"now", followJson (w.now)}};
		json to = followJson ({{"mode", w.mode}, {"voice", w.voice}});
		p["to"] = to;
		int from = w.now.value ("mode", 0);
		bool same = from == w.mode && (w.mode != 6 || w.now.value ("voice", 0) == w.voice);
		p["effect"] = same ? "unchanged" : effect (from, w.mode);
		plan.push_back (p);
	}
	auto readPitches = [&] (const Want& w) {
		std::map<std::string, int> m;
		for (auto& p : checked (P::getNotes ({{"track", w.id}}, timeMap ())).value ("parts", json::array ()))
			for (auto& n : p.value ("notes", json::array ()))
				m[n.value ("id", "")] = n.value ("pitch", 0);
		return m;
	};
	// Validate the controller and any required scale baseline for every track before mutating one.
	std::map<std::string, Pitches> baselines;
	const auto initial = references;
	for (size_t i = 0; i < wants.size (); ++i)
	{
		auto& w = wants[i];
		if (plan[i]["effect"] == "unchanged") continue;
		auto state = checked (P::setChordFollow ({{"track", w.id}, {"mode", w.mode}, {"voice", w.voice}, {"_preflight", true}}));
		const int prev = w.now.at ("mode");
		if (state.at ("mode") != prev || state.at ("voice") != w.now.at ("voice"))
			throw std::runtime_error ("follow mode changed during planning. Nothing was changed");
		auto& pitches = baselines[w.id] = readPitches (w);
		if (prev > 0 && prev < 5 && w.mode > 0 && w.mode < 5 && (w.mode == 2 || prev == 2))
		{
			auto ref = initial.find ({project, w.id});
			if (ref == initial.end () || ref->second.mode != prev || ref->second.last != pitches)
				throw std::runtime_error ("no unchanged follow reference for this scale switch; revert the previous follow change first. Nothing was changed");
		}
	}
	if (a.value ("dry_run", false))
		return {{"dry_run", true}, {"tracks", plan}};

	json done = json::array (), previous = json::array ();
	int steps = 0;
	bool verified = true;
	std::vector<const Want*> touched;
	try
	{
		for (size_t i = 0; i < wants.size (); ++i)
		{
			auto& w = wants[i];
			if (plan[i]["effect"] == "unchanged")
			{
				json r = plan[i];
				r["changed"] = false;
				done.push_back (r);
				continue;
			}
			auto pitches = [&] { return readPitches (w); };
			auto before = baselines.at (w.id);
			const int prevMode = w.now.value ("mode", 0);
			const auto key = std::make_pair (project, w.id);
			auto ref = initial.find (key);
			const bool regular = prevMode > 0 && prevMode < 5 && w.mode > 0 && w.mode < 5;
			const bool valid = regular && ref != initial.end () && ref->second.mode == prevMode && ref->second.last == before;
			Pitches original = valid ? ref->second.original : before;
			touched.push_back (&w);
			int resetSteps = 0;
			if (regular && (w.mode == 2 || prevMode == 2))
			{
				json edits = json::array ();
				for (auto& [id, pitch] : original)
					if (before.at (id) != pitch)
						edits.push_back ({{"id", id}, {"pitch", pitch}});
				checked (P::setChordFollow ({{"track", w.id}, {"mode", 0}}));
				if (!edits.empty ())
				{
					auto ids = checked (P::editNotes ({{"changes", edits}}, timeMap ())).at ("replaced_ids");
					for (auto& entry : ids.items ())
					{
						// A pitch edit replaces its note. Compare the same musical note across IDs.
						auto id = entry.value ().get<std::string> ();
						before[id] = before.at (entry.key ());
						original[id] = original.at (entry.key ());
						before.erase (entry.key ());
						original.erase (entry.key ());
					}
					resetSteps = 1;
				}
			}
			json r = checked (P::setChordFollow ({{"track", w.id}, {"mode", w.mode}, {"voice", w.voice}}));
			// Cubase may transpose a moment later (the first use of the voicings): wait until its history and the notes settle
			int n = -1, stable = 0;
			std::map<std::string, int> now;
			for (int k = 0; k < 25 && stable < 3; ++k)
			{
				if (k)
					std::this_thread::sleep_for (std::chrono::milliseconds (100));
				int n2 = checked (P::undoStepsSinceMark (w.id, r.value ("undo_mark", ""))).value ("steps", -1);
				auto now2 = pitches ();
				stable = (k && n2 == n && now2 == now) ? stable + 1 : 0;
				n = n2, now = std::move (now2);
			}
			P::countUndoSteps (n);
			n += resetSteps;
			if (w.mode > 0 && w.mode < 5 && (!regular || valid))
			{
				if (references.size () >= 128 && !references.count (key))
					references.erase (references.begin ());
				references[key] = {original, now, w.mode};
			}
			else
				references.erase (key);
			int changed = 0;
			for (auto& [id, p] : before)
				changed += !now.count (id) || now[id] != p;
			for (auto& [id, p] : now)
				changed += !before.count (id);
			bool ok = r.value ("mode", -1) == w.mode && (w.mode != 6 || r.value ("voice", -1) == w.voice);
			if (!ok) throw std::runtime_error ("Cubase did not accept the requested follow mode");
			if (n > 0)
				steps += n;
			json out = {{"track", r["track"]}, {"track_id", r["track_id"]}, {"previous", followJson (r["previous"])}, {"verified", ok},
			            {"notes_changed", changed}, {"undo_steps", std::max (n, 0)}, {"changed", true}};
			if (r.value ("restarted", false))
				out["restarted"] = true; // stopped and started again from the current notes (voicings keep state of their own)
			out.update (followJson (r));
			if (n < 0)
				out["undo_note"] = "Cubase's history could not be followed back to before the change";
			done.push_back (out);
			json prev = {{"track", w.id}};
			prev.update (followJson (r["previous"]));
			previous.push_back (prev);
		}
	}
	catch (const std::exception& error)
	{
		json pending = json::array ();
		for (auto it = touched.rbegin (); it != touched.rend (); ++it)
		{
			const auto& w = **it;
			references.erase ({project, w.id});
			try
			{
				if (HostSafety::restartRequired || P::projectId () != project)
					throw std::runtime_error ("project unavailable");
				auto state = checked (P::chordFollow (w.id));
				if (followJson (state) != followJson (w.now))
					state = checked (P::setChordFollow ({{"track", w.id}, {"mode", w.now.at ("mode")}, {"voice", w.now.at ("voice")}}));
				if (followJson (state) == followJson (w.now) && readPitches (w) == baselines.at (w.id))
					continue;
			}
			catch (const std::exception&) {}
			pending.push_back ({{"track", w.id}, {"previous", followJson (w.now)}});
		}
		throw ProjectSafety::FollowFailure (error.what (), pending);
	}
	json out = {{"tracks", done}, {"undo_steps", steps}, {"verified", verified}};
	if (!previous.empty ())
		out["previous"] = previous;
	out["note"] = "The follow setting itself is not in Cubase's undo history: undo takes back the transposition when a track "
	              "started following, and the recovery switches the setting back.";
	return out;
}

/** write_arranger_chain (issue #69): resolve and check everything, write through P::writeArrangerChain, read back */
static json writeArrangerChainTool (const json& a)
{
	json now = arrangerReading ();
	if (!now.value ("track", false))
	{
		// only arranger mode off, with no arranger track: nothing can play as a chain, so it is off already. This is
		// how a revert ends when the same change set also created the arranger track and its undo removed it first
		if (a.size () == 1 && a.contains ("arranger_mode") && a["arranger_mode"] == false)
			return json {{"arranger_mode", false}, {"undo_steps", 0}, {"note", "the project has no arranger track: arranger mode is off"}};
		throw std::runtime_error ("the project has no arranger track: add sections with write_arranger first");
	}
	if (now.contains ("chains_error"))
		throw std::runtime_error ("arranger chains are not available in this Cubase build: " + now["chains_error"].get<std::string> ());
	const std::string name = a.value ("chain", "");
	const bool del = a.value ("delete", false);
	const bool hasEntries = a.contains ("entries"), hasRename = a.contains ("rename"), hasCopy = a.contains ("copy_from");
	const json* chain = chainIn (now, name);
	if (name.empty () && (del || hasCopy))
		throw std::runtime_error ("'chain' names the chain to delete or create");
	if (del && (hasEntries || hasRename || hasCopy || a.value ("activate", false)))
		throw std::runtime_error ("delete goes alone (with arranger_mode at most)");
	if (del && !chain)
		throw std::runtime_error ("no chain '" + name + "'; nothing was changed");
	if (del && now["chains"].size () < 2)
		throw std::runtime_error ("the only chain cannot be deleted; nothing was changed");
	if (hasCopy && chain)
		throw std::runtime_error ("chain '" + name + "' exists already; copy_from makes a new chain");
	if (hasCopy && !chainIn (now, a["copy_from"].get<std::string> ()))
		throw std::runtime_error ("no chain '" + a["copy_from"].get<std::string> () + "' to copy; nothing was changed");
	if (hasRename)
	{
		std::string to = a["rename"].get<std::string> ();
		if (to.empty ())
			throw std::runtime_error ("rename: give the new name");
		if (to != name && chainIn (now, to))
			throw std::runtime_error ("a chain '" + to + "' exists already; nothing was changed");
	}
	// entries: sections by id or by name; one section twice in a row is one entry with the repeats added (Cubase keeps
	// it that way too)
	json entries = json::array (), merged = json::array ();
	if (hasEntries)
	{
		if (a["entries"].size () > 64)
			throw std::runtime_error ("at most 64 entries");
		for (auto& e : a["entries"])
		{
			std::string ref = e.is_string () ? e.get<std::string> () : e.value ("section", "");
			const json* hit = nullptr;
			int byName = 0;
			for (auto& x : now["sections"])
				if (x["id"] == ref)
					hit = &x;
			if (!hit)
				for (auto& x : now["sections"])
					if (x["name"] == ref)
						hit = &x, ++byName;
			if (!hit)
				throw std::runtime_error ("no arranger section '" + ref + "' (an id or a name from get_arranger); nothing was changed");
			if (byName > 1)
				throw std::runtime_error ("more than one section is named '" + ref + "': give its id; nothing was changed");
			json rep = e.is_object () ? e.value ("repeats", json (1)) : json (1);
			if (!rep.is_number_integer () || rep.get<int> () < 1 || rep.get<int> () > 999)
				throw std::runtime_error ("repeats: a whole number 1..999 (section '" + ref + "')");
			if (!entries.empty () && entries.back ()["section"] == (*hit)["id"])
			{
				entries.back ()["repeats"] = entries.back ()["repeats"].get<int> () + rep.get<int> ();
				merged.push_back (ref);
			}
			else
				entries.push_back ({{"section", (*hit)["id"]}, {"name", (*hit)["name"]}, {"repeats", rep.get<int> ()}});
		}
	}
	if (!del && !hasEntries && !hasRename && !hasCopy && !a.contains ("activate") && !a.contains ("arranger_mode") && chain)
		throw std::runtime_error ("nothing to write: give entries, rename, copy_from, delete, activate or arranger_mode");
	const bool create = !del && !chain;
	json before = {{"active_chain", now.value ("active_chain", json ())}, {"arranger_mode", now.value ("arranger_mode", json ())}};
	if (a.value ("dry_run", false))
	{
		json plan = {{"dry_run", true}, {"chain", name.empty () ? now.value ("active_chain", json ()) : json (name)}, {"now", before}};
		if (create)
			plan["would_create"] = hasCopy ? "a copy of '" + a["copy_from"].get<std::string> () + "'" : std::string ("an empty chain");
		if (chain)
			plan["entries_now"] = (*chain)["entries"];
		if (hasEntries)
			plan["entries"] = entries;
		if (!merged.empty ())
			plan["merged"] = merged;
		plan["note"] = "Nothing was changed.";
		return plan;
	}
	json spec = {{"chain", name}, {"delete", del}};
	for (const char* k : {"rename", "copy_from", "activate", "arranger_mode"})
		if (a.contains (k))
			spec[k] = a[k];
	if (hasEntries)
	{
		spec["entries"] = json::array ();
		for (auto& e : entries)
			spec["entries"].push_back ({{"section", e["section"]}, {"repeats", e["repeats"]}});
	}
	json w = checked (P::writeArrangerChain (spec));
	// read back
	json after = arrangerReading ();
	const std::string finalName = hasRename ? a["rename"].get<std::string> () : name;
	const json* got = del ? nullptr : chainIn (after, finalName);
	bool ok = del ? chainIn (after, name) == nullptr : got != nullptr;
	if (got && hasEntries)
	{
		const json& ge = (*got)["entries"];
		ok = ok && ge.size () == entries.size ();
		for (size_t i = 0; ok && i < entries.size (); ++i)
			ok = ge[i]["section"] == entries[i]["section"] && std::fabs (ge[i]["repeats"].get<double> () - entries[i]["repeats"].get<double> ()) < 1e-9;
	}
	if (got && a.value ("activate", false))
		ok = ok && (*got).value ("active", false);
	if (a.contains ("arranger_mode"))
		ok = ok && after.value ("arranger_mode", json ()) == a["arranger_mode"];
	json out = {{"active_chain", after.value ("active_chain", json ())}, {"arranger_mode", after.value ("arranger_mode", json ())},
	            {"previous", before}, {"verified", ok}, {"undo_steps", w["undo_steps"]}};
	if (got)
		out["chain"] = *got;
	if (del)
		out["deleted"] = name;
	if (create)
		out["created"] = true;
	if (!merged.empty ())
		out["merged"] = merged;
	if (!ok)
		out["note"] = "the readback differs from what was asked: compare 'chain' with the request (undo with undo_steps takes it back)";
	return out;
}

/** write_chords (issue #67): parse, check against the chords there, write through P::writeChords, read back */
static json writeChordsTool (const json& a)
{
	namespace V = Variations;
	auto tm = timeMap ();
	const std::string mode = a.value ("mode", "add");
	if (mode != "add" && mode != "replace")
		throw std::runtime_error ("mode: add or replace");
	const bool replace = mode == "replace";
	if (replace && !(a.contains ("from") && a.contains ("to")))
		throw std::runtime_error ("mode replace needs from and to (the range whose chords are replaced)");
	double from = a.contains ("from") ? tm.parsePosition (a["from"]) : 0, to = a.contains ("to") ? tm.parsePosition (a["to"]) : 0;
	if (replace && !(to > from))
		throw std::runtime_error ("'to' must be after 'from'");
	auto pcOf = [] (const std::string& n) {
		V::Reading r;
		if (!V::parseChord (n, r) || r.bass >= 0)
			throw std::runtime_error ("not a note name: '" + n + "'");
		return r.root;
	};
	struct New { double t; int key, bass, structure; std::string name; json pos; };
	std::vector<New> adds;
	for (auto& c : a.value ("chords", json::array ()))
	{
		if (!c.contains ("pos"))
			throw std::runtime_error ("each chord needs 'pos'");
		New n;
		n.pos = c["pos"];
		n.t = tm.parsePosition (c["pos"]);
		std::vector<int> tones;
		if (c.contains ("chord"))
		{
			V::Reading r;
			std::string name = c["chord"].is_string () ? c["chord"].get<std::string> () : c["chord"].dump ();
			if (!V::parseChord (name, r))
			{
				std::string known;
				for (auto& [sfx, iv] : V::chordTable ())
					known += (known.empty () ? "" : ", ") + std::string ("X") + sfx;
				throw std::runtime_error ("cannot read the chord '" + name + "' (qualities: " + known +
				                          "; a slash bass: C/E). For other chords give root and intervals. Nothing was changed.");
			}
			n.key = r.root;
			n.bass = r.bass >= 0 ? r.bass : r.root;
			tones = r.tones;
			n.name = r.name;
		}
		else if (c.contains ("root") && c.contains ("intervals"))
		{
			n.key = pcOf (c["root"].get<std::string> ());
			n.bass = c.contains ("bass") ? pcOf (c["bass"].get<std::string> ()) : n.key;
			for (auto& i : c["intervals"])
				tones.push_back (i.get<int> ());
			n.name = c["root"].get<std::string> () + " " + c["intervals"].dump () + (c.contains ("bass") ? "/" + c["bass"].get<std::string> () : "");
		}
		else
			throw std::runtime_error ("each chord needs 'chord' (a name) or 'root' with 'intervals'");
		n.structure = 0;
		for (int iv : tones)
			if (int m = ((iv % 12) + 12) % 12; m != 0)
				n.structure |= 1 << (m - 1);
		if (n.structure == 0)
			throw std::runtime_error ("chord at " + c["pos"].dump () + " has no interval above its root");
		if (replace && (n.t < from - 1e-9 || n.t >= to - 1e-9))
			throw std::runtime_error ("chord at " + tm.format (n.t) + " is outside [from, to); nothing was changed");
		for (auto& o : adds)
			if (std::fabs (o.t - n.t) < 1e-4)
				throw std::runtime_error ("two chords at " + tm.format (n.t) + "; nothing was changed");
		adds.push_back (n);
	}
	if (adds.empty () && !replace)
		throw std::runtime_error ("nothing to write: give chords (or mode replace with from and to to clear a range)");
	// the chords there now, with Cubase's names
	json native = checked (P::chordEvents ());
	json names = musicalTrack ("Chord");
	auto cubaseName = [&] (double t) -> json {
		if (names.contains ("response") && names["response"].contains ("track"))
			for (auto& trk : names["response"]["track"])
				for (auto& e : trk.value ("events", json::array ()))
					if (e.contains ("start_time") && std::fabs (e["start_time"].get<double> () - t) < 1e-4)
						return e.value ("name", json ());
		return nullptr;
	};
	json existing = json::array (), removeIds = json::array (), removed = json::array ();
	for (auto& e : native.value ("events", json::array ()))
	{
		double t = e.value ("t", 0.0);
		json row = {{"id", e["id"]}, {"pos", tm.format (t)}, {"chord", cubaseName (t)}};
		bool inRange = replace ? (t >= from - 1e-9 && t < to - 1e-9) : false;
		if (inRange)
		{
			removeIds.push_back (e["id"]);
			removed.push_back (row);
		}
		else
			for (auto& n : adds)
				if (std::fabs (n.t - t) < 1e-4)
					throw std::runtime_error ("conflicting chord: " + row["chord"].dump () + " is already at " + row["pos"].get<std::string> () +
					                          " (" + e["id"].get<std::string> () + "). Use mode replace with a range, or another position. Nothing was changed.");
		if (!replace || inRange || (t >= from - 1e-9 && t < to - 1e-9))
			existing.push_back (row);
	}
	json addRows = json::array ();
	for (auto& n : adds)
		addRows.push_back ({{"pos", tm.format (n.t)}, {"chord", n.name}, {"key", Music::pitchClassName (n.key)},
		                    {"bass", Music::pitchClassName (n.bass)}, {"structure", n.structure}});
	if (a.value ("dry_run", false))
	{
		json out = {{"dry_run", true}, {"mode", mode}, {"remove", removed}, {"add", addRows},
		            {"chord_track", native.value ("track", false) ? json ("present") : json ("would be created (an undo step of its own)")},
		            {"note", "Nothing was changed. The same call without dry_run writes this in one undo step."}};
		if (replace)
			out["range"] = {{"from", tm.format (from)}, {"to", tm.format (to)}};
		return out;
	}
	json spec = {{"remove", removeIds}, {"add", json::array ()}};
	for (auto& n : adds)
		spec["add"].push_back ({{"t", n.t}, {"key", n.key}, {"bass", n.bass}, {"structure", n.structure}});
	json w = checked (P::writeChords (spec));
	// read back: Cubase's own fields and name for every new event
	json after = musicalTrack ("Chord");
	json written = json::array ();
	size_t bad = 0;
	for (auto& n : adds)
	{
		json got;
		if (after.contains ("response") && after["response"].contains ("track"))
			for (auto& trk : after["response"]["track"])
				for (auto& e : trk.value ("events", json::array ()))
					if (e.contains ("start_time") && std::fabs (e["start_time"].get<double> () - n.t) < 1e-4)
						got = e;
		long key = -1, mask = -1, bass = -1;
		try
		{
			key = std::stol (got.value ("keyNote", std::string ("-1")));
			mask = std::stol (got.value ("mask", std::string ("-1")), nullptr, 0);
			bass = std::stol (got.value ("bassNote", std::string ("-1"))) % 12;
		}
		catch (...)
		{
		}
		bool ok = key == n.key && mask == n.structure && bass == n.bass;
		bad += !ok;
		json row = {{"pos", tm.format (n.t)}, {"asked", n.name}, {"cubase", got.value ("name", json ())}, {"verified", ok}};
		for (auto& g : w.value ("added", json::array ()))
			if (std::fabs (g.value ("t", -1.0) - n.t) < 1e-4)
				row["id"] = g["id"];
		written.push_back (row);
	}
	json out = {{"written", written}, {"removed", removed}, {"verified", bad == 0}, {"undo_steps", w.value ("undo_steps", 0)}};
	if (w.value ("created_track", false))
		out["chord_track_created"] = true;
	if (bad)
		out["verify"] = std::to_string (bad) + " chord(s) read back differently from what was asked: check the chord track";
	return out;
}

/** The harmony a revoice reads (issue #53): estimates per chord onset of the part, with the other pitched MIDI tracks
 *  (the parts scope of #48) or from the part alone, and what the chord track says. */
static Harmony harmonyFor (const json& a, const json& t, const std::vector<Variations::Note>& src, double b0, double b1, double ps, double pe,
                           const P::TimeMap& tm)
{
	namespace V = Variations;
	Harmony h;
	auto pos = [&] (double rel) { return tm.format (tm.beatsToSeconds (b0 + rel)); };
	std::vector<double> starts;
	for (auto& g : V::groups (src))
		if (g.size () >= 2)
			starts.push_back (src[g.front ()].start);
	std::vector<Music::Note> own, ctx;
	for (auto& n : src)
		own.push_back ({n.pitch, n.start, n.start + n.length, n.velocity, n.channel});
	ctx = own;
	json used = json::array (), excluded = json::array ();
	int mutedParts = 0;
	const std::string scope = a.value ("parts", std::string ("unmuted"));
	for (auto& tn : midiNotes ({{"parts", scope}}, tm))
	{
		if (tn.id == t.value ("id", ""))
			continue;
		int mutedNotes = 0;
		tn.mutedIn (b0, b1, mutedParts, mutedNotes);
		std::vector<Music::Note> in;
		for (auto& n : tn.notes)
			if (n.end > b0 && n.start < b1)
				in.push_back ({n.pitch, n.start - b0, n.end - b0, n.velocity, n.channel});
		if (in.empty ())
			continue;
		if (!Music::unpitched (in).empty ())
		{
			excluded.push_back (tn.name);
			continue;
		}
		used.push_back (tn.name);
		ctx.insert (ctx.end (), in.begin (), in.end ());
	}
	for (size_t i = 0; i < starts.size (); ++i)
	{
		double from = starts[i], to = i + 1 < starts.size () ? starts[i + 1] : b1 - b0;
		h.context.push_back (V::inferred (Music::chordIn (ctx, from, to), from, to));
		h.part.push_back (V::inferred (Music::chordIn (own, from, to), from, to));
	}
	// the chord track: the chord sounding at the part start may begin before it
	json ev = authoredEvents ("Chord", 0, pe, tm);
	std::vector<json> evs;
	for (auto& e : ev)
		if (e.contains ("start_time") && e["start_time"].is_number ())
			evs.push_back (e);
	std::sort (evs.begin (), evs.end (), [] (const json& x, const json& y) { return x["start_time"].get<double> () < y["start_time"].get<double> (); });
	json authored = json::array ();
	bool decoded = false;
	for (size_t i = 0; i < evs.size (); ++i)
	{
		double s0 = evs[i]["start_time"].get<double> (), s1 = i + 1 < evs.size () ? evs[i + 1]["start_time"].get<double> () : pe;
		if (s1 <= ps + 1e-6 || s0 >= pe - 1e-6)
			continue;
		V::Reading r = authoredReading (evs[i]);
		r.start = tm.secondsToBeats (std::max (s0, ps)) - b0;
		r.end = tm.secondsToBeats (std::min (s1, pe)) - b0;
		decoded = decoded || (r.readable && !evs[i].contains ("name") && !evs[i].contains ("chord"));
		json row = {{"pos", pos (r.start)}, {"chord", r.readable ? json (r.name) : json (nullptr)}};
		if (!r.readable || decoded)
			row["event"] = evs[i];
		authored.push_back (row);
		h.authored.push_back (r);
	}
	h.report = {{"scope", {{"parts", scope}}}, {"estimated_with", used}, {"chord_track", authored}};
	if (mutedParts)
		h.report["scope"]["muted_parts_left_out"] = mutedParts;
	if (!excluded.empty ())
		h.report["unpitched_left_out"] = excluded;
	if (decoded)
		h.report["chord_track_decoding"] = "keyNote is the root's pitch class (0 = C), bassNote 24 + the bass's pitch class, mask bit k the "
		                                   "interval k+1 above the root (checked against Cubase's own chord names, issue #67); the raw "
		                                   "events are shown";
	h.report["precedence"] = "chosen (chords) before the chord track before the estimate; an ambiguous estimate is left as played";
	return h;
}

/** a revoice candidate from its request entry */
static Variations::Candidate revoiceCandidate (const json& js, const std::vector<Variations::Note>& src, const std::vector<Variations::Bar>& bars,
                                               const Variations::Constraints& c, const Harmony& h, const std::function<std::string (double)>& pos,
                                               const P::TimeMap& tm, double b0, double b1)
{
	namespace V = Variations;
	V::RevoiceSpec rs;
	rs.voicing = js.value ("voicing", std::string ("close"));
	if (js.contains ("keep"))
	{
		rs.keepTop = rs.keepBass = false;
		for (auto& k : js["keep"])
		{
			std::string v = k.is_string () ? k.get<std::string> () : "";
			if (v == "top")
				rs.keepTop = true;
			else if (v == "bass")
				rs.keepBass = true;
			else
				throw std::runtime_error ("revoice: keep is a list of 'top' and 'bass' (lock other notes with lock.notes)");
		}
	}
	if (js.contains ("range"))
	{
		rs.low = js["range"].contains ("low") ? P::parsePitch (js["range"]["low"]) : 0;
		rs.high = js["range"].contains ("high") ? P::parsePitch (js["range"]["high"]) : 127;
	}
	std::vector<V::Reading> chosen;
	for (auto& ch : js.value ("chords", json::array ()))
	{
		V::Reading r;
		std::string name = ch.value ("chord", std::string ());
		if (!V::parseChord (name, r))
			throw std::runtime_error ("revoice: '" + name + "' is not a chord name this reads (C, Am7, F#m7b5, Bb/D, C6, Am7/C, Gsus4, Cadd9)");
		r.source = "chosen";
		r.start = ch.contains ("from") ? tm.secondsToBeats (tm.parsePosition (ch["from"])) - b0 : ch.value ("start", 0.0);
		r.end = ch.contains ("to") ? tm.secondsToBeats (tm.parsePosition (ch["to"])) - b0 : -1;
		chosen.push_back (r);
	}
	std::sort (chosen.begin (), chosen.end (), [] (auto& x, auto& y) { return x.start < y.start; });
	for (size_t i = 0; i < chosen.size (); ++i)
		if (chosen[i].end < 0)
			chosen[i].end = i + 1 < chosen.size () ? chosen[i + 1].start : b1 - b0;
	std::string hm = js.value ("harmony", std::string ("context"));
	if (hm != "context" && hm != "part")
		throw std::runtime_error ("revoice: harmony is 'context' (default: with the other pitched tracks) or 'part' (this part alone)");
	return V::revoice (rs, src, bars, c, V::mergeReadings (chosen, h.authored, hm == "part" ? h.part : h.context), pos);
}

/** the peak of a rendered file in dBFS (null: silent) */
static json peakDb (const std::string& file)
{
	auto b = Audio::read (file);
	float peak = 0;
	for (auto& ch : b.channels)
		for (float x : ch)
			peak = std::max (peak, std::fabs (x));
	if (peak <= 0)
		return nullptr;
	return std::round (20 * std::log10 (peak) * 10) / 10;
}

json createVariations (const json& a)
{
	namespace V = Variations;
	auto tm = timeMap ();
	json t = findTrack (a.value ("track", json ()), tm);
	std::string type = t.value ("type", "");
	if (type != "midi" && type != "instrument")
		throw std::runtime_error ("track '" + t.value ("name", "") + "' is a " + type + " track: variations need a MIDI part");
	// the part: by id, or the one MIDI part in [from, to) (the same refusals as for notes: never a guess)
	json parts = json::array ();
	for (auto& p : t.value ("parts", json::array ()))
		if (p.value ("type", "midi") == "midi")
			parts.push_back (p);
	json part;
	if (a.contains ("part"))
	{
		for (auto& p : parts)
			if (p.value ("id", "") == a["part"])
				part = p;
		if (part.is_null ())
			throw std::runtime_error ("part " + a["part"].dump () + " is not a MIDI part of '" + t.value ("name", "") +
			                          "' (stale id? part ids change when a part is recreated; re-read with project_overview)");
	}
	else
	{
		double from = a.contains ("from") ? tm.parsePosition (a["from"]) : -1e18, to = a.contains ("to") ? tm.parsePosition (a["to"]) : 1e18;
		json hit = json::array ();
		for (auto& p : parts)
			if (p.value ("end_s", 0.0) > from + 1e-6 && p.value ("start_s", 0.0) < to - 1e-6)
				hit.push_back (p);
		if (hit.empty ())
			throw std::runtime_error ("no MIDI part of '" + t.value ("name", "") + "' in that range");
		if (hit.size () > 1)
		{
			std::string list;
			for (auto& p : hit)
				list += (list.empty () ? "" : ", ") + p.value ("id", "") + " (" + p.value ("start", "") + "-" + p.value ("end", "") + ")";
			throw std::runtime_error (std::to_string (hit.size ()) + " MIDI parts of '" + t.value ("name", "") + "' are in that range: " + list +
			                          ". Give 'part' (one id) or a narrower from/to");
		}
		part = hit[0];
	}
	double ps = part["start_s"].get<double> (), pe = part["end_s"].get<double> ();
	{ // the overview rounds to the ms; writes into the part use its exact start
		auto spans = P::eventSpans ();
		if (auto sp = spans.find (part.value ("id", "")); sp != spans.end ())
			ps = sp->second.first, pe = sp->second.second;
	}
	// parts of the same track over the same time: apply and previews write into this part only (by its id, never by
	// position), but the others play along
	json overlapping = json::array ();
	for (auto& p : parts)
		if (p["id"] != part["id"] && p.value ("end_s", 0.0) > ps + 1e-6 && p.value ("start_s", 0.0) < pe - 1e-6)
			overlapping.push_back (p.value ("id", ""));
	const double b0 = tm.secondsToBeats (ps), b1 = tm.secondsToBeats (pe);
	auto pos = [&] (double rel) { return tm.format (tm.beatsToSeconds (b0 + rel)); };

	// the source: notes, controllers, tempo and meter of the part, and a revision of all of it
	json got = P::getNotes ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}, {"_exact", true}, {"_score", true}}, tm);
	std::vector<V::Note> src;
	for (auto& gp : got.value ("parts", json::array ()))
		if (gp.value ("id", "") == part["id"])
			for (auto& n : gp.value ("notes", json::array ()))
				src.push_back ({n.value ("id", ""), n.value ("pitch", 60), n.value ("beat_exact", 0.0) - b0, n.value ("length", 1.0),
				                n.value ("velocity", 100), n.value ("channel", 1)});
	bool partMuted = false;
	for (auto& gp : got.value ("parts", json::array ()))
		if (gp.value ("id", "") == part["id"])
			partMuted = gp.value ("muted", false);
	json ctl = P::getControllers ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}}, tm);
	auto controls = [] (const json& events) {
		std::vector<V::Control> out;
		for (auto& e : events)
			out.push_back ({e.value ("start", 0.0), e.value ("type", std::string ("cc")), e.value ("controller", 0), e.value ("value", 0.0)});
		return out;
	};
	std::vector<V::Bar> bars;
	for (double b = tm.barStartBeats (b0 + 1e-9); b < b1 - 1e-6;)
	{
		double len = tm.barLengthBeats (b + 1e-9);
		std::string f = tm.format (tm.beatsToSeconds (b));
		double bar = std::stod (f.substr (0, f.find ('.')));
		double unit = tm.barToBeats (bar, 2) - tm.barToBeats (bar, 1);
		bars.push_back ({b - b0, len, unit > 0 ? unit : 1});
		if (len <= 0)
			break;
		b += len;
	}
	json meter = json::array ();
	for (auto& br : bars)
		if (meter.empty () || std::fabs (meter.back ()["bar_beats"].get<double> () - br.length) > 1e-6 || std::fabs (meter.back ()["beat"].get<double> () - br.beat) > 1e-6)
			meter.push_back ({{"from", pos (br.start)}, {"bar_beats", br.length}, {"beat", br.beat}});
	json ctlEvents = ctl.value ("events", json::array ());
	// the project too: a part of the same id and content in another project (or the same one reopened) is not this
	// revision (issue #49); tempo is in it through the part's seconds next to its length in ticks
	std::string revSrc = P::projectId () + "|" + t.value ("id", "") + "|" + part.value ("id", "") + "|" + std::to_string (std::lround (ps * 1000)) + "|" +
	                     std::to_string (std::lround (pe * 1000)) + "|" + V::canonical (src) + "|" + ctlEvents.dump () + "|" + meter.dump () + "|" +
	                     tm.format (ps) + "|" + std::to_string (std::lround (tm.secondsToBeats (pe) * 480));
	auto lyrics = [&] (const json& data) {
		json words = json::array ();
		for (auto& gp : data.at ("parts"))
			if (gp.at ("id") == part["id"])
				for (auto& n : gp.at ("notes"))
					if (n.contains ("lyric"))
						words.push_back ({n.at ("beat_exact"), n.at ("pitch"), n.at ("channel"), n.at ("lyric")});
		return words;
	};
	const auto words = lyrics (got);
	auto score = [&] (const json& data) {
		json counts = json::object ();
		for (auto& gp : data.at ("parts"))
			if (gp.at ("id") == part["id"])
				for (auto& n : gp.at ("notes"))
					if (n.at ("score_attributes") != 0)
						counts[n.at ("id").get<std::string> ()] = n.at ("score_attributes");
		return counts;
	};
	const auto attrs = score (got);
	const bool protectedNotes = !attrs.empty () || !words.empty ();
	revSrc += words.dump () + attrs.dump ();
	bool metadataMatch = true;
	const std::string revision = "rev_" + V::hex (V::fnv (revSrc));

	// constraints
	V::Constraints c;
	c.partLength = b1 - b0;
	json lock = a.value ("lock", json::object ());
	c.lockFirstOfBar = lock.value ("first_of_bar", false);
	c.lockDownbeats = lock.value ("downbeats", false);
	for (auto& id : lock.value ("notes", json::array ()))
		c.lockIds.insert (id.get<std::string> ());
	for (auto& p : lock.value ("positions", json::array ()))
		c.lockPositions.push_back (tm.secondsToBeats (tm.parsePosition (p)) - b0);
	if (a.contains ("register"))
	{
		c.low = a["register"].contains ("low") ? P::parsePitch (a["register"]["low"]) : 0;
		c.high = a["register"].contains ("high") ? P::parsePitch (a["register"]["high"]) : 127;
	}
	c.minLength = a.value ("min_length", 0.0);
	c.maxLength = a.value ("max_length", 1e9);
	auto bad = V::impossible (src, bars, c, pos);
	if (!bad.empty ())
	{
		std::string why;
		for (auto& b : bad)
			why += (why.empty () ? "" : "; ") + b;
		throw std::runtime_error ("these constraints cannot be met: " + why + ". Nothing was proposed or changed");
	}

	// candidates
	json specs = a.value ("variations", json::array ({{{"kind", "original"}}, {{"kind", "sparse"}, {"amount", 0.3}}, {{"kind", "anticipate"}, {"amount", 0.5}}}));
	if (!specs.is_array () || specs.empty () || specs.size () > 12)
		throw std::runtime_error ("variations: 1 to 12 entries");
	struct Made
	{
		std::string id, label;
		json spec;
		V::Candidate cand;
	};
	std::vector<Made> made;

	// harmony for revoice (issue #53): read only when a revoice is asked for
	Harmony harmony;
	bool wantsHarmony = false;
	for (auto& js : specs)
		wantsHarmony = wantsHarmony || (js.is_object () && js.value ("kind", "") == "revoice");
	if (wantsHarmony)
	{
		// a track that follows the chord track (issue #67) has its notes rewritten by Cubase from its own reference whenever
		// the chords change: a revoice would be lost or transformed twice
		json follow = P::chordFollow (t["id"]);
		if (follow.value ("mode", 0) != 0)
			throw std::runtime_error ("track '" + follow.value ("track", std::string ()) + "' follows the chord track (" +
			                          followJson (follow)["mode"].get<std::string> () + "): Cubase rewrites its notes whenever the "
			                          "chords change, which would undo or double a revoice. Switch following off first "
			                          "(follow_chord_track mode off keeps the notes as they are); nothing was changed");
		harmony = harmonyFor (a, t, src, b0, b1, ps, pe, tm);
	}

	// combine (issue #52): a take is an earlier entry (index or label, or its id), "original", or a part over the same time
	auto donorFor = [&] (const json& ref, size_t upTo) {
		V::Donor d;
		d.from = 0, d.to = b1 - b0;
		std::string want = ref.is_string () ? ref.get<std::string> () : ref.dump ();
		d.label = want;
		if (ref.is_number_integer ())
		{
			int i = ref.get<int> ();
			if (i < 0 || i >= (int)upTo)
				return d.known = false, d.problem = "is not an earlier entry of variations (0-" + std::to_string ((int)upTo - 1) + ")", d;
			d.label = made[(size_t)i].label;
			if (!made[(size_t)i].cand.refused.empty ())
				return d.known = false, d.problem = "is refused itself: " + made[(size_t)i].cand.refused.front (), d;
			d.notes = made[(size_t)i].cand.notes;
			return d;
		}
		for (size_t i = 0; i < upTo; ++i)
			if (made[i].label == want || made[i].id == want)
			{
				if (!made[i].cand.refused.empty ())
					return d.known = false, d.problem = "is refused itself: " + made[i].cand.refused.front (), d;
				d.notes = made[i].cand.notes;
				return d;
			}
		if (want == "original" || want == part.value ("id", ""))
			return d.notes = src, d;
		if (want.rfind ("prt_", 0) == 0)
		{ // a part over the same time on any MIDI track: its notes by project position
			json ov = P::overview (tm);
			for (auto& tr : ov.value ("tracks", json::array ()))
				for (auto& p : tr.value ("parts", json::array ()))
					if (p.value ("id", "") == want)
					{
						if (p.value ("type", "midi") != "midi")
							return d.known = false, d.problem = "is not a MIDI part", d;
						json dn = P::getNotes ({{"track", tr["id"]}, {"from", p["start"]}, {"to", p["end"]}, {"_exact", true}}, tm);
						for (auto& gp : dn.value ("parts", json::array ()))
							if (gp.value ("id", "") == want)
								for (auto& n : gp.value ("notes", json::array ()))
									d.notes.push_back ({"", n.value ("pitch", 60), n.value ("beat_exact", 0.0) - b0, n.value ("length", 1.0), n.value ("velocity", 100),
									                    n.value ("channel", 1)});
						d.from = tm.secondsToBeats (p.value ("start_s", 0.0)) - b0;
						d.to = tm.secondsToBeats (p.value ("end_s", 0.0)) - b0;
						d.controls = controls (P::getControllers ({{"track", tr["id"]}, {"from", p["start"]}, {"to", p["end"]}}, tm).value ("events", json::array ()));
						for (auto& cc : d.controls)
							cc.start += d.from;
						d.label = want + " (" + tr.value ("name", "") + ")";
						return d;
					}
			return d.known = false, d.problem = "is not a part of this project (stale id? re-read with project_overview)", d;
		}
		return d.known = false, d.problem = "is not an earlier entry's label or id, 'original' or a MIDI part id", d;
	};
	auto combineCandidate = [&] (const json& js, size_t upTo) {
		V::Donor base = donorFor (js.value ("base", json ("original")), upTo);
		if (!base.known)
		{
			V::Candidate bad;
			bad.notes = src;
			bad.refused.push_back ("base '" + base.label + "' " + base.problem);
			return bad;
		}
		std::vector<V::Donor> donors;
		std::vector<V::TakeRange> ranges;
		for (auto& r : js.value ("ranges", json::array ()))
		{
			json ref = r.value ("take", json ());
			donors.push_back (donorFor (ref, upTo));
			int di = (int)donors.size () - 1;
			std::string label = donors.back ().label;
			if (r.contains ("every_bars"))
			{
				json beat = r.value ("beat", json ("last"));
				int b = beat.is_number () ? beat.get<int> () : 0;
				if (beat.is_string () && beat != "last")
					throw std::runtime_error ("ranges: beat is a number (1 = the first beat of the bar) or \"last\"");
				auto pr = V::barPattern (bars, r.value ("every_bars", 1), r.value ("bar", r.value ("every_bars", 1)), b, r.value ("beats", 1.0));
				if (pr.empty ())
					ranges.push_back ({0, 0, di, label}); // reported as empty
				for (auto& [f, to] : pr)
					ranges.push_back ({f, to, di, label});
			}
			else
			{
				if (!r.contains ("from") || !r.contains ("to"))
					throw std::runtime_error ("ranges: each range has from and to (positions), or every_bars (with bar, beat, beats)");
				ranges.push_back ({tm.secondsToBeats (tm.parsePosition (r["from"])) - b0, tm.secondsToBeats (tm.parsePosition (r["to"])) - b0, di, label});
			}
		}
		return V::combine (base, donors, ranges, bars, b1 - b0, controls (ctlEvents), pos);
	};
	for (auto& js : specs)
	{
		V::Spec sp;
		sp.kind = js.value ("kind", "");
		sp.amount = js.value ("amount", 0.5);
		if (sp.amount < 0 || sp.amount > 1)
			throw std::runtime_error ("variations: amount is 0-1 (" + sp.kind + ")");
		sp.seed = js.value ("seed", (uint64_t)1);
		sp.step = js.value ("step", 0.5);
		for (auto& f : js.value ("focus", json::array ()))
			sp.focus.insert (P::parsePitch (f));
		if (sp.kind == "notes")
		{
			if (!js.contains ("notes") || !js["notes"].is_array ())
				throw std::runtime_error ("variations: kind 'notes' needs 'notes' (start in beats from the part start, pitch, length, velocity, channel)");
			for (auto& n : js["notes"])
			{
				double st = n.contains ("pos") ? tm.secondsToBeats (tm.parsePosition (n["pos"])) - b0 : n.value ("start", 0.0);
				sp.notes.push_back ({"", P::parsePitch (n.value ("pitch", json (60))), st, n.value ("length", 1.0), n.value ("velocity", 100), n.value ("channel", 1)});
			}
		}
		Made m;
		if (sp.kind == "revoice")
			m.cand = revoiceCandidate (js, src, bars, c, harmony, pos, tm, b0, b1);
		else if (sp.kind == "combine")
			m.cand = combineCandidate (js, made.size ());
		else
			m.cand = V::transform (sp, src, bars, c);
		if (m.cand.refused.empty ())
			V::check (m.cand, src, bars, c, pos);
		m.id = "var_" + V::hex (V::fnv (revision + "|" + V::canonical (m.cand.notes)));
		m.label = js.value ("label", sp.kind);
		m.spec = js;
		made.push_back (std::move (m));
	}

	// apply and preview: the same request again, bound to the revision it was proposed for
	auto pickFor = [&] (const std::string& want, const char* what) -> const Made& {
		if (a.value ("revision", "") != revision)
			throw std::runtime_error ("the part changed since the proposal (revision " + a.value ("revision", std::string ("missing")) + ", now " + revision +
			                          "): propose again and choose from the new candidates (or keep this part and write the take to another "
			                          "track with write_notes). Nothing was changed");
		for (auto& m : made)
			if (m.id == want)
			{
				if (!m.cand.refused.empty ())
					throw std::runtime_error (want + " breaks the constraints: " + m.cand.refused.front () + ". Nothing was changed");
				return m;
			}
		throw std::runtime_error (std::string ("this request does not produce ") + want + " (for " + what +
		                          "): send the same variations and constraints as the proposal; a revoice also changes when the chord track or "
		                          "the other tracks change, a combine when a donor part changes. Nothing was changed");
	};
	// the part as it is now, by its id (verification after a write)
	auto readPart = [&] () {
		std::vector<V::Note> now;
		json g = P::getNotes ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}, {"_exact", true}, {"_score", true}}, tm);
		for (auto& gp : g.value ("parts", json::array ()))
			if (gp.value ("id", "") == part["id"])
				for (auto& n : gp.value ("notes", json::array ()))
					now.push_back ({n.value ("id", ""), n.value ("pitch", 60), n.value ("beat_exact", 0.0) - b0, n.value ("length", 1.0), n.value ("velocity", 100),
					                n.value ("channel", 1)});
		metadataMatch = lyrics (g) == words && score (g) == attrs;
		return now;
	};
	// one undo step: the candidate replaces the part's notes, written into this part by its id (never found by position)
	auto writeInto = [&] (const std::vector<V::Note>& ns) {
		// Velocity edits leave Cubase's separate lyric events and note attributes intact.
		if (protectedNotes)
		{
			std::map<std::string, V::Note> originals;
			for (auto& n : src)
				originals.emplace (n.id, n);
			json changes = json::array (), ids = json::array ();
			for (auto& n : ns)
			{
				auto i = originals.find (n.id);
				if (i == originals.end () || i->second.pitch != n.pitch || i->second.channel != n.channel ||
				    n.start != i->second.start || n.length != i->second.length)
					throw std::runtime_error ("this variation needs lyric remapping or would detach note attributes; no notes were changed");
				if (i->second.velocity != n.velocity)
					changes.push_back ({{"id", n.id}, {"velocity", n.velocity}});
				ids.push_back (n.id);
				originals.erase (i);
			}
			if (!originals.empty ())
				throw std::runtime_error ("this variation would remove sung or articulated notes; no notes were changed");
			auto result = checked (P::editNotes ({{"changes", changes}}, tm));
			result["note_ids"] = ids;
			return result;
		}
		json notes = json::array ();
		for (auto& n : ns)
			notes.push_back ({{"pitch", n.pitch}, {"start", n.start}, {"length", n.length}, {"velocity", n.velocity}, {"channel", n.channel}});
		char at[48]; // the part's own start in seconds: a formatted position is rounded to a tick
		snprintf (at, sizeof at, "%.9fs", ps);
		return checked (P::writeNotes ({{"track", t["id"]}, {"start", at}, {"length", b1 - b0}, {"mode", "replace"}, {"notes", notes}, {"_part", part["id"]}}, tm));
	};
	if (a.contains ("apply") && a.contains ("preview"))
		throw std::runtime_error ("apply or preview, not both: listen first, then apply the one to keep");
	if (a.contains ("apply"))
	{
		std::string want = a["apply"].get<std::string> ();
		const Made& pick = pickFor (want, "apply");
		if (V::canonical (pick.cand.notes) == V::canonical (src))
			return {{"applied", want}, {"changed", false}, {"why", "this candidate is the part as it is"}, {"recovery", {{"kind", "unchanged"}}}};
		json r = writeInto (pick.cand.notes);
		bool verified = V::canonical (readPart ()) == V::canonical (pick.cand.notes) && metadataMatch;
		json out = {{"applied", want}, {"label", pick.label}, {"part", part["id"]}, {"notes", pick.cand.notes.size ()},
		            {"verified", verified}, {"controllers", "unchanged"}, {"undo_steps", r.value ("undo_steps", 1)}, {"note_ids_changed", !protectedNotes}};
		if (!verified)
			out["warning"] = "the part does not hold exactly the candidate after writing: check it (get_notes) or undo";
		if (r.contains ("note_ids"))
			out["note_ids"] = r["note_ids"];
		out["recovery"] = {{"kind", "undo"}};
		return out;
	}

	// preview (issue #50): each candidate is written into the part, rendered through the track's own instrument and
	// routing, and undone; the project is checked to be as before after each one
	if (a.contains ("preview"))
	{
		if (!a["preview"].is_array () || a["preview"].empty () || a["preview"].size () > 6)
			throw std::runtime_error ("preview: 1 to 6 candidate ids");
		std::vector<const Made*> picks;
		for (auto& id : a["preview"])
			picks.push_back (&pickFor (id.is_string () ? id.get<std::string> () : id.dump (), "preview"));
		if (partMuted)
			throw std::runtime_error ("part " + part.value ("id", "") + " is muted, so a preview would be silent. Unmute it (update_events) to listen; nothing was changed");
		const std::string listen = a.value ("listen", std::string ("track"));
		if (listen != "track" && listen != "mix")
			throw std::runtime_error ("listen: 'track' (default: this track alone) or 'mix'");
		json range = {{"from", a.contains ("preview_from") ? a["preview_from"] : part["start"]}, {"to", a.contains ("preview_to") ? a["preview_to"] : part["end"]}};
		if (listen == "track")
			range["tracks"] = json::array ({t["id"]});
		const std::string project = P::projectId ();
		std::string fpBase = P::fingerprint (tm); // the project before each preview
		bool allRestored = true;
		json previews = json::array ();
		int left = 0, undoneTotal = 0; // steps of previews still in Cubase's history (only when an undo was not safe), steps undone
		bool stopped = false;
		std::exception_ptr pending;
		for (const Made* m : picks)
		{
			json pv = {{"id", m->id}, {"label", m->label}};
			if (stopped)
			{
				pv["skipped"] = "an earlier preview could not be restored by undo";
				previews.push_back (pv);
				continue;
			}
			if (P::fingerprint (tm) != fpBase)
			{
				pv["skipped"] = "the project changed between previews (not by this call): nothing more is written";
				previews.push_back (pv);
				stopped = true;
				continue;
			}
			const bool same = V::canonical (m->cand.notes) == V::canonical (src);
			int steps0 = P::undoStepsRecorded (), written = 0;
			std::string fp1;
			try
			{
				if (!same)
				{
					writeInto (m->cand.notes);
					written = P::undoStepsRecorded () - steps0;
					pv["sounding_as_proposed"] = V::canonical (readPart ()) == V::canonical (m->cand.notes) && metadataMatch;
				}
				else
					pv["sounding_as_proposed"] = true, pv["written"] = false;
				fp1 = P::fingerprint (tm);
				auto rd = renderMix (range, tm, "wav");
				pv["file"] = rd.file;
				if (!rd.revision.empty ())
					pv["revision"] = rd.revision; // preview_audio pins the file by it
				pv["length_s"] = std::round ((rd.to - rd.from) * 1000.0) / 1000.0;
				try
				{
					pv["peak_db"] = peakDb (rd.file);
				}
				catch (const std::exception& e)
				{
					pv["peak_db"] = nullptr, pv["peak_note"] = std::string ("the render could not be read: ") + e.what ();
				}
				if (pv["peak_db"].is_null () || pv["peak_db"].get<double> () < -70)
					pv["warning"] = "the render is silent: the track may be muted in the mixer, or its instrument not loaded";
			}
			catch (...)
			{
				pending = std::current_exception (); // restore first, then report
				pv["error"] = "the preview failed (see error); the part was restored as 'restored' says";
			}
			written = P::undoStepsRecorded () - steps0; // also what a write that failed half-way recorded
			if (written > 0)
			{ // undo only when nothing else changed meanwhile; otherwise the original notes are written back
				bool untouched = !fp1.empty () && P::fingerprint (tm) == fp1;
				int undone = 0;
				if (untouched)
					for (; undone < written; ++undone)
						if (!Introspect::command ("Edit", "Undo", false).value ("executed", false))
							break;
				undoneTotal += undone;
				if (undone == written)
				{
					bool back = V::canonical (readPart ()) == V::canonical (src) && metadataMatch;
					pv["restored"] = back ? "undo" : "failed";
					if (!back)
					{
						pv["restore_note"] = "after the undo the part does not hold its original notes: check it (get_notes); Edit > History in Cubase shows the steps";
						allRestored = false, stopped = true;
					}
				}
				else
				{ // something else changed during the render: never undo another edit; write the part's notes back
					try
					{
						int before = P::undoStepsRecorded ();
						writeInto (src);
						left += (written - undone) + (P::undoStepsRecorded () - before);
						bool back = V::canonical (readPart ()) == V::canonical (src) && metadataMatch;
						pv["restored"] = back ? "rewritten" : "failed";
						allRestored = allRestored && back;
						pv["restore_note"] = "the project changed during the render (not by this call): the part's notes were written back instead of undone; "
						                     "the preview and the restore stay in Cubase's history";
					}
					catch (const std::exception& e)
					{
						left += written - undone;
						allRestored = false;
						pv["restored"] = "failed";
						pv["restore_note"] = std::string ("could not restore the part: ") + e.what () + ". Undo in Cubase (Edit > History)";
					}
					stopped = true;
				}
			}
			fpBase = P::fingerprint (tm);
			previews.push_back (pv);
			if (pending)
				break;
		}
		std::string failure;
		bool cancelled = false;
		if (pending)
		{ // reported, not thrown: the steps written and undone in this call must reach the change record as they are
			try
			{
				std::rethrow_exception (pending);
			}
			catch (const Cancelled& e)
			{
				failure = e.what (), cancelled = true;
			}
			catch (const std::exception& e)
			{
				failure = e.what ();
			}
			catch (...)
			{
				failure = "unknown error";
			}
		}
		json out = {{"previews", previews}, {"project", project}, {"revision", revision}, {"part", part["id"]}, {"listen", listen},
		            {"range", {range["from"], range["to"]}}, {"all_restored", allRestored}, {"history_steps_left", left},
		            {"undone_in_call", undoneTotal}};
		if (!failure.empty ())
			out["error"] = failure, out["cancelled"] = cancelled;
		if (!overlapping.empty ())
			out["also_playing"] = {{"parts", overlapping}, {"note", "these parts of the track overlap this one and play in the previews too"}};
		out["next"] = ProjectSafety::previewOutcome (allRestored, left, revision);
		return out;
	}

	json cands = json::array ();
	std::map<std::vector<long>, std::vector<std::string>> byRhythm;
	for (auto& m : made)
		if (m.cand.refused.empty ())
			byRhythm[V::rhythm (m.cand.notes)].push_back (m.id);
	std::set<std::string> seen;
	for (auto& m : made)
	{
		json n = json::array ();
		for (auto& x : m.cand.notes)
			n.push_back ({{"pitch", x.pitch}, {"start", std::round (x.start * 1000) / 1000}, {"length", std::round (x.length * 1000) / 1000},
			              {"velocity", x.velocity}, {"channel", x.channel}});
		json cj = {{"id", m.id}, {"label", m.label}, {"request", m.spec}, {"usable", m.cand.refused.empty ()}};
		if (!m.cand.refused.empty ())
			cj["refused"] = m.cand.refused;
		if (!m.cand.notes_.empty ())
			cj["remarks"] = m.cand.notes_;
		if (seen.count (m.id))
			cj["same_as_earlier"] = true; // another request gave exactly these notes
		seen.insert (m.id);
		cj["diff"] = V::diff (src, m.cand.notes, bars.size (), pos);
		if (!m.cand.detail.is_null ())
			cj["detail"] = m.cand.detail;
		if (m.cand.refused.empty ())
		{
			json twins = json::array ();
			for (auto& o : byRhythm[V::rhythm (m.cand.notes)])
				if (o != m.id && !twins.contains (o))
					twins.push_back (o);
			if (!twins.empty ())
			{ // the same onsets: only velocity or which pitch (a cymbal for another) differs
				cj["rhythm_identical_to"] = twins;
				if (m.spec.value ("kind", "") == "dynamics")
					cj["intent"] = "dynamics only (asked for)";
			}
		}
		cj["notes"] = n;
		cands.push_back (cj);
	}
	json lockedOut = json::array ();
	for (size_t i : V::lockedNotes (src, bars, c))
		lockedOut.push_back (src[i].id);
	json out = {{"source", {{"track", t.value ("name", "")}, {"track_id", t["id"]}, {"part", part["id"]}, {"from", part["start"]}, {"to", part["end"]},
	                        {"bars", bars.size ()}, {"meter", meter},
	                        {"tempo_bpm", pe > ps ? json (std::round (60.0 * (tm.secondsToBeats (pe) - tm.secondsToBeats (ps)) / (pe - ps) * 100.0) / 100.0) : json ()},
	                        {"notes", src.size ()}, {"controller_events", ctlEvents.size ()},
	                        {"locked_notes", lockedOut}, {"muted", partMuted}}},
	            {"revision", revision},
	            {"candidates", cands},
	            {"edits", 0},
	            {"next", "Nothing was changed. To listen: the same call with preview: [candidate ids] and revision: " + revision +
	                         " (each is written, rendered and undone). To keep one: apply: <candidate id> with the revision (one undo step; "
	                         "controllers stay). A candidate's notes start in beats from the part start."}};
	if (!overlapping.empty ())
		out["source"]["overlapping_parts"] = overlapping;
	if (wantsHarmony)
		out["harmony"] = harmony.report;
	return out;
}

//------------------------------------------------------------------------

json Handlers::analyze_harmony(const json& a) { return analyzeHarmony (a); }

json Handlers::analyze_timing(const json& a) { return analyzeTiming (a); }

json Handlers::transfer_groove(const json& a) { return transferGroove (a); }

json Handlers::create_variations(const json& a) { return createVariations (a); }

json Handlers::write_chords(const json& a) { return writeChordsTool (a); }

json Handlers::follow_chord_track(const json& a) { return followChordTrackTool (a); }

json Handlers::write_arranger(const json& a) { return writeArrangerTool (a); }

json Handlers::write_arranger_chain(const json& a) { return writeArrangerChainTool (a); }

}
