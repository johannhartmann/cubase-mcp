// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "audio_analysis.h"
#include "note_selection.h"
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

int main ()
{
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	noteSelection ();
	trackRefs ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
