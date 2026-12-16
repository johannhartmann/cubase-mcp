// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "audio_analysis.h"
#include "note_selection.h"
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

/** issue #56: synthetic sounds, 3 s at 48 kHz: harmonics (bright) or a sine (dark), plucked (decays) or held */
static Audio::Buffer synth (bool bright, bool pluck, double gain = 0.3)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (2, std::vector<float> (3 * 48000, 0.0f));
	for (size_t i = 4800; i < 3 * 48000; ++i)
	{
		double t = (i - 4800) / 48000.0, env = pluck ? std::exp (-t / 0.12) : std::min (1.0, t / 0.005) * (t < 2.0 ? 1.0 : 0.0), v = 0;
		for (int k = 1; k <= (bright ? 24 : 1); ++k)
			v += std::sin (2 * M_PI * 220.0 * k * t) / k;
		b.channels[0][i] = b.channels[1][i] = (float)(gain * env * v / (bright ? 2.5 : 1.0));
	}
	return b;
}

static void soundDescriptors ()
{
	auto bp = Audio::describeSound (synth (true, true)), bq = Audio::describeSound (synth (true, true, 0.02)),
	     dp = Audio::describeSound (synth (false, true)), ds = Audio::describeSound (synth (false, false)),
	     bs = Audio::describeSound (synth (true, false));
	check ("sounds: a gain change alone (-23.5 dB) is no difference", Audio::soundDistance (bp, bq) < 0.15, std::to_string (Audio::soundDistance (bp, bq)));
	std::vector<std::string> why;
	double d = Audio::soundDistance (bp, dp, &why);
	check ("sounds: bright against dark is a clear difference, said as 'darker'", d > 1 && !why.empty () && why[0].rfind ("darker", 0) == 0,
	       std::to_string (d) + " " + (why.empty () ? "" : why[0]));
	why.clear ();
	Audio::soundDistance (dp, ds, &why);
	check ("sounds: a note held 2 s against a pluck has a longer decay (until it stops)", !why.empty () && why[0].find ("longer decay") != std::string::npos &&
	       ds.decayS > 1.9 && ds.decayS < 2.1 && !dp.sustained,
	       why.empty () ? "" : why[0]);
	check ("sounds: the pluck falls 20 dB in about 0.28 s (tau 0.12 s: 0.12 * ln 10)", dp.decayS > 0.24 && dp.decayS < 0.32, std::to_string (dp.decayS));
	check ("sounds: brightness is the centre of the spectrum", bp.centroidHz > 2 * dp.centroidHz && dp.centroidHz > 150 && dp.centroidHz < 300,
	       std::to_string (bp.centroidHz) + " / " + std::to_string (dp.centroidHz));
	// the nearest to a dark pluck among a bright pluck, a dark held note and a quiet dark pluck: the quiet dark pluck
	auto quiet = Audio::describeSound (synth (false, true, 0.01));
	double a = Audio::soundDistance (dp, bp), b = Audio::soundDistance (dp, ds), c = Audio::soundDistance (dp, quiet);
	check ("sounds: ranking prefers the same sound at another level over a different sound", c < a && c < b && c < 0.15,
	       std::to_string (a) + " " + std::to_string (b) + " " + std::to_string (c));
	check ("sounds: the bright held sound is far from the dark pluck in two respects", Audio::soundDistance (dp, bs) > Audio::soundDistance (dp, bp));
	Audio::Buffer silent;
	silent.sampleRate = 48000;
	silent.channels.assign (1, std::vector<float> (48000, 0.0f));
	check ("sounds: silence has no descriptors", !Audio::describeSound (silent).valid && !std::isfinite (Audio::soundDistance (dp, Audio::describeSound (silent))));
}

int main ()
{
	soundDescriptors ();
	variations ();
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	noteSelection ();
	trackRefs ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
