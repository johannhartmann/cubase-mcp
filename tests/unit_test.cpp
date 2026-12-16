// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "audio_analysis.h"
#include "automation_shapes.h"
#include "mix_review.h"
#include "mix_setup.h"
#include "note_selection.h"
#include "tune_search.h"
#include "variations.h"
#include "verified_builds.h"
#include "window_choice.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace CubaseMcp;

static int failures = 0;
static void check (const char* name, bool ok, const std::string& detail = "")
{
	failures += !ok;
	printf ("%s %s%s%s\n", ok ? "ok  " : "FAIL", name, detail.empty () ? "" : ": ", detail.c_str ());
}
static std::string thrown (const std::function<void ()>& f)
{
	try
	{
		f ();
	}
	catch (const std::exception& e)
	{
		return e.what ();
	}
	return {};
}

static void windowChoice ()
{
	using WindowChoice::Candidate;
	const std::string doc = "NSDocumentWindow";
	std::vector<Candidate> w = {
	    {12, "Pool - Song", doc, true},
	    {10, "Cubase Pro-Projekt - Song Alt", doc, true},
	    {11, "Cubase Pro-Projekt - Song", doc, true},
	    {13, "MixConsole - Song", doc, true},
	};
	std::string why;
	check ("window: the project window, not the Pool or the mixer", WindowChoice::projectWindow (w, "Song", &why) == 11, why);
	check ("window: 'Song' does not match 'Song Alt'", WindowChoice::projectWindow (w, "Song Alt", &why) == 10, why);
	why.clear ();
	check ("window: a project without a window", WindowChoice::projectWindow (w, "Other", &why) == 0 && why.find ("not found") != std::string::npos, why);
	auto twice = w;
	twice.push_back ({14, "Cubase Pro-Projekt - Song", doc, true});
	why.clear ();
	check ("window: two projects of the same name are ambiguous", WindowChoice::projectWindow (twice, "Song", &why) == 0 && why.find ("two open windows") != std::string::npos, why);
	auto hidden = w;
	hidden[2].visible = false;
	check ("window: a hidden project window is not taken (the Pool is first then)", WindowChoice::projectWindow (hidden, "Song") == 12);
	std::vector<Candidate> panel = {{5, "Cubase Pro-Projekt - Song", "NSPanel", true}};
	check ("window: only document windows", WindowChoice::projectWindow (panel, "Song") == 0);
	check ("window: no project", WindowChoice::projectWindow (w, "", &why) == 0 && why == "no project is open");
}

static void noteSelection ()
{
	using NoteSelection::Filter;
	std::vector<NoteSelection::Note> eight;
	for (int i = 0; i < 8; ++i)
		eight.push_back ({"note_" + std::to_string (i), i * 0.5 + 0.04, 40});
	auto ids = [&] (const NoteSelection::Result& r) {
		std::string s;
		for (size_t i : r.selected)
			s += eight[i].id + " ";
		return s;
	};
	auto all = NoteSelection::select (eight, Filter (), -1e18, 1e18, {});
	check ("notes: no filter = all eight", all.selected.size () == 8);
	std::string e = thrown ([&] { NoteSelection::select (eight, Filter {true, {}}, -1e18, 1e18, {}); });
	check ("notes: [] selects nothing and is refused, never the whole track", e.find ("selects no notes") != std::string::npos, e);
	Filter four {true, {"note_1", "note_3", "note_5", "note_7"}};
	auto r4 = NoteSelection::select (eight, four, -1e18, 1e18, {});
	check ("notes: four of eight", r4.selected.size () == 4 && ids (r4) == "note_1 note_3 note_5 note_7 ", ids (r4));
	Filter stale {true, {"note_1", "note_99"}};
	e = thrown ([&] { NoteSelection::select (eight, stale, -1e18, 1e18, {}); });
	check ("notes: a stale id refuses the whole call", e.find ("1 of the 2 given notes") != std::string::npos && e.find ("note_99") != std::string::npos, e);
	e = thrown ([&] { NoteSelection::select (eight, four, 0, 2, {}); });
	check ("notes: a selected note outside [from, to) is reported, not dropped", e.find ("2 of the 4") != std::string::npos, e);
	auto range = NoteSelection::select (eight, Filter (), 1.0, 2.0, {});
	check ("notes: range [1, 2) without a filter", range.selected.size () == 2, ids (range));
	check ("notes: a pitch filter", NoteSelection::select (eight, Filter (), -1e18, 1e18, {36}).selected.empty ());
}

static void trackRefs ()
{
	std::vector<std::string> ids = {"trk_a", "trk_b", "trk_c"}, names = {"Bass", "Drums", "Bass"};
	std::vector<long> idx = {1, 2, 3};
	auto byString = [&] (const std::string& s) { return NoteSelection::track (ids, names, idx, s, true, 0, false, "\"" + s + "\""); };
	check ("track: by id", byString ("trk_c") == 2);
	check ("track: a unique name", byString ("Drums") == 1);
	check ("track: by index", NoteSelection::track (ids, names, idx, "", false, 3, true, "3") == 2);
	std::string e = thrown ([&] { byString ("Bass"); });
	check ("track: a shared name is refused with both ids", e.find ("2 tracks are named") != std::string::npos && e.find ("trk_a, trk_c") != std::string::npos, e);
	e = thrown ([&] { byString ("Keys"); });
	check ("track: unknown", e.find ("unknown track") != std::string::npos, e);
}

static void verifiedBuilds ()
{
	const Compat::Verified& v = Compat::kVerified[0];
	check ("verified: the checked pair", Compat::verifiedFor (true, v.uuid, v.extension) == &v);
	check ("verified: the same Cubase build with a newer extension is not verified", Compat::verifiedFor (true, v.uuid, "99.0.0") == nullptr);
	check ("verified: ... but says which version was", Compat::verifiedWithOtherVersion (true, v.uuid, "99.0.0") == &v);
	check ("verified: another Cubase build", Compat::verifiedFor (true, "00000000-0000-0000-0000-000000000000", v.extension) == nullptr &&
	                                         Compat::verifiedWithOtherVersion (true, "00000000-0000-0000-0000-000000000000", v.extension) == nullptr);
	check ("verified: never outside Cubase", Compat::verifiedFor (false, v.uuid, v.extension) == nullptr);
	bool complete = true;
	for (auto& e : Compat::kVerified)
		complete &= *e.version && *e.uuid && *e.extension && *e.commit && *e.date && *e.suite;
	check ("verified: every entry names version, build, extension, commit, date and suite", complete);
}

/** issue #47's fixtures: 4 s mono at 48 kHz, a 1 s 100 Hz sine at 10000/32768 peak with 10 ms fades */
static Audio::Buffer tone (double startS)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (1, std::vector<float> (4 * 48000, 0.0f));
	const size_t s0 = (size_t)(startS * 48000), len = 48000, fade = 480;
	for (size_t i = 0; i < len; ++i)
	{
		double g = std::min ({1.0, i / (double)fade, (len - 1 - i) / (double)fade});
		b.channels[0][s0 + i] = (float)(g * 10000.0 / 32768.0 * std::sin (2 * M_PI * 100.0 * i / 48000.0));
	}
	return b;
}

static void bandOverlap ()
{
	auto a = Audio::bandFrames (tone (0)), same = Audio::bandFrames (tone (0)), later = Audio::bandFrames (tone (2));
	auto o = Audio::bandOverlap (a, same, "bass");
	check ("overlap: two tones at the same time overlap about 1 s in the bass band", o.seconds > 0.9 && o.seconds < 1.2 && o.fraction > 0.9,
	       std::to_string (o.seconds) + " s, fraction " + std::to_string (o.fraction));
	check ("overlap: the range is where they sound", !o.ranges.empty () && o.ranges[0].from < 0.1 && o.ranges[0].to > 0.9 && o.ranges[0].to < 1.2,
	       o.ranges.empty () ? "" : std::to_string (o.ranges[0].from) + "-" + std::to_string (o.ranges[0].to));
	auto t = Audio::bandOverlap (a, later, "bass");
	check ("overlap: the same tones one second apart do not overlap (they take turns)", t.seconds < 0.15 && t.activeSeconds > 1.8,
	       std::to_string (t.seconds) + " s of " + std::to_string (t.activeSeconds));
	Audio::Buffer quiet;
	quiet.sampleRate = 48000;
	quiet.channels.assign (1, std::vector<float> (4 * 48000, 0.0f));
	auto s = Audio::bandOverlap (a, Audio::bandFrames (quiet), "bass");
	check ("overlap: against silence nothing overlaps", s.seconds == 0 && s.ranges.empty ());
	check ("overlap: a band where neither sounds", Audio::bandOverlap (a, same, "brilliance").activeSeconds == 0);
	check ("overlap: an unknown band", Audio::bandOverlap (a, same, "nope").seconds == 0);
}

/** issue #49: the demo chorus (companion Demo.swift, bars 9-17) as parts starting at the chorus */
namespace V = Variations;
static std::vector<V::Note> demoChorus (const std::string& which)
{
	static const int chords[4][3] = {{45, 48, 52}, {41, 45, 48}, {48, 52, 55}, {43, 47, 50}};
	static const int roots[4] = {33, 29, 36, 31};
	std::vector<V::Note> n;
	int id = 0;
	auto add = [&] (int p, double st, double len, int vel) { n.push_back ({which + std::to_string (++id), p, st, len, vel, 1}); };
	for (int bar = 0; bar < 8; ++bar)
	{
		if (which == "keys")
			for (int p : chords[bar % 4])
				add (p + 12, bar * 4, 4, 85);
		for (int e = 0; e < 8 && which != "keys"; ++e)
		{
			double at = bar * 4 + e * 0.5;
			if (which == "drums")
			{
				add (42, at + (e % 2 ? 1.0 / 6 : 0), 0.25, e % 2 ? 70 : 90);
				if (e == 0 || e == 4)
					add (36, at, 0.25, 110);
				if (e == 2 || e == 6)
					add (38, at, 0.25, 100);
			}
			else
				add (e == 7 ? roots[bar % 4] + 7 : roots[bar % 4], at, 0.45, e % 2 ? 80 : 100);
		}
	}
	return n;
}

static void variations ()
{
	std::vector<V::Bar> bars;
	for (int b = 0; b < 8; ++b)
		bars.push_back ({b * 4.0, 4, 1});
	V::Constraints c;
	c.partLength = 32;
	auto pos = [] (double b) { return std::to_string (b); };
	auto drums = demoChorus ("drums"), keys = demoChorus ("keys"), bass = demoChorus ("bass");
	V::Spec sparse {"sparse", 0.5, 7};
	auto one = V::transform (sparse, drums, bars, c), two = V::transform (sparse, drums, bars, c);
	check ("variations: the same seed gives the same candidate", V::canonical (one.notes) == V::canonical (two.notes) && one.notes.size () < drums.size ());
	V::Spec other = sparse;
	other.seed = 8;
	check ("variations: another seed may choose other onsets, the same amount", V::transform (other, drums, bars, c).notes.size () == one.notes.size ());

	V::Constraints down = c;
	down.lockDownbeats = true;
	V::Spec all {"sparse", 1.0, 1};
	auto s1 = V::transform (all, drums, bars, down);
	V::check (s1, drums, bars, down, pos);
	int downbeats = 0;
	for (auto& n : s1.notes)
		downbeats += std::fmod (n.start, 4.0) == 0;
	check ("variations: sparse 1.0 with downbeats locked keeps exactly the downbeat notes", s1.refused.empty () && downbeats == 16 && s1.notes.size () == 16,
	       std::to_string (s1.notes.size ()));

	V::Spec ant {"anticipate", 1.0, 1};
	auto a1 = V::transform (ant, keys, bars, c);
	V::check (a1, keys, bars, c, pos);
	int moved = 0, keptEnd = 0, overlaps = 0;
	for (size_t i = 0; i < keys.size (); ++i)
	{
		moved += a1.notes[i].start == keys[i].start - 0.5;
		keptEnd += a1.notes[i].start + a1.notes[i].length == keys[i].start + keys[i].length;
		for (size_t j = 0; j < keys.size (); ++j)
			overlaps += i != j && a1.notes[i].pitch == a1.notes[j].pitch && a1.notes[i].start < a1.notes[j].start &&
			            a1.notes[i].start + a1.notes[i].length > a1.notes[j].start + 1e-9;
	}
	check ("variations: anticipate moves every chord change an eighth earlier (not the first bar), keeping ends, no same-pitch overlap",
	       a1.refused.empty () && moved == 21 && overlaps == 0 && keptEnd >= 16, std::to_string (moved) + " moved, " + std::to_string (keptEnd) + " ends kept");
	auto d1 = V::diff (keys, a1.notes, 8, pos);
	check ("variations: the diff counts 21 moved notes and 7 changed onsets", d1["notes"]["moved"] == 21 && d1["onsets"]["added_count"] == 7 &&
	       d1["onsets"]["removed_count"] == 7 && d1["pitches"]["added"].empty (), d1.dump ().substr (0, 300));
	V::Constraints first = c;
	first.lockFirstOfBar = true;
	auto a2 = V::transform (ant, keys, bars, first);
	check ("variations: with the first notes of each bar locked, nothing is anticipated and it says so",
	       V::canonical (a2.notes) == V::canonical (keys) && !a2.notes_.empty ());

	// a meter change: bars of 4, 3 (3/4), 4: the 3/4 bar's start is a downbeat, its beats are beats
	std::vector<V::Bar> mixed = {{0, 4, 1}, {4, 3, 1}, {7, 4, 1}};
	check ("variations: a 3/4 bar after a 4/4 bar starts a bar", V::weight (mixed, 4) == 4 && V::weight (mixed, 6) == 3 && V::weight (mixed, 7) == 4 &&
	       V::weight (mixed, 6.5) == 2 && V::weight (mixed, 8) == 3);
	std::vector<V::Bar> eighths = {{0, 3, 0.5}}; // 6/8: the beat is an eighth
	check ("variations: in 6/8 the eighths are beats", V::weight (eighths, 0.5) == 3 && V::weight (eighths, 0.25) == 2);
	std::vector<V::Note> waltz = {{"w1", 60, 0, 4, 90, 1}, {"w2", 62, 4, 3, 90, 1}, {"w3", 64, 7, 4, 90, 1}};
	V::Constraints wc;
	wc.partLength = 11;
	auto a3 = V::transform (ant, waltz, mixed, wc);
	check ("variations: anticipating across a meter change lands an eighth before each bar", a3.notes[1].start == 3.5 && a3.notes[2].start == 6.5);

	V::Constraints imp = c;
	imp.low = 70;
	imp.high = 60;
	imp.lockIds = {"gone"};
	auto why = V::impossible (keys, bars, imp, pos);
	check ("variations: a register upside down and a stale lock are impossible", why.size () == 2, std::to_string (why.size ()));
	V::Constraints reg = c;
	reg.low = 60;
	reg.lockIds = {bass[0].id};
	check ("variations: a locked note outside the register is impossible", V::impossible (bass, bars, reg, pos).size () == 1);

	V::Spec custom {"notes"};
	custom.notes = {{"", 48, 0, 1, 90, 1}, {"", 48, 33, 1, 90, 1}, {"", 20, 1, 1, 90, 1}};
	V::Constraints cr = c;
	cr.low = 30;
	auto cc = V::transform (custom, bass, bars, cr);
	V::check (cc, bass, bars, cr, pos);
	check ("variations: a client's notes outside the part or the register are refused", cc.refused.size () == 2, std::to_string (cc.refused.size ()));

	V::Spec dyn {"dynamics", 0.8, 3};
	auto dy = V::transform (dyn, drums, bars, c);
	check ("variations: dynamics keeps the rhythm and changes velocities",
	       V::rhythm (dy.notes) == V::rhythm (drums) && V::diff (drums, dy.notes, 8, pos)["notes"]["velocity_changed"].get<int> () > 0);
	V::Spec cym {"notes"};
	cym.notes = drums;
	for (auto& n : cym.notes)
		if (n.pitch == 42)
			n.pitch = 46, n.velocity = 64;
	check ("variations: open hi-hats for closed ones at other velocities are rhythmically identical",
	       V::rhythm (V::transform (cym, drums, bars, c).notes) == V::rhythm (drums));

	V::Spec space {"sparse", 1.0, 1};
	space.focus = {38};
	space.step = 0.5;
	auto sp = V::transform (space, drums, bars, c);
	int snares = 0, near = 0;
	for (auto& n : sp.notes)
	{
		snares += n.pitch == 38;
		near += n.pitch != 38 && std::fabs (std::fmod (n.start, 2.0) - 1.0) <= 0.5 && n.start != std::floor (n.start / 4) * 4;
	}
	V::Spec half = space;
	half.amount = 0.25;
	auto sh = V::transform (half, drums, bars, c);
	int nearHalf = 0;
	for (auto& n : sh.notes)
		nearHalf += n.pitch == 42 && std::fabs (std::fmod (n.start, 2.0) - 1.0) <= 0.5 + 1e-9 && std::fabs (std::fmod (n.start, 2.0) - 1.0) > 1e-9;
	check ("variations: sparse around the snare keeps every snare and clears around it first", snares == 16 && nearHalf < 16, std::to_string (nearHalf));
}

static void automationShapes ()
{
	namespace A = Automation;
	std::vector<A::Point> ramp = {{0, 0.2}, {10, 0.8}};
	check ("automation: linear between points", std::fabs (*A::valueAt (ramp, 5) - 0.5) < 1e-12);
	check ("automation: first value before, last after", *A::valueAt (ramp, -3) == 0.2 && *A::valueAt (ramp, 12) == 0.8);
	check ("automation: a step lane holds the previous value", *A::valueAt (ramp, 9.9, true) == 0.2);
	check ("automation: an empty lane has no value", !A::valueAt ({}, 1).has_value ());

	// a plateau written into the middle of a moving curve: the curve outside stays exactly as it was
	const double d = 0.01;
	auto sp = A::splice (ramp, {{4, 0.5}, {6, 0.5}}, 4, 6, d, d);
	auto after = A::applied (ramp, sp);
	bool outside = true;
	for (double t : {-1.0, 0.0, 1.0, 3.0, 3.99, 6.01, 7.0, 9.5, 10.0, 11.0})
		outside = outside && std::fabs (*A::valueAt (after, t) - *A::valueAt (ramp, t)) < 1e-9;
	check ("automation: splice keeps the moving curve outside the range", outside, std::to_string (after.size ()) + " points");
	check ("automation: two guards, at the tick before and after", sp.add.size () == 4 && sp.add.front ().guard && sp.add.back ().guard &&
	                                                                     std::fabs (sp.add.front ().t - 3.99) < 1e-12 && std::fabs (sp.add.back ().t - 6.01) < 1e-12);
	check ("automation: inside it is the new shape", std::fabs (*A::valueAt (after, 5) - 0.5) < 1e-12);

	// a shape that starts after 'from': the guard sits on the edge itself
	auto sp2 = A::splice (ramp, {{5, 0.9}}, 4, 6, d, d);
	check ("automation: guard on the edge when the shape starts inside", sp2.add.size () == 3 && sp2.add[0].t == 4 && sp2.add[2].t == 6);

	// existing points inside are removed, also at the edges; a half-open range keeps an old point at its end
	std::vector<A::Point> pts = {{0, 0.1}, {4, 0.3}, {5, 0.9}, {6, 0.3}, {8, 0.1}};
	auto sp3 = A::splice (pts, {{4, 0.6}, {5.5, 0.6}}, 4, 6, d, d, false, true);
	bool removed45 = sp3.remove.size () == 2 && sp3.remove[0].t == 4 && sp3.remove[1].t == 5;
	bool noRightGuard = !sp3.add.back ().guard;
	auto after3 = A::applied (pts, sp3);
	check ("automation: half-open range removes [4, 6) and keeps the point at 6", removed45 && noRightGuard && *A::valueAt (after3, 6) == 0.3 &&
	                                                                              std::fabs (*A::valueAt (after3, 7) - 0.2) < 1e-12);
	check ("automation: an empty lane gets no guards", A::splice ({}, {{2, 0.5}}, 2, 2, d, d).add.size () == 1);
	auto clear = A::splice (pts, {}, 3, 7, d, d, false, true);
	auto after4 = A::applied (pts, clear);
	check ("automation: clearing a range holds the old values at its edges",
	       std::fabs (*A::valueAt (after4, 2) - *A::valueAt (pts, 2)) < 1e-12 && std::fabs (*A::valueAt (after4, 7.5) - *A::valueAt (pts, 7.5)) < 1e-12 &&
	           after4.size () == 4);
	auto muted = A::applied (pts, A::splice (pts, {{4.5, 1}}, 4.5, 4.5, d, d, true));
	check ("automation: a mute point replaces only its own instant of a step lane", *A::valueAt (muted, 4.505, true) == 1 &&
	                                                                                    *A::valueAt (muted, 4.52, true) == 0.3 && *A::valueAt (muted, 4.4, true) == 0.3);

	// gestures
	A::Gesture th;
	th.kind = "throw";
	th.from = 30;
	th.to = 31; // the last word: one beat
	th.targetNorm = 0.7;
	auto g = A::gesturePoints (th, {}, 0.0);
	check ("gesture: a throw opens at the word, holds and closes right after",
	       g.size () >= 4 && g.front ().t == 30 && g.front ().v == 0 && std::fabs (*A::valueAt (g, 30.5) - 0.7) < 1e-12 && g.back ().v == 0 &&
	           std::fabs (g.back ().t - (31 + 1.0 / 16)) < 1e-12);
	A::Gesture rise;
	rise.kind = "rise";
	rise.from = 56;
	rise.to = 64; // the last two bars before the drop
	rise.targetNorm = 1.0;
	std::vector<A::Point> moving = {{40, 0.2}, {70, 0.5}};
	auto r = A::gesturePoints (rise, moving, 0);
	bool starts = std::fabs (r.front ().v - *A::valueAt (moving, 56)) < 1e-12;
	bool ends = std::fabs (r.back ().v - *A::valueAt (moving, r.back ().t)) < 1e-12;
	bool monotone = true;
	for (size_t i = 1; i < r.size (); ++i)
		monotone = monotone && (r[i].t > r[i - 1].t);
	check ("gesture: a filter rise starts and returns on the moving curve", starts && ends && monotone && std::fabs (*A::valueAt (r, 64) - 1.0) < 1e-12,
	       std::to_string (r.size ()) + " points");
	auto s2 = A::splice (moving, r, r.front ().t, r.back ().t, 1.0 / 480, 1.0 / 480);
	auto a2 = A::applied (moving, s2);
	check ("gesture: spliced in, the curve after the drop is the old one", std::fabs (*A::valueAt (a2, 66) - *A::valueAt (moving, 66)) < 1e-12 &&
	                                                                              std::fabs (*A::valueAt (a2, 50) - *A::valueAt (moving, 50)) < 1e-12);
	A::Gesture dip;
	dip.kind = "dip";
	dip.from = 8;
	dip.to = 16;
	dip.offset = -3; // dB
	A::Converter db; // a toy fader law: 0..1 <-> -60..+6 dB, -inf at 0
	db.toValue = [] (double n) { return n <= 0 ? -INFINITY : -60 + 66 * n; };
	db.toNorm = [] (double v) { return std::isfinite (v) ? std::clamp ((v + 60) / 66, 0.0, 1.0) : 0.0; };
	auto dp = A::gesturePoints (dip, {}, db.toNorm (-6), db);
	check ("gesture: a dip lowers by its offset in dB and comes back", std::fabs (db.toValue (*A::valueAt (dp, 12)) - -9) < 1e-9 &&
	                                                                       std::fabs (db.toValue (dp.back ().v) - -6) < 1e-9);
	check ("gesture: an offset on a silent send is refused", !thrown ([&] {
		                                                         A::Gesture t2 = th;
		                                                         t2.targetNorm.reset ();
		                                                         t2.offset = 6;
		                                                         A::gesturePoints (t2, {}, 0.0, db);
	                                                         }).empty ());
	check ("gesture: unknown kind refused", !thrown ([&] {
		                                        A::Gesture x = th;
		                                        x.kind = "wobble";
		                                        A::gesturePoints (x, {}, 0);
	                                        }).empty ());
}

static void tuneSearch ()
{
	using namespace Tune;
	// runs a search against a response curve; returns the stop and the trials
	auto run = [] (Spec s, double start, const std::function<double (double)>& f, std::vector<Trial>& trials) {
		trials = {{start, f (start)}};
		for (int guard = 0; guard < 50; ++guard)
		{
			Next n = next (s, trials);
			if (n.stop != Stop::None)
				return n;
			trials.push_back ({n.value, f (n.value)});
		}
		return Next {};
	};
	std::vector<Trial> tr;
	Spec lin;
	lin.target = -22;
	lin.lo = -12, lin.hi = 6;
	lin.slopeGuess = 1;
	auto n = run (lin, 0, [] (double v) { return v - 20; }, tr);
	check ("tune: linear gain converges with one render after the baseline", n.stop == Stop::Converged && tr.size () == 2 && std::fabs (tr[1].value + 2) < 1e-9,
	       n.why);
	Spec lim = lin;
	lim.target = -10;
	lim.hi = 12;
	n = run (lim, 0, [] (double v) { return std::min (v - 20, -14.0); }, tr);
	check ("tune: a limiter that holds the level is reported unreachable, not chased", n.stop == Stop::Unreachable && tr.size () <= 4, n.why);
	Spec far = lin;
	far.target = -40;
	n = run (far, 0, [] (double v) { return v - 20; }, tr);
	check ("tune: a target beyond the permitted range stops at the limit", n.stop == Stop::Unreachable && tr.back ().value == -12, n.why);
	Spec rnd = lin;
	rnd.target = -25;
	rnd.maxTrials = 6;
	n = next (rnd, {{0, -20}, {-2, -21}, {-1, -23.5}});
	check ("tune: a response that is not monotone stops the search", n.stop == Stop::NonMonotone, n.why);
	Spec bud = lin;
	bud.maxTrials = 1;
	n = run (bud, 0, [] (double v) { return -20 + 0.3 * v; }, tr);
	check ("tune: the render budget is respected", n.stop == Stop::Budget && tr.size () == 2, n.why);
	Spec plug;
	plug.target = -16;
	plug.lo = 0, plug.hi = 1;
	plug.probeStep = 0.1;
	n = run (plug, 0.5, [] (double v) { return -30 + 20 * v; }, tr);
	check ("tune: an unknown slope is probed, then followed", n.stop == Stop::Converged && tr.size () == 3, n.why + " " + std::to_string (tr.size ()));
	Spec curve = lin;
	curve.target = -26;
	curve.tolerance = 0.1;
	curve.maxTrials = 8;
	n = run (curve, 0, [] (double v) { return -20 + 0.6 * v - 0.02 * v * v; }, tr);
	check ("tune: a curved response is bracketed and narrowed", n.stop == Stop::Converged && tr.size () <= 6, std::to_string (tr.size ()) + " " + n.why);
	n = next (lin, {{0, -21.8}});
	check ("tune: the baseline itself can already be within tolerance", n.stop == Stop::Converged);
}

static void mixSetup ()
{
	namespace M = MixSetup;
	using json = nlohmann::json;
	json src = json::parse (R"({
	  "key": "Lead Vox", "mixer": {"volume_db": -3.5, "pan": -20, "output": "Stereo Out"},
	  "inserts": [{"slot": 1, "plugin": "StereoDelay", "bypass": false,
	               "params": [{"index": 0, "param_id": 10, "name": "Mix", "normalized": 0.3, "value": "30"},
	                          {"index": 1, "param_id": 11, "name": "Feedback", "normalized": 0.5, "value": "50"}],
	               "sidechain": {"active": false}},
	              {"slot": 2, "plugin": "MissingFX", "params": []}],
	  "eq": {"bands": [{"band": 1, "on": true, "type": "High Pass II", "freq_hz": 90, "gain_db": 0, "q": 1, "inverted": false}], "bypass": false},
	  "strip": [{"kind": "compressor", "module": "Standard Compressor", "bypass": false, "params": [{"index": 0, "name": "Threshold", "normalized": 0.4, "value": "-20"}]}],
	  "sends": [{"slot": 1, "destination": "FX 1-Vocal Verb", "volume_db": -10, "on": true, "pre_fader": false},
	            {"slot": 2, "destination": "FX 2-Delay Bus", "volume_db": -12, "on": true}],
	  "instrument": null})");
	json fresh = json::parse (R"({"mixer": {"volume_db": 0, "pan": 0, "output": "Stereo Out"}, "inserts": [], "sends": [],
	  "eq": {"bands": [{"band": 1, "on": false, "type": "Parametric II", "freq_hz": 100, "gain_db": 0, "q": 1, "inverted": false}], "bypass": false},
	  "strip": [{"kind": "compressor", "module": null}]})");
	M::Env env;
	env.plugins = {"stereodelay", "chorus"};
	env.returns = {"Vocal Verb", "Drum Room"};
	M::Options o;
	json plan = M::planChannel (src, fresh, "trk_new", o, env);
	auto find = [&] (const std::string& area, const std::string& status, int slot = 0) {
		for (auto& s : plan)
			if (s["area"] == area && s["status"] == status && (!slot || s.value ("slot", 0) == slot))
				return s;
		return json ();
	};
	json mixer = find ("mixer", "apply");
	check ("mix setup: level and pan planned, the same output left alone",
	       !mixer.is_null () && mixer["arguments"]["volume_db"] == -3.5 && mixer["arguments"]["pan"] == -20 && !mixer["arguments"].contains ("output"));
	check ("mix setup: an empty slot gets the plug-in, then its parameters",
	       find ("insert", "apply", 1)["tool"] == "set_insert" && plan.dump ().find ("\"set_plugin_params\"") != std::string::npos);
	check ("mix setup: a missing plug-in is skipped with the reason", find ("insert", "skip", 2).value ("why", "").find ("missing plug-in") == 0);
	check ("mix setup: EQ and strip module planned", find ("eq", "apply")["tool"] == "set_channel_eq" && find ("strip", "apply")["arguments"]["load"] == "Standard Compressor");
	json send = find ("send", "apply", 1);
	check ("mix setup: a send goes to the return of the same name here", send["arguments"]["destination"] == "Vocal Verb" && send["arguments"]["volume_db"] == -10);
	check ("mix setup: a send whose return does not exist here is skipped", find ("send", "skip", 2).value ("why", "").find ("no FX channel") == 0);
	auto sum = M::summary (plan);
	check ("mix setup: summary counts", sum["skip"] == 2 && sum["conflict"] == 0, sum.dump ());

	json occupied = fresh;
	occupied["inserts"] = json::parse (R"([{"slot": 1, "plugin": "Chorus", "params": []}])");
	plan = M::planChannel (src, occupied, "trk_new", o, env);
	check ("mix setup: an occupied insert is a conflict, never silently replaced", find ("insert", "conflict", 1).value ("why", "").find ("Chorus") != std::string::npos &&
	                                                                                 find ("insert", "apply", 1).is_null ());
	o.replaceOccupied = true;
	plan = M::planChannel (src, occupied, "trk_new", o, env);
	check ("mix setup: replace_occupied replaces with discard", find ("insert", "apply", 1)["arguments"].value ("discard", false));
	o.replaceOccupied = false;

	// the destination already as the recipe (a round trip): nothing to apply
	json same = src;
	same["sends"][0]["destination"] = "FX 1-Vocal Verb";
	same["inserts"].erase (1);
	json src2 = src;
	src2["inserts"].erase (1);
	src2["sends"].erase (1);
	plan = M::planChannel (src2, same, "trk_x", o, env);
	check ("mix setup: a channel already set up has nothing to apply", M::summary (plan)["apply"] == 0, plan.dump ().substr (0, 300));
	// a manual adjustment shows up as a one-parameter diff
	same["inserts"][0]["params"][1]["normalized"] = 0.7;
	plan = M::planChannel (src2, same, "trk_x", o, env);
	json pp = find ("insert", "apply", 1);
	check ("mix setup: a hand-changed parameter is the only change", pp["tool"] == "set_plugin_params" && pp["arguments"]["params"].size () == 1 &&
	                                                                     pp["arguments"]["params"][0]["index"] == 1);
	check ("mix setup: format and version are checked", !thrown ([] { M::checkRecipe (json {{"format", "x"}}); }).empty () &&
	                                                        !thrown ([] { M::checkRecipe (json {{"format", M::kFormat}, {"version", 99}, {"channels", {1}}}); }).empty ());
	check ("mix setup: file names stay in their folder", M::fileName ("../../etc/passwd") == "______etc_passwd.json");
}

static void mixReview ()
{
	namespace R = MixReview;
	using json = nlohmann::json;
	// segment stats: bar 1 clean and in phase, bar 2 clipping, bar 3 out of phase
	Audio::Buffer b;
	b.sampleRate = 1000;
	b.channels.assign (2, std::vector<float> (3000));
	for (int i = 0; i < 3000; ++i)
	{
		float v = 0.5f * (float)std::sin (i * 0.3);
		b.channels[0][i] = i >= 1000 && i < 2000 ? (i % 4 == 0 ? 1.0f : v) : v;
		b.channels[1][i] = i >= 2000 ? -v : b.channels[0][i];
	}
	auto st = Audio::segmentStats (b, {{0, 1, "1"}, {1, 2, "2"}, {2, 3, "3"}});
	check ("segment stats: clipping only where it is", st[0].clipped == 0 && st[1].clipped == 2 * 250 && st[2].clipped == 0, std::to_string (st[1].clipped));
	check ("segment stats: correlation +1 in phase, -1 out of phase", st[0].correlation > 0.99 && st[2].correlation < -0.99);
	std::vector<R::Bar> bars;
	for (int i = 0; i < 3; ++i)
		bars.push_back ({std::to_string (i + 1) + ".1.1.0", std::to_string (i + 2) + ".1.1.0", st[i]});
	json cmp = json::parse (R"({"tracks": [{"track": "Bass", "integrated_lufs": -14}, {"track": "Kick", "integrated_lufs": -16}],
	  "conflicts": [{"band": "bass", "hz": [60, 250], "levels_db": {"Bass": -18, "Kick": -20},
	                 "overlap": [{"tracks": ["Bass", "Kick"], "overlap_s": 3.2, "overlap_fraction": 0.6,
	                              "strongest_ranges": [{"from": "5.1.1.0", "to": "7.1.1.0", "level_db": -15}]}]}]})");
	std::map<std::string, std::string> ids = {{"Bass", "trk_b"}, {"Kick", "trk_k"}};
	R::Options o;
	json r = R::findings (bars, cmp, ids, o);
	const json& f = r["findings"];
	check ("review: clipping first, then stereo, then band competition", f.size () == 3 && f[0]["kind"] == "clipping" && f[1]["kind"] == "stereo_cancellation_risk" &&
	                                                                         f[2]["kind"] == "band_competition", f.dump ().substr (0, 200));
	check ("review: ranges are the bars where it happens", f[0]["range"]["from"] == "2.1.1.0" && f[0]["range"]["to"] == "3.1.1.0" && f[1]["range"]["from"] == "3.1.1.0");
	check ("review: without focus the louder track in the band is dipped", f[2]["experiment"]["track"] == "trk_b" && f[2]["experiment"]["from"] == "5.1.1.0");
	check ("review: competition is possible masking, not proof", f[2]["uncertainty"].get<std::string> ().find ("possible masking") == 0);
	check ("review: stereo finding offers no experiment (no track known)", f[1]["experiment"].is_null ());
	o.focus = "trk_b";
	r = R::findings (bars, cmp, ids, o);
	check ("review: with a focus the other track makes room", r["findings"][2]["experiment"]["track"] == "trk_k");
	o.maxFindings = 1;
	r = R::findings (bars, cmp, ids, o);
	check ("review: bounded list, the rest counted", r["findings"].size () == 1 && r["more"] == 2);
	check ("review: nothing found in a clean mix", R::findings ({bars[0]}, json (), {}, R::Options ())["findings"].empty ());
}

int main ()
{
	mixReview ();
	mixSetup ();
	tuneSearch ();
	automationShapes ();
	variations ();
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	noteSelection ();
	trackRefs ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
