// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "audio_analysis.h"
#include "delivery.h"
#include "review.h"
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

static void delivery ()
{
	using namespace Delivery;
	using nlohmann::json;
	std::vector<Track> t = {{"trk_1", "Drums", "instrument", 1}, {"trk_2", "Bass", "audio", 2}, {"trk_3", "Lead Vocal", "audio", 3},
	                        {"trk_4", "Keys", "midi", 4},       {"trk_5", "Reverb", "fx", 5},    {"trk_6", "Vox", "audio", 6},
	                        {"trk_7", "Vox", "audio", 7, true}, {"trk_8", "Band", "folder", 8}};
	std::vector<std::string> setErr;
	auto p = plan (t, json::parse (R"([{"name": "Full mix"}, {"name": "Instrumental", "without": ["Lead Vocal", "trk_6", 7]},
	                                   {"name": "Backing", "without": ["lead vocal"], "gain_db": -3}])"), "My: Song", setErr);
	check ("delivery: three versions, no set errors", p.size () == 3 && setErr.empty ());
	check ("delivery: the full mix solos nothing", p[0].fullMix && p[0].ids.empty () && p[0].errors.empty ());
	check ("delivery: file names without characters a file system refuses", p[0].file == "My_ Song - Full mix.wav", p[0].file);
	check ("delivery: the instrumental plays every audio and instrument track but the vocals",
	       p[1].ids == std::vector<std::string> ({"trk_1", "trk_2"}) && p[1].leftOut.size () == 3 && p[1].errors.empty (),
	       std::to_string (p[1].ids.size ()));
	bool midiWarned = false;
	for (auto& w : p[1].warnings)
		midiWarned = midiWarned || w.find ("Keys") != std::string::npos;
	check ("delivery: MIDI tracks are not soloed and named in a warning", midiWarned);
	check ("delivery: a name matches ignoring case; gain kept", p[2].ids.size () == 5 - 1 && p[2].gainDb == -3, std::to_string (p[2].ids.size ()));
	p = plan (t, json::parse (R"([{"name": "Vocals", "tracks": ["Vox"]}])"), "", setErr);
	check ("delivery: a name shared by two tracks is ambiguous and names their ids",
	       p[0].errors.size () == 1 && p[0].errors[0].find ("trk_6, trk_7") != std::string::npos, p[0].errors.empty () ? "" : p[0].errors[0]);
	p = plan (t, json::parse (R"([{"name": "Keys", "tracks": ["Keys", "Band"]}, {"name": "keys"}, {"name": "X", "tracks": ["trk_7"]},
	                             {"name": "Y", "tracks": ["Drums"], "without": ["Bass"]}, {"name": "Z", "without": ["Reverb"]}])"), "", setErr);
	check ("delivery: MIDI and folder tracks have no channel to solo", p[0].errors.size () == 2, std::to_string (p[0].errors.size ()));
	check ("delivery: two versions writing the same file are refused", p[1].errors.size () == 1, std::to_string (p[1].errors.size ()));
	check ("delivery: a muted track is a warning, not an error", p[2].errors.empty () && p[2].warnings.size () == 1);
	check ("delivery: tracks and without together are refused", !p[3].errors.empty ());
	check ("delivery: 'without' an FX channel is refused (leave out what feeds it)", !p[4].errors.empty ());
	setErr.clear ();
	plan (t, json::array (), "", setErr);
	check ("delivery: an empty set is refused", setErr.size () == 1);

	// gain-only variation, written and read back; a decoded copy delayed by 100 samples is found
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (2, std::vector<float> (48000 * 2));
	uint32_t seed = 1;
	for (size_t i = 0; i < b.frames (); ++i)
	{
		seed = seed * 1664525u + 1013904223u;
		float v = 0.3f * (float)std::sin (2 * M_PI * 440 * i / 48000.0) + 0.1f * ((seed >> 8) / 8388608.0f - 1.0f);
		b.channels[0][i] = b.channels[1][i] = v;
	}
	std::string path = std::string (getenv ("TMPDIR") ? getenv ("TMPDIR") : "/tmp") + "/cubase-mcp-unit-gain.wav";
	Audio::writeFloatWav (path, Audio::withGain (b, -6));
	auto back = Audio::read (path);
	auto r0 = Audio::analyze (b), r1 = Audio::analyze (back);
	check ("delivery: gain_db -6 written as float reads back 6 dB quieter, same length",
	       back.frames () == b.frames () && std::fabs (r1["loudness"]["integrated_lufs"].get<double> () - r0["loudness"]["integrated_lufs"].get<double> () + 6) < 0.05);
	std::remove (path.c_str ());
	Audio::Buffer late = b;
	for (auto& ch : late.channels)
	{
		ch.insert (ch.begin (), 100, 0.0f);
		ch.resize (b.frames ());
	}
	auto c = Audio::compareDecoded (b, r0, late);
	check ("delivery: a decoded copy 100 samples late is found by cross-correlation", c["delay_samples"] == 100 && c["match"].get<double> () > 0.99, c.dump ());
	Audio::Buffer hot = Audio::withGain (b, 9);
	auto h = Audio::compareDecoded (b, r0, hot);
	check ("delivery: a decoded copy over full scale clips", h["clips"] == true && h["loudness_change_lu"].get<double> () > 8, h.dump ().substr (0, 200));
}

static void review ()
{
	using namespace Review;
	auto ev = [] (uint64_t seq, const char* name, long long ms, bool user = true, bool track = false) {
		return Event {seq, name, user, ms, track, false};
	};
	Part a {"prt_a", "midi", 0, 2, "h1", 4, false}, a2 {"prt_a", "midi", 0, 2, "h2", 5, false}, b {"prt_b", "midi", 2, 4, "h3", 8, false};
	Snapshot before {{"prt_a", a}};

	Tracker play; // ordinary playback: start, stop, nothing edited
	play.feed (ev (1, "transport.started", 1000));
	play.feed (ev (2, "transport.stopped", 9000));
	check ("review: playback that only ended is nothing to review", play.state (20000) == "idle" && play.playbackOnly == 1, play.state (20000));

	Tracker loop; // loop recording: edits while running (two takes), then the stop
	loop.feed (ev (1, "transport.started", 1000));
	loop.feed (ev (2, "project.edited", 5000, true, true));
	check ("review: while the transport runs with new material it waits", loop.state (5100) == "recording", loop.state (5100));
	loop.feed (ev (3, "project.edited", 9000, true, true));
	loop.feed (ev (4, "transport.stopped", 9500));
	check ("review: right after the stop it settles first", loop.state (10000) == "settling", loop.state (10000));
	check ("review: then it is ready", loop.state (11100) == "ready", loop.state (11100));
	Part take2 {"prt_c", "midi", 2, 4, "h4", 8, false};
	auto d = diff (before, {{"prt_a", a}, {"prt_b", b}, {"prt_c", take2}});
	auto p = provenance (d, loop);
	check ("review: two new parts while running are a loop recording", d.fresh.size () == 2 && p["kind"] == "recording" &&
	       p["why"].get<std::string> ().find ("takes") != std::string::npos, p.dump ());

	Tracker take; // Cubase writes the take as the transport stops
	take.feed (ev (1, "transport.started", 1000));
	take.feed (ev (2, "transport.stopped", 8000));
	take.feed (ev (3, "project.edited", 8400, true, true));
	check ("review: a take written with the stop is not ordinary playback", take.playbackOnly == 0 && take.editsWithStop == 1);
	p = provenance (diff (before, {{"prt_a", a}, {"prt_b", b}}), take);
	check ("review: ... and a new part then is a recording", p["kind"] == "recording", p.dump ());

	Tracker quick; // a manual edit immediately after stopping playback: existing notes changed
	quick.feed (ev (1, "transport.started", 1000));
	quick.feed (ev (2, "transport.stopped", 8000));
	quick.feed (ev (3, "project.edited", 8600, true, true));
	p = provenance (diff (before, {{"prt_a", a2}}), quick);
	check ("review: an edit right after a stop that changed an existing part is uncertain", p["kind"] == "uncertain", p.dump ());

	Tracker edit; // stopped, an edit later
	edit.feed (ev (1, "project.edited", 30000, true, true));
	p = provenance (diff (before, {{"prt_a", a2}}), edit);
	check ("review: changed while stopped is an edit", edit.state (32000) == "ready" && p["kind"] == "edit", p.dump ());

	Tracker own; // the assistant's own edits, renders, other tracks, a client's playback: ignored
	own.feed (ev (1, "project.edited", 1000, false, true));
	own.feed (ev (2, "transport.started", 2000, false));
	own.feed (ev (3, "transport.stopped", 3000, false));
	own.feed (ev (4, "render.finished", 3000, false));
	own.feed (ev (5, "project.edited", 4000, true, false));
	own.feed (ev (6, "mixer.changed", 4000));
	check ("review: own edits, renders, a client's playback and other tracks start no review", own.state (60000) == "idle" && own.clientEdits == 1 && own.ignored == 5,
	       std::to_string (own.ignored));

	Tracker dup; // a replay after a reconnection repeats events
	dup.feed (ev (1, "transport.started", 1000));
	dup.feed (ev (2, "project.edited", 2000, true, true));
	dup.feed (ev (3, "transport.stopped", 3000));
	dup.feed (ev (2, "project.edited", 2000, true, true));
	dup.feed (ev (3, "transport.stopped", 3000));
	check ("review: duplicate events count once", dup.editsDuringRun == 1 && dup.userRuns == 1);

	Tracker gap; // an interrupted event stream: judged by content, provenance uncertain
	gap.truncated = true;
	p = provenance (diff (before, {{"prt_a", a}, {"prt_b", b}}), gap);
	check ("review: missed events make the origin uncertain", gap.state (99999) == "ready" && p["kind"] == "uncertain", p.dump ());

	Tracker sw;
	sw.feed (ev (1, "project.opened", 1000));
	check ("review: a project switch stops watching", sw.state (2000) == "stopped");
	Tracker del;
	del.feed (Event {1, "project.edited", true, 1000, true, true});
	check ("review: a deleted track stops watching", del.state (2000) == "stopped");
	check ("review: nothing changed by content gives an empty diff", diff (before, before).fresh.empty () && diff (before, before).changed.empty ());
}

int main ()
{
	review ();
	delivery ();
	variations ();
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	noteSelection ();
	trackRefs ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
