// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "audio_analysis.h"
#include "listening.h"
#include "note_selection.h"
#include "variations.h"
#include "verified_builds.h"
#include "window_choice.h"

#include <cmath>
#include <cstdio>
#include <algorithm>
#include <functional>
#include <unistd.h>
#include <string>
#include <vector>

using namespace CubaseMcp;
using json = nlohmann::json;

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

/** issue #54's and #62's fixtures: 3 s stereo at 48 kHz, a 440 Hz tone at 'gainDb' below -12 dBFS, plus noise (a
 *  synthesizer that varies from render to render) of the given level and seed */
static Audio::Buffer synth (double gainDb, double noise = 0, unsigned seed = 1, double seconds = 3)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	const size_t n = (size_t)(seconds * 48000);
	b.channels.assign (2, std::vector<float> (n, 0.0f));
	const double g = std::pow (10.0, (gainDb - 12.0) / 20.0);
	uint32_t x = seed * 2654435761u + 1;
	for (size_t i = 0; i < n; ++i)
	{
		x = x * 1664525u + 1013904223u;
		double r = ((x >> 8) / 16777216.0 - 0.5) * 2 * noise;
		double v = g * std::sin (2 * M_PI * 440.0 * i / 48000.0);
		b.channels[0][i] = (float)(v + r);
		b.channels[1][i] = (float)(0.9 * v - r);
	}
	return b;
}

static uint32_t be32At (const std::string& s, size_t o)
{
	return (uint32_t)(unsigned char)s[o] << 24 | (uint32_t)(unsigned char)s[o + 1] << 16 | (uint32_t)(unsigned char)s[o + 2] << 8 | (unsigned char)s[o + 3];
}

static void previews ()
{
	check ("base64: known vectors", Audio::base64 ("") == "" && Audio::base64 ("f") == "Zg==" && Audio::base64 ("fo") == "Zm8=" &&
	                                    Audio::base64 ("foobar") == "Zm9vYmFy");
	// a WAV excerpt reads back as the same tone
	auto t = synth (0);
	std::string wav = Audio::wav16 (t);
	std::string path = "/tmp/cubase-mcp-unit-wav16-" + std::to_string ((long)getpid ()) + ".wav";
	FILE* f = fopen (path.c_str (), "wb");
	fwrite (wav.data (), 1, wav.size (), f);
	fclose (f);
	auto back = Audio::read (path);
	remove (path.c_str ());
	double maxErr = 0;
	for (size_t c = 0; c < 2; ++c)
		for (size_t i = 0; i < t.frames (); ++i)
			maxErr = std::max (maxErr, std::fabs ((double)back.channels[c][i] - t.channels[c][i]));
	check ("wav16: 16-bit excerpt reads back (rate, channels, samples within one step)",
	       back.sampleRate == 48000 && back.channels.size () == 2 && back.frames () == t.frames () && maxErr < 1.0 / 32767, std::to_string (maxErr));
	check ("wav16: mono folds the channels", Audio::wav16 (t, true).size () == 44 + t.frames () * 2);
	// PNG structure: signature, IHDR, palette, chunk CRCs (the pixels are decoded by tests/media_test.py with zlib)
	std::string p = Audio::waveformPng (t, 300, 80, {{0.0, "1"}, {1.5, "2"}});
	bool sig = p.compare (0, 8, "\x89PNG\r\n\x1a\n") == 0;
	check ("png: signature and IHDR size", sig && p.compare (12, 4, "IHDR") == 0 && be32At (p, 16) == 300 && be32At (p, 20) == 80 && p[24] == 8 && p[25] == 3);
	check ("png: ends with IEND", p.size () > 12 && p.compare (p.size () - 8, 4, "IEND") == 0);
	Audio::SpectrogramInfo info;
	std::string sp = Audio::spectrogramPng (t, 200, 128, {}, info);
	check ("spectrogram: PNG of the asked size, 20 Hz to 20 kHz, -100..0 dB", be32At (sp, 16) == 200 && be32At (sp, 20) == 128 && info.fromHz == 20 &&
	                                                                         info.toHz == 20000 && info.floorDb == -100 && info.fftSize == 2048);
	Audio::Buffer silence = synth (0);
	for (auto& c : silence.channels)
		std::fill (c.begin (), c.end (), 0.0f);
	std::string sil = Audio::waveformPng (silence, 400, 100);
	check ("png: silence compresses to a few hundred bytes", sil.size () < 600, std::to_string (sil.size ()));
	int calls = 0;
	std::string why = thrown ([&] { Audio::spectrogramPng (t, 400, 64, {}, info, [&] { return ++calls > 2; }); });
	check ("spectrogram: a cancelled request stops between columns", why == "cancelled" && calls == 3, why);
	why = thrown ([&] { Audio::waveformPng (t, 400, 64, {}, [] { return true; }); });
	check ("waveform: a cancelled request stops", why == "cancelled", why);
}

static void renderVariation ()
{
	auto an = [] (const Audio::Buffer& b) { return Audio::analyze (b); };
	auto same = an (synth (0));
	auto v = Audio::variation ({same, same, same}, {{{"identical", true}}, {{"identical", true}}});
	check ("variation: identical renders spread 0 and pass the null test",
	       v["metrics"]["integrated_lufs"]["spread"] == 0.0 && v["null_test"]["identical"] == true && v["metrics"]["integrated_lufs"]["values"].size () == 3);
	check ("variation: band levels and stereo are measured", v["metrics"].contains ("band_mid_db") && v["metrics"].contains ("stereo_correlation"));
	auto louder = Audio::classify (v, an (synth (1.0)));
	check ("variation: a 1 dB gain change is larger than the spread of identical renders",
	       louder["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread" && louder["metrics"]["true_peak_dbtp"]["verdict"] == "larger_than_spread",
	       louder["metrics"]["integrated_lufs"].dump ());
	check ("variation: ... and the correlation of a gain change stays within", louder["metrics"]["stereo_correlation"]["verdict"] == "within_spread");
	auto again = Audio::classify (v, same);
	check ("variation: the same render again is within the spread", again["summary"]["larger_than_spread"].empty () && again["summary"]["insufficient"].empty ());
	auto two = Audio::classify (Audio::variation ({same, same}), an (synth (1.0)));
	check ("variation: two passes are insufficient evidence for anything outside", two["metrics"]["integrated_lufs"]["verdict"] == "insufficient");
	// a synthesizer that varies: noise of another seed in every pass
	std::vector<json> varying;
	for (unsigned s = 1; s <= 4; ++s) // and a level that drifts by up to 0.15 dB, like a free-running LFO
		varying.push_back (an (synth (0.15 * ((int)(s % 3) - 1), 0.02 * (1 + 0.1 * s), s)));
	auto vv = Audio::variation (varying, {{{"identical", false}, {"difference_db", -20.0}}});
	double spread = vv["metrics"]["integrated_lufs"]["spread"];
	auto fifth = Audio::classify (vv, an (synth (0, 0.025, 9)));
	check ("variation: a varying synth has a spread, and a fifth unchanged render is not called a change",
	       spread >= 0.2 && vv["metrics"]["band_brilliance_db"]["spread"].get<double> () > 0 && fifth["summary"]["larger_than_spread"].empty (),
	       std::to_string (spread) + " " + fifth["summary"].dump ());
	check ("variation: its null test is flagged as no evidence", vv["null_test"]["identical"] == false && fifth["notes"].dump ().find ("null test") != std::string::npos);
	auto big = Audio::classify (vv, an (synth (3.0, 0.02, 9)));
	check ("variation: a 3 dB change on the varying synth is larger than its spread", big["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread",
	       big["metrics"]["integrated_lufs"].dump ());
	// silence: loudness is not measurable, said so
	Audio::Buffer quiet = synth (0);
	for (auto& c : quiet.channels)
		std::fill (c.begin (), c.end (), 0.0f);
	auto sv = Audio::variation ({an (quiet), an (quiet), an (quiet)});
	check ("variation: silence lists loudness as unavailable with a reason",
	       sv["unavailable"].contains ("integrated_lufs") && !sv["metrics"].contains ("integrated_lufs") &&
	           sv["unavailable"]["integrated_lufs"]["reason"].get<std::string> ().find ("silent") != std::string::npos,
	       sv["unavailable"].dump ().substr (0, 200));
	auto cs = Audio::classify (sv, an (synth (0)));
	check ("variation: against a silent baseline loudness is unavailable, not a change",
	       cs["metrics"]["integrated_lufs"]["verdict"] == "unavailable");
	auto cm = Audio::classify (v, an (Audio::slice (synth (0), 0, 3)));
	Audio::Buffer mono = synth (0);
	mono.channels.resize (1);
	auto cmono = Audio::classify (v, an (mono));
	check ("variation: a mono render reports the stereo metrics as unavailable", cmono["metrics"]["stereo_correlation"]["verdict"] == "unavailable" &&
	                                                                                  cm["metrics"]["stereo_correlation"]["verdict"] == "within_spread");
}

static void listening ()
{
	namespace L = Listening;
	// issue #54: when a baseline applies
	L::BaselineKey b {"prj_1", 10, 20, "", "r1", "c1", 3};
	L::BaselineKey now = b;
	now.content = "c2"; // the edit being judged
	check ("baseline: a content edit is what is judged, it does not invalidate", L::staleReason (b, now).empty ());
	now.from = 10.5;
	check ("baseline: another range invalidates", L::staleReason (b, now).find ("range") != std::string::npos);
	now = b, now.tracks = "[\"Bass\"]";
	check ("baseline: other tracks invalidate", !L::staleReason (b, now).empty ());
	now = b, now.routing = "r2";
	check ("baseline: another plug-in or send invalidates", L::staleReason (b, now).find ("plug-ins") != std::string::npos);
	now = b, now.project = "prj_2";
	check ("baseline: another project invalidates", L::staleReason (b, now) == "another project is open");
	now = b, now.handEdits = 4;
	check ("baseline: a hand edit during the passes invalidates it", L::changedDuring (b, now).find ("by hand") != std::string::npos);
	now = b, now.content = "c2";
	check ("baseline: a parameter change during the passes invalidates it", !L::changedDuring (b, now).empty () && L::changedDuring (b, b).empty ());
	json cs = {{"trk_1", {{"track", "Synth"}, {"inserts", {{{"slot", 1}, {"plugin", "EQ"}, {"bypass", false}}}}, {"sends", json::array ()},
	                     {"strip", {{{"slot", 1}, {"module", "Comp"}, {"params", {{{"name", "Ratio"}, {"value", "4:1"}}}}}}}, {"eq", {{"on", true}}}}}};
	json knob = cs;
	knob["trk_1"]["strip"][0]["params"][0]["value"] = "8:1";
	json bypass = cs;
	bypass["trk_1"]["inserts"][0]["bypass"] = true;
	check ("baseline: routing ignores knobs and keeps plug-ins and bypass",
	       L::routingOf (cs) == L::routingOf (knob) && L::routingOf (cs) != L::routingOf (bypass));
	// issue #64: watched parameters
	json before = {{"plugin", "Filter"}, {"params", {{{"index", 0}, {"name", "Cutoff"}, {"value", "1.2 kHz"}, {"normalized", 0.5}},
	                                                 {{"index", 1}, {"name", "Resonance"}, {"value", "10 %"}, {"normalized", 0.1}}}}};
	json swept = before;
	swept["params"][0]["value"] = "3.4 kHz", swept["params"][0]["normalized"] = 0.7;
	auto pb = L::paramsOf (before), ps = L::paramsOf (swept);
	auto ch = L::paramChanges (pb, ps);
	check ("watch: a filter sweep is one change, in the plug-in's units",
	       ch["count"] == 1 && ch["changed"][0]["before"] == "1.2 kHz" && ch["changed"][0]["now"] == "3.4 kHz" && ch["changed"][0]["normalized_change"] == 0.2,
	       ch.dump ());
	check ("watch: an unchanged sound has no changes", L::paramChanges (pb, pb)["count"] == 0);
	check ("watch: still moving between two reads", L::motion (pb, ps) == L::Motion::Moving && L::motion (ps, ps) == L::Motion::Settled);
	json other = {{"params", {{{"index", 0}, {"name", "Drive"}, {"value", "0"}, {"normalized", 0}}}}};
	check ("watch: a replaced plug-in is not the same plug-in", !L::samePlugin (pb, L::paramsOf (other)) && L::samePlugin (pb, ps));
	// issue #51: auditions
	std::vector<L::Take> t = {{"a", -14.0, -1.0, 8, 48000, 2}, {"b", -11.0, 0.5, 8, 48000, 2}, {"c", -16.5, -3.0, 8, 48000, 2}};
	auto m = L::matchLevels (t);
	check ("audition: every take turned down to the quietest, never up", m.matched && m.gainDb[0] == -2.5 && m.gainDb[1] == -5.5 && m.gainDb[2] == 0,
	       m.note);
	t.push_back ({"d", std::nullopt, std::nullopt, 6, 44100, 1});
	auto m2 = L::matchLevels (t);
	auto notes = L::compatibility (t);
	std::string all;
	for (auto& n : notes)
		all += n + " | ";
	check ("audition: a silent take plays unchanged, and lengths, rates, channels and silence are explained",
	       m2.gainDb[3] == 0 && notes.size () == 4 && all.find ("'d' is silent") != std::string::npos && all.find ("8.000") != std::string::npos, all);
	check ("audition: level matching off says so", !L::matchLevels (t, false).matched && L::matchLevels (t, false).gainDb == std::vector<double> (4, 0.0));
	auto p1 = L::shuffle (5, 42), p2 = L::shuffle (5, 42), p3 = L::shuffle (5, 43);
	auto sorted = p1;
	std::sort (sorted.begin (), sorted.end ());
	check ("audition: the shuffle is a permutation, fixed by its seed", p1 == p2 && sorted == std::vector<int> ({0, 1, 2, 3, 4}) && p1 != p3);
}

int main ()
{
	listening ();
	previews ();
	renderVariation ();
	variations ();
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	noteSelection ();
	trackRefs ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
