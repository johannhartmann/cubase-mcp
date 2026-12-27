// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann

#include "tool_contract.h"
#include "change_scope.h"
#include "strip_state.h"
#include "tools.h"
#include "windows_env.h"
#include "windows_ui.h"
#include "background_read.h"
#include "events.h"
#include "compat.h"
#include "abi_resolver.h"
#include "audio_analysis.h"
#include "audio_import.h"
#include "delivery.h"
#include "time_batch.h"
#include "review.h"
#include "music_analysis.h"
#include "note_selection.h"
#include "revoice.h"
#include "takes.h"
#include "transport_claims.h"
#include "variations.h"
#include "tune_search.h"
#include "mix_setup.h"
#include "revert_plan.h"
#include "mix_review.h"
#include "automation_shapes.h"
#include "host_bridge.h"
#include "introspect.h"
#include "macui.h"
#include "edition.h"
#include "project_api.h"
#include "version.h"
#include "watch.h"
#include "listening.h"
#include "midi_file.h"
#include "save_plan.h"
#include "recording_setup.h"
#include "vocal.h"
#include "plugin_inventory.h"

#include <fstream>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "windows_files.h"
#include "windows_codec.h"
#include "host_classes.h"
#else
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <crt_externs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <libproc.h>
#include <CoreFoundation/CoreFoundation.h>
#include <AudioToolbox/AudioConverter.h>
#include <AudioToolbox/ExtendedAudioFile.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <deque>
#include <set>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <random>
#include <stdexcept>
#include <vector>

using json = nlohmann::json;

namespace CubaseMcp::Tools {

namespace P = CubaseMcp::ProjectApi;

static const char* kPayloadVersion = "2026.10.01"; // format ^\d{4}\.\d{2}\.\d{2}$ (projectplugin.bundle)

//------------------------------------------------------------------------
//------------------------------------------------------------------------
// Cubase project plug-in service (projectplugin.bundle)
//------------------------------------------------------------------------
/** Runs a request and returns Cubase's response document; throws on failure. */
static json cubase (json payload, double timeout = 30.0)
{
	payload["payload_version"] = kPayloadVersion;
	auto r = HostBridge::instance ().request (payload.dump (), timeout);
	if (!r.ok)
		throw std::runtime_error (r.error.empty () ? "Cubase did not answer" : r.error);
	auto resp = json::parse (r.json, nullptr, false);
	if (resp.is_discarded ())
		throw std::runtime_error ("unreadable answer from Cubase");
	std::string status = resp.value ("response_status", "");
	if (!status.empty () && status != "Success")
		throw std::runtime_error ("Cubase answered " + status + ": " + resp.dump ());
	return resp;
}

static json musicalTrack (const char* type, double from = 0, double duration = 360000.0)
{
    try {
        return {{"response", cubase ({{"command", "GetMusicalTrack"}, {"type", type},
            {"range", {{"mode", "Seconds"}, {"start_time", from}, {"duration", duration}}}}, 10.0)}};
    } catch (const std::exception& e) {
        throw std::runtime_error (std::string ("Cannot read project ") + type + ": " + e.what ());
    }
}

/** With the tempo track switched off Cubase plays one fixed tempo, whatever the tempo track holds. */
static P::TimeMap timeMap ()
{
#ifdef CUBASE_MCP_TESTHOST
    // A disconnected test server has no native project. Supply the test fixture's
    // explicit timing to exercise validation and file-only baselines, never the plug-in.
    if (auto refusal = Introspect::mainThreadRefusal (); !refusal.empty ())
        throw std::runtime_error (refusal);
    return P::TimeMap::fromCubase (
        json::parse (R"({"response":{"track":[{"events":[{"start_time":0,"tempo":120}]}]}})"),
        json::parse (R"({"response":{"track":[{"events":[{"start_time":0,"numerator":4,"denominator":4}]}]}})"));
#else
	json tempo = musicalTrack ("Tempo");
	if (auto f = P::fixedTempo ())
		tempo = {{"response", {{"track", {{{"events", {{{"start_time", 0.0}, {"tempo", *f}}}}}}}}}};
	else
	{ // ramps: GetMusicalTrack lists the events without their type
		auto ramps = P::tempoRampTimes ();
		if (!ramps.empty () && tempo.contains ("response") && tempo["response"].contains ("track"))
			for (auto& t : tempo["response"]["track"])
				if (t.contains ("events"))
					for (auto& e : t["events"])
						for (double r : ramps)
							if (std::fabs (e.value ("start_time", -1.0) - r) < 1e-4)
								e["ramp"] = true;
	}
	return P::TimeMap::fromCubase (tempo, musicalTrack ("Bar Signature"));
#endif
}

/** tempo and signature lists as project_overview shows them, read after an edit */
static json withTimeline (json r)
{
	if (r.contains ("error"))
		return r;
	auto d = timeMap ().describe ();
	r["tempo"] = d["tempo"];
	r["time_signature"] = d["time_signature"];
	if (auto f = P::fixedTempo ())
		r["tempo_track"] = "off (fixed tempo)";
	return r;
}

/** project_api functions report errors as {"error": "..."} */
static json checked (json r)
{
	if (r.is_object () && r.contains ("error"))
		throw std::runtime_error (r["error"].get<std::string> ());
	return r;
}

static double num (const json& v, double def) { return v.is_number () ? v.get<double> () : def; }

//------------------------------------------------------------------------
// Arrangement edits on parts as a whole
//------------------------------------------------------------------------

/** An edit of several undo steps: when it fails after some of them, the error says how many to undo to take it back
 *  (what already happened is not taken back on its own: the user may want to see it first) */
static json undoHintOnFailure (const char* what, const std::function<json ()>& edit)
{
	const int steps0 = P::undoStepsRecorded ();
	try
	{
		return edit ();
	}
	catch (const std::exception& e)
	{
		const int steps = P::undoStepsRecorded () - steps0;
		if (steps <= 0)
			throw;
		throw std::runtime_error (std::string (e.what ()) + ". " + what + " stopped half-way: undo with steps " + std::to_string (steps) + " takes it back");
	}
}

static json editArrangement (const json& a)
{
	auto tm = timeMap ();
	std::string op = a.value ("op", "");
	json ids = a.value ("ids", json::array ());
	if (!ids.is_array () || ids.empty ())
		throw std::runtime_error ("give the ids of the parts / audio events (project_overview)");
	// in beats, from the exact positions: copies stay on the grid however many there are, and a move into another
	// tempo keeps the parts' spacing in bars, not in seconds
	std::map<std::string, std::pair<double, double>> spans;
	for (auto& [id, sp] : P::eventSpans ())
		spans[id] = {tm.secondsToBeats (sp.first), tm.secondsToBeats (sp.second)};
	double first = 1e300, last = -1e300;
	for (auto& id : ids)
	{
		auto it = spans.find (id.get<std::string> ());
		if (it == spans.end ())
			throw std::runtime_error ("no part or audio event '" + id.get<std::string> () + "' (see project_overview)");
		first = std::min (first, it->second.first);
		last = std::max (last, it->second.second);
	}
	auto at = [&] (const std::string& id, double baseBeats) { // a position in seconds, printed exactly
		char b[64];
		snprintf (b, sizeof (b), "%.9fs", tm.beatsToSeconds (spans[id].first - first + baseBeats));
		return json (b);
	};
	const json track = a.value ("track", json ());
	if (!track.is_null () && op != "move" && op != "copy")
		throw std::runtime_error ("'track' goes with op move or copy. Nothing was changed");
	// onto another track without 'to': where they are now
	auto target = [&] { return !track.is_null () && !a.contains ("to") ? first : tm.secondsToBeats (tm.parsePosition (a.value ("to", json ()))); };
	if (op == "delete")
		return checked (P::deleteEvents (ids));
	if (op == "move")
	{
		double to = target ();
		json moves = json::array ();
		for (auto& id : ids)
			moves.push_back ({{"id", id}, {"to", at (id, to)}});
		return undoHintOnFailure ("The move", [&] { return checked (track.is_null () ? P::moveEvents (moves, tm) : P::copyParts (moves, track, true, tm)); });
	}
	if (op == "copy" || op == "duplicate")
	{
		// copy: one copy at 'to'; duplicate: 'times' copies back to back after the given block
		int times = op == "copy" ? 1 : std::clamp (a.value ("times", 1), 1, 64);
		double base = op == "copy" ? target () : last;
		json copies = json::array ();
		for (int i = 0; i < times; ++i)
			for (auto& id : ids)
				copies.push_back ({{"id", id}, {"to", at (id, base + i * (last - first))}});
		return undoHintOnFailure ("The copy", [&] { return checked (P::copyParts (copies, track, false, tm)); });
	}
	if (op == "split")
		return checked (P::splitParts (ids, tm.parsePosition (a.value ("at", json ())), tm));
	throw std::runtime_error ("op must be move, copy, duplicate, split or delete");
}

//------------------------------------------------------------------------
// Schema helpers
//------------------------------------------------------------------------
static json obj (json props, json required = json::array ())
{
	if (!required.is_array ()) // {} braces to null: no required properties is an empty list, never null (invalid schema)
		required = json::array ();
	return {{"type", "object"}, {"properties", std::move (props)}, {"required", std::move (required)}, {"additionalProperties", false}};
}
static json str (const std::string& d) { return {{"type", "string"}, {"description", d}}; }
static json integer (const std::string& d) { return {{"type", "integer"}, {"description", d}}; }
static json number (const std::string& d) { return {{"type", "number"}, {"description", d}}; }
static json boolean (const std::string& d) { return {{"type", "boolean"}, {"description", d}}; }
static json oneOf (std::vector<std::string> values, const std::string& d) { return {{"type", "string"}, {"enum", values}, {"description", d}}; }

static const json kPos = {
    {"type", {"number", "string"}},
    {"description", "Position (format: see instructions)"}};
static const json kTrack = {{"type", {"string", "integer"}},
                            {"description", "Track id, index or name"}};
static const json kFxSlot = {{"type", {"integer", "string"}},
                             {"description", "Insert slot 1-16, or \"instrument\" for the instrument of an instrument track"}};
static const json kTracks = {
    {"type", "array"},
    {"items", kTrack},
    {"description", "Render only these tracks (as they sound in the mix, with their effects, groups and sends), not the whole "
                    "mix. Cubase solos them for the render and restores the solo buttons after"}};
static const json kPitch = {{"type", {"integer", "string"}}, {"description", "MIDI note number or name: 60 = \"C3\", \"F#2\", \"Bb4\""}};
static const json kNoteIds = {{"type", "array"},
                              {"items", {{"type", "string"}}},
                              {"description", "Only these note ids (from get_selection or get_notes). All must still be on the track, "
                                              "else nothing is changed."}};

struct Hints
{
	bool readOnly = false, destructive = false, idempotent = false;
};

struct Recovery
{
	std::function<json (const json& args)> before; // the state the call is going to overwrite
	std::function<void (const json& args, const json& before, const json& out, json& rec)> after;
};
static const std::map<std::string, Recovery>& recoveries ();

struct Tool
{
	std::string name, title, description;
	json input;
	Hints hints;
	std::function<json (const json&)> run;
	bool debug = false;
	bool rangeRequired = false; // from/to (left/right) or a section must be given
	ToolContract contract;
	const Recovery* recovery = nullptr;
};

// change sets (defined near call ())
static json captureMixSetup (const json& a);
static json reviewMix (const json& a);
static json runDirect (const std::string& name, const json& args);
static json tryMixExperiment (const json& a);
static bool flagArg (const json& a, const char* key);
static json applyMixSetup (const json& a);
static json captureChannel (const json& track, const json* owner = nullptr);
static json beginChanges (const json& a);
static json endChanges (const json& a);
static json listChanges (const json& a);
static json revertChanges (const json& a);
static std::string connectionOf (const std::string& label);
static json clientActivity ();
static bool accessPaused ();
static json accessJson ();
static json getEvents (const json& a);
static json waitForEvent (const json& a);

//------------------------------------------------------------------------
// Instruments load their samples in the background after load_preset / set_instrument (Groove Agent kits:
// about 15 s); a render before that is silent. Results say so, so an agent waits instead of giving up.
//------------------------------------------------------------------------
static std::atomic<int64_t> gInstrumentLoadedAt {0}; // steady clock, ms
static constexpr int64_t kSampleLoadMs = 30000;

static int64_t nowMs ()
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}

/** A preset whose plug-in Cubase does not offer (MediaBay still lists, say, HALion 4 presets when only HALion Sonic
 *  is installed) makes Cubase show a modal "The preset could not be loaded" dialog that blocks it until someone
 *  clicks OK. The preset's plug-in from MediaBay is checked against the plug-ins Cubase offers before loading. */
static std::string lower (std::string s);

/** a bundle of this plug-in in Cubase's components or the VST3 folders (name exact or with a version suffix) */
static bool pluginBundleInstalled (const std::string& plugin, bool requireBinary = false)
{
	namespace fs = std::filesystem;
#ifdef CUBASE_MCP_TESTHOST
	// An isolated fixture for transport tests and the complete generated reference. Never in the shipped plug-in.
	if (const char* root = getenv ("CUBASE_MCP_TEST_PLUGIN_ROOT"))
		return PluginInventory::installed ({fs::u8path (root)}, plugin, requireBinary);
#endif
#ifdef _WIN32
	auto roots = windowsPluginRoots ();
#else
	std::vector<fs::path> roots = {"/Library/Audio/Plug-Ins/VST3"};
	if (const char* home = getenv ("HOME"))
		roots.push_back (fs::path (home) / "Library/Audio/Plug-Ins/VST3");
	char exe[4096];
	uint32_t size = sizeof exe;
	if (_NSGetExecutablePath (exe, &size) == 0) // .../Cubase 16.app/Contents/MacOS/Cubase 16
		roots.push_back (fs::path (exe).parent_path ().parent_path () / "Components");
#endif
	return PluginInventory::installed (roots, plugin, requireBinary);
}

static void presetPluginAvailable (const json& a)
{
	const std::string preset = a.value ("preset", "");
	std::string plugin;
	try
	{
		// Native Windows preset paths use backslashes. MediaBay also returns
		// paths with forward slashes, so compare path components on this host.
		const auto path = std::filesystem::u8path (preset);
		std::string leaf = path.filename ().u8string ();
		if (leaf.size () > 10 && leaf.substr (leaf.size () - 10) == ".vstpreset")
			leaf.resize (leaf.size () - 10);
		json found = P::listPresets ({{"kind", "any"}, {"query", leaf}, {"limit", 200}});
		for (auto& x : found.value ("presets", json::array ()))
			if (std::filesystem::u8path (x.value ("preset", "")) == path)
				plugin = x.value ("plugin", "");
	}
	catch (const std::exception&)
	{
		return; // MediaBay not readable: Cubase's own checks apply
	}
	if (plugin.empty ())
		return;
	auto offered = [&] (const std::string& kind) {
		json args = {{"kind", kind}};
		if (kind == "instrument")
			args["track"] = a.value ("track", json ());
		json l = P::listPlugins (args);
		for (const char* key : {"instruments", "effects", "plugins"})
			for (auto& n : l.value (key, json::array ()))
			{
				std::string name = n.is_string () ? n.get<std::string> () : n.value ("name", "");
				std::string leaf = name.substr (name.find_last_of ('/') + 1);
				// MediaBay and the plug-in list can differ by a version suffix ("Groove Agent SE" / "Groove Agent SE 5")
				std::string x = lower (leaf), y = lower (plugin);
				if (x == y || x.rfind (y + " ", 0) == 0 || y.rfind (x + " ", 0) == 0)
					return true;
			}
		return false;
	};
	bool known = false;
	for (const char* kind : {"instrument", "effect"})
		try
		{
			if (offered (kind))
				return;
			known = true;
		}
		catch (const std::exception&)
		{
		}
	// Cubase's own instruments that the plug-in list does not show (Drum Machine is a component of the Cubase app)
	if (known && pluginBundleInstalled (plugin))
		return;
	if (known)
		throw std::runtime_error ("the preset belongs to '" + plugin + "', which Cubase does not offer here (see list_plugins): loading it "
		                          "would stop Cubase with a dialog. Pick a preset of an installed plug-in (list_presets plugin)");
}

static json noteInstrumentLoad (json r)
{
	if (r.contains ("slot")) // an effect preset into an insert slot: nothing to load in the background
		return r;
	gInstrumentLoadedAt = nowMs ();
	r["note"] = "The instrument loads its samples in the background (drum kits about 15 s): a render right away can be "
	            "silent. Wait about 20 s before export_mix / analyze_audio.";
	return r;
}

static std::atomic<bool> gSang {false}; // a line was sung in this session: a silent render may be Omnivocal's terms

/** for a silent render: a hint when an instrument was loaded moments ago, or a line was sung */
static void hintIfLoading (json& out)
{
	int64_t since = nowMs () - gInstrumentLoadedAt.load ();
	if (gInstrumentLoadedAt.load () != 0 && since < kSampleLoadMs)
		out["hint"] = "Silent, but an instrument was loaded " + std::to_string (since / 1000) +
		              " s ago and may still be loading its samples: wait a few seconds and render again.";
	else if (gSang)
		out["hint"] = "Silent. If this is the line sing_melody sang: Omnivocal sings only after the user has opened its window once and accepted "
		              "its terms of use.";
}

//------------------------------------------------------------------------
// A sung demo line (Omnivocal, the singer that comes with Cubase)
//------------------------------------------------------------------------
static constexpr const char* kSinger = "Omnivocal";

/** why sing_melody cannot sing here, and what to do: there is nothing to install for a Cubase on Windows on Arm */
static std::string singerMissing ()
{
	if (Compat::build ().arch == "arm64ec")
		return "Omnivocal is not installed, and there is no version of it for Windows on Arm. write_notes can still write "
		       "the lyrics onto the notes.";
	return "Omnivocal is not installed. It comes with Cubase: install it with Steinberg Download Assistant, restart "
	       "Cubase and reconnect the MCP client.";
}

/** Omnivocal loads its voice and sings new notes in the background: a render waits (cancellable) until it had time to */
static std::atomic<int64_t> gSungReadyMs {0};
static constexpr int64_t kSingerLoadMs = 20000, kSingerNotesMs = 3000;

static void throwIfCancelled ();

/** before a render: wait until the newest sung line is ready; returns the ms waited */
static int64_t waitForSungLine ()
{
	int64_t waited = 0;
	while (nowMs () < gSungReadyMs.load ())
	{
		throwIfCancelled ();
		std::this_thread::sleep_for (std::chrono::milliseconds (250));
		waited += 250;
	}
	return waited;
}

static json singMelody (const json& a)
{
	namespace V = CubaseMcp::Vocal;
	const std::string language = a.value ("language", "english");
	if (language != "english" && language != "japanese")
		throw std::runtime_error ("language: english or japanese (Omnivocal sings no other)");
	if (a.contains ("notes") && a.contains ("melody"))
		throw std::runtime_error ("give either notes or melody, not both");

	auto tm = timeMap ();
	auto beatsAt = [&] (const json& pos) { return tm.secondsToBeats (tm.parsePosition (pos)); };
	std::vector<V::Note> notes;
	if (a.contains ("notes"))
	{
		for (auto& n : a["notes"])
		{
			V::Note x;
			x.start = beatsAt (n.at ("start"));
			x.length = n.at ("length").get<double> ();
			x.pitch = n.at ("pitch").is_number () ? n["pitch"].get<int> () : P::parsePitch (n["pitch"]);
			x.lyric = n.value ("lyric", "");
			if (x.length <= 0)
				throw std::runtime_error ("notes: length must be above 0 beats");
			notes.push_back (x);
		}
	}
	else if (a.contains ("melody"))
	{
		const json& m = a["melody"];
		double from = m.contains ("from") ? beatsAt (m["from"]) : -1e18, to = m.contains ("to") ? beatsAt (m["to"]) : 1e18;
		json got = checked (P::getNotes ({{"track", m.at ("track")}}, tm));
		for (auto& part : got.value ("parts", json::array ()))
			for (auto& n : part.value ("notes", json::array ()))
			{
				double s = n.value ("start", 0.0);
				if (s < from - 1e-9 || s >= to - 1e-9)
					continue;
				V::Note x;
				x.start = s;
				x.length = n.value ("length", 0.0);
				x.pitch = n["pitch"].is_number () ? n["pitch"].get<int> () : n["pitch"].value ("number", 60);
				x.velocity = n.value ("velocity", 100);
				x.lyric = n.value ("lyric", "");
				notes.push_back (x);
			}
	}
	else
		throw std::runtime_error ("give melody (a MIDI track to sing, optionally from/to) or notes");
	std::stable_sort (notes.begin (), notes.end (), [] (const V::Note& x, const V::Note& y) { return x.start < y.start; });
	if (notes.empty ())
		throw std::runtime_error ("no notes to sing in that range");
	if (notes.size () > 2000)
		throw std::runtime_error ("at most 2000 notes in one line");
	int ov = V::firstOverlap (notes);
	if (ov >= 0)
		throw std::runtime_error ("one voice sings one note at a time, but two notes overlap at " + tm.format (tm.beatsToSeconds (notes[ov].start)) +
		                          ": sing a single line (one MIDI track per voice)");
	if (a.contains ("lyrics"))
	{
		auto syl = V::syllables (a["lyrics"].get<std::string> ());
		if (syl.size () != notes.size ())
			throw std::runtime_error ("lyrics: " + std::to_string (syl.size ()) + " syllables for " + std::to_string (notes.size ()) +
			                          " notes; one syllable per note (\"ne-ver\" is two, a lone \"-\" holds the syllable before)");
		if (!syl.empty () && syl[0] == "-")
			throw std::runtime_error ("lyrics: the first note needs a syllable, not \"-\"");
		for (size_t i = 0; i < notes.size (); ++i)
			notes[i].lyric = syl[i];
	}
	else if (std::all_of (notes.begin (), notes.end (), [] (const V::Note& n) { return n.lyric.empty (); }))
		for (auto& n : notes)
			n.lyric = "la";
	const int held = V::holdSyllables (notes);

	const double from = notes.front ().start, to = notes.back ().start + notes.back ().length;
	json written = json::array (), line = json::array ();
	for (size_t i = 0; i < notes.size (); ++i)
	{
		auto& n = notes[i];
		if (i + 1 < notes.size ())
			n.length = std::min (n.length, notes[i + 1].start - n.start);
		json w = {{"pitch", n.pitch}, {"velocity", n.velocity}, {"start", n.start - from}, {"length", n.length}};
		if (!n.lyric.empty ())
			w["lyric"] = n.lyric;
		written.push_back (w);
		if (line.size () < 64)
			line.push_back ({{"pos", tm.format (tm.beatsToSeconds (n.start))}, {"pitch", n.pitch}, {"lyric", n.lyric.empty () ? "-" : n.lyric}});
	}
	const std::string lang = language == "japanese" ? "ja" : "en";
	checked (P::checkLyrics (written, lang)); // what cannot be written is refused before the instrument changes

	const json track = a.at ("track");
	json si = {{"track", track}, {"plugin", kSinger}};
	if (a.contains ("discard"))
		si["discard"] = a["discard"];
	const bool wasEmpty = !P::getInserts ({{"track", track}}).value ("instrument", json ()).is_string ();
	json inst = P::setInstrument (si);
	if (inst.contains ("error") && inst["error"].is_string () && inst["error"].get<std::string> ().rfind ("no instrument", 0) == 0)
		throw std::runtime_error (singerMissing ());
	checked (inst);
	const bool loaded = !inst.value ("unchanged", false);
	if (loaded)
		gInstrumentLoadedAt = nowMs ();
	char at[48];
	snprintf (at, sizeof at, "%.9fs", tm.beatsToSeconds (from));
	json r;
	try
	{
		r = checked (P::writeNotes ({{"track", track}, {"start", at}, {"length", to - from}, {"mode", "replace"}, {"notes", written}, {"lyric_language", lang}}, tm));
	}
	catch (const std::exception&)
	{
		if (loaded && wasEmpty) // the track is left as it was
			P::setInstrument ({{"track", track}, {"plugin", nullptr}, {"discard", true}});
		throw;
	}
	gSungReadyMs = std::max (gSungReadyMs.load (), nowMs () + (loaded ? kSingerLoadMs : kSingerNotesMs));
	gSang = true;
	json out = {{"track", r.value ("track", json ())},
	            {"sung_by", kSinger},
	            {"language", language},
	            {"notes", notes.size ()},
	            {"from", tm.format (tm.beatsToSeconds (from))},
	            {"to", tm.format (tm.beatsToSeconds (to))},
	            {"line", line},
	            {"part_id", r.value ("part_id", json ())},
	            {"replaced_notes", r.value ("removed", 0)},
	            {"ready_in_s", std::max<int64_t> (0, (gSungReadyMs.load () - nowMs () + 999) / 1000)},
	            {"note", "The line is on the track as notes with lyrics: edit_notes and write_notes change it, set_plugin_params (slot "
	                     "\"instrument\") sets the voice's Singing Style, Power, Air, Formant and vibrato. export_mix waits until the voice is "
	                     "ready. If it stays silent, the user has to open Omnivocal's window once and accept its terms of use."}};
	if (notes.size () > line.size ())
		out["line_note"] = "the first " + std::to_string (line.size ()) + " notes";
	if (held)
		out["held_note"] = std::to_string (held) + " notes are held up to the next one, because \"-\" goes on there";
	return out;
}

//------------------------------------------------------------------------
// Rendering and analysis
//------------------------------------------------------------------------
// Progress and cancellation of the running tool call (one per server thread)
//------------------------------------------------------------------------
static thread_local CallContext* tCall = nullptr;
static thread_local int tStage = 0, tStages = 1; // renders of a call with several (compare_tracks)
static thread_local std::vector<std::string> tRendered; // files this call rendered (render.finished reports only these)
static thread_local std::vector<json> tMedia; // content blocks the call attaches on request (preview_audio media: true)
static thread_local bool tContentOnly = false; // result_mode "content_only": no structuredContent (issue #73)

/** a stopped call: by the client (cancelled), or by the user pausing Cubase MCP, which the client did not ask for */
struct Cancelled : std::runtime_error
{
	Cancelled () : std::runtime_error (accessPaused () ? "stopped: the user paused Cubase MCP" : "cancelled") {}
};

/** at most n bytes, not cutting a UTF-8 character in two (JSON output refuses half characters) */
static std::string utf8Prefix (const std::string& s, size_t n)
{
	if (s.size () <= n)
		return s;
	while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
		--n;
	return s.substr (0, n);
}

static void throwIfCancelled ()
{
	if (tCall && tCall->cancelled)
		throw Cancelled ();
}

/** The project's MixDown folder, learned from the last render (Cubase reports the path only at the end). */
static std::mutex gMixdownMutex;
static std::string gMixdownDir;

/** The folder of the render Cubase is writing right now, found among this process's open files (Cubase reports
 *  the path only at the end; the first render of a session has no earlier one to learn the folder from). */
static std::string openRenderDir ()
{
#ifndef _WIN32
	int pid = getpid ();
	int bytes = proc_pidinfo (pid, PROC_PIDLISTFDS, 0, nullptr, 0);
	if (bytes <= 0)
		return {};
	std::vector<proc_fdinfo> fds ((size_t)bytes / sizeof (proc_fdinfo) + 16);
	bytes = proc_pidinfo (pid, PROC_PIDLISTFDS, 0, fds.data (), (int)(fds.size () * sizeof (proc_fdinfo)));
	if (bytes <= 0)
		return {};
	for (size_t i = 0; i < (size_t)bytes / sizeof (proc_fdinfo); ++i)
	{
		if (fds[i].proc_fdtype != PROX_FDTYPE_VNODE)
			continue;
		vnode_fdinfowithpath vi {};
		if (proc_pidfdinfo (pid, fds[i].proc_fd, PROC_PIDFDVNODEPATHINFO, &vi, sizeof (vi)) != sizeof (vi))
			continue;
		std::filesystem::path path (vi.pvip.vip_path);
		if (path.filename ().string ().rfind ("audiopreview", 0) == 0)
			return path.parent_path ().string ();
	}
#endif
	return {};
}

/** How far a render is: Cubase writes the WAV header first, then the samples in order. -1 if unknown. */
static double renderFraction (const std::filesystem::path& dir, std::filesystem::file_time_type since, double seconds)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path best;
	fs::file_time_type bestTime {};
	for (auto& e : fs::directory_iterator (dir, ec))
	{
		auto n = e.path ().filename ().string ();
		if (n.rfind ("audiopreview", 0) != 0 || !e.is_regular_file (ec))
			continue;
		auto t = e.last_write_time (ec);
		if (!ec && t >= since && (best.empty () || t > bestTime))
			best = e.path (), bestTime = t;
	}
	if (best.empty ())
		return -1;
#ifdef _WIN32
	FILE* f = _wfopen (best.c_str (), L"rb");
#else
	FILE* f = fopen (best.c_str (), "rb");
#endif
	if (!f)
		return -1;
	unsigned char h[512];
	size_t n = fread (h, 1, sizeof (h), f);
#ifdef _WIN32 // the directory shows the size of an open file late, the file itself does not
	const long long length = _fseeki64 (f, 0, SEEK_END) == 0 ? _ftelli64 (f) : -1;
#else
	const long long length = fseeko (f, 0, SEEK_END) == 0 ? (long long)ftello (f) : -1;
#endif
	fclose (f);
	if (n < 12 || memcmp (h, "RIFF", 4) != 0 || memcmp (h + 8, "WAVE", 4) != 0)
		return -1;
	auto u32 = [&] (size_t o) { return (uint32_t)h[o] | (uint32_t)h[o + 1] << 8 | (uint32_t)h[o + 2] << 16 | (uint32_t)h[o + 3] << 24; };
	uint32_t byteRate = 0;
	size_t dataAt = 0;
	for (size_t o = 12; o + 8 <= n;)
	{
		uint32_t len = u32 (o + 4);
		if (memcmp (h + o, "fmt ", 4) == 0 && o + 16 <= n)
			byteRate = u32 (o + 16);
		if (memcmp (h + o, "data", 4) == 0)
		{
			dataAt = o + 8;
			break;
		}
		o += 8 + len + (len & 1);
	}
	if (!byteRate || !dataAt)
		return -1;
	if (length < (long long)dataAt)
		return -1;
	return std::clamp ((double)(length - (long long)dataAt) / (seconds * byteRate), 0.0, 1.0);
}

static std::atomic<int> gRendering {0};
// Every platform shares Cubase's mixer. Hold across solo, export and
// restore, including full mixes which would otherwise inherit a solo.
static std::timed_mutex gExportMutex;
static std::atomic<long long> gRenderEndMs {0};
static TransportClaims gTransportClaims;

static long long steadyNowMs ()
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}

struct RenderingScope
{
	RenderingScope () { ++gRendering; }
	~RenderingScope ()
	{
		gRenderEndMs = steadyNowMs ();
		--gRendering;
	}
};

/** While Cubase renders (its main thread busy in the export loop): report progress and, once the call is
 *  cancelled, press the cancel button of Cubase's export dialog. */
class RenderWatch
{
public:
	/** target: the folder the render is written to, when it is known beforehand */
	RenderWatch (double seconds, std::filesystem::path target) : ctx (tCall), stage (tStage), stages (tStages), seconds (seconds), dir (std::move (target))
	{
		if (!ctx)
			return;
		if (dir.empty ())
		{ // Cubase writes to its own MixDown folder
			std::lock_guard<std::mutex> l (gMixdownMutex);
			dir = gMixdownDir;
		}
		since = std::filesystem::file_time_type::clock::now () - std::chrono::seconds (1);
		// the windows before the render, so its progress dialog can be told apart
		MacUI::runOnMainAnyMode ([this] { before = MacUI::visibleWindows (); }, 2000);
		thread = std::thread ([this] { run (); });
	}
	~RenderWatch ()
	{
		{
			std::lock_guard<std::mutex> guard (waitMutex);
			stop = true;
		}
		wake.notify_all ();
		if (thread.joinable ())
			thread.join ();
	}
	bool pressedCancel () const { return pressed; }

private:
	void run ()
	{ // its own thread: an exception must not leave it (that ends Cubase); after one it carries on
		auto start = std::chrono::steady_clock::now ();
		while (!stop)
			try
			{
				watchLoop (start);
			}
			catch (const std::exception& e)
			{
				log ("render watch: %s", e.what ());
				waitForPoll ();
			}
			catch (...)
			{
				waitForPoll ();
			}
	}
	void watchLoop (std::chrono::steady_clock::time_point start)
	{
		while (!stop)
		{
			waitForPoll ();
			if (stop)
				break;
			if (!ctx->cancelled && accessPaused ())
				ctx->cancelled = true; // the user paused cubase-mcp: stop the render (Cubase removes the partial file)
			// again every 2 s while the dialog is still there: a press while it is just opening can be lost
			if (ctx->cancelled && (!pressed || sincePress++ % 8 == 7) && ++attempts <= 40)
				MacUI::runOnMainAnyMode ([this] { pressed = MacUI::pressSoleButtonOfNewWindow (before) || pressed; }, 1000);
			if (!ctx->progress || ctx->cancelled)
				continue;
			if (dir.empty ())
				dir = openRenderDir ();
			double f = dir.empty () ? -1 : renderFraction (dir, since, seconds);
			double elapsed = std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
			char msg[160];
			if (f >= 0)
			{
				snprintf (msg, sizeof (msg), "rendering%s: %.0f%% of %.0f s", stages > 1 ? (" " + std::to_string (stage + 1) + "/" + std::to_string (stages)).c_str () : "",
				          f * 100, seconds);
				ctx->progress ((stage + f) / stages * 100, 100, msg);
			}
			else
			{
				snprintf (msg, sizeof (msg), "rendering %.0f s of audio (%.0f s so far)", seconds, elapsed);
				ctx->progress (stage * 100.0 / stages, 100, msg);
			}
		}
	}

	CallContext* ctx;
	int stage, stages;
	double seconds;
	std::filesystem::path dir;
	std::filesystem::file_time_type since;
	std::vector<long> before;
	std::thread thread;
	std::mutex waitMutex;
	std::condition_variable wake;
	void waitForPoll ()
	{
		std::unique_lock<std::mutex> lock (waitMutex);
		wake.wait_for (lock, std::chrono::milliseconds (250), [this] { return stop.load (); });
	}
	std::atomic<bool> stop {false}, pressed {false};
	int attempts = 0, sincePress = 0;
};

//------------------------------------------------------------------------
struct Render
{
	std::string file, format;
	double from = 0, to = 0; // project seconds
	nlohmann::json tracks;   // the tracks heard, when not the whole mix
	std::string revision;    // fileRevision of the file in the cache (issue #62)
	int projectRate = 0, hostRate = 0, exportRate = 0;
	std::string hostSampleFormat;
	int64_t waitedForVoiceMs = 0; // waited for a sung line to be synthesized first
};

/** Cubase always renders into the project's MixDown folder (a path in the request is ignored). Renders are
 *  working files, not mixdowns: they go to ~/Library/Caches/cubase-mcp/renders, which keeps the newest kKeepRenders,
 *  so the user's project folder stays as it was. */
static constexpr size_t kKeepRenders = 50;
static std::optional<std::set<std::string>> auditionFiles (); // the audio the kept auditions play: never pruned (below)

static std::filesystem::path renderCache ()
{
#ifdef _WIN32
	return windowsData () / "cache/renders";
#else
	const char* home = getenv ("HOME");
	return std::filesystem::path (home ? home : "/tmp") / "Library/Caches/cubase-mcp/renders";
#endif
}

/** An output folder a client names: absolute, and never cubase-mcp's own settings folder (access.json, the debug
 *  switch, auditions): a tool that writes there could change what clients may do. Empty: allowed. */
static std::string outputFolderRefusal (const std::filesystem::path& folder, const char* arg)
{
	namespace fs = std::filesystem;
	if (folder.is_relative ())
		return std::string (arg) + ": an absolute path";
#ifdef _WIN32
	std::error_code ec;
	auto canon = [&] (const fs::path& p) {
		auto c = fs::weakly_canonical (p, ec);
		if (ec) throw std::runtime_error ("Unable to resolve folder");
		return lower (c.generic_u8string ()) + "/";
	};
	std::string f = canon (folder), own = canon (windowsData ());
#else
	const char* home = getenv ("HOME");
	std::error_code ec;
	auto canon = [&] (const fs::path& p) { auto c = fs::weakly_canonical (p, ec); return (ec ? p.lexically_normal () : c).string (); };
	std::string f = canon (folder) + "/", own = canon (fs::path (home ? home : "/tmp") / "Library/Application Support/cubase-mcp") + "/";
#endif
	if (f.rfind (own, 0) == 0)
		return std::string (arg) + ": not cubase-mcp's own settings folder (" + own + ")";
	return "";
}

/** a render deleted on purpose (a probe, a cancelled export): its sidecar goes with it (cache eviction lists audio only) */
static void removeRender (const std::string& file)
{
	std::error_code ec;
	std::filesystem::remove (file, ec);
	std::filesystem::remove (file + ".json", ec);
}

static std::string moveToRenderCache (const std::string& rendered)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path dir = renderCache ();
	fs::create_directories (dir, ec);
	static std::atomic<unsigned> counter {0};
	auto stamp = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ();
	fs::path src (rendered);
	fs::path dst = dir / ("render-" + std::to_string (stamp) + "-" + std::to_string (counter++) + src.extension ().string ());
	fs::rename (src, dst, ec);
	if (ec) // another volume: copy, then remove the original
	{
		ec.clear ();
		fs::copy_file (src, dst, fs::copy_options::overwrite_existing, ec);
		if (ec)
			return rendered; // keep Cubase's file rather than lose the render
		fs::remove (src, ec);
	}
	// keep the newest renders only
	// (the audio files: each one's sidecar "<file>.json" goes with it, issue #62)
	std::vector<std::pair<fs::file_time_type, fs::path>> files;
	std::vector<fs::path> sidecars;
	for (auto& e : fs::directory_iterator (dir, ec))
		if (e.is_regular_file () && e.path ().filename ().string ().rfind ("render-", 0) == 0)
		{
			if (e.path ().extension () == ".json")
				sidecars.push_back (e.path ());
			else
				files.push_back ({e.last_write_time (), e.path ()});
		}
	const auto heardOrNot = files.size () > kKeepRenders ? auditionFiles () : std::optional<std::set<std::string>> (std::set<std::string> ());
	if (files.size () > kKeepRenders && heardOrNot) // an unreadable audition list: prune nothing (its takes may be among them)
	{
		// a take of a kept audition stays (the musician may not have listened yet) and does not count
		const std::set<std::string>& heard = *heardOrNot;
		files.erase (std::remove_if (files.begin (), files.end (), [&] (auto& f) { return heard.count (f.second.string ()) > 0; }), files.end ());
		std::sort (files.begin (), files.end ());
		for (size_t i = 0; i + kKeepRenders < files.size (); ++i)
		{
			fs::remove (files[i].second, ec);
			fs::remove (fs::path (files[i].second.string () + ".json"), ec);
		}
	}
	for (auto& sc : sidecars) // a sidecar whose render is gone
	{
		std::string audio = sc.string ().substr (0, sc.string ().size () - 5);
		if (!fs::exists (audio, ec))
			fs::remove (sc, ec);
	}
	return dst.string ();
}

static void writeRenderMeta (Render& r, const P::TimeMap& tm);

/** Renders [from, to) of the mix, or the locator range when neither is given. */
static Render renderMix (const json& a, const P::TimeMap& tm, const std::string& format)
{
	Render r;
	if (a.contains ("from") || a.contains ("to"))
	{
		if (!a.contains ("from") || !a.contains ("to"))
			throw std::runtime_error ("give both 'from' and 'to', or neither (locators)");
		r.from = tm.parsePosition (a["from"]);
		r.to = tm.parsePosition (a["to"]);
	}
	else
	{
		auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		r.from = g.value ("left_locator_time", 0.0);
		r.to = g.value ("right_locator_time", 0.0);
	}
	if (!(r.to > r.from))
		throw std::runtime_error ("'to' must be after 'from'");
	if (r.to - r.from > 4 * 3600)
		throw std::runtime_error ("a render is at most four hours long; give a shorter range");
	const auto project = P::projectBrief ();
	r.projectRate = project.value ("sample_rate", 0);
	if (!r.projectRate && a.value ("_match_project_rate", false) && Compat::build ().inCubase)
		throw std::runtime_error ("cannot verify the project sample rate for export");
// The same validated host export interface on both platforms. Never infer
	// project rate from the legacy JSON export, which may resample to 44.1 kHz.
	const bool direct = Compat::build ().inCubase && r.projectRate > 0;
	r.waitedForVoiceMs = waitForSungLine ();
	// Cubase hands some edits to the engine on its next idle pass (audio event fades, undo of event volume):
	// a render that starts right after an edit can play the old state. One pass takes well under 50 ms.
	if (direct)
	{
		// Require two main-thread round trips across a quiet 50 ms interval.
		// Under continuing notifications retain the previous 150 ms settling budget.
		auto rev = Watch::revision ();
		int quiet = 0;
		for (int pass = 0; pass < 6 && quiet < 2; ++pass)
		{
			std::this_thread::sleep_for (std::chrono::milliseconds (25));
			throwIfCancelled ();
			if (P::projectId () != project.at ("id")) throw std::runtime_error ("project changed before render");
			auto now = Watch::revision ();
			quiet = now == rev ? quiet + 1 : 0;
			rev = now;
		}
	}
	// The project service accepts WAV. The MCP encoder owns the requested file format.
	const std::string fmt = "WAV";
	std::unique_lock<std::timed_mutex> exportLock (gExportMutex, std::defer_lock);
	while (!exportLock.try_lock_for (std::chrono::milliseconds (100))) throwIfCancelled ();
	throwIfCancelled ();
	RenderingScope rendering; // the event watcher leaves the mixer and the transport alone meanwhile
	json solo; // with 'tracks': only those are audible during the render, the solo state is restored after
	json recovery, resp;
	bool cancelled = false;
	try
	{
		if (a.contains ("tracks"))
		{
			solo = P::soloOnly (a["tracks"], recovery);
			if (solo.contains ("error")) throw std::runtime_error (solo.at ("error").get<std::string> ());
		}
		namespace fs = std::filesystem;
		fs::path dir; // of a direct render: known before it starts, so its progress can be read from the file
		if (direct)
		{
			fs::create_directories (renderCache ());
			dir = renderCache () / ("native-" + std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ()));
			if (!fs::create_directory (dir))
				throw std::runtime_error ("cannot reserve a native render folder");
		}
		RenderWatch watch (r.to - r.from, dir);
		if (direct)
		{
			auto target = dir / "audiopreview.wav";
			try
			{
				resp = P::nativeExport (project.at ("id"), r.projectRate, r.from, r.to - r.from, target.u8string ());
				// A cancelled native mixdown may return an error or no WAV. Use the
				// request flag before interpreting either as a host failure.
				throwIfCancelled ();
				if (resp.contains ("error"))
					throw std::runtime_error (resp["error"].get<std::string> ());
				if (!fs::exists (target))
					throw std::runtime_error ("Cubase cancelled the native export or wrote no file");
				resp["file_path"] = moveToRenderCache (target.u8string ());
			}
			catch (...)
			{
				std::error_code ec;
				fs::remove (target, ec);
				fs::remove (dir, ec);
				throw;
			}
			std::error_code ec;
			fs::remove (dir, ec);
		}
		else
			resp = cubase ({{"command", "ExportMix"}, {"file_type", fmt},
			                {"range", {{"mode", "Seconds"}, {"start_time", r.from}, {"duration", r.to - r.from}}}}, 600.0);
		cancelled = tCall && tCall->cancelled;
	}
	catch (...)
	{
		P::restoreSolo (recovery);
		throw;
	}
	if (!solo.is_null ())
	{
		P::restoreSolo (recovery);
		r.tracks = solo["tracks"];
	}
	r.file = resp.value ("file_path", "");
	r.format = resp.value ("file_type", fmt);
	if (!r.file.empty ())
	{
		std::lock_guard<std::mutex> l (gMixdownMutex);
		gMixdownDir = std::filesystem::path (r.file).parent_path ().string ();
	}
	std::error_code ec;
	if (cancelled)
	{ // a cancelled export answers "Success" too; Cubase removes the partial file, a finished one goes as well
		if (!r.file.empty ())
			removeRender (r.file);
		throw Cancelled ();
	}
	if (r.file.empty ())
		throw std::runtime_error ("Cubase did not report the rendered file");
	if (!std::filesystem::exists (r.file, ec))
		throw std::runtime_error ("the render was cancelled in Cubase (no file)");
	if (!direct)
		r.file = moveToRenderCache (r.file);
	try
	{
		const auto header = Audio::fileFormat (r.file);
		r.hostRate = r.exportRate = (int)header.rate;
		r.hostSampleFormat = header.sampleFormat;
		if (direct && !header.floatWave32 ())
			throw std::runtime_error ("Cubase returned " + header.sampleFormat + ", expected native float32 WAV. No conversion was performed.");
		if ((direct || (a.value ("_match_project_rate", false) && r.projectRate)) &&
		    !Delivery::nativeRate (r.projectRate, r.hostRate))
			throw std::runtime_error ("Cubase rendered at " + std::to_string (r.hostRate) + " Hz, expected " +
			                          std::to_string (r.projectRate) + " Hz. No conversion was performed.");
	}
	catch (...) { removeRender (r.file); throw; }
	if (format == "aiff")
	{
		auto dst = std::filesystem::path (r.file).replace_extension (".aiff");
		if (std::filesystem::exists (dst))
			throw std::runtime_error ("AIFF destination already exists");
		try
		{
			Audio::writeAiff24 (dst.u8string (), Audio::read (r.file));
		}
		catch (...)
		{
			std::filesystem::remove (dst, ec);
			removeRender (r.file);
			throw;
		}
		removeRender (r.file);
		r.file = dst.string ();
		r.format = "AIFF";
	}
	tRendered.push_back (r.file);
	try
	{
		writeRenderMeta (r, tm);
	}
	catch (const std::exception& e)
	{
		log ("render metadata not written: %s", e.what ());
	}
	try
	{
		P::releaseEqUsers (); // the render ran audio through every woken EQ
	}
	catch (const std::exception&)
	{
	}
	return r;
}

/** One timeline segment per bar of [from, to) (project seconds), grouped to at most 64 entries. */
static std::vector<Audio::Segment> barSegments (const P::TimeMap& tm, double from, double to)
{
	std::vector<double> starts; // bar starts in seconds
	// to the tick first: a start a hair before a bar line (float tempi) is that bar line, not the bar before
	double b = tm.barStartBeats (std::round (tm.secondsToBeats (from) * 480.0) / 480.0);
	for (int guard = 0; tm.beatsToSeconds (b) < to - 1e-6 && guard < 100000; ++guard)
	{
		starts.push_back (tm.beatsToSeconds (b));
		b += tm.barLengthBeats (b);
	}
	size_t group = (starts.size () + 63) / 64;
	std::vector<Audio::Segment> segs;
	for (size_t i = 0; i < starts.size (); i += std::max<size_t> (group, 1))
	{
		double s0 = std::max (from, starts[i]);
		double s1 = i + group < starts.size () ? starts[i + group] : to;
		segs.push_back ({s0 - from, std::min (s1, to) - from, tm.format (s0)});
	}
	return segs;
}

/** per track, per segment of the mix range: what review_mix needs to name the track behind a finding (issue #59) */
struct TrackSegments
{
	std::vector<Audio::SegmentStats> stats;
	std::vector<std::vector<double>> bands; // [segment][band] in the order of 'bandNames'
	std::vector<std::string> bandNames;
};

/** compare_tracks: each track rendered on its own, bands, leaders, conflicts with when they overlap (issue #47).
 *  With 'segs' and 'perTrackSegs', each render is also measured per segment (seconds from the render start). */
static json findTrack (const json& ref, const P::TimeMap& tm);

static json compareTracks (const json& a, const std::vector<Audio::Segment>* segs = nullptr, std::vector<TrackSegments>* perTrackSegs = nullptr)
{
	auto tm = timeMap ();
	json perTrack = json::array ();
	json hz = json::object ();
	std::vector<std::string> bandOrder;
	std::string from, to;
	if (!a["tracks"].is_array () || a["tracks"].empty () || a["tracks"].size () > 12)
			              throw std::runtime_error ("'tracks' is a list of 1 to 12 tracks (each one is a render)");
	tStages = (int)a["tracks"].size ();
	tStage = 0;
	std::vector<Audio::BandFrames> frames; // per track, from the same renders (issue #47: when they overlap)
	double fromS = 0;
	std::vector<json> resolved; // the tracks' Cubase ids, whatever the caller named them by (issue #47)
	for (auto& id : a["tracks"])
	{
			              try
			              {
				              resolved.push_back (findTrack (id, tm).value ("id", json (id)));
			              }
			              catch (...)
			              {
				              resolved.push_back (id); // the render below says what is wrong with it
			              }
			              json one = a;
			              one["tracks"] = json::array ({id});
			              auto r = renderMix (one, tm, "wav");
			              from = tm.format (r.from);
			              to = tm.format (r.to);
			              fromS = r.from;
			              Audio::Buffer buf = Audio::read (r.file);
			              frames.push_back (Audio::bandFrames (buf));
			              if (segs && perTrackSegs)
				              perTrackSegs->push_back ({Audio::segmentStats (buf, *segs), Audio::segmentBands (frames.back (), *segs), frames.back ().bands});
			              json res = Audio::analyze (buf);
			              json bands = json::object ();
			              for (auto& b : res["spectrum"]["bands"])
			              {
				              std::string n = b["band"];
				              bands[n] = b["level_db"];
				              if (!hz.contains (n))
				              {
					              hz[n] = b["hz"];
					              bandOrder.push_back (n);
				              }
			              }
			              perTrack.push_back ({{"track", r.tracks.empty () ? id : r.tracks[0]},
			                                   {"track_id", resolved.back ()},
			                                   {"file", r.file},
			                                   {"integrated_lufs", res["loudness"]["integrated_lufs"]},
			                                   {"peak_dbfs", res["level"]["peak_dbfs"]},
			                                   {"silent", res.value ("silent", false)},
			                                   {"bands", bands}});
			              ++tStage;
	}
	// two tracks with the same name stay apart: the name is the key below
	{
			              std::map<std::string, int> seen;
			              for (auto& tr : perTrack)
				              seen[tr["track"].get<std::string> ()]++;
			              for (size_t k = 0; k < perTrack.size (); ++k)
				              if (seen[perTrack[k]["track"].get<std::string> ()] > 1)
					              perTrack[k]["track"] = perTrack[k]["track"].get<std::string> () + " (" +
					                                     (a["tracks"][k].is_string () ? a["tracks"][k].get<std::string> () : a["tracks"][k].dump ()) + ")";
	}
	// a band is one of a track's main bands when it is within 10 dB of the track's strongest band, per
	// octave: the bands are 0.6 to 2 octaves wide, and a wide band holds more energy for the same sound
	constexpr double kMain = 10.0, kClose = 6.0;
	auto level = [] (const json& v) { return v.is_number () ? v.get<double> () : -INFINITY; };
	auto octaves = [&] (const std::string& n) {
			              const json& h = hz.value (n, json ());
			              if (h.is_array () && h.size () == 2 && h[0].is_number () && h[1].is_number () && h[0].get<double> () > 0 && h[1] > h[0])
				              return std::log2 (h[1].get<double> () / h[0].get<double> ());
			              return 1.0;
	};
	auto density = [&] (const json& tr, const std::string& n) { return level (tr["bands"][n]) - 10.0 * std::log10 (octaves (n)); };
	json leaders = json::object ();
	json conflicts = json::array (), alternating = json::array ();
	for (auto& tr : perTrack)
	{
			              double top = -INFINITY;
			              for (auto& n : bandOrder)
				              top = std::max (top, density (tr, n));
			              json main = json::array ();
			              for (auto& n : bandOrder)
				              if (std::isfinite (top) && density (tr, n) >= top - kMain)
					              main.push_back (n);
			              tr["main_bands"] = main;
	}
	double loudest = -INFINITY; // bands far below the loudest band of all tracks are left out
	for (auto& tr : perTrack)
			              for (auto& [n, v] : tr["bands"].items ())
				              loudest = std::max (loudest, level (v));
	constexpr double kAudible = 40.0;
	for (auto& n : bandOrder)
	{
			              std::vector<std::pair<double, std::string>> lv;
			              for (auto& tr : perTrack)
				              if (std::isfinite (level (tr["bands"][n])))
					              lv.push_back ({level (tr["bands"][n]), tr["track"].get<std::string> ()});
			              std::sort (lv.rbegin (), lv.rend ());
			              if (lv.empty () || lv[0].first < loudest - kAudible)
				              continue;
			              json lead = {{"track", lv[0].second}, {"level_db", std::round (lv[0].first * 10) / 10}};
			              if (lv.size () > 1)
				              lead["ahead_db"] = std::round ((lv[0].first - lv[1].first) * 10) / 10;
			              leaders[n] = lead;
			              // competing: tracks for which the band is a main band, within kClose dB of the loudest of them
			              json comp = json::object ();
			              double best = -INFINITY;
			              for (auto& tr : perTrack)
			              {
				              bool isMain = false;
				              for (auto& m : tr["main_bands"])
					              isMain = isMain || m == n;
				              if (isMain)
					              best = std::max (best, level (tr["bands"][n]));
			              }
			              for (auto& tr : perTrack)
			              {
				              bool isMain = false;
				              for (auto& m : tr["main_bands"])
					              isMain = isMain || m == n;
				              double l = level (tr["bands"][n]);
				              if (isMain && l >= best - kClose)
					              comp[tr["track"].get<std::string> ()] = std::round (l * 10) / 10;
			              }
			              if (comp.size () >= 2)
			              {
				              std::string names;
				              for (auto& [k, v] : comp.items ())
					              names += (names.empty () ? "" : ", ") + k;
				              // when: pairs of the competing tracks that sound in this band at the same time (issue #47)
				              json pairs = json::array ();
				              double overlapS = 0;
				              std::vector<size_t> members;
				              for (size_t k = 0; k < perTrack.size (); ++k)
					              if (comp.contains (perTrack[k]["track"].get<std::string> ()))
						              members.push_back (k);
				              for (size_t x = 0; x < members.size (); ++x)
					              for (size_t y = x + 1; y < members.size (); ++y)
					              {
						              auto o = Audio::bandOverlap (frames[members[x]], frames[members[y]], n);
						              overlapS = std::max (overlapS, o.seconds);
						              json ranges = json::array ();
						              for (auto& rg : o.ranges)
							              ranges.push_back ({{"from", tm.format (fromS + rg.from)}, {"to", tm.format (fromS + rg.to)},
							                                 {"seconds", std::round ((rg.to - rg.from) * 100) / 100}, {"level_db", rg.strengthDb}});
						              pairs.push_back ({{"tracks", {perTrack[members[x]]["track"], perTrack[members[y]]["track"]}},
						                                {"track_ids", {resolved[members[x]], resolved[members[y]]}},
						                                {"overlap_s", o.seconds},
						                                {"active_s", o.activeSeconds},
						                                {"overlap_fraction", o.fraction},
						                                {"strongest_ranges", ranges}});
					              }
				              auto fmt1 = [] (double v) {
					              char b[32];
					              snprintf (b, sizeof b, "%.1f", v);
					              return std::string (b);
				              };
				              json c = {{"band", n}, {"hz", hz[n]}, {"levels_db", comp}, {"overlap", pairs}};
				              if (overlapS < 0.15) // under about three frames: they take turns
				              {
					              c["note"] = names + ": strong in " + n + " and close in level, but they never sound there at the same "
					                                  "time (they take turns), so neither masks the other";
					              alternating.push_back (c);
				              }
				              else
				              {
					              c["note"] = names + ": all strong in " + n + " and within " + std::to_string ((int)kClose) +
					                          " dB of each other, sounding together for " + fmt1 (overlapS) +
					                          " s: possible masking (strongest_ranges are ready to loop with locators)";
					              conflicts.push_back (c);
				              }
			              }
	}
	json out = {{"from", from}, {"to", to}, {"tracks", perTrack}, {"band_hz", hz}, {"band_leaders", leaders}, {"conflicts", conflicts}};
	if (!alternating.empty ())
			              out["alternating"] = alternating;
	out["overlap_method"] = "A track counts as sounding in a band where the band is at least -60 dBFS and within 30 dB of "
	                        "its own loudest moment there (frames of about 85-93 ms, half of that apart); overlap_fraction = time both "
	                        "sound / time at least one does. Each track was rendered on its own, so side-chains and shared "
	                        "bus processing can sound different in the full mix: these are possible masking spots, not proof.";
	for (auto& t : perTrack)
			              if (t.value ("silent", false))
			              {
				              hintIfLoading (out);
				              break;
			              }
	return out;
}

//------------------------------------------------------------------------
// Render identity (issue #62): every render in the cache has a sidecar "<file>.json" with its revision, project,
// range, tracks and bar lines, so a later call can use it without rendering again
//------------------------------------------------------------------------
extern thread_local std::string tClient;
/** save_project with a 'path': whether that path is the project's own file is known only in the handler, which then
 *  refuses with this (the access check's verdict on saving over the file); empty: allowed */
static thread_local std::string tSaveOverRefusal;
static std::string nowIso ();

static uint64_t fnv64 (const std::string& s)
{
	uint64_t h = 1469598103934665603ull;
	for (unsigned char c : s)
		h = (h ^ c) * 1099511628211ull;
	return h;
}

static std::string hex64 (uint64_t v)
{
	char b[17];
	snprintf (b, sizeof b, "%016llx", (unsigned long long)v);
	return b;
}

/** FNV-1a 64 of a file's bytes; nullopt if it cannot be read */
static std::optional<uint64_t> fileContentHash (const std::string& path)
{
	std::ifstream f (path, std::ios::binary);
	if (!f)
		return std::nullopt;
	uint64_t h = 1469598103934665603ull;
	char buf[65536];
	while (f)
	{
		f.read (buf, sizeof buf);
		for (std::streamsize i = 0, n = f.gcount (); i < n; ++i)
			h = (h ^ (unsigned char)buf[i]) * 1099511628211ull;
	}
	if (f.bad ())
		return std::nullopt;
	return h;
}

/** A render's revision: its name, size, modification time and content. A file replaced at the same path gets another
 *  one, also when the file system keeps the time in whole seconds (HFS+, exFAT) and the new render has the same size.
 *  The content hash is reused for a file whose time is older than a few seconds and that is still the same file (inode
 *  and change time); a fresh file is read each time. "" if the file is missing. The companion computes the same (renderRevision in Audition.swift). */
static std::string fileRevision (const std::string& path)
{
#ifdef _WIN32
	WinFileStat st {};
	if (!winFileStat (path, st))
#else
	struct stat st {};
	if (stat (path.c_str (), &st) != 0)
#endif
		return "";
	std::string stamp = std::filesystem::u8path (path).filename ().u8string () + "|" + std::to_string ((long long)st.st_size) + "|" +
	                    std::to_string ((long long)st.st_mtimespec.tv_sec) + "." + std::to_string ((long long)st.st_mtimespec.tv_nsec);
	// The cache key also holds the file's identity (inode and change time), which setting the modification time back
	// does not restore: a file replaced at the same path with the same size and time is read again.
#ifdef _WIN32
	const std::string id = WinFiles::identity (path);
#else
	const std::string id = std::to_string ((unsigned long long)st.st_dev) + ":" + std::to_string ((unsigned long long)st.st_ino) + ":" +
	                       std::to_string ((long long)st.st_ctimespec.tv_sec) + "." + std::to_string ((long long)st.st_ctimespec.tv_nsec);
#endif
	static std::mutex m;
	static std::map<std::string, uint64_t> cache; // path + stamp + identity -> content hash, only for files settled when read
	const std::string ck = path + "\n" + stamp + "\n" + id;
	std::optional<uint64_t> content;
	{
		std::lock_guard<std::mutex> lock (m);
		if (auto it = cache.find (ck); it != cache.end ())
			content = it->second;
	}
	if (!content)
	{
		content = fileContentHash (path);
		if (!content)
			return "";
		if (!id.empty () && (long long)time (nullptr) - (long long)st.st_mtimespec.tv_sec > 3)
		{
			std::lock_guard<std::mutex> lock (m);
			if (cache.size () > 4096)
				cache.clear ();
			cache[ck] = *content;
		}
	}
	return "rv_" + hex64 (fnv64 (stamp + "|" + hex64 (*content))).substr (0, 12);
}

static double round3 (double v) { return std::round (v * 1000.0) / 1000.0; }

static void writeRenderMeta (Render& r, const P::TimeMap& tm)
{
	r.revision = fileRevision (r.file);
	json bars = json::array ();
	double b = tm.barStartBeats (std::round (tm.secondsToBeats (r.from) * 480.0) / 480.0);
	for (int guard = 0; guard < 4000; ++guard)
	{
		double s = tm.beatsToSeconds (b);
		if (s >= r.to - 1e-6)
			break;
		if (s >= r.from - 1e-6)
			bars.push_back ({{"at_s", round3 (std::max (0.0, s - r.from))}, {"label", tm.format (s)}});
		b += tm.barLengthBeats (b);
	}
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
	json meta = {{"revision", r.revision}, {"project", project}, {"from_s", r.from}, {"to_s", r.to}, {"from", tm.format (r.from)},
	             {"to", tm.format (r.to)}, {"tracks", r.tracks}, {"rendered_at", nowIso ()}, {"bars", bars}};
	std::ofstream (r.file + ".json") << meta.dump ();
}

/** The sidecar of a render, or null (none, unreadable) */
static json renderMeta (const std::string& file)
{
	std::ifstream in (file + ".json");
	if (!in)
		return nullptr;
	json m = json::parse (in, nullptr, false);
	return m.is_object () ? m : json ();
}

/** A render this server made: canonical path inside the render cache, or an error that says what to do. */
static std::string cachedRender (const json& v, const char* what)
{
	namespace fs = std::filesystem;
	if (!v.is_string () || v.get<std::string> ().empty ())
		throw std::runtime_error (std::string (what) + " is the path of a render (the 'file' of export_mix, analyze_audio or compare_tracks)");
	std::error_code ec;
	fs::path cache = fs::weakly_canonical (renderCache (), ec);
	fs::path p = fs::weakly_canonical (fs::path (v.get<std::string> ()), ec);
	if (ec || p.parent_path () != cache || p.filename ().string ().rfind ("render-", 0) != 0 || p.extension () == ".json")
		throw std::runtime_error (std::string (what) + " '" + v.get<std::string> () + "' is not a render of Cubase MCP (" + cache.string () +
		                          "): only those can be previewed or auditioned. analyze_audio measures other files.");
	if (!fs::exists (p, ec))
		throw std::runtime_error (std::string (what) + " '" + p.string () + "' is no longer in the render cache (the newest " +
		                          std::to_string (kKeepRenders) + " renders are kept): render again with export_mix.");
	return p.string ();
}

//------------------------------------------------------------------------
// Previews for MCP clients (issue #62)
//------------------------------------------------------------------------
static constexpr double kPreviewAudioMaxS = 30, kPreviewImageMaxS = 600;
static constexpr size_t kPreviewMaxBytes = 4u << 20; // encoded file, before base64 (about 5.6 MB as base64)

static constexpr size_t kKeepExcerpts = 50;

/** Encode a WAV as AAC (.m4a, 128 kbit/s, at most 48 kHz). False when any step fails; `to` may then be incomplete. */
static bool encodeAac (const std::filesystem::path& from, const std::filesystem::path& to)
{
#ifdef _WIN32
	return WindowsCodec::convert (from, to, "aac", 128000, [] { return tCall && tCall->cancelled; }).status == 0;
#else
	struct File
	{
		ExtAudioFileRef ref = nullptr;
		~File () { if (ref) ExtAudioFileDispose (ref); }
	} in, out;
	struct Url
	{
		CFURLRef ref;
		explicit Url (const std::string& p) : ref (CFURLCreateFromFileSystemRepresentation (nullptr, (const UInt8*)p.data (), (CFIndex)p.size (), false)) {}
		~Url () { if (ref) CFRelease (ref); }
	} src (from.string ()), dst (to.string ());
	AudioStreamBasicDescription file {};
	UInt32 size = sizeof (file);
	if (!src.ref || !dst.ref || ExtAudioFileOpenURL (src.ref, &in.ref) != noErr ||
	    ExtAudioFileGetProperty (in.ref, kExtAudioFileProperty_FileDataFormat, &size, &file) != noErr || file.mChannelsPerFrame < 1 || file.mChannelsPerFrame > 2)
		return false;
	AudioStreamBasicDescription pcm {}, aac {};
	pcm.mFormatID = kAudioFormatLinearPCM;
	pcm.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
	pcm.mSampleRate = file.mSampleRate;
	pcm.mChannelsPerFrame = file.mChannelsPerFrame;
	pcm.mBitsPerChannel = 32;
	pcm.mFramesPerPacket = 1;
	pcm.mBytesPerFrame = pcm.mBytesPerPacket = 4 * pcm.mChannelsPerFrame;
	aac.mFormatID = kAudioFormatMPEG4AAC;
	aac.mSampleRate = std::min (file.mSampleRate, 48000.0);
	aac.mChannelsPerFrame = file.mChannelsPerFrame;
	if (ExtAudioFileCreateWithURL (dst.ref, kAudioFileM4AType, &aac, nullptr, kAudioFileFlags_EraseFile, &out.ref) != noErr ||
	    ExtAudioFileSetProperty (in.ref, kExtAudioFileProperty_ClientDataFormat, sizeof (pcm), &pcm) != noErr ||
	    ExtAudioFileSetProperty (out.ref, kExtAudioFileProperty_ClientDataFormat, sizeof (pcm), &pcm) != noErr)
		return false;
	// the encoder keeps its own default when it cannot do this rate (low sample rates)
	AudioConverterRef conv = nullptr;
	size = sizeof (conv);
	UInt32 bits = 128000;
	if (ExtAudioFileGetProperty (out.ref, kExtAudioFileProperty_AudioConverter, &size, &conv) == noErr && conv &&
	    AudioConverterSetProperty (conv, kAudioConverterEncodeBitRate, sizeof (bits), &bits) == noErr)
	{
		CFArrayRef config = nullptr; // tells ExtAudioFile that its converter changed
		ExtAudioFileSetProperty (out.ref, kExtAudioFileProperty_ConverterConfig, sizeof (config), &config);
	}
	std::vector<float> buf (8192 * pcm.mChannelsPerFrame);
	for (;;)
	{
		AudioBufferList l;
		l.mNumberBuffers = 1;
		l.mBuffers[0] = {pcm.mChannelsPerFrame, (UInt32)(buf.size () * 4), buf.data ()};
		UInt32 frames = 8192;
		if (ExtAudioFileRead (in.ref, &frames, &l) != noErr)
			return false;
		if (frames == 0)
			break;
		if (ExtAudioFileWrite (out.ref, frames, &l) != noErr)
			return false;
	}
	const OSStatus closed = ExtAudioFileDispose (out.ref); // writes the index: only now is the file complete
	out.ref = nullptr;
	return closed == noErr;
#endif
}

/** An audio excerpt as a file of its own, beside the content block: some clients drop MCP audio but hand a sound file
 *  they open to the model (Antigravity). AAC, because such a client sends every file again with each request and stops
 *  at a limit (Antigravity: 24 MiB, seven WAVs of 20 s); a WAV when that fails. The name says nothing about the source (a blind audition stays blind).
 *  Only the newest kKeepExcerpts are kept. Empty when it cannot be written: the block is sent all the same. */
static std::string saveExcerpt (const std::string& bytes)
{
	namespace fs = std::filesystem;
	static std::mutex m;
	std::lock_guard<std::mutex> l (m);
	static unsigned counter = 0;
	std::error_code ec;
	const fs::path dir = renderCache ().parent_path () / "excerpts";
	fs::create_directories (dir, ec);
	const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ();
	fs::path file = dir / ("excerpt-" + std::to_string (stamp) + "-" + std::to_string (counter++) + ".wav");
	{
		std::ofstream f (file, std::ios::binary);
		f.write (bytes.data (), (std::streamsize)bytes.size ());
		f.close ();
		if (!f)
		{
			log ("preview_audio: the excerpt cannot be written to %s", file.string ().c_str ());
			fs::remove (file, ec);
			return "";
		}
	}
	if (fs::path small = fs::path (file).replace_extension (".m4a"); encodeAac (file, small))
	{
		fs::remove (file, ec);
		file = small;
	}
	else
	{
		log ("preview_audio: %s stays a WAV, it cannot be encoded as AAC", file.string ().c_str ());
		fs::remove (small, ec);
	}
	std::vector<std::pair<fs::file_time_type, fs::path>> all;
	fs::directory_iterator it (dir, ec), end;
	for (; !ec && it != end; it.increment (ec))
	{
		std::error_code e2;
		if (it->path () != file && it->path ().filename ().string ().rfind ("excerpt-", 0) == 0 &&
		    (it->path ().extension () == ".m4a" || it->path ().extension () == ".wav"))
			all.push_back ({it->last_write_time (e2), it->path ()});
	}
	std::sort (all.rbegin (), all.rend ());
	for (size_t i = kKeepExcerpts - 1; i < all.size (); ++i)
		fs::remove (all[i].second, ec);
	return file.string ();
}

static json previewAudioCore (const json& a, double gainDb, bool external = false);
static json auditionPreview (const json& a);
static json referencePreview (const json& a);

static json previewAudio (const json& a)
{
	if (a.contains ("audition"))
		return auditionPreview (a);
	if (a.contains ("reference"))
		return referencePreview (a);
	if (a.contains ("take"))
		throw std::runtime_error ("take is for an audition: give audition too (or file for a render)");
	if (!a.contains ("file"))
		throw std::runtime_error ("give file (a render from export_mix, analyze_audio or compare_tracks), audition and take, or reference");
	return previewAudioCore (a, 0.0);
}

/** gainDb: the playback gain an audition applies (issue #76), once, before the summary and the encoding */
static json previewAudioCore (const json& a, double gainDb, bool external)
{
	// external: a reference the musician selected in the companion (issue #77), checked by referencePreview; no render
	// record, no project bars
	const std::string file = external ? a["file"].get<std::string> () : cachedRender (a.value ("file", json ()), "file");
	const std::string kind = a.value ("kind", std::string ("waveform"));
	if (kind != "audio" && kind != "waveform" && kind != "spectrogram")
		throw std::runtime_error ("kind is audio, waveform or spectrogram");
	// how the answer is sent (issue #73): "mixed" (default) text, media and structuredContent; "content_only" the
	// text and the media block without structuredContent, for clients that prefer structured content and then drop
	// the media. Only with media: true, where there is a block to keep.
	const std::string mode = a.value ("result_mode", std::string ("mixed"));
	if (mode != "mixed" && mode != "content_only")
		throw std::runtime_error ("result_mode is mixed (default: text, the media block and structuredContent) or content_only (text and the media block)");
	if (mode == "content_only" && a.value ("media", false) != true)
		throw std::runtime_error ("result_mode content_only is for media: true (it keeps the media block where a client would drop it for the "
		                          "structured content); without media the text answer already is the whole answer. Nothing was sent.");
	const std::string rev = fileRevision (file);
	if (a.contains ("revision") && a["revision"] != rev)
		throw std::runtime_error ("the render at this path was replaced: revision " + a["revision"].dump () + " was asked for, the file is now " + rev +
		                          ". Nothing was sent: preview the current revision or render again.");
	json meta = external ? json () : renderMeta (file);
	const bool metaOk = meta.is_object () && meta.value ("revision", "") == rev;
	// project scope: a render of another project is not sent (nor one whose project cannot be confirmed)
	std::string open; // the open project ("" when none is open, or it cannot be read)
	try
	{
		open = P::projectId ();
	}
	catch (const std::exception&)
	{
	}
	// media (audio or pictures entering the chat) of a render whose project is not recorded (rendered before 1.0) is
	// not sent while a project is open: it may be another project's. Text and numbers are still given.
	if (!external && (!metaOk || !meta["project"].is_object ()) && !open.empty () && a.value ("media", false) == true)
		throw std::runtime_error ("the project this render belongs to is not known (rendered before 1.0, or its record is missing), so it "
		                          "may not be the open project's: no media was sent. Render it again with export_mix, or ask without "
		                          "media for the numbers.");
	if (metaOk && meta["project"].is_object ())
	{
		if (open != meta["project"].value ("id", ""))
			throw std::runtime_error ("this render belongs to the project '" + meta["project"].value ("name", std::string ("?")) + "', " +
			                          (open.empty () ? std::string ("and the open project cannot be read") : "which is not the open project") +
			                          ". Previews are limited to the open project; nothing was sent.");
	}
	Audio::Buffer buf = Audio::read (file);
	const double total = buf.seconds ();
	const bool image = kind != "audio";
	const double maxLen = image ? kPreviewImageMaxS : kPreviewAudioMaxS;
	// an arranger chain render (issue #74): its segments map file seconds to project seconds one by one, and its bar
	// labels repeat (A-B-A plays bar 1 twice), so bars are counted inside one segment
	const json segments = metaOk && meta.contains ("segments") && meta["segments"].is_array () ? meta["segments"] : json ();
	const json* segment = nullptr;
	if (a.contains ("segment"))
	{
		if (segments.is_null ())
			throw std::runtime_error ("segment is for an arranger chain render (export_mix with arranger_chain): this render plays the project "
		                              "linearly, use offset_s or from_bar");
		if (!a["segment"].is_number_integer ())
			throw std::runtime_error ("segment is a number from the chain render's timeline");
		for (auto& g : segments)
			if (g.value ("segment", 0) == a["segment"].get<int> ())
				segment = &g;
		if (!segment)
			throw std::runtime_error ("segment " + a["segment"].dump () + " is not in this chain render (it has 1 to " + std::to_string (segments.size ()) + ")");
	}
	// the range: seconds into the render, or bars (when the render's bar lines are known)
	json bars = metaOk && meta["bars"].is_array () ? meta["bars"] : json::array ();
	if (!segments.is_null ())
	{
		bars = json::array ();
		for (auto& b : meta.value ("chain_bars", json::array ()))
			if (!segment || b.value ("segment", 0) == (*segment)["segment"].get<int> ())
				bars.push_back (b);
		if ((a.contains ("from_bar") || a.contains ("to_bar")) && !segment)
			throw std::runtime_error ("a chain render plays bars more than once (each repeat, each occurrence): give segment (its timeline "
			                          "number) with from_bar / to_bar, or offset_s / length_s");
	}
	auto barAt = [&] (const json& n, bool end) -> double {
		if (!n.is_number_integer ())
			throw std::runtime_error ("from_bar and to_bar are bar numbers");
		if (bars.empty ())
			throw std::runtime_error ("the bar lines of this render are unknown (rendered before 1.0 or replaced): use offset_s and length_s");
		int want = n.get<int> ();
		for (auto& b : bars)
			if (atoi (b.value ("label", std::string ("0")).c_str ()) == want)
				return b.value ("at_s", 0.0);
		int last = atoi (bars.back ().value ("label", std::string ("0")).c_str ());
		if (end && want == last + 1)
			return segment ? (*segment)["to_s"].get<double> () : total;
		throw std::runtime_error ("bar " + std::to_string (want) + " is not in this render (it covers bars " + bars[0].value ("label", std::string ("?")) +
		                          " to " + bars.back ().value ("label", std::string ("?")) + ")");
	};
	double off = 0, len = 0;
	if (a.contains ("from_bar") || a.contains ("to_bar"))
	{
		if (a.contains ("offset_s") || a.contains ("length_s"))
			throw std::runtime_error ("give from_bar / to_bar or offset_s / length_s, not both");
		off = a.contains ("from_bar") ? barAt (a["from_bar"], false) : 0.0;
		double end = a.contains ("to_bar") ? barAt (a["to_bar"], true) : std::min (total, off + (image ? std::min (total, maxLen) : 10.0));
		len = end - off;
	}
	else if (segment)
	{ // offset_s counts from the segment's start; the default length is the segment (up to the limit)
		const double sf = (*segment)["from_s"].get<double> (), st = std::min (total, (*segment)["to_s"].get<double> ());
		off = sf + num (a.value ("offset_s", json (0)), 0);
		len = a.contains ("length_s") ? num (a["length_s"], 0) : std::min (st - off, image ? maxLen : 10.0);
	}
	else
	{
		off = num (a.value ("offset_s", json (0)), 0);
		len = a.contains ("length_s") ? num (a["length_s"], 0) : std::min (total - off, image ? maxLen : 10.0);
	}
	char range[200];
	snprintf (range, sizeof range, "the render is %.3f s long; the excerpt [%.3f, %.3f) s", total, off, off + len);
	if (!(off >= 0) || off >= total)
		throw std::runtime_error (std::string ("out of range: ") + range + " starts outside it. Nothing was sent.");
	if (!(len > 0))
		throw std::runtime_error (std::string ("out of range: ") + range + " is empty. Nothing was sent.");
	if (len > maxLen + 1e-9)
		throw std::runtime_error (std::string ("too long: ") + (image ? "an image covers" : "an audio excerpt is") + " at most " +
		                          std::to_string ((int)maxLen) + " s; ask for a shorter range. Nothing was sent.");
	if (off + len > total + 0.0005)
		throw std::runtime_error (std::string ("out of range: ") + range + " ends after the render. Nothing was sent.");
	len = std::min (len, total - off);
	Audio::Buffer ex = Audio::slice (buf, off, off + len);
	if (gainDb != 0.0)
	{
		const float g = (float)std::pow (10.0, gainDb / 20.0);
		for (auto& ch : ex.channels)
			for (auto& v : ch)
				v *= g;
	}
	throwIfCancelled ();

	json out = {{"file", file}, {"revision", rev}, {"kind", kind}};
	out["scope"] = !metaOk ? json ("unknown (no metadata for this revision)") : meta["tracks"].is_null () ? json ("mix") : json ({{"tracks", meta["tracks"]}});
	out["project"] = metaOk ? meta["project"] : json (nullptr);
	json excerpt = {{"offset_s", round3 (off)}, {"length_s", round3 (len)}, {"sample_rate", buf.sampleRate}, {"channels", buf.channels.size ()}};
	if (metaOk && meta["from_s"].is_number ())
		excerpt["project_from_s"] = round3 (meta["from_s"].get<double> () + off), excerpt["project_to_s"] = round3 (meta["from_s"].get<double> () + off + len);
	if (!segments.is_null ())
	{ // per segment heard: which piece of the chain, and the project seconds it plays (no project_from_s: time jumps)
		json heard = json::array ();
		for (auto& g : segments)
		{
			double f = g["from_s"].get<double> (), t = g["to_s"].get<double> ();
			double a0 = std::max (f, off), a1 = std::min (t, off + len);
			if (a1 - a0 <= 1e-6)
				continue;
			double sf = g["source_from_s"].get<double> ();
			heard.push_back ({{"segment", g["segment"]}, {"name", g["name"]}, {"section", g["section"]}, {"occurrence", g["occurrence"]},
			                  {"pass", g["pass"]}, {"partial", g["partial"]}, {"excerpt_from_s", round3 (a0 - off)}, {"excerpt_to_s", round3 (a1 - off)},
			                  {"project_from_s", round3 (sf + a0 - f)}, {"project_to_s", round3 (sf + a1 - f)}});
		}
		excerpt["segments"] = heard;
		excerpt["note"] = "an arranger chain render: project time restarts at each segment (a jump), hard cuts between them";
		out["arranger_chain"] = meta.value ("arranger_chain", json ());
	}
	out["excerpt"] = excerpt;
	std::vector<Audio::Marker> marks;
	json inside = json::array ();
	for (auto& b : bars)
	{
		double at = b.value ("at_s", -1.0) - off;
		if (at >= -1e-6 && at < len)
		{
			marks.push_back ({std::max (0.0, at), b.value ("label", std::string ())});
			if (inside.size () < 64)
				inside.push_back ({{"at_s", round3 (std::max (0.0, at))}, {"bar", b.value ("label", std::string ())}});
		}
	}
	out["bars"] = metaOk ? (json)inside : json ("unknown: the bar lines of this render were not recorded");
	// the text fallback: what the excerpt holds, for clients that cannot show media (and as a check for those that can)
	json an = Audio::analyze (ex);
	json loudest = nullptr;
	double top = -INFINITY;
	for (auto& b : an["spectrum"]["bands"])
		if (b["level_db"].is_number () && b["level_db"].get<double> () > top)
			top = b["level_db"], loudest = b["band"];
	json onsets = json::array ();
	for (auto& o : Audio::onsets (ex))
		if (onsets.size () < 24)
			onsets.push_back (round3 (o.at));
	out["summary"] = {{"silent", an["silent"]},
	                  {"integrated_lufs", an["loudness"]["integrated_lufs"]},
	                  {"peak_dbfs", an["level"]["peak_dbfs"]},
	                  {"true_peak_dbtp", an["level"]["true_peak_dbtp"]},
	                  {"loudest_band", loudest},
	                  {"centroid_hz", an["spectrum"]["centroid_hz"]},
	                  {"onsets_s", onsets}};
	const bool send = a.value ("media", false);
	const std::string type = image ? "image" : "audio", mime = image ? "image/png" : "audio/wav";
	if (!send)
	{
		char why[300];
		snprintf (why, sizeof why,
		          "Not sent: media is opt-in. Call again with media: true to receive the %s as an MCP %s content block (%s); it then enters this "
		          "client's chat context.",
		          kind.c_str (), type.c_str (), image ? "a PNG, usually 10 to 300 kB" : (std::to_string ((44 + ex.frames () * (a.value ("mono", false) ? 1 : std::min<size_t> (2, ex.channels.size ())) * 2) / 1024) + " kB WAV").c_str ());
		out["media"] = {{"sent", false}, {"why", why}};
		return out;
	}
	auto cancelled = [] { return tCall && tCall->cancelled.load (); };
	std::string bytes;
	json m = {{"sent", true}, {"type", type}, {"mime_type", mime}};
	if (kind == "audio")
	{
		bool mono = a.value ("mono", false);
		bytes = Audio::wav16 (ex, mono);
		m["format"] = "WAV, 16-bit PCM";
		m["channels"] = mono || ex.channels.size () > 2 ? 1 : ex.channels.size ();
		m["sample_rate"] = buf.sampleRate;
	}
	else
	{
		int w = std::clamp ((int)num (a.value ("width", json (1000)), 1000), 64, 2000);
		int h = std::clamp ((int)num (a.value ("height", json (kind == "waveform" ? 240 : 256)), 240), 32, 800);
		m["width"] = w, m["height"] = h;
		if (kind == "waveform")
		{
			bytes = Audio::waveformPng (ex, w, h, marks, cancelled);
			m["shows"] = "one lane per channel (left on top), min/max per column in light blue with the RMS in dark blue, full scale in red, bar lines in grey";
		}
		else
		{
			Audio::SpectrogramInfo info;
			bytes = Audio::spectrogramPng (ex, w, h, marks, info, cancelled);
			m["shows"] = "channels averaged; time left to right, frequency bottom to top (logarithmic), level dark to bright; bar lines as ticks at the top";
			m["axes"] = {{"from_hz", info.fromHz}, {"to_hz", info.toHz}, {"floor_db", info.floorDb}, {"top_db", info.topDb}, {"fft_size", info.fftSize},
			             {"column_s", round3 (info.columnSeconds * 1000) / 1000}};
		}
	}
	throwIfCancelled ();
	if (bytes.size () > kPreviewMaxBytes)
		throw std::runtime_error ("the " + kind + " would be " + std::to_string (bytes.size () / 1024) + " kB, more than the " + std::to_string (kPreviewMaxBytes >> 10) +
		                          " kB limit: ask for a shorter range" + (image ? ", a smaller width or height" : " or mono") + ". Nothing was sent.");
	m["bytes"] = bytes.size ();
	m["note"] = "The " + kind + " follows this text as an MCP " + type + " content block and enters this client's chat context. A client that cannot show it "
	            "has the summary above.";
	std::string heardAs;
	if (kind == "audio")
		if (std::string saved = saveExcerpt (bytes); !saved.empty ())
		{
			m["file"] = saved;
			heardAs = " If no audio block reached you, open media.file (this excerpt, compressed) with your own tool for reading files: some "
			          "clients pass sound to the model only that way.";
			m["note"] = m["note"].get<std::string> () + heardAs;
		}
	out["media"] = m;
	tMedia.push_back ({{"type", type}, {"data", Audio::base64 (bytes)}, {"mimeType", mime}});
	if (mode == "content_only")
	{
		tContentOnly = true;
		out["result_mode"] = "content_only";
		m["note"] = "The " + kind + " follows this text as an MCP " + type + " content block (no structuredContent in this mode: this text is the "
		            "whole answer)." + heardAs;
		out["media"] = m;
	}
	return out;
}

//------------------------------------------------------------------------
// Normal render variation (issue #54): baselines kept across restarts in
// ~/Library/Application Support/cubase-mcp/render_baselines.json (the newest Listening::kKeepStored, written
// atomically). Each is keyed to its project (id and name), range, tracks, plug-in routing and project state.
//------------------------------------------------------------------------
static std::mutex gBaselineMutex;

static std::string canonicalTracks (const json& t) { return t.is_null () ? std::string () : t.dump (); }

/** the project now (Cubase): id, name, routing, content and hand edits; range and tracks are the caller's */
static Listening::BaselineKey projectStateKey (const P::TimeMap& tm)
{
	Listening::BaselineKey k;
	k.project = P::projectId ();
	json pb = P::projectBrief ();
	k.projectName = pb.value ("name", std::string ());
	json cs = P::channelState ();
	if (cs.is_object () && cs.contains ("error"))
		throw std::runtime_error ("the mixer state cannot be read: " + cs["error"].get<std::string> ());
	k.routing = hex64 (fnv64 (Listening::routingKey (cs)));
	std::string fp = P::fingerprint (tm);
	k.content = fp + "/" + hex64 (fnv64 (cs.dump ()));
	k.state = P::fingerprint (tm, true);
	Watch::settleClientChange (); // a tool change just before: its late notifications are not a hand edit
	k.handEdits = Watch::handEdits (true);
	return k;
}

static Listening::BaselineKey stateKey (const P::TimeMap& tm, double from, double to, const json& tracks)
{
	Listening::BaselineKey k = projectStateKey (tm);
	k.from = from, k.to = to;
	k.tracks = canonicalTracks (tracks);
	return k;
}

static std::string storeProblem; // guarded by gBaselineMutex: the last unreadable store, reported once

static json loadBaselines ()
{
	std::string problem;
	json l = Listening::loadStore (Listening::storePath (), &problem);
	if (!problem.empty ())
	{
		log ("render baselines: %s", problem.c_str ());
		storeProblem = problem;
	}
	return l;
}

/** Stores a baseline record (the newest last) and returns the store's note, if any */
static void storeBaseline (const json& record)
{
	std::lock_guard<std::mutex> l (gBaselineMutex);
	json list = loadBaselines ();
	list.push_back (record);
	Listening::saveStore (Listening::storePath (), list);
}

static std::optional<json> findBaseline (const std::string& id)
{
	std::lock_guard<std::mutex> l (gBaselineMutex);
	for (auto& e : loadBaselines ())
		if (e.value ("id", "") == id)
			return e;
	return std::nullopt;
}

static std::string newBaselineId (const std::string& salt)
{
	static std::atomic<unsigned> counter {0};
	return "base_" + hex64 (fnv64 (nowIso () + salt + std::to_string (counter++) + std::to_string ((long)getpid ()))).substr (0, 10);
}

/** a render's key from its sidecar (for files given by path): project, range, tracks; routing unknown */
static std::optional<Listening::BaselineKey> keyOfFile (const std::string& path)
{
	json m = renderMeta (path);
	if (!m.is_object () || m.value ("revision", "") != fileRevision (path) || !m["from_s"].is_number ())
		return std::nullopt;
	Listening::BaselineKey k;
	k.project = m["project"].is_object () ? m["project"].value ("id", "") : "";
	k.projectName = m["project"].is_object () && m["project"]["name"].is_string () ? m["project"]["name"].get<std::string> () : "";
	k.from = m["from_s"], k.to = m["to_s"];
	k.tracks = canonicalTracks (m["tracks"]);
	return k;
}

static json describeKey (const Listening::BaselineKey& k, const json& rangeLabel)
{
	json o = {{"project", k.projectName.empty () ? json (nullptr) : json (k.projectName)},
	          {"range", rangeLabel.is_object () ? rangeLabel : json ({{"from_s", round3 (k.from)}, {"to_s", round3 (k.to)}})},
	          {"tracks", k.tracks.empty () ? json ("whole mix") : json::parse (k.tracks, nullptr, false)}};
	return o;
}

/** A finished baseline: stored when valid; the answer common to measure_render_variation and tune_to_target */
static json baselineRecord (const std::string& source, bool bound, const Listening::BaselineKey& key, const json& rangeLabel,
                            const json& variation, const json& files)
{
	json rec = {{"id", newBaselineId (files.dump ())},
	            {"created", nowIso ()},
	            {"client", tClient},
	            {"source", source},
	            {"bound", bound},
	            {"key", Listening::keyJson (key)},
	            {"range", rangeLabel},
	            {"passes", variation.value ("passes", 0)},
	            {"variation", variation},
	            {"files", files}};
	return rec;
}

static json measureVariation (const json& a)
{
	if (a.value ("list", false))
	{ // the stored baselines and whether each applies to the open project now (no render)
		json list;
		std::string problem;
		{
			std::lock_guard<std::mutex> l (gBaselineMutex);
			list = loadBaselines ();
			problem.swap (storeProblem);
		}
		std::optional<Listening::BaselineKey> now;
		std::string nowError;
		try
		{
			now = projectStateKey (timeMap ());
		}
		catch (const std::exception& e)
		{
			nowError = e.what ();
		}
		json out = json::array ();
		for (int i = (int)list.size () - 1; i >= 0; --i)
		{
			const json& e = list[(size_t)i];
			Listening::BaselineKey k = Listening::keyFromJson (e.value ("key", json ()));
			json o = {{"baseline", e.value ("id", "")}, {"created", e.value ("created", "")}, {"source", e.value ("source", "")},
			          {"passes", e.value ("passes", 0)}};
			o.update (describeKey (k, e.value ("range", json ())));
			if (!e.value ("bound", false))
				o["applies"] = "files only: not tied to a project state";
			else if (!now)
				o["applies"] = nullptr, o["why"] = "the open project cannot be read now (" + nowError + ")";
			else
			{
				Listening::BaselineKey n = *now;
				n.from = k.from, n.to = k.to, n.tracks = k.tracks;
				std::string why = Listening::staleReason (k, n);
				o["applies"] = why.empty ();
				if (!why.empty ())
					o["why"] = why;
				else if (!Listening::staleReason (k, n, true).empty ())
					o["note"] = Listening::staleReason (k, n, true) + ": analyze_audio may still use it, tune_to_target does not reuse it on its own";
			}
			out.push_back (o);
		}
		json r = {{"stored", out},
		          {"kept", "the newest " + std::to_string (Listening::kKeepStored) + ", across restarts, in " + Listening::storePath ()}};
		if (!problem.empty ())
			r["problem"] = problem;
		return r;
	}
	std::vector<json> passes, nullTests;
	bool vocal = a.value ("vocal", false);
	if (!a.contains ("files") && a.contains ("tracks") && a["tracks"].is_array () && a["tracks"].size () == 1)
	{
		auto ins = P::getInserts ({{"track", a["tracks"][0]}});
		auto label = ins.value ("instrument", json ());
		if (label.is_string () && Delivery::lowerCase (label.get<std::string> ()).find ("omnivocal") != std::string::npos)
			vocal = true;
	}
	std::vector<Audio::VocalContour> contours;
	json files = json::array ();
	bool bound = false;
	Listening::BaselineKey key;
	json rangeLabel = nullptr;
	std::string invalid, fileNote;
	if (a.contains ("files"))
	{
		if (a.contains ("renders") || a.contains ("from") || a.contains ("to") || a.contains ("tracks"))
			throw std::runtime_error ("give 'files' (existing renders) or 'renders' with a range, not both");
		if (!a["files"].is_array () || a["files"].size () < 2 || a["files"].size () > 16)
			throw std::runtime_error ("'files' lists 2 to 16 renders of the same unchanged passage");
		Audio::Buffer first;
		std::vector<std::optional<Listening::BaselineKey>> keys;
		for (auto& f : a["files"])
		{
			if (!f.is_string ())
				throw std::runtime_error ("'files' lists file paths");
			std::string path = f.get<std::string> ();
			Audio::Buffer b = Audio::read (path);
			json an = Audio::analyze (b);
			if (vocal) contours.push_back (Audio::vocalContour (b, [] { throwIfCancelled (); }));
			if (passes.empty ())
				first = b;
			else
			{
				json copy = an;
				json c = Audio::compare (first, passes[0], b, copy);
				nullTests.push_back ({{"identical", c.value ("identical", false)}, {"difference_db", c["difference_db"]}});
			}
			passes.push_back (an);
			files.push_back ({{"file", path}, {"revision", fileRevision (path)}});
			keys.push_back (keyOfFile (path));
			throwIfCancelled ();
		}
		// renders of this server carry their passage: when every file agrees, the baseline is bound to it
		bool all = std::all_of (keys.begin (), keys.end (), [] (auto& k) { return k.has_value () && (!k->project.empty () || !k->projectName.empty ()); });
		if (all)
		{
			bound = true;
			for (auto& k : keys)
				if (k->project != keys[0]->project || k->projectName != keys[0]->projectName || !Listening::staleReason (*keys[0], *k).empty ())
					bound = false;
			if (bound)
				key = *keys[0];
			else
				invalid = "the files are renders of different projects, ranges or tracks";
		}
		else
			fileNote = "files only: not every file has render metadata naming its project, range and tracks, so the baseline is not tied to a passage; "
			           "make sure later renders cover the same passage";
	}
	else
	{
		if (!a.contains ("renders"))
			throw std::runtime_error ("'renders' is the render budget (2 to 8 renders of the same passage); nothing is rendered without it");
		int n = (int)num (a["renders"], 0);
		if (n < 2 || n > 8)
			throw std::runtime_error ("'renders' is 2 to 8 (3 or more give a usable spread)");
		auto tm = timeMap ();
		// the range once, in seconds, so every pass renders exactly the same samples (a moved locator does not count)
		json ra = a;
		ra.erase ("renders");
		auto secs = [] (double v) {
			char b[40];
			snprintf (b, sizeof b, "%.9fs", v);
			return std::string (b);
		};
		double from, to;
		if (!ra.contains ("from") && !ra.contains ("to"))
		{
			auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
			from = g.value ("left_locator_time", 0.0), to = g.value ("right_locator_time", 0.0);
		}
		else if (!ra.contains ("from") || !ra.contains ("to"))
			throw std::runtime_error ("give both 'from' and 'to', or neither (locators)");
		else
			from = tm.parsePosition (ra["from"]), to = tm.parsePosition (ra["to"]);
		ra["from"] = secs (from), ra["to"] = secs (to);
		Listening::BaselineKey start = stateKey (tm, from, to, json ());
		Audio::Buffer first;
		tStages = n;
		for (tStage = 0; tStage < n; ++tStage)
		{
			auto r = renderMix (ra, tm, "wav");
			if (tStage == 0)
				start.tracks = canonicalTracks (r.tracks);
			Audio::Buffer b = Audio::read (r.file);
			json an = Audio::analyze (b);
			if (vocal) contours.push_back (Audio::vocalContour (b, [] { throwIfCancelled (); }));
			if (passes.empty ())
				first = b;
			else
			{
				json copy = an;
				json c = Audio::compare (first, passes[0], b, copy);
				nullTests.push_back ({{"identical", c.value ("identical", false)}, {"difference_db", c["difference_db"]}});
			}
			passes.push_back (an);
			files.push_back ({{"file", r.file}, {"revision", r.revision}});
			if (tCall && tCall->progress)
				tCall->progress ((tStage + 1) * 100.0 / n, 100, "pass " + std::to_string (tStage + 1) + " of " + std::to_string (n) + " measured");
		}
		key = start;
		Listening::BaselineKey end = stateKey (tm, from, to, json ());
		end.tracks = start.tracks;
		invalid = Listening::changedDuring (start, end);
		if (!invalid.empty ())
			invalid += ": the passes did not hear the same project. Measure again without editing";
		bound = true;
		rangeLabel = {{"from", tm.format (from)}, {"to", tm.format (to)}};
	}
	json variation = Audio::variation (passes, nullTests);
	if (vocal)
	{
		variation["musical_consistency"] = invalid.empty () ? Audio::vocalConsistency (contours, variation.at ("metrics"))
		                                                 : json {{"status", "insufficient_evidence"}, {"reason", invalid}};
		variation["null_test"]["technical_only"] = true;
	}
	json rec = baselineRecord (a.contains ("files") ? "files" : "renders", bound, key, rangeLabel, variation, files);
	const std::string id = rec["id"];
	json out = {{"baseline", invalid.empty () ? json (id) : json (nullptr)}, {"passes", passes.size ()}, {"valid", invalid.empty ()}};
	if (!invalid.empty ())
		out["invalid_because"] = invalid + ". Nothing was stored.";
	if (bound)
		out.update (describeKey (key, rangeLabel));
	if (!fileNote.empty ())
		out["bound"] = fileNote;
	else if (bound && a.contains ("files"))
		out["bound"] = "to the passage in the files' render metadata (project, range, tracks); the plug-in routing they heard is unknown";
	out["renders"] = files;
	out["variation"] = variation;
	if (invalid.empty ())
	{
		storeBaseline (rec);
		out["stored"] = "kept across restarts (the newest " + std::to_string (Listening::kKeepStored) +
		                "); measure_render_variation with list: true shows the stored ones and whether they apply";
		out["next"] = "analyze_audio with baseline: \"" + id +
		              "\" on a later render of the same range and tracks tells, per metric, whether it is within this spread, larger, or "
		              "insufficient evidence; tune_to_target on this passage reuses it while the project state matches.";
	}
	return out;
}

/** The variation section of analyze_audio (or watch_sound) for a render of [from, to) with these tracks; 'now'
 *  nullopt = a file without render metadata. */
static json judgeAgainst (const std::string& id, const json& analysis, std::optional<Listening::BaselineKey> now)
{
	auto rec = findBaseline (id);
	if (!rec)
		throw std::runtime_error ("unknown baseline '" + id + "': the newest " + std::to_string (Listening::kKeepStored) +
		                          " are kept (measure_render_variation with list: true shows them); measure one with measure_render_variation");
	json out = {{"baseline", id}};
	const bool bound = rec->value ("bound", false);
	Listening::BaselineKey k = Listening::keyFromJson (rec->value ("key", json ()));
	if (bound)
	{
		std::string why = now ? Listening::staleReason (k, *now) : "the range and tracks of this file are unknown (no render metadata)";
		if (!why.empty ())
		{
			out["valid"] = false;
			out["why"] = "The baseline does not apply: " + why + ". Measure a new baseline for this passage.";
			return out;
		}
	}
	out["valid"] = true;
	if (!bound)
		out["note"] = "The baseline was built from files: it is not checked against the project, range or tracks.";
	else if (k.routing.empty () || !now || now->routing.empty ())
		out["note"] = "Checked against project, range and tracks; the plug-in routing is not known on both sides and was not compared.";
	out.update (Audio::classify (rec->value ("variation", json ()), analysis));
	return out;
}

//------------------------------------------------------------------------
// A watched sound (issue #64): one track's sound over a fixed range, pinned before the user tweaks a plug-in by
// hand, then compared after. Parameters are read back only on check and capture (no polling, no render per knob).
//------------------------------------------------------------------------
struct SoundPin
{
	std::string id, project, created, client;
	json track;            // as the client gave it
	std::string trackName; // as rendered
	int slot = 0;          // insert slot of the watched plug-in, -1 = the instrument of an instrument track, 0 = none (audio only)
	std::string plugin;
	std::vector<std::string> filter; // parameter name substrings (lower case), empty = all
	std::vector<Listening::Param> params;
	double from = 0, to = 0;
	std::string fileA, revA, baseline;
	json routing;      // output and sends when pinned (issue #64)
	std::string phrase; // the notes in the range when pinned (MIDI and instrument tracks), as a fingerprint
	json captures = json::array ();
};
static std::mutex gPinMutex;

/** what besides the sound shapes the pinned render: the track's output and sends */
static json pinRouting (const json& track)
{
	json out = json::object ();
	try
	{
		json m = checked (P::getMixer ({{"track", track}}));
		out["output"] = m["channels"].at (0).value ("output", json ());
	}
	catch (const std::exception&)
	{
	}
	try
	{
		json sends = json::array ();
		for (auto& x : checked (P::getSends ({{"track", track}})).value ("sends", json::array ()))
			sends.push_back ({{"slot", x.value ("slot", 0)}, {"destination", x.value ("destination", json ())}, {"on", x.value ("on", true)}});
		out["sends"] = sends;
	}
	catch (const std::exception&)
	{
	}
	return out;
}

/** the notes the pinned range plays, as a fingerprint ("" for audio tracks or when they cannot be read) */
static std::string pinPhrase (const json& track, const std::string& from, const std::string& to, const P::TimeMap& tm)
{
	try
	{
		json n = P::getNotes ({{"track", track}, {"from", from}, {"to", to}}, tm);
		std::string acc;
		for (auto& part : n.value ("parts", json::array ()))
			for (auto& x : part.value ("notes", json::array ()))
				acc += x.value ("pos", json ()).dump () + x.value ("pitch", json ()).dump () + x.value ("length", json ()).dump () +
				       x.value ("velocity", json ()).dump () + ";";
		return acc.empty () ? "" : hex64 (fnv64 (acc));
	}
	catch (const std::exception&)
	{
		return "";
	}
}
static std::map<std::string, SoundPin> gPins;
static constexpr size_t kMaxPins = 8;

static json pinSlot (int slot)
{
	return slot < 0 ? json ("instrument") : json (slot);
}

static std::vector<Listening::Param> readParams (const SoundPin& p, std::string* plugin = nullptr, bool* reading = nullptr)
{
	json r = checked (P::getPluginParams ({{"track", p.track}, {"slot", pinSlot (p.slot)}}));
	if (plugin)
		*plugin = r.value ("plugin", "");
	if (reading)
		*reading = r.value ("automation_read", false);
	auto all = Listening::paramsOf (r);
	if (p.filter.empty ())
		return all;
	std::vector<Listening::Param> out;
	for (auto& x : all)
	{
		std::string n = x.name;
		std::transform (n.begin (), n.end (), n.begin (), ::tolower);
		for (auto& f : p.filter)
			if (n.find (f) != std::string::npos)
			{
				out.push_back (x);
				break;
			}
	}
	return out;
}

static SoundPin pinOf (const json& a)
{
	std::lock_guard<std::mutex> l (gPinMutex);
	auto it = gPins.find (a.value ("pin", ""));
	if (it == gPins.end ())
		throw std::runtime_error ("unknown pin '" + a.value ("pin", std::string ()) + "': pins live until Cubase quits or watch_sound stop");
	return it->second;
}

static const char* kObservable =
    "Read through the host: the values of the watched plug-in's or instrument's parameters (as the plug-in shows them), read "
    "on check and capture only. Not visible: sample or wavetable loads, preset browsers, modulation inside the plug-in and any "
    "state that is not a host parameter. capture compares the audio in every case.";

static json watchSound (const json& a)
{
	const std::string action = a.value ("action", "");
	auto secs = [] (double v) {
		char b[40];
		snprintf (b, sizeof b, "%.9fs", v);
		return std::string (b);
	};
	if (action == "pin")
	{
		if (!a.contains ("track"))
			throw std::runtime_error ("pin needs the track whose sound to keep");
		SoundPin p;
		p.track = a["track"];
		p.slot = !a.contains ("slot") ? 0 : a["slot"] == "instrument" ? -1 : (int)num (a["slot"], 0);
		if (a.contains ("slot") && p.slot == 0)
			throw std::runtime_error ("slot: an insert slot 1-16, or \"instrument\" for the instrument of an instrument track");
		if (a.contains ("params") && a["params"].is_array ())
			for (auto& f : a["params"])
				if (f.is_string ())
				{
					std::string s = f.get<std::string> ();
					std::transform (s.begin (), s.end (), s.begin (), ::tolower);
					p.filter.push_back (s);
				}
		if (!p.filter.empty () && !p.slot)
			throw std::runtime_error ("'params' needs 'slot': the insert slot of the plug-in, or \"instrument\", whose parameters to watch");
		p.baseline = a.value ("baseline", "");
		auto tm = timeMap ();
		p.project = P::projectId ();
		if (p.slot)
			p.params = readParams (p, &p.plugin);
		json ra = {{"tracks", json::array ({p.track})}};
		if (a.contains ("from") || a.contains ("to"))
			ra["from"] = a.value ("from", json ()), ra["to"] = a.value ("to", json ());
		auto r = renderMix (ra, tm, "wav");
		p.from = r.from, p.to = r.to;
		p.trackName = r.tracks.is_array () && !r.tracks.empty () ? r.tracks[0].get<std::string> () : "";
		p.fileA = r.file, p.revA = r.revision;
		p.routing = pinRouting (p.track);
		p.phrase = pinPhrase (p.track, secs (p.from), secs (p.to), tm);
		p.created = nowIso (), p.client = tClient;
		p.id = "snd_" + hex64 (fnv64 (p.fileA + p.created)).substr (0, 10);
		{
			std::lock_guard<std::mutex> l (gPinMutex);
			if (gPins.size () >= kMaxPins)
				throw std::runtime_error ("at most " + std::to_string (kMaxPins) + " sounds are watched at once: stop one with watch_sound stop");
			gPins[p.id] = p;
		}
		json watched = json::array ();
		for (auto& x : p.params)
			if (watched.size () < 40)
				watched.push_back ({{"name", x.name}, {"value", x.value}});
		json out = {{"pin", p.id},
		            {"track", p.trackName},
		            {"range", {{"from", tm.format (p.from)}, {"to", tm.format (p.to)}}},
		            {"before", {{"file", p.fileA}, {"revision", p.revA}}},
		            {"pinned", {{"routing", p.routing}, {"phrase", p.phrase.empty () ? json ("audio track or no notes in the range") : json ("the notes in the range")}}},
		            {"observable", kObservable}};
		if (p.slot)
			out["plugin"] = {{"slot", pinSlot (p.slot)}, {"name", p.plugin}, {"params_watched", p.params.size ()}, {"values", watched}};
		else
			out["plugin"] = "none watched: only the audio is compared (give 'slot': an insert slot or \"instrument\", to watch parameters)";
		out["next"] = "Tweak the sound in Cubase. watch_sound check (cheap, no render) says what changed and whether it has settled; "
		              "watch_sound capture renders the same range again and compares at matched level. Nothing is ever reverted.";
		return out;
	}
	if (action == "list")
	{
		std::lock_guard<std::mutex> l (gPinMutex);
		json list = json::array ();
		for (auto& [id, p] : gPins)
			list.push_back ({{"pin", id}, {"track", p.trackName}, {"plugin", p.plugin}, {"slot", pinSlot (p.slot)}, {"captures", p.captures.size ()}, {"client", p.client}});
		return json {{"pins", list}};
	}
	if (action == "stop")
	{
		SoundPin p = pinOf (a);
		{
			std::lock_guard<std::mutex> l (gPinMutex);
			gPins.erase (p.id);
		}
		return json {{"stopped", p.id}, {"note", "Observation stopped. Nothing was reverted; the renders stay in the render cache."}};
	}
	if (action != "check" && action != "capture")
		throw std::runtime_error ("action is pin, check, capture, stop or list");
	SoundPin p = pinOf (a);
	std::string now;
	try
	{
		now = P::projectId ();
	}
	catch (const std::exception&)
	{
	}
	if (now != p.project)
	{
		std::lock_guard<std::mutex> l (gPinMutex);
		gPins.erase (p.id);
		throw std::runtime_error ("another project is open (or none): the pin " + p.id + " is stopped. The earlier render stays at " + p.fileA + ".");
	}
	json out = {{"pin", p.id}, {"track", p.trackName}};
	json paramsOut = nullptr;
	bool replaced = false, playing = P::transportRunning () == 1;
	if (p.slot)
	{
		std::string plugin, gone;
		std::vector<Listening::Param> first;
		try
		{
			first = readParams (p, &plugin);
		}
		catch (const std::exception& e)
		{ // removed (the slot is empty) or the track is gone
			gone = e.what ();
		}
		replaced = !gone.empty () || plugin != p.plugin || !Listening::samePlugin (p.params, first);
		if (replaced)
			paramsOut = {{"plugin_replaced", true}, {"was", p.plugin}, {"now", gone.empty () ? json (plugin) : json (nullptr)},
			             {"note", (gone.empty () ? (p.slot < 0 ? std::string ("Another instrument is loaded") : "Another plug-in is in slot " + std::to_string (p.slot))
			                                     : "The plug-in cannot be read (" + gone + ")") +
			                          ": its parameters cannot be compared with the pinned ones; the audio still can (capture)."}};
		else
		{
			std::this_thread::sleep_for (std::chrono::milliseconds (400)); // a second read: still moving?
			bool reading = false;
			auto second = readParams (p, nullptr, &reading);
			paramsOut = Listening::paramChanges (p.params, second);
			paramsOut["settled"] = !playing && Listening::motion (first, second) == Listening::Motion::Settled;
			std::string automated = Listening::automatedNote (paramsOut, reading);
			if (playing)
				paramsOut["note"] = "Cubase is playing: automated parameters move by themselves, so these changes are not attributed to you; "
				                    "stop playback for a reliable check.";
			else if (!paramsOut["settled"].get<bool> ())
				paramsOut["note"] = "The values are still moving (a knob is being turned): check again when you stop.";
			else if (!automated.empty ())
				paramsOut["note"] = automated;
		}
	}
	else
		paramsOut = "no plug-in is watched for this pin: parameter changes are unknown, the audio is compared by capture";
	out["parameters"] = paramsOut;
	{ // the material and routing the comparison assumes unchanged (issue #64): a change there is not the sound's
		json other = json::array ();
		json routing = pinRouting (p.track);
		if (routing.value ("output", json ()) != p.routing.value ("output", json ()))
			other.push_back ("the output changed: " + p.routing.value ("output", json ()).dump () + " -> " + routing.value ("output", json ()).dump ());
		if (routing.value ("sends", json ()) != p.routing.value ("sends", json ()))
			other.push_back ("the sends changed (destination or on/off)");
		auto tmNow = timeMap ();
		if (pinPhrase (p.track, secs (p.from), secs (p.to), tmNow) != p.phrase)
			other.push_back ("the notes in the pinned range changed: the renders do not play the same phrase");
		if (!other.empty ())
			out["not_the_sound"] = {{"changes", other},
			                        {"note", "Besides the sound, these changed since the pin: a difference in the audio may come from them, not "
			                                 "from the sound. Pin again for a clean comparison."}};
	}
	if (action == "check")
	{
		bool settled = paramsOut.is_object () && paramsOut.value ("settled", false) && paramsOut.value ("count", 0) > 0;
		out["next"] = settled ? "The change has settled: watch_sound capture compares the sound with the pinned one."
		                      : "watch_sound capture renders the same range and compares (also when no parameter change is visible).";
		return out;
	}
	// capture: the same range and track again
	auto tm = timeMap ();
	auto r = renderMix ({{"tracks", json::array ({p.track})}, {"from", secs (p.from)}, {"to", secs (p.to)}}, tm, "wav");
	Audio::Buffer before = Audio::read (p.fileA), after = Audio::read (r.file);
	json anA = Audio::analyze (before), anB = Audio::analyze (after);
	json level = Audio::compareReference (after, anB, before, anA); // B against A at matched loudness
	json anB2 = anB;
	json raw = Audio::compare (before, anA, after, anB2);
	out["before"] = {{"file", p.fileA}, {"revision", p.revA}};
	out["after"] = {{"file", r.file}, {"revision", r.revision}};
	out["range"] = {{"from", tm.format (p.from)}, {"to", tm.format (p.to)}};
	out["loudness_change_lu"] = raw["loudness_lu"];
	out["level_matched"] = level.contains ("level_matched") ? level["level_matched"] : json (nullptr);
	out["null_test"] = {{"identical", raw.value ("identical", false)}, {"difference_db", raw["difference_db"]}};
	if (!p.baseline.empty ())
	{
		Listening::BaselineKey k = stateKey (tm, r.from, r.to, r.tracks);
		out["variation"] = judgeAgainst (p.baseline, anB, k);
	}
	json notes = json::array ();
	if (raw.value ("identical", false))
		notes.push_back ("The render is sample-identical to the pinned one: the sound did not change in this range.");
	else if (p.baseline.empty ())
		notes.push_back ("Small differences may be normal render variation: measure_render_variation on the pinned sound tells how much "
		                 "unchanged renders differ (pass its baseline to pin).");
	notes.push_back ("Compared at matched loudness: the louder render is not favoured. The pinned render stays available as before; "
	                 "nothing was reverted.");
	out["notes"] = notes;
	{
		std::lock_guard<std::mutex> l (gPinMutex);
		if (auto it = gPins.find (p.id); it != gPins.end ())
			it->second.captures.push_back ({{"file", r.file}, {"revision", r.revision}, {"at", nowIso ()}});
	}
	return out;
}

//------------------------------------------------------------------------
// Auditions of several takes (issue #51): level-matched, optionally blind, votes bound to the exact audio. Kept in
// ~/Library/Application Support/cubase-mcp/auditions.json, so a restart keeps them: every audition still waiting for
// the musician's pick (up to kKeepOpenAuditions) and the newest decided ones (kKeepAuditions in all). Their audio
// stays in the render cache as long as they are kept.
//------------------------------------------------------------------------
static constexpr size_t kKeepAuditions = 20;
static constexpr size_t kKeepOpenAuditions = 100;
static std::mutex gAuditionMutex;

static std::string auditionsPath ()
{
#ifdef _WIN32
	return (windowsData () / "auditions.json").string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/auditions.json";
#endif
}

/** drops the oldest decided auditions beyond kKeepAuditions, and the oldest open ones only beyond kKeepOpenAuditions:
 *  an audition the musician has not decided is work still waiting */
static std::vector<std::string> pruneAuditions (json& all)
{
	std::vector<std::string> droppedOpen;
	auto count = [&] (bool decided) {
		size_t n = 0;
		for (auto& a : all)
			n += a.contains ("choice") == decided;
		return n;
	};
	for (bool decided : {true, false})
	{
		const size_t keep = decided ? (count (false) >= kKeepAuditions ? 0 : kKeepAuditions - count (false)) : kKeepOpenAuditions;
		for (size_t n = count (decided); n > keep; --n)
			for (size_t i = 0; i < all.size (); ++i)
				if (all[i].contains ("choice") == decided)
				{
					if (!decided)
						droppedOpen.push_back (all[i].value ("id", ""));
					all.erase (all.begin () + (long)i);
					break;
				}
	}
	return droppedOpen;
}

/** the kept auditions; none when the file does not exist yet. A file that cannot be read is an error, never an empty
 *  list: an empty list would be saved over it and would let the render cache delete the takes it plays. */
static json loadAuditions ()
{
	std::error_code ec;
	if (!std::filesystem::exists (auditionsPath (), ec))
		return json::array ();
	std::ifstream in (auditionsPath ());
	json j = in ? json::parse (in, nullptr, false) : json ();
	if (!j.is_array ())
		throw std::runtime_error (auditionsPath () + " cannot be read, so the auditions in it are left as they are (and their "
		                          "takes stay in the render cache). Move the file away to start a new list.");
	return j;
}

/** the audio the kept auditions play; nullopt when the list cannot be read (then nothing may be pruned) */
static std::optional<std::set<std::string>> auditionFiles ()
{
	std::set<std::string> files;
	try
	{
		for (auto& a : loadAuditions ()) // read only: the file is replaced whole (rename), so no lock is needed
			for (auto& k : a.value ("takes", json::array ()))
				if (k.is_object () && k.contains ("file") && k["file"].is_string ())
					files.insert (k["file"].get<std::string> ());
	}
	catch (const std::exception&)
	{
		return std::nullopt;
	}
	return files;
}

static void saveAuditions (const json& list)
{
	std::error_code ec;
	std::filesystem::create_directories (std::filesystem::path (auditionsPath ()).parent_path (), ec);
	std::string tmp = auditionsPath () + ".tmp";
	{
		std::ofstream out (tmp);
		out << list.dump (1);
		if (!out)
			throw std::runtime_error ("cannot write " + auditionsPath ());
	}
	std::filesystem::rename (tmp, auditionsPath (), ec);
	if (ec)
		throw std::runtime_error ("cannot write " + auditionsPath () + ": " + ec.message ());
}

/** the companion's player writes a choice to audition-choices/<id>.json (it never writes auditions.json, so the two
 *  processes never overwrite each other); the next audition_takes call merges it into the record once */
static std::string auditionChoicesDir ()
{
#ifdef _WIN32
	return (windowsData () / "audition-choices").string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/audition-choices";
#endif
}

/** the neutral name of a take heard: 1 = A, 2 = B ... (the companion's player shows these) */
static std::string takeLetter (int k)
{
	return k >= 1 && k <= 26 ? std::string (1, (char)('A' + k - 1)) : std::to_string (k);
}

/** merges choice files into their records; true when a record changed. A choice is accepted only for the exact
 *  audio heard: the revision the player read must be the one prepared and still the file's current one. */
static bool mergeAuditionChoices (json& all)
{
	bool changed = false;
	{ // choices for auditions no longer kept: nothing can take them, so they go
		std::set<std::string> kept;
		for (auto& rec : all)
			kept.insert (rec.value ("id", std::string ()) + ".json");
		std::error_code ec;
		for (auto& e : std::filesystem::directory_iterator (auditionChoicesDir (), ec))
			if (e.path ().extension () == ".json" && !kept.count (e.path ().filename ().string ()))
			{
				std::error_code ignore;
				std::filesystem::remove (e.path (), ignore);
			}
	}
	for (auto& rec : all)
	{
		const std::string id = rec.value ("id", "");
		if (id.empty () || id.find ('/') != std::string::npos)
			continue;
		const std::string path = auditionChoicesDir () + "/" + id + ".json";
		json c;
		{
			std::ifstream in (path);
			if (!in)
				continue;
			c = json::parse (in, nullptr, false);
		}
		std::error_code ec;
		std::filesystem::remove (path, ec);
		if (rec.contains ("choice"))
			continue; // decided already: a second choice is not taken
		changed = true;
		const int n = (int)rec["order"].size ();
		const int k = c.is_object () && c.contains ("take") && c["take"].is_number_integer () ? c["take"].get<int> () : 0;
		std::string why;
		if (k < 1 || k > n)
			why = "the choice names no take of this audition";
		const json* t = why.empty () ? &rec["takes"][(size_t)rec["order"][(size_t)(k - 1)].get<int> ()] : nullptr;
		if (t && (!c.contains ("revision") || c["revision"] != (*t)["revision"]))
			why = "the player heard another render of take " + takeLetter (k) + " than the one prepared";
		else if (t && fileRevision ((*t)["file"].get<std::string> ()) != (*t)["revision"])
			why = "take " + takeLetter (k) + " was re-rendered or removed since the audition was prepared";
		if (!why.empty ())
		{
			rec["choice_refused"] = {{"take", k}, {"why", why + ": prepare a new audition"}, {"at", nowIso ()}};
			continue;
		}
		json ranking = json::array ({k});
		if (c.contains ("ranking") && c["ranking"].is_array ())
			for (auto& r : c["ranking"])
				if (r.is_number_integer () && r.get<int> () >= 1 && r.get<int> () <= n && std::find (ranking.begin (), ranking.end (), r) == ranking.end ())
					ranking.push_back (r);
		std::string notes = c.contains ("notes") && c["notes"].is_string () ? c["notes"].get<std::string> () : "";
		if (notes.size () > 2000)
			notes = utf8Prefix (notes, 2000);
		std::string by = c.contains ("by") && c["by"].is_string () ? utf8Prefix (c["by"].get<std::string> (), 80) : "companion";
		std::string at = c.contains ("at") && c["at"].is_string () ? utf8Prefix (c["at"].get<std::string> (), 40) : nowIso ();
		rec["choice"] = {{"take", k}, {"file", (*t)["file"]}, {"revision", (*t)["revision"]}, {"ranking", ranking}, {"notes", notes}, {"by", by}, {"at", at}};
		rec["votes"].push_back ({{"take", k}, {"file", (*t)["file"]}, {"revision", (*t)["revision"]}, {"feedback", notes}, {"client", by}, {"at", at}});
		rec["revealed"] = true; // the reveal comes with the choice
		rec.erase ("choice_refused");
	}
	return changed;
}

/** what the musician chose, in the words of the takes heard (letters), with what it was once revealed */
static json auditionChoiceOut (const json& rec)
{
	const json& c = rec["choice"];
	json ranking = json::array ();
	for (auto& r : c["ranking"])
		ranking.push_back (takeLetter (r.get<int> ()));
	const int k = c["take"].get<int> ();
	json out = {{"take", k}, {"letter", takeLetter (k)}, {"ranking", ranking}, {"by", c["by"]}, {"at", c["at"]}};
	if (!c.value ("notes", std::string ()).empty ())
		out["notes"] = c["notes"];
	const json& t = rec["takes"][(size_t)rec["order"][(size_t)(k - 1)].get<int> ()];
	out["label"] = t["label"], out["candidate"] = t["candidate"], out["revision"] = t["revision"];
	out["proposal_revision"] = t.value ("proposal_revision", json (nullptr));
	return out;
}

static json auditionTakes (const json& a)
{
	const std::string action = a.value ("action", "");
	std::lock_guard<std::mutex> l (gAuditionMutex);
	json all = loadAuditions ();
	if (mergeAuditionChoices (all))
		saveAuditions (all);
	auto find = [&] () -> json& {
		std::string id = a.value ("audition", "");
		for (auto& x : all)
			if (x.value ("id", "") == id)
				return x;
		throw std::runtime_error ("unknown audition '" + id + "' (auditions waiting for a pick are kept, decided ones the newest " + std::to_string (kKeepAuditions) + ")");
	};
	if (action == "prepare")
	{
		// another round of an earlier audition (the same takes and controls in another order), or controls added to new takes
		json takesIn = a.value ("takes", json ());
		std::vector<json> controlInfo; // per take: null, or {kind, of (take index), gain_db}
		const json* base = nullptr;
		if (a.contains ("round_of"))
		{
			if (a.contains ("takes") || a.contains ("controls"))
				throw std::runtime_error ("round_of repeats that audition's takes and controls in another order: leave out takes and controls");
			const std::string bid = a["round_of"].is_string () ? a["round_of"].get<std::string> () : "";
			for (auto& x : all)
				if (x.value ("id", "") == bid)
					base = &x;
			if (!base)
				throw std::runtime_error ("unknown audition '" + bid + "' for round_of (auditions waiting for a pick are kept, decided ones the newest " + std::to_string (kKeepAuditions) + ")");
			takesIn = json::array ();
			for (auto& t : (*base)["takes"])
			{
				takesIn.push_back ({{"file", t["file"]}, {"revision", t["revision"]}, {"label", t["label"]}, {"candidate", t["candidate"]},
				                    {"proposal_revision", t.value ("proposal_revision", json (nullptr))}});
				controlInfo.push_back (t.value ("control", json (nullptr)));
			}
		}
		if (!takesIn.is_array () || takesIn.size () < 2 || takesIn.size () > 8)
			throw std::runtime_error ("'takes' lists 2 to 8 renders (3 or more for an audition beyond A/B)");
		const bool blind = a.value ("blind", base ? (*base).value ("blind", true) : true),
		           match = a.value ("level_match", base ? (*base).value ("level_matched", true) : true),
		           anonymous = a.value ("anonymous", base ? (*base).value ("anonymous", false) : false);
		if (anonymous && !blind)
			throw std::runtime_error ("anonymous is a blind audition whose takes the assistant hears by handle: leave blind on");
		if (base && !blind)
			throw std::runtime_error ("a round of an audition is blind: its point is that the order is not known");
		if (!base)
			controlInfo.assign (takesIn.size (), json (nullptr));
		if (a.contains ("controls"))
		{ // issue: a control the listener should not prefer: an exact copy of a take, or a copy that differs only in level
			const json& cs = a["controls"];
			if (!cs.is_array () || cs.empty ())
				throw std::runtime_error ("controls is a list of {kind: copy or gain, of: the take's number in takes (1 = first), gain_db for gain}");
			if (takesIn.size () + cs.size () > 8)
				throw std::runtime_error ("takes and controls together are at most 8");
			if (!blind)
				throw std::runtime_error ("controls belong in a blind audition: a control the listener can see is no control");
			const size_t given = takesIn.size ();
			for (auto& c : cs)
			{
				const std::string kind = c.is_object () ? c.value ("kind", "") : "";
				const int of = c.is_object () && c.contains ("of") && c["of"].is_number_integer () ? c["of"].get<int> () : 0;
				if (kind != "copy" && kind != "gain")
					throw std::runtime_error ("a control's kind is copy (the identical audio) or gain (the same audio at another level)");
				if (of < 1 || of > (int)given)
					throw std::runtime_error ("a control's 'of' is the number of a take in takes, 1 to " + std::to_string (given));
				double g = 0;
				if (kind == "gain")
				{
					if (!c.contains ("gain_db") || !c["gain_db"].is_number ())
						throw std::runtime_error ("a gain control needs gain_db, -12 to -0.1 (only quieter, so nothing clips)");
					g = c["gain_db"].get<double> ();
					if (g < -12 || g > -0.1)
						throw std::runtime_error ("gain_db of a gain control is -12 to -0.1 (only quieter, so nothing clips)");
				}
				else if (c.contains ("gain_db"))
					throw std::runtime_error ("gain_db is for a gain control; a copy is the identical audio");
				const json& src = takesIn[(size_t)(of - 1)];
				const std::string srcFile = cachedRender (src.is_object () ? src.value ("file", json ()) : src, "take");
				if (src.is_object () && src.contains ("revision") && src["revision"] != fileRevision (srcFile))
					throw std::runtime_error ("take " + std::to_string (of) + " was replaced since it was named: render it again");
				namespace fs = std::filesystem;
				std::error_code ec;
				fs::create_directories (renderCache (), ec);
				const fs::path tmp = renderCache () / ("control-" + hex64 (fnv64 (srcFile + nowIso () + std::to_string (rand ()))).substr (0, 10) + ".wav");
				if (kind == "copy")
				{
					fs::copy_file (srcFile, tmp, fs::copy_options::overwrite_existing, ec);
					if (ec)
						throw std::runtime_error ("could not copy take " + std::to_string (of) + " for a control: " + ec.message ());
				}
				else
					Audio::writeFloatWav (tmp.string (), Audio::withGain (Audio::read (srcFile), g));
				const std::string file = moveToRenderCache (tmp.string ());
				if (file == tmp.string ())
				{
					fs::remove (tmp, ec);
					throw std::runtime_error ("could not put a control into the render cache");
				}
				const std::string rev = fileRevision (file);
				json m = renderMeta (srcFile);
				if (m.is_object ())
				{
					m["revision"] = rev;
					std::ofstream (file + ".json") << m.dump ();
				}
				const std::string srcLabel = src.is_object () && src.contains ("label") && src["label"].is_string ()           ? src["label"].get<std::string> ()
				                             : src.is_object () && src.contains ("candidate") && src["candidate"].is_string () ? src["candidate"].get<std::string> ()
				                                                                                                               : fs::path (srcFile).filename ().string ();
				takesIn.push_back ({{"file", file}, {"revision", rev}, {"label", "control (" + kind + ") of " + srcLabel},
				                    {"candidate", src.is_object () ? src.value ("candidate", json (nullptr)) : json (nullptr)},
				                    {"proposal_revision", src.is_object () ? src.value ("proposal_revision", json (nullptr)) : json (nullptr)}});
				json ci = {{"kind", kind}, {"of", of - 1}};
				if (kind == "gain")
					ci["gain_db"] = g;
				controlInfo.push_back (ci);
			}
		}
		json takes = json::array ();
		std::vector<Listening::Take> lt;
		std::set<std::string> seen;
		json ranges = json::array ();
		for (size_t i = 0; i < takesIn.size (); ++i)
		{
			const json& t = takesIn[i];
			json f = t.is_object () ? t.value ("file", json ()) : t;
			std::string file = cachedRender (f, "take");
			if (!seen.insert (file).second)
				throw std::runtime_error ("take '" + file + "' is listed twice");
			std::string rev = fileRevision (file);
			if (t.is_object () && t.contains ("revision") && t["revision"] != rev)
				throw std::runtime_error ("take '" + file + "' was replaced: revision " + t["revision"].dump () + " was asked for, it is now " + rev);
			Audio::Buffer b = Audio::read (file);
			json an = Audio::analyze (b);
			std::string label = t.is_object () && t.contains ("label") && t["label"].is_string ()           ? t["label"].get<std::string> ()
			                    : t.is_object () && t.contains ("candidate") && t["candidate"].is_string () ? t["candidate"].get<std::string> ()
			                                                                                                : std::filesystem::path (file).filename ().string ();
			Listening::Take x;
			x.label = blind ? "take " + takeLetter ((int)i + 1) : label; // renamed below to the letter heard
			if (an["loudness"]["integrated_lufs"].is_number () && !an.value ("silent", false))
				x.lufs = an["loudness"]["integrated_lufs"].get<double> ();
			if (an["level"]["true_peak_dbtp"].is_number ())
				x.truePeak = an["level"]["true_peak_dbtp"].get<double> ();
			x.seconds = b.seconds (), x.sampleRate = b.sampleRate, x.channels = (int)b.channels.size ();
			lt.push_back (x);
			json m = renderMeta (file);
			bool metaOk = m.is_object () && m.value ("revision", "") == rev;
			ranges.push_back (metaOk ? json ({m["project"].is_object () ? m["project"].value ("id", "") : "", m["from_s"], m["to_s"], m["tracks"]}) : json ());
			json propRev = t.is_object () && t.contains ("proposal_revision") ? t["proposal_revision"] : json (nullptr);
			if (!propRev.is_null () && (!propRev.is_string () || !t.contains ("candidate")))
				throw std::runtime_error ("take " + std::to_string (i + 1) + ": proposal_revision is the revision create_variations gave "
				                          "with the candidate, so it needs 'candidate' too");
			takes.push_back ({{"label", label},
			                  {"candidate", t.is_object () && t.contains ("candidate") ? t["candidate"] : json (nullptr)},
			                  {"proposal_revision", propRev},
			                  {"file", file},
			                  {"revision", rev},
			                  {"metrics", {{"integrated_lufs", an["loudness"]["integrated_lufs"]},
			                               {"true_peak_dbtp", an["level"]["true_peak_dbtp"]},
			                               {"length_s", an["length_s"]},
			                               {"silent", an["silent"]}}}});
		}
		std::random_device rd;
		uint64_t seed = ((uint64_t)rd () << 32) ^ rd ();
		for (size_t i = 0; i < takes.size (); ++i)
			if (!controlInfo[i].is_null ())
				takes[i]["control"] = controlInfo[i];
		std::vector<int> order = blind ? Listening::shuffle (takes.size (), seed) : Listening::shuffle (0, 0);
		if (base)
			order = Listening::reorder ((*base)["order"].get<std::vector<int>> (), seed);
		if (!blind)
			for (size_t i = 0; i < takes.size (); ++i)
				order.push_back ((int)i);
		// level matching and compatibility in the order heard (blind: the notes name letters, not takes)
		std::vector<Listening::Take> heard;
		for (size_t k = 0; k < order.size (); ++k)
		{
			heard.push_back (lt[(size_t)order[k]]);
			if (blind)
				heard.back ().label = "take " + takeLetter ((int)k + 1);
		}
		auto matching = Listening::matchLevels (heard, match);
		auto notes = Listening::compatibility (heard);
		bool sameRange = true;
		for (auto& r : ranges)
			sameRange = sameRange && !r.is_null () && r == ranges[0];
		if (!sameRange)
			notes.push_back ("The takes are not known to be renders of the same project, range and tracks: they are compared as given.");
		json heardList = json::array ();
		const std::string audId = "aud_" + hex64 (fnv64 (std::to_string (seed) + nowIso ())).substr (0, 10);
		for (size_t k = 0; k < order.size (); ++k)
		{
			json& t = takes[(size_t)order[k]];
			if (anonymous)
			{ // issue #76: only the letter and a handle; file, revision, gain and metrics stay in the record (the companion reads them)
				heardList.push_back ({{"take", k + 1}, {"letter", takeLetter ((int)k + 1)}});
				continue;
			}
			json h = {{"take", k + 1}, {"letter", takeLetter ((int)k + 1)}, {"file", t["file"]}, {"revision", t["revision"]}, {"gain_db", matching.gainDb[k]}};
			if (!blind)
				h["label"] = t["label"], h["candidate"] = t["candidate"], h["metrics"] = t["metrics"],
				h["proposal_revision"] = t.value ("proposal_revision", json (nullptr));
			heardList.push_back (h);
		}
		json rec = {{"id", audId},
		            {"created", nowIso ()},
		            {"client", tClient},
		            {"blind", blind},
		            {"anonymous", anonymous},
		            {"level_matched", match},
		            {"revealed", !blind},
		            {"takes", takes},
		            {"order", order},
		            {"gain_db", matching.gainDb},
		            {"level_note", matching.note},
		            {"notes", notes},
		            {"votes", json::array ()}};
		{ // rounds of one audition share a group; a first audition is its own group
			const std::string group = base ? (*base).value ("group", (*base)["id"].get<std::string> ()) : audId;
			int round = 1;
			for (auto& x : all)
				round += x.value ("group", x.value ("id", std::string ())) == group;
			rec["group"] = group, rec["round"] = base ? round : 1;
		}
		if (sameRange && !ranges.empty ())
		{ // the passage every take renders (issue #51): project, tracks and range, shown in the companion too
			json m = renderMeta (takes[0]["file"].get<std::string> ());
			rec["passage"] = {{"project", m.value ("project", json ())}, {"tracks", m.value ("tracks", json ())}, {"from", m.value ("from", json ())},
			                  {"to", m.value ("to", json ())}, {"from_s", m.value ("from_s", json ())}, {"to_s", m.value ("to_s", json ())}};
		}
		all.push_back (rec);
		const auto droppedOpen = pruneAuditions (all);
		saveAuditions (all);
		json out = {{"audition", rec["id"]}, {"blind", blind}, {"takes", heardList}, {"level_match", matching.note}, {"notes", notes}};
		if (!droppedOpen.empty ())
			out["dropped_open"] = droppedOpen,
			out["dropped_note"] = "More than " + std::to_string (kKeepOpenAuditions) + " auditions were waiting for a pick: the oldest "
			                      "of them were dropped (their takes may now leave the render cache).";
		size_t nControls = 0;
		for (auto& c : controlInfo)
			nControls += !c.is_null ();
		if (base)
			out["round"] = rec["round"], out["round_of"] = rec["group"],
			out["round_note"] = "The same takes in another order: no take is where it was before. Judge it fresh, without the earlier "
			                    "pass; after the musician's pick, reveal compares the rounds (a preference that follows the place is unstable).";
		if (nControls)
			out["controls"] = nControls,
			out["controls_note"] = std::to_string (nControls) + " of the takes are controls (an identical copy, or a copy that differs only in "
			                       "level, which level matching plays at the same level as its source). Which ones stays hidden until the reveal. "
			                       "A preference between a control and its source, or a difference described between them, means the run cannot "
			                       "tell versions apart.";
		if (anonymous)
		{
			out["anonymous"] = true;
			out["level_match"] = match ? "level matched: each take plays at the gain the companion uses (not shown, it would tell the takes apart)"
			                           : "not level matched (level_match off): each take plays as rendered";
			out["hear"] = "preview_audio with audition: " + audId + " and take: 1 to " + std::to_string (order.size ()) +
			              " (or the letter) plays a take as the musician hears it, at its matched level, with media: true as usual. "
			              "Nothing names the source of a take until the musician's pick reveals it.";
		}
		if (rec.contains ("passage"))
			out["passage"] = rec["passage"];
		out["how"] = std::string ("Play the takes looped over the same passage on one clock, each at its gain_db (never above 0 dB, so nothing clips that "
		                          "did not), and switch at the current position. ") +
		             (blind ? "Blind: names, metrics and file order stay hidden until reveal (file names carry render times: a player "
		                      "shows only the numbers). "
		                    : "") +
		             "The companion's blind comparison window plays it (takes 1, 2, 3 ... as A, B, C ...) and saves the musician's pick; "
		             "status then shows the choice. vote records a choice against the exact audio heard; " +
		             (blind ? std::string ("reveal shows what each take was, after the musician's pick in the companion. ") : std::string ()) + "Nothing in the project changes.";
		if (anonymous)
			out["how"] = "The companion's blind comparison window plays the takes looped on one clock at their matched levels and saves the musician's "
			             "pick; only that pick reveals what each take is. vote records the assistant's impression against the exact audio, "
			             "without revealing. Nothing in the project changes.";
		return out;
	}
	if (action == "vote")
	{
		json& rec = find ();
		int k = a.contains ("take") && a["take"].is_number_integer () ? a["take"].get<int> () : 0;
		if (k < 1 || k > (int)rec["order"].size ())
			throw std::runtime_error ("'take' is the number heard, 1 to " + std::to_string (rec["order"].size ()));
		json& t = rec["takes"][(size_t)rec["order"][(size_t)(k - 1)].get<int> ()];
		std::string now = fileRevision (t["file"].get<std::string> ());
		const bool hide = rec.value ("anonymous", false) && !rec.value ("revealed", false);
		if (now != t["revision"])
			throw std::runtime_error ("take " + std::to_string (k) + " was re-rendered or removed since this audition was prepared" +
			                          (hide ? std::string () : " (revision " + t["revision"].get<std::string> () + ", now " + (now.empty () ? std::string ("missing") : now) + ")") +
			                          ": a vote would not match what was heard. Prepare a new audition.");
		std::string fb = a.value ("feedback", std::string ());
		if (fb.size () > 2000)
			fb = utf8Prefix (fb, 2000);
		rec["votes"].push_back ({{"take", k}, {"file", t["file"]}, {"revision", t["revision"]}, {"feedback", fb}, {"client", tClient}, {"at", nowIso ()}});
		saveAuditions (all);
		json out = {{"audition", rec["id"]}, {"recorded", {{"take", k}, {"revision", t["revision"]}}}};
		if (rec.value ("anonymous", false) && !rec.value ("revealed", false))
			out["recorded"].erase ("revision"); // issue #76: pinned in the record, not shown
		if (!rec.value ("revealed", false))
			out["note"] = "Recorded against the audio of take " + std::to_string (k) + "; what it is stays hidden until the musician picks in "
			              "the companion (a vote does not reveal).";
		return out;
	}
	if (action == "list")
	{
		json list = json::array ();
		for (auto it = all.rbegin (); it != all.rend (); ++it)
		{
			const json& rec = *it;
			json e = {{"audition", rec["id"]}, {"created", rec["created"]}, {"takes", rec["order"].size ()}, {"blind", rec["blind"]},
			          {"revealed", rec.value ("revealed", false)}, {"votes", rec["votes"].size ()}};
			e["chosen"] = rec.contains ("choice") ? json (takeLetter (rec["choice"]["take"].get<int> ())) : json (nullptr);
			if (rec.contains ("choice_refused"))
				e["choice_refused"] = rec["choice_refused"]["why"];
			list.push_back (e);
		}
		return {{"auditions", list},
		        {"note", "Newest first. Auditions waiting for a pick are kept, decided ones the newest " + std::to_string (kKeepAuditions) + ". status <id> shows one; names stay hidden until a choice."}};
	}
	if (action == "reveal" || action == "status")
	{
		json& rec = find ();
		const std::string group = rec.value ("group", rec["id"].get<std::string> ());
		bool groupChose = rec.contains ("choice");
		std::vector<const json*> rounds;
		for (auto& x : all)
			if (x.value ("group", x.value ("id", std::string ())) == group)
				rounds.push_back (&x), groupChose = groupChose || x.contains ("choice");
		std::sort (rounds.begin (), rounds.end (), [] (const json* p, const json* q) { return p->value ("round", 1) < q->value ("round", 1); });
		if (action == "reveal" && !rec.value ("revealed", false) && rec.value ("blind", true) && !groupChose)
			throw std::runtime_error ("audition " + rec["id"].get<std::string> () +
			                          " is blind and the musician has not picked yet: the reveal comes after the choice in the companion "
			                          "(blind comparison window), so it cannot sway it. Votes are recorded but do not reveal; status shows the state "
			                          "without revealing.");
		if (action == "reveal" && !rec.value ("revealed", false))
		{
			rec["revealed"] = true;
			saveAuditions (all);
		}
		const bool open = rec.value ("revealed", false);
		json list = json::array ();
		for (size_t k = 0; k < rec["order"].size (); ++k)
		{
			const json& t = rec["takes"][(size_t)rec["order"][k].get<int> ()];
			std::string now = fileRevision (t["file"].get<std::string> ());
			json h = {{"take", k + 1}, {"letter", takeLetter ((int)k + 1)}, {"gain_db", rec["gain_db"][k]}, {"current", now == t["revision"]}};
			if (rec.value ("anonymous", false) && !open)
				h.erase ("gain_db"); // issue #76: the gain tells the takes apart
			if (open)
			{
				h["label"] = t["label"], h["candidate"] = t["candidate"], h["file"] = t["file"], h["revision"] = t["revision"], h["metrics"] = t["metrics"],
				h["proposal_revision"] = t.value ("proposal_revision", json (nullptr));
				if (t.contains ("control"))
				{
					json c = {{"kind", t["control"]["kind"]}};
					for (size_t j = 0; j < rec["order"].size (); ++j)
						if (rec["order"][j] == t["control"]["of"])
							c["of_take"] = j + 1;
					if (t["control"].contains ("gain_db"))
						c["gain_db"] = t["control"]["gain_db"];
					h["control"] = c;
				}
			}
			int votes = 0, outdated = 0;
			for (auto& v : rec["votes"])
				if (v["take"] == (int)k + 1)
					++votes, outdated += v["revision"] != json (now);
			h["votes"] = votes;
			if (outdated)
				h["outdated_votes"] = outdated;
			list.push_back (h);
		}
		json out = {{"audition", rec["id"]}, {"blind", rec["blind"]}, {"revealed", open}, {"takes", list}, {"level_match", rec["level_note"]}, {"notes", rec["notes"]}};
		size_t nControls = 0;
		for (auto& t : rec["takes"])
			nControls += t.contains ("control");
		if (nControls && !open)
			out["controls"] = nControls;
		if (rounds.size () > 1 || rec.value ("round", 1) > 1)
			out["round"] = rec.value ("round", 1), out["rounds"] = rounds.size ();
		if (open)
		{
			out["votes"] = rec["votes"];
			if (nControls)
			{ // each control against its source: votes on each (a vote for one of two identical takes carries no information)
				json checks = json::array ();
				for (size_t k = 0; k < rec["order"].size (); ++k)
				{
					const json& t = rec["takes"][(size_t)rec["order"][k].get<int> ()];
					if (!t.contains ("control"))
						continue;
					int src = 0, vc = 0, vs = 0;
					for (size_t j = 0; j < rec["order"].size (); ++j)
						if (rec["order"][j] == t["control"]["of"])
							src = (int)j + 1;
					for (auto& v : rec["votes"])
						vc += v["take"] == (int)k + 1, vs += v["take"] == src;
					checks.push_back ({{"control", k + 1}, {"of_take", src}, {"kind", t["control"]["kind"]}, {"votes_control", vc}, {"votes_source", vs},
					                   {"verdict", vc == vs ? "no_preference" : "split"}});
				}
				out["control_checks"] = checks;
				out["control_note"] = "split: the votes fell on one of two takes that are the same music. Read the feedback: if it describes a "
				                      "difference between them, the run cannot tell versions apart and its verdict is discarded.";
			}
			if (rounds.size () > 1)
			{ // per voter: the take preferred in each round, by source (a control counts for what it copies)
				std::map<std::string, std::vector<int>> pref;
				for (size_t r = 0; r < rounds.size (); ++r)
				{
					const json& x = *rounds[r];
					std::vector<int> controlOf;
					for (auto& t : x["takes"])
						controlOf.push_back (t.contains ("control") ? t["control"]["of"].get<int> () : -1);
					std::map<std::string, std::vector<int>> voted;
					for (auto& v : x["votes"])
					{
						int k = v.value ("take", 0);
						if (k >= 1 && k <= (int)x["order"].size ())
							voted[v.value ("client", std::string ("?"))].push_back (x["order"][(size_t)(k - 1)].get<int> ());
					}
					for (auto& [who, takes] : voted)
					{
						auto& p = pref[who];
						p.resize (rounds.size (), -1);
						p[r] = Listening::preferredSource (takes, controlOf);
					}
				}
				json byVoter = json::array ();
				for (auto& [who, p] : pref)
				{
					json labels = json::array ();
					for (int s : p)
						labels.push_back (s >= 0 ? rec["takes"][(size_t)s]["label"] : json (nullptr));
					byVoter.push_back ({{"by", who}, {"preferred", labels}, {"verdict", Listening::roundsVerdict (p)}});
				}
				json ids = json::array ();
				for (auto* x : rounds)
					ids.push_back ((*x)["id"]);
				out["rounds_compared"] = {{"auditions", ids}, {"by_voter", byVoter},
				                          {"note", "stable: the same take preferred in every round with a clear preference; unstable: the preference "
				                                   "followed the order; too_few: fewer than two rounds with a clear preference (null: no vote or a tie)."}};
			}
		}
		if (rec.contains ("choice_refused"))
			out["choice_refused"] = rec["choice_refused"];
		if (rec.contains ("choice"))
		{
			json c = auditionChoiceOut (rec);
			out["choice"] = c;
			std::string what = "The musician chose take " + std::to_string (c["take"].get<int> ()) + " (" + c["letter"].get<std::string> () + ") in " +
			                   (c["by"] == "companion" || c["by"].get<std::string> ().find ("ompanion") != std::string::npos ? "the companion's player" : c["by"].get<std::string> ()) +
			                   ": \"" + c["label"].get<std::string> () + "\"" + (rec.value ("blind", true) ? ", revealed only after the choice" : "") + ". ";
			std::string keepRev = c.value ("proposal_revision", json (nullptr)).is_string ()
			                          ? "revision: " + c["proposal_revision"].get<std::string> ()
			                          : std::string ("the revision of its proposal");
			out["next"] = what + (c["candidate"].is_string ()
			                          ? "To keep it: create_variations with apply: " + c["candidate"].get<std::string> () + " and " + keepRev +
			                                " (refused if the part changed since)."
			                          : "It is not a create_variations candidate: if it is the original, keeping it needs nothing (auditioning changed "
			                            "nothing); otherwise make the change it was rendered from.");
		}
		else
			out["next"] = open ? "To keep a take that is a create_variations candidate: create_variations with apply: <candidate> and its revision. "
			                     "Keeping the original needs nothing: auditioning changed nothing."
			                   : "Waiting for a choice: the musician picks in the companion (blind comparison window); only that pick reveals what "
			                     "each take is. A take the musician names to you can be recorded with vote (it does not reveal).";
		return out;
	}
	throw std::runtime_error ("action is prepare, vote, reveal, status or list");
}

/** A reference the musician selected in the companion for one project (issue #77): references.json, written only by
 *  the companion; an entry removed there is revoked. Its path never leaves the extension. */
static std::string referencesPath ()
{
#ifdef _WIN32
	return (windowsData () / "references.json").string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/references.json";
#endif
}

static json referencePreview (const json& a)
{
	for (const char* k : {"file", "audition", "take", "segment", "revision"})
		if (a.contains (k))
			throw std::runtime_error (std::string ("reference is a source of its own: leave out ") + k);
	if (a.contains ("from_bar") || a.contains ("to_bar"))
		throw std::runtime_error ("a reference is an external recording: it has no project bars. Give offset_s and length_s in its own seconds.");
	const std::string id = a["reference"].is_string () ? a["reference"].get<std::string> () : "";
	json entry;
	{
		std::ifstream in (referencesPath ());
		json all = in ? json::parse (in, nullptr, false) : json ();
		if (all.is_object () && all["references"].is_array ())
			for (auto& r : all["references"])
				if (r.is_object () && r.value ("id", "") == id && !r.value ("revoked", false))
					entry = r;
	}
	if (!entry.is_object () || !entry["path"].is_string ())
		throw std::runtime_error ("unknown reference '" + id + "': it was never selected or the musician revoked it (companion, Settings > References). "
		                          "Nothing was sent.");
	std::string open, openName;
	try
	{
		json pb = P::projectBrief ();
		if (pb.value ("open", json ()) == true)
			open = pb.value ("id", ""), openName = pb.value ("name", "");
	}
	catch (const std::exception&)
	{
	}
	const json proj = entry.value ("project", json ());
	if (!proj.is_object () || open.empty () || proj.value ("id", "") != open)
		throw std::runtime_error ("reference '" + id + "' was selected for the project '" + (proj.is_object () ? proj.value ("name", std::string ("?")) : std::string ("?")) +
		                          "', " + (open.empty () ? std::string ("and no project is open") : "not for the open one") +
		                          ": the musician selects it again for this project in the companion. Nothing was sent.");
	const std::string path = entry["path"];
	if (fileRevision (path) != entry.value ("revision", ""))
		throw std::runtime_error ("reference '" + id + "' was replaced or removed since the musician selected it: it is not the recording they "
		                          "approved. They select it again in the companion. Nothing was sent.");
	json b = a;
	b.erase ("reference");
	b["file"] = path;
	json out;
	try
	{
		out = previewAudioCore (b, 0.0, true);
	}
	catch (const std::exception& e)
	{
		std::string m = e.what ();
		for (size_t p; (p = m.find (path)) != std::string::npos;)
			m.replace (p, path.size (), "the reference");
		throw std::runtime_error (m);
	}
	json res = {{"reference", id}, {"label", entry.value ("label", std::string ())}, {"project", {{"id", open}, {"name", openName}}}};
	for (auto& [key, v] : out.items ())
		if (key != "file" && key != "revision" && key != "project" && key != "scope" && key != "bars")
			res[key] = v;
	res["scope"] = "an external recording the musician approved; times are seconds of the recording, no project bars";
	return res;
}

/** preview_audio of an audition's take (issue #76): the file and revision pinned at prepare, the matched gain applied
 *  once; while the audition is hidden nothing in the answer or an error names the source (file, revision, gain). */
static json auditionPreview (const json& a)
{
	if (a.contains ("file") || a.contains ("revision"))
		throw std::runtime_error ("give audition and take, or file: an audition's take is pinned to the render prepared");
	std::string file, rev, letter;
	double gain = 0;
	bool hide = false;
	int k = 0;
	std::string audId = a["audition"].is_string () ? a["audition"].get<std::string> () : "";
	{
		std::lock_guard<std::mutex> l (gAuditionMutex);
		json all = loadAuditions ();
		if (mergeAuditionChoices (all))
			saveAuditions (all);
		const json* rec = nullptr;
		for (auto& x : all)
			if (x.value ("id", "") == audId)
				rec = &x;
		if (!rec)
			throw std::runtime_error ("unknown audition '" + audId + "' (auditions waiting for a pick are kept, decided ones the newest " + std::to_string (kKeepAuditions) + "): nothing was sent");
		const int n = (int)(*rec)["order"].size ();
		const json& tk = a.value ("take", json ());
		if (tk.is_number_integer ())
			k = tk.get<int> ();
		else if (tk.is_string ())
			for (int i = 1; i <= n; ++i)
				if (takeLetter (i) == tk.get<std::string> ())
					k = i;
		if (k < 1 || k > n)
			throw std::runtime_error ("take is the number (1 to " + std::to_string (n) + ") or letter (A to " + takeLetter (n) + ") heard");
		const json& t = (*rec)["takes"][(size_t)(*rec)["order"][(size_t)(k - 1)].get<int> ()];
		file = t["file"], rev = t["revision"], letter = takeLetter (k);
		gain = (*rec)["gain_db"][(size_t)(k - 1)].get<double> ();
		hide = (*rec).value ("blind", true) && !(*rec).value ("revealed", false);
	}
	if (fileRevision (file) != rev)
		throw std::runtime_error ("take " + letter + " was re-rendered or removed since the audition was prepared: it is no longer the audio "
		                          "the musician hears. Prepare a new audition. Nothing was sent.");
	json b = a;
	b.erase ("audition"), b.erase ("take");
	b["file"] = file, b["revision"] = rev;
	json out;
	try
	{
		out = previewAudioCore (b, gain);
	}
	catch (const std::exception& e)
	{ // the core's errors may name the file: not while the audition is hidden
		std::string m = e.what ();
		for (size_t p; hide && (p = m.find (file)) != std::string::npos;)
			m.replace (p, file.size (), "take " + letter);
		throw std::runtime_error (m);
	}
	json res = {{"audition", audId}, {"take", k}, {"letter", letter}};
	for (auto& [key, v] : out.items ())
		if (!hide || (key != "file" && key != "revision"))
			res[key] = v;
	res["level"] = gain != 0.0 ? "played at its matched level, as in the companion" : "played as rendered";
	if (!hide)
		res["gain_db"] = gain;
	return res;
}

//------------------------------------------------------------------------
// Tool table
//------------------------------------------------------------------------
//------------------------------------------------------------------------
// Musical analysis of MIDI tracks (issues #16, #17): notes in beats for music_analysis.cpp
//------------------------------------------------------------------------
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

static json analyzeHarmony (const json& a)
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
static json findTrack (const json& ref, const P::TimeMap& tm)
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
static std::vector<Music::Hit> trackHits (const json& trackRef, const json& a, const char* fromKey, const char* toKey,
                                          const P::TimeMap& tm, std::string* kind, std::vector<std::string>* noteIds = nullptr,
                                          int* mutedLeftOut = nullptr)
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

static double offsetMs (double pos, double off, const P::TimeMap& tm)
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
/** The harmony a revoice reads (issue #53): estimates per chord onset of the part, with the other pitched MIDI tracks
 *  (the parts scope of #48) or from the part alone, and what the chord track says. */
struct Harmony
{
	std::vector<Variations::Reading> context, part, authored;
	json report;
};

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
static json arrangerReading ()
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
static std::string seconds (double s);

static json renderArrangerChain (const json& a)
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
	fs::remove (r.file, ec); // the linear render was only the material
	fs::remove (r.file + ".json", ec);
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
	std::ofstream (file + ".json") << meta.dump ();
	json res = {{"file", file}, {"revision", revision}, {"format", "WAV"}, {"length_s", round3 (out.seconds ())}, {"sample_rate", sr},
	            {"project_sample_rate", r.projectRate ? json (r.projectRate) : json (nullptr)}, {"host_sample_rate", r.hostRate},
	            {"resampled", r.hostRate != r.exportRate}, {"arranger_chain", (*chain)["name"]}, {"timeline", timeline},
	            {"note", "assembled from one render of the sections in play order with the repeats; jumps are hard cuts, so "
	                     "tails that would ring over a jump (reverb, delay) end there: a preview of the form, not of the real-time "
	                     "transition. preview_audio takes 'segment' (a timeline number) to hear one piece, e.g. the second A."}};
	if (!r.tracks.is_null ())
		res["tracks"] = r.tracks;
	return res;
}

/** write_arranger_chain (issue #69): resolve and check everything, write through P::writeArrangerChain, read back */
/** Follow Chord Track (issue #67): names of Cubase's modes (its numbers 0..6) and of the single voices */
static const char* const kFollowModes[] = {"off", "chords", "scales", "root_notes", "chords_and_scales", "voicings", "single_voice"};
static const char* const kFollowVoices[] = {"soprano", "alto", "tenor", "bass"};

static json followJson (const json& r)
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
	if (a.value ("dry_run", false))
		return {{"dry_run", true}, {"tracks", plan}};

	json done = json::array (), previous = json::array ();
	int steps = 0;
	bool verified = true;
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
		auto pitches = [&] {
			std::map<std::string, int> m;
			for (auto& p : checked (P::getNotes ({{"track", w.id}}, timeMap ())).value ("parts", json::array ()))
				for (auto& n : p.value ("notes", json::array ()))
					m[n.value ("id", "")] = n.value ("pitch", 0);
			return m;
		};
		auto before = pitches ();
		const int prevMode = w.now.value ("mode", 0);
		const auto key = std::make_pair (project, w.id);
		auto ref = references.find (key);
		const bool regular = prevMode > 0 && prevMode < 5 && w.mode > 0 && w.mode < 5;
		const bool valid = regular && ref != references.end () && ref->second.mode == prevMode && ref->second.last == before;
		Pitches original = valid ? ref->second.original : before;
		int resetSteps = 0;
		if (regular && (w.mode == 2 || prevMode == 2))
		{
			if (!valid)
				throw std::runtime_error ("no unchanged follow reference for this scale switch; revert the previous follow change first");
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
		verified = verified && ok;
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
	json out = {{"tracks", done}, {"undo_steps", steps}, {"verified", verified}};
	if (!previous.empty ())
		out["previous"] = previous;
	out["note"] = "The follow setting itself is not in Cubase's undo history: undo takes back the transposition when a track "
	              "started following, and the recovery switches the setting back.";
	return out;
}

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

static json createVariations (const json& a)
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
	json got = P::getNotes ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}, {"_exact", true}}, tm);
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
	revSrc += words.dump ();
	bool lyricsMatch = true;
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
		json g = P::getNotes ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}, {"_exact", true}}, tm);
		for (auto& gp : g.value ("parts", json::array ()))
			if (gp.value ("id", "") == part["id"])
				for (auto& n : gp.value ("notes", json::array ()))
					now.push_back ({n.value ("id", ""), n.value ("pitch", 60), n.value ("beat_exact", 0.0) - b0, n.value ("length", 1.0), n.value ("velocity", 100),
					                n.value ("channel", 1)});
		lyricsMatch = lyrics (g) == words;
		return now;
	};
	// one undo step: the candidate replaces the part's notes, written into this part by its id (never found by position)
	auto writeInto = [&] (const std::vector<V::Note>& ns) {
		// Velocity edits leave Cubase's separate lyric events and note attributes intact.
		if (!words.empty ())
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
					throw std::runtime_error ("this variation needs lyric remapping; no notes were changed");
				if (i->second.velocity != n.velocity)
					changes.push_back ({{"id", n.id}, {"velocity", n.velocity}});
				ids.push_back (n.id);
				originals.erase (i);
			}
			if (!originals.empty ())
				throw std::runtime_error ("this variation would remove sung notes; no notes were changed");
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
		bool verified = V::canonical (readPart ()) == V::canonical (pick.cand.notes) && lyricsMatch;
		json out = {{"applied", want}, {"label", pick.label}, {"part", part["id"]}, {"notes", pick.cand.notes.size ()},
		            {"verified", verified}, {"controllers", "unchanged"}, {"undo_steps", r.value ("undo_steps", 1)}, {"note_ids_changed", words.empty ()}};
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
					pv["sounding_as_proposed"] = V::canonical (readPart ()) == V::canonical (m->cand.notes) && lyricsMatch;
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
					bool back = V::canonical (readPart ()) == V::canonical (src) && lyricsMatch;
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
						bool back = V::canonical (readPart ()) == V::canonical (src) && lyricsMatch;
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
		out["next"] = left == 0 ? "Nothing was changed: each candidate was written, rendered and undone. Listen to the files; apply: <id> with revision " +
		                              revision + " keeps one (one undo step). Note ids of the part may be new after the undo."
		                        : "A preview could not be undone safely; see restored. The part holds its original notes.";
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
// Sound audition (issue #55): a phrase played by a few presets, each on a preview track of its own; the source
// instrument is never touched
//------------------------------------------------------------------------
struct SoundAudition
{
	std::string project, source;
	struct Preview
	{
		std::string track, preset, notes; // notes: what was written (a changed preview is the user's and is kept)
		std::string state;                // name and channel settings: renamed or mixed, it is the user's too
	};
	std::vector<Preview> previews;
};
static std::map<std::string, SoundAudition> gSoundAuditions;

/** A preview's name and its channel settings (fader, pan, mute, output), to see whether the user changed them */
static std::string previewState (const std::string& track)
{
	json st;
	try
	{
		for (auto& c : P::getMixer ({{"track", track}}).value ("channels", json::array ()))
			if (c.value ("id", "") == track)
				for (const char* k : {"track", "name", "volume_db", "pan", "mute", "output"})
					if (c.contains (k))
						st[k] = c[k];
	}
	catch (const std::exception&)
	{
	}
	return st.dump ();
}
static std::mutex gSoundAuditionMutex;
static int gSoundAuditionSeq = 0;

/** the notes of a track in [from, to) as text, to tell whether the user changed a preview */
static std::string previewNotes (const std::string& track, const json& from, const json& to, const P::TimeMap& tm)
{
	json got = P::getNotes ({{"track", track}, {"from", from}, {"to", to}}, tm);
	std::string out;
	for (auto& p : got.value ("parts", json::array ()))
		for (auto& n : p.value ("notes", json::array ()))
			out += n.value ("pos", "") + ":" + std::to_string (n.value ("pitch", 0)) + ":" + std::to_string (n.value ("velocity", 0)) + ":" +
			       std::to_string (n.value ("length", 0.0)) + ":" + n.value ("lyric", "") + ";";
	return out;
}

static double mixerValue (const std::string& track, const char* key, double fallback)
{
	json m = P::getMixer ({{"track", track}});
	for (auto& c : m.value ("channels", json::array ()))
		if (c.value ("id", "") == track && c.contains (key))
		{
			if (c[key].is_number ())
				return c[key].get<double> ();
			if (c[key].is_boolean ())
				return c[key].get<bool> () ? 1 : 0;
		}
	return fallback;
}

static json auditionFinish (const json& a)
{
	std::string id = a["audition"].get<std::string> ();
	SoundAudition au;
	{
		std::lock_guard<std::mutex> l (gSoundAuditionMutex);
		auto it = gSoundAuditions.find (id);
		if (it == gSoundAuditions.end ())
			throw std::runtime_error ("unknown audition " + id + " (finished already, or Cubase was restarted)");
		au = it->second;
	}
	if (P::projectId () != au.project)
		throw std::runtime_error ("audition " + id + " was made in another project; open it again to finish");
	auto tm = timeMap ();
	std::string keep = a.value ("keep", "");
	json kept = json::array (), removed = json::array (), userKept = json::array ();
	bool found = keep.empty ();
	for (auto& pv : au.previews)
	{
		json t;
		try
		{
			t = findTrack (pv.track, tm);
		}
		catch (const std::exception&)
		{
			continue; // deleted by hand already
		}
		if (pv.track == keep || pv.preset == keep)
		{
			found = true;
			kept.push_back ({{"track", t.value ("name", "")}, {"track_id", pv.track}, {"preset", pv.preset}});
			continue;
		}
		// only previews the user left as they were are removed; an edited one is theirs now
		std::string now;
		bool edited = false;
		for (auto& p : t.value ("parts", json::array ()))
			now += p.value ("start", "") + "-" + p.value ("end", "") + ";";
		json parts = t.value ("parts", json::array ());
		if (!parts.empty ())
			edited = previewNotes (pv.track, parts.front ()["start"], parts.back ()["end"], tm) != pv.notes;
		if (edited)
		{
			userKept.push_back ({{"track", t.value ("name", "")}, {"track_id", pv.track}, {"why", "its notes were changed after the audition"}});
			continue;
		}
		// A fresh preview has no automation. Never delete on an unreadable lane.
		bool automated = false;
		try
		{
			for (auto param : {"pan", "volume", "mute"})
				automated |= !checked (P::getAutomation ({{"track", pv.track}, {"param", param}}, tm)).at ("points").empty ();
		}
		catch (...) { automated = true; }
		if (automated || (!pv.state.empty () && previewState (pv.track) != pv.state))
		{
			userKept.push_back ({{"track", t.value ("name", "")}, {"track_id", pv.track},
			                     {"why", "automation or channel settings changed, or the preview could not be verified"}});
			continue;
		}
		checked (P::updateTrack ({{"track", pv.track}, {"delete", true}}));
		removed.push_back ({{"track", t.value ("name", "")}, {"preset", pv.preset}});
	}
	if (!found)
		throw std::runtime_error ("keep: '" + keep + "' is not a preview track or preset of " + id + ". Nothing was removed");
	{
		std::lock_guard<std::mutex> l (gSoundAuditionMutex);
		gSoundAuditions.erase (id);
	}
	json out = {{"audition", id}, {"kept", kept}, {"removed", removed}};
	if (!userKept.empty ())
		out["kept_because_edited"] = userKept;
	out["source"] = "unchanged (its instrument was never touched)";
	return out;
}

static json auditionSounds (const json& a)
{
	if (a.contains ("audition"))
		return auditionFinish (a);
	auto tm = timeMap ();
	json src = findTrack (a.value ("track", json ()), tm);
	std::string type = src.value ("type", "");
	if (type != "midi" && type != "instrument")
		throw std::runtime_error ("track '" + src.value ("name", "") + "' is a " + type + " track: the audition plays a MIDI phrase");
	if (!a.contains ("from") || !a.contains ("to"))
		throw std::runtime_error ("give the phrase: from and to (or a section)");
	json presets = a.value ("presets", json::array ());
	if (!presets.is_array () || presets.empty () || presets.size () > 4)
		throw std::runtime_error ("presets: 1 to 4 'preset' values from list_presets (kind instrument)");
	const std::string srcId = src["id"];
	json notes = P::getNotes ({{"track", srcId}, {"from", a["from"]}, {"to", a["to"]}}, tm);
	json noteList = json::array ();
	// the phrase is [from, to): a note that starts on 'to' (a tick's rounding away) belongs to what follows
	const double phraseEnd = tm.parsePosition (a["to"]);
	for (auto& p : notes.value ("parts", json::array ()))
		for (auto& n : p.value ("notes", json::array ()))
			if (tm.parsePosition (n["pos"]) < phraseEnd - 1e-3)
			{
				noteList.push_back ({{"pitch", n["pitch"]}, {"pos", n["pos"]}, {"length", n["length"]}, {"velocity", n["velocity"]}, {"channel", n["channel"]}});
				if (n.contains ("lyric"))
					noteList.back ()["lyric"] = n["lyric"];
			}
	if (noteList.empty ())
		throw std::runtime_error ("no notes of '" + src.value ("name", "") + "' start in that range: nothing to audition");
	json ctl = P::getControllers ({{"track", srcId}, {"from", a["from"]}, {"to", a["to"]}}, tm);
	json ctlList = json::array ();
	for (auto& e : ctl.value ("events", json::array ()))
	{
		json w = {{"type", e.value ("type", "cc")}, {"pos", e["pos"]}, {"value", e["value"]}, {"channel", e.value ("channel", 1)}};
		if (e.contains ("controller"))
			w[e.value ("type", "cc") == "poly_pressure" ? "pitch" : "controller"] = e["controller"];
		ctlList.push_back (w);
	}
	// what a preview cannot copy: the source's insert effects and sends (its output is copied)
	json differences = json::array ();
	if (type == "instrument")
	{
		try
		{
			json ins = P::getInserts ({{"track", srcId}});
			for (auto& i : ins.value ("inserts", json::array ()))
				differences.push_back ("insert " + std::to_string (i.value ("slot", 0)) + " (" + i.value ("plugin", std::string ("?")) + ") is not on the previews");
			json se = P::getSends ({{"track", srcId}});
			for (auto& x : se.value ("sends", json::array ()))
				if (x.value ("on", true) && x.contains ("destination") && x["destination"].is_string ())
					differences.push_back ("send to " + x["destination"].get<std::string> () + " is not on the previews");
		}
		catch (const std::exception&)
		{
		}
	}
	else
		differences.push_back ("the source is a MIDI track: its external or other-track instrument is not compared in context");
	try
	{ // an expression map turns note attributes and directions into key switches the previews' instruments do not get
		json em = P::trackExpressionMap (srcId);
		if (em.value ("map", json ()).is_string () && !em["map"].get<std::string> ().empty ())
			differences.push_back ("expression map '" + em["map"].get<std::string> () + "' is not on the previews: articulations play as plain notes");
	}
	catch (const std::exception&)
	{ // no map, or not readable: nothing to say
	}
	std::string output;
	try
	{
		json m = P::getMixer ({{"track", srcId}});
		for (auto& c : m.value ("channels", json::array ()))
			if (c.value ("id", "") == srcId && c.contains ("output") && c["output"].is_string ())
				output = c["output"];
	}
	catch (const std::exception&)
	{
	}
	const bool context = a.value ("context", true);
	const int waitS = std::clamp (a.value ("wait_s", 20), 0, 60);
	tStages = 1 + (int)presets.size () * (context ? 2 : 1);
	tStage = 0;
	// renders start a little before 'from': a note-on exactly on the first sample of an export is not played
	const double phraseStart = tm.parsePosition (a["from"]);
	json reach = {{"from", phraseStart > 0.1 ? json (seconds (phraseStart - 0.1)) : a["from"]}, {"to", a["to"]}};

	// the source alone: the level every preview is matched to
	json ra = reach;
	ra["tracks"] = json::array ({srcId});
	double srcLufs = NAN;
	json srcOut;
	if (type == "instrument")
	{
		auto r = renderMix (ra, tm, "wav");
		json res = Audio::analyze (Audio::read (r.file));
		srcLufs = res["loudness"]["integrated_lufs"].is_number () ? res["loudness"]["integrated_lufs"].get<double> () : NAN;
		srcOut = {{"file", r.file}, {"integrated_lufs", res["loudness"]["integrated_lufs"]}};
	}
	++tStage;

	SoundAudition au;
	au.project = P::projectId ();
	au.source = srcId;
	std::string auId;
	{
		std::lock_guard<std::mutex> l (gSoundAuditionMutex);
		auId = "sa_" + std::to_string (++gSoundAuditionSeq);
	}
	json cands = json::array ();
	std::vector<std::string> created;
	auto cleanup = [&] {
		for (auto& id : created)
			try
			{
				P::updateTrack ({{"track", id}, {"delete", true}});
			}
			catch (...)
			{
			}
	};
	try
	{
		for (auto& pr : presets)
		{
			throwIfCancelled ();
			std::string preset = pr.get<std::string> ();
			std::string label = std::filesystem::path (preset).stem ().string ();
			json c = {{"preset", preset}, {"name", label}};
			json t = checked (P::addTrack ({{"type", "instrument"}, {"name", "Audition " + label}}));
			std::string tid = t["id"];
			created.push_back (tid);
			c["track_id"] = tid;
			c["track"] = t.value ("name", "");
			json lp;
			try
			{
				presetPluginAvailable ({{"track", tid}, {"preset", preset}});
				lp = P::loadPreset ({{"track", tid}, {"preset", preset}});
			}
			catch (const std::exception& e)
			{ // a missing or unreadable file is refused by throwing; a preset the plug-in rejects comes back as an error
				lp = {{"error", e.what ()}};
			}
			if (lp.contains ("error"))
			{ // an unavailable preset: the empty preview goes again
				c["status"] = "unavailable";
				c["why"] = lp["error"];
				P::updateTrack ({{"track", tid}, {"delete", true}});
				created.pop_back ();
				cands.push_back (c);
				tStage += context ? 2 : 1;
				continue;
			}
			checked (P::writeNotes ({{"track", tid}, {"start", a["from"]}, {"notes", noteList}}, tm));
			if (!ctlList.empty ())
				checked (P::writeControllers ({{"track", tid}, {"start", a["from"]}, {"events", ctlList}}, tm));
			if (!output.empty ())
				P::setMixer ({{"track", tid}, {"output", output}});
			// sampler content loads in the background: render until it sounds, at most wait_s
			json solo;
			double lufs = NAN;
			auto loaded = std::chrono::steady_clock::now ();
			for (int attempt = 0;; ++attempt)
			{
				json rs = reach;
				rs["tracks"] = json::array ({tid});
				auto r = renderMix (rs, tm, "wav");
				json res = Audio::analyze (Audio::read (r.file));
				lufs = res["loudness"]["integrated_lufs"].is_number () ? res["loudness"]["integrated_lufs"].get<double> () : NAN;
				solo = {{"file", r.file}, {"integrated_lufs", res["loudness"]["integrated_lufs"]}, {"attempts", attempt + 1}};
				double waited = std::chrono::duration<double> (std::chrono::steady_clock::now () - loaded).count ();
				if (std::isfinite (lufs) || waited >= waitS)
					break;
				for (int i = 0; i < 30; ++i) // 3 s, cancellable
				{
					throwIfCancelled ();
					std::this_thread::sleep_for (std::chrono::milliseconds (100));
				}
			}
			++tStage;
			if (!std::isfinite (lufs))
			{ // still loading, or loaded and silent with these notes? A middle C on the preview track tells them apart
				// (issue #55); the probe note is deleted again, the track is the audition's own
				bool probeSounds = false;
				try
				{
					json w = checked (P::writeNotes ({{"track", tid}, {"start", a["from"]}, {"mode", "add"},
					                                   {"notes", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 110}}})}},
					                                  tm));
					json rs = reach;
					rs["tracks"] = json::array ({tid});
					json pr = Audio::analyze (Audio::read (renderMix (rs, tm, "wav").file));
					probeSounds = pr["level"]["peak_dbfs"].is_number () && pr["level"]["peak_dbfs"].get<double> () > -80;
					if (w.contains ("note_ids"))
						checked (P::editNotes ({{"delete", w["note_ids"]}}, tm));
				}
				catch (...)
				{
				}
				c["status"] = probeSounds ? "silent" : "loading";
				c["why"] = probeSounds ? "the sound plays (a middle C on its own sounds) but not with these notes in this range: a key range "
				                         "that misses them, or an attack too slow for the phrase"
				                       : "nothing sounds after " + std::to_string (waitS) + " s, not even a middle C on its own: the sound is "
				                         "probably still loading (render again later, or give a longer wait_s), or the instrument is broken";
			}
			else
				c["status"] = "ready";
			// level match on the phrase alone; the context render keeps that level
			double gain = 0;
			if (std::isfinite (lufs) && std::isfinite (srcLufs))
			{
				gain = std::clamp (srcLufs - lufs, -40.0, 6.0);
				if (std::fabs (gain) > 0.05)
					P::setMixer ({{"track", tid}, {"volume_db", std::round (gain * 10) / 10}});
				solo["matched_lufs"] = std::round ((lufs + gain) * 10) / 10;
			}
			solo["gain_db"] = std::round (gain * 10) / 10;
			c["solo"] = solo;
			SoundAudition::Preview p {tid, preset, previewNotes (tid, a["from"], a["to"], tm), previewState (tid)};
			au.previews.push_back (p);
			cands.push_back (c);
		}
		// in context: the whole mix with the source muted and exactly one preview playing
		if (context)
		{
			std::vector<std::pair<std::string, double>> mutes; // what to put back
			std::vector<std::string> ids = {srcId}, others; // others: previews of auditions not finished yet, silent here
			for (auto& pv : au.previews)
				ids.push_back (pv.track);
			{
				std::lock_guard<std::mutex> l (gSoundAuditionMutex);
				for (auto& [id, other] : gSoundAuditions)
					if (other.project == au.project)
						for (auto& pv : other.previews)
							ids.push_back (pv.track), others.push_back (pv.track);
			}
			for (auto& id : ids)
				try
				{
					mutes.push_back ({id, mixerValue (id, "mute", 0) != 0 ? 1.0 : 0.0});
				}
				catch (...)
				{ // a preview of an earlier audition that was deleted by hand
				}
			auto restore = [&] {
				for (auto& [id, m] : mutes)
					try
					{
						P::setMixer ({{"track", id}, {"mute", m != 0}});
					}
					catch (...)
					{
					}
			};
			try
			{
				bool sourceMuted = type == "instrument" && !P::setMixer ({{"track", srcId}, {"mute", true}}).contains ("error");
				for (auto& o : others)
					try
					{
						P::setMixer ({{"track", o}, {"mute", true}});
					}
					catch (...)
					{ // deleted by hand meanwhile
					}
				for (auto& c : cands)
				{
					if (c.value ("status", "") == "unavailable")
						continue;
					throwIfCancelled ();
					for (auto& pv : au.previews)
						P::setMixer ({{"track", pv.track}, {"mute", pv.track != c["track_id"]}});
					auto r = renderMix (reach, tm, "wav");
					json res = Audio::analyze (Audio::read (r.file));
					c["in_context"] = {{"file", r.file}, {"integrated_lufs", res["loudness"]["integrated_lufs"]},
					                   {"source_muted", sourceMuted}};
					++tStage;
				}
			}
			catch (...)
			{
				restore ();
				throw;
			}
			restore ();
		}
	}
	catch (...)
	{ // cancelled or failed: nothing of the audition stays
		cleanup ();
		throw;
	}
	{
		std::lock_guard<std::mutex> l (gSoundAuditionMutex);
		gSoundAuditions[auId] = au;
	}
	json out = {{"audition", auId},
	            {"phrase", {{"track", src.value ("name", "")}, {"track_id", srcId}, {"from", tm.format (tm.parsePosition (a["from"]))},
	                        {"to", tm.format (tm.parsePosition (a["to"]))}, {"notes", noteList.size ()}, {"controller_events", ctlList.size ()}}},
	            {"source", srcOut.is_null () ? json ("not rendered (a MIDI track)") : srcOut},
	            {"candidates", cands},
	            {"next", "Listen to the files (solo: the preview alone at its own level, before the fader match: apply its gain_db "
	                     "to compare levels; in_context: the mix with only that preview playing, at the matched level). Then "
	                     "audition_sounds with audition: " + auId + " and keep: <track id or preset> keeps that preview track "
	                     "and removes the others the user did not edit (notes, lyrics, automation, name or channel); without keep all unedited ones "
	                     "go."}};
	if (!differences.empty ())
		out["not_reproduced"] = differences;
	return out;
}

//------------------------------------------------------------------------
// Sounds by how they sound (issue #56): each candidate preset plays one probe note on a temporary track; its
// attack, decay, brightness and low end are compared with a reference excerpt. Measurements are cached per preset
// file (path, size, modification time) and probe; the MediaBay database is only read.
//------------------------------------------------------------------------
static double fileSeconds (const json& v, const char* what);

static std::filesystem::path soundCachePath ()
{
	return renderCache ().parent_path () / "sound-descriptors.json";
}

static json soundCacheLoad ()
{
	std::ifstream f (soundCachePath ());
	json j = json::object ();
	if (f)
		try
		{
			f >> j;
		}
		catch (...)
		{
			j = json::object ();
		}
	return j.is_object () ? j : json::object ();
}

static json descriptorsJson (const Audio::SoundDescriptors& d)
{
	return {{"attack_ms", d.attackMs}, {"decay_s", d.decayS}, {"sustained", d.sustained}, {"brightness_hz", d.centroidHz}, {"low_db", d.lowDb}};
}

static Audio::SoundDescriptors descriptorsFrom (const json& j)
{
	Audio::SoundDescriptors d;
	d.valid = true;
	d.attackMs = j.value ("attack_ms", 0.0);
	d.decayS = j.value ("decay_s", 0.0);
	d.sustained = j.value ("sustained", false);
	d.centroidHz = j.value ("brightness_hz", 0.0);
	d.lowDb = j.value ("low_db", 0.0);
	return d;
}

/** deletes a temporary track; false when that failed (the caller says so instead of hiding the first error) */
static bool dropProbe (const std::string& tid)
{
	try
	{
		return !P::updateTrack ({{"track", tid}, {"delete", true}}).contains ("error");
	}
	catch (...)
	{
		return false;
	}
}

static json findSimilarSounds (const json& a)
{
	std::string ref = a.value ("reference", "");
	if (ref.empty ())
		throw std::runtime_error ("reference: a WAV or AIFF file with the sound to match (e.g. a render from audition_sounds or export_mix)");
	Audio::Buffer rb = Audio::read (ref);
	if (a.contains ("reference_from") || a.contains ("reference_to"))
		rb = Audio::slice (rb, a.contains ("reference_from") ? fileSeconds (a["reference_from"], "reference_from") : 0,
		                   a.contains ("reference_to") ? fileSeconds (a["reference_to"], "reference_to") : rb.seconds ());
	Audio::SoundDescriptors target = Audio::describeSound (rb);
	if (!target.valid)
		throw std::runtime_error ("the reference is silent there: nothing to compare with");
	json measured = descriptorsJson (target);
	// what the musician asked to change about it
	json adjust = a.value ("adjust", json::object ());
	auto want = [&] (const char* key, const char* down, const char* up) -> int {
		if (!adjust.contains (key))
			return 0;
		std::string v = adjust[key];
		if (v == down)
			return -1;
		if (v == up)
			return 1;
		throw std::runtime_error (std::string ("adjust.") + key + ": '" + down + "' or '" + up + "'");
	};
	int att = want ("attack", "harder", "softer"), dec = want ("decay", "shorter", "longer"), bri = want ("brightness", "darker", "brighter"),
	    low = want ("low_end", "less", "more");
	target.attackMs *= std::pow (2.0, att);
	target.decayS *= std::pow (2.0, dec);
	target.centroidHz *= std::pow (1.41421356, bri);
	target.lowDb += 6 * low;

	// candidates: the MediaBay search with the caller's text and category filters
	json q = {{"kind", "instrument"}, {"limit", std::clamp (a.value ("limit", 6), 1, 12)}};
	for (const char* k : {"query", "plugin", "category"})
		if (a.contains (k))
			q[k] = a[k];
	json found = checked (P::listPresets (q));
	json list = found.value ("presets", found.value ("results", json::array ()));
	if (list.empty ())
		throw std::runtime_error ("no instrument presets match that search: widen query, plugin or category");

	auto tm = timeMap ();
	const int pitch = P::parsePitch (a.value ("probe_pitch", json ("C3")));
	const int waitS = std::clamp (a.value ("wait_s", 15), 0, 60);
	const std::string method = "probe pitch " + std::to_string (pitch) + ", 1.5 s at velocity 100, 4 s render";
	// the probe plays after everything in the project: solo, so nothing else sounds anyway
	double endS = 0;
	for (auto& t : json (P::overview (tm)["tracks"]))
		for (auto& p : t.value ("parts", json::array ()))
			endS = std::max (endS, p.value ("end_s", 0.0));
	double startB = tm.barStartBeats (tm.secondsToBeats (endS) + 1e-6) + 2 * tm.barLengthBeats (tm.secondsToBeats (endS));
	double startS = tm.beatsToSeconds (startB), lenB = tm.secondsToBeats (startS + 1.5) - startB;
	json cache = soundCacheLoad ();
	json ranked = json::array (), unmeasured = json::array ();
	tStages = (int)list.size ();
	tStage = 0;
	for (auto& pr : list)
	{
		throwIfCancelled ();
		std::string preset = pr.value ("preset", "");
		std::string name = pr.value ("name", std::filesystem::path (preset).stem ().string ());
		std::error_code ec;
		auto size = std::filesystem::file_size (preset, ec);
		long long mtime = ec ? 0 : (long long)std::filesystem::last_write_time (preset, ec).time_since_epoch ().count ();
		std::string key = preset + "|" + std::to_string ((unsigned long long)size) + "|" + std::to_string (mtime) + "|" + method;
		json entry = {{"preset", preset}, {"name", name}};
		if (pr.contains ("category"))
			entry["category"] = pr["category"];
		{ // a changed preset (another size or time): descriptors measured before the change are stale and go (#56)
			const std::string prefix = preset + "|", suffix = "|" + method;
			for (auto it = cache.begin (); it != cache.end ();)
			{
				const std::string& k = it.key ();
				if (k != key && k.rfind (prefix, 0) == 0 && k.size () >= suffix.size () && k.compare (k.size () - suffix.size (), suffix.size (), suffix) == 0)
					it = cache.erase (it), entry["stale_dropped"] = "descriptors from before the preset changed were dropped";
				else
					++it;
			}
		}
		Audio::SoundDescriptors d;
		if (cache.contains (key))
		{
			d = descriptorsFrom (cache[key]);
			entry["cached"] = true;
		}
		else
		{
			std::string tid;
			try
			{
				json t = checked (P::addTrack ({{"type", "instrument"}, {"name", "Sound probe"}}));
				tid = t["id"];
				json lp = P::loadPreset ({{"track", tid}, {"preset", preset}});
				if (lp.contains ("error"))
					throw std::runtime_error (lp["error"].is_string () ? lp["error"].get<std::string> () : "the preset did not load");
				checked (P::writeNotes ({{"track", tid}, {"start", std::to_string (startS) + "s"}, {"notes", {{{"pitch", pitch}, {"length", lenB}, {"velocity", 100}}}}}, tm));
				auto loaded = std::chrono::steady_clock::now ();
				for (;;)
				{
					auto r = renderMix ({{"from", std::to_string (startS) + "s"}, {"to", std::to_string (startS + 4) + "s"}, {"tracks", json::array ({tid})}}, tm, "wav");
					d = Audio::describeSound (Audio::read (r.file));
					removeRender (r.file);
					if (d.valid || std::chrono::duration<double> (std::chrono::steady_clock::now () - loaded).count () >= waitS)
						break;
					for (int i = 0; i < 30; ++i)
					{
						throwIfCancelled ();
						std::this_thread::sleep_for (std::chrono::milliseconds (100));
					}
				}
				P::updateTrack ({{"track", tid}, {"delete", true}});
				tid.clear ();
			}
			catch (const Cancelled&)
			{
				if (!tid.empty () && !dropProbe (tid))
					throw std::runtime_error ("cancelled; the temporary track 'Sound probe' (" + tid + ") could not be deleted: delete it by hand");
				throw;
			}
			catch (const std::exception& e)
			{
				entry["why"] = std::string ("not measured: ") + e.what ();
				if (!tid.empty () && !dropProbe (tid))
					entry["why"] = entry["why"].get<std::string> () + "; the temporary track 'Sound probe' (" + tid + ") could not be deleted: delete it by hand";
				unmeasured.push_back (entry);
				++tStage;
				continue;
			}
			if (!d.valid)
			{
				entry["why"] = "silent on the probe note after " + std::to_string (waitS) + " s (still loading, or no sound at that pitch)";
				unmeasured.push_back (entry);
				++tStage;
				continue;
			}
			cache[key] = descriptorsJson (d);
			entry["cached"] = false;
		}
		std::vector<std::string> why;
		entry["distance"] = Audio::soundDistance (target, d, &why);
		entry["differences"] = why.empty () ? json::array ({"close in attack, decay, brightness and low end"}) : json (why);
		entry["measured"] = descriptorsJson (d);
		ranked.push_back (entry);
		++tStage;
	}
	{
		std::error_code ec;
		std::filesystem::create_directories (soundCachePath ().parent_path (), ec);
		std::ofstream f (soundCachePath ());
		if (f)
			f << cache.dump ();
	}
	std::stable_sort (ranked.begin (), ranked.end (), [] (const json& x, const json& y) { return x["distance"].get<double> () < y["distance"].get<double> (); });
	{ // two presets with one name (other folders or plug-ins): the path tells them apart (#56)
		std::map<std::string, int> names;
		for (auto& e : ranked)
			++names[e.value ("name", "")];
		for (auto& e : unmeasured)
			++names[e.value ("name", "")];
		for (auto* l : {&ranked, &unmeasured})
			for (auto& e : *l)
				if (names[e.value ("name", "")] > 1)
					e["duplicate_name"] = "another preset has this name: tell them apart by 'preset' (the file)";
	}
	json out = {{"reference", {{"file", ref}, {"measured", measured}, {"target", descriptorsJson (target)}}},
	            {"ranked", ranked},
	            {"method", method + "; level does not count (attack, decay, brightness and low end are measured relative to the sound "
	                                "itself). The reference is measured on its loudest attack: a phrase at another pitch than the "
	                                "probe shifts brightness. Text and category filters chose the candidates; the ranking is acoustic."}};
	if (!unmeasured.empty ())
		out["metadata_only"] = unmeasured;
	out["next"] = "Hear the best ones on the phrase with audition_sounds (presets: the 'preset' values).";
	return out;
}

//------------------------------------------------------------------------
// Reference comparison (issue #18)
//------------------------------------------------------------------------
/** seconds in a file: 75, "75s", "1:15" or "1:15.5" */
static double fileSeconds (const json& v, const char* what)
{
	if (v.is_number ())
		return v.get<double> ();
	std::string s = v.is_string () ? v.get<std::string> () : "";
	if (!s.empty () && s.back () == 's')
		s.pop_back ();
	auto colon = s.find (':');
	char* end = nullptr;
	double x = colon == std::string::npos ? std::strtod (s.c_str (), &end) : std::strtod (s.c_str () + colon + 1, &end);
	if (s.empty () || !end || *end)
		throw std::runtime_error (std::string (what) + ": seconds in the file, like 75, \"75s\" or \"1:15\"");
	return colon == std::string::npos ? x : std::atof (s.substr (0, colon).c_str ()) * 60 + x;
}

static json compareReference (const json& a)
{
	std::string refPath = a.value ("reference", "");
	if (refPath.empty ())
		throw std::runtime_error ("'reference': the path of the reference file (WAV or AIFF)");
	Audio::Buffer ref = Audio::read (refPath);
	double rf = a.contains ("reference_from") ? fileSeconds (a["reference_from"], "reference_from") : 0.0;
	double rt = a.contains ("reference_to") ? fileSeconds (a["reference_to"], "reference_to") : ref.seconds ();
	if (rf < 0 || rf >= ref.seconds ())
		throw std::runtime_error ("reference_from is outside the reference file (" + std::to_string ((int)ref.seconds ()) + " s long)");
	if (rt <= rf)
		throw std::runtime_error ("reference_to must be after reference_from");
	Audio::Buffer refPart = Audio::slice (ref, rf, rt);
	json out;
	Audio::Buffer mix;
	if (a.contains ("file"))
	{
		mix = Audio::read (a["file"].get<std::string> ());
		out["mix"] = {{"file", a["file"]}};
	}
	else
	{
		auto tm = timeMap ();
		auto r = renderMix (a, tm, "wav");
		mix = Audio::read (r.file);
		out["mix"] = {{"file", r.file}, {"from", tm.format (r.from)}, {"to", tm.format (r.to)}};
		if (!r.tracks.is_null ())
			out["mix"]["tracks"] = r.tracks;
	}
	out["mix"]["seconds"] = std::round (mix.seconds () * 10) / 10;
	out["mix"]["sample_rate"] = mix.sampleRate;
	out["reference"] = {{"file", refPath}, {"from_s", std::round (rf * 100) / 100}, {"to_s", std::round (std::min (rt, ref.seconds ()) * 100) / 100},
	                    {"seconds", std::round (refPart.seconds () * 10) / 10}, {"sample_rate", ref.sampleRate}};
	json mr = Audio::analyze (mix), rr = Audio::analyze (refPart);
	out.update (Audio::compareReference (mix, mr, refPart, rr));
	out["note"] = "Positive differences: the mix has more than the reference. Both files are only read.";
	return out;
}

static std::optional<json> findIn (const json& list, const char* key, const json& value);
static std::string lower (std::string s);

//------------------------------------------------------------------------
// tune_to_target (issue #60): one gain-like control tuned to a measured outcome within a render budget
//------------------------------------------------------------------------
/** A control the tuning writes: the track's fader, a send level or an insert plug-in parameter (normalized). */
struct TuneControl
{
	std::string kind = "volume"; // volume | send | plugin
	json track;
	int slot = 0;
	json param;                  // plugin: {index} after resolution
	std::string label, unit;
	std::string name;            // the track's name (what a render of its stem lists)

	/** the value now, exact (dB; normalized for a plug-in parameter); -inf for a silent fader or send */
	double read () const
	{
		if (kind == "volume")
		{
			json m = checked (P::getMixer ({{"track", track}, {"_exact", true}}));
			const json& v = m["channels"].at (0)["volume_db"];
			return v.is_number () ? v.get<double> () : -INFINITY;
		}
		if (kind == "send")
		{
			json s = checked (P::getSends ({{"track", track}, {"_exact", true}}));
			for (auto& e : s.value ("sends", json::array ()))
				if (e.value ("slot", 0) == slot)
					return e.value ("volume_db", json ()).is_number () ? e["volume_db"].get<double> () : -INFINITY;
			throw std::runtime_error ("send " + std::to_string (slot) + " is no longer routed");
		}
		json p = checked (P::getPluginParams ({{"track", track}, {"slot", slot}, {"_exact", true}}));
		for (auto& e : p.value ("params", json::array ()))
			if (e.value ("index", -1) == param.value ("index", -2))
				return e.value ("normalized", 0.0);
		throw std::runtime_error ("the parameter is gone (another plug-in in slot " + std::to_string (slot) + "?)");
	}
	void write (double v) const
	{
		if (kind == "volume")
			checked (P::setMixer ({{"track", track}, {"volume_db", v}}));
		else if (kind == "send")
			checked (P::setSend ({{"track", track}, {"slot", slot}, {"volume_db", v}}));
		else
			checked (P::setPluginParams ({{"track", track}, {"slot", slot}, {"params", json::array ({{{"index", param["index"]}, {"normalized", v}}})}}));
	}
	double eps () const { return kind == "plugin" ? 1e-4 : 0.01; }
	/** the call that puts a value back (the recovery's restore) */
	json restoreCall (double v) const
	{
		if (kind == "volume")
			return {{"tool", "set_mixer"}, {"arguments", {{"track", track}, {"volume_db", std::isfinite (v) ? json (v) : json ("-inf")}}}};
		if (kind == "send")
			return {{"tool", "set_send"}, {"arguments", {{"track", track}, {"slot", slot}, {"volume_db", std::isfinite (v) ? json (v) : json ("-inf")}}}};
		return {{"tool", "set_plugin_params"}, {"arguments", {{"track", track}, {"slot", slot}, {"params", json::array ({{{"index", param["index"]}, {"normalized", v}}})}}}};
	}
};

/** Resolves and checks the control before anything is written (issue #28): the track, slot and parameter exist once,
 *  a plug-in parameter is writable, the fader is not driven by automation. */
static TuneControl tuneControl (const json& a)
{
	TuneControl c;
	c.track = a["track"];
	json ctl = a.value ("control", json {{"kind", "volume"}});
	c.kind = ctl.value ("kind", "volume");
	json brief = checked (P::getMixer ({{"track", c.track}}));
	std::string name = brief["channels"].at (0).value ("track", std::string ());
	c.track = brief["channels"].at (0).value ("id", c.track); // the id: a rename during the trial does not move it
	c.name = name;
	if (c.kind == "volume")
	{
		json lane = checked (P::getAutomation ({{"track", c.track}, {"param", "volume"}}, timeMap ()));
		if (lane.value ("read", false) && !lane.value ("points", json::array ()).empty ())
			throw std::runtime_error ("the fader of '" + name + "' follows its volume automation (" + std::to_string (lane["points"].size ()) +
			                          " points, read on): a static change would be overridden. Nothing was changed. Tune a send or a plug-in "
			                          "gain instead, or switch automation read off first.");
		c.label = "the fader of '" + name + "'";
		c.unit = "dB";
	}
	else if (c.kind == "send")
	{
		c.slot = ctl.value ("slot", 0);
		json s = checked (P::getSends ({{"track", c.track}}));
		auto e = findIn (s.value ("sends", json ()), "slot", c.slot);
		if (!e)
			throw std::runtime_error ("send " + std::to_string (c.slot) + " of '" + name + "' is not routed. Nothing was changed.");
		c.label = "send " + std::to_string (c.slot) + " of '" + name + "' to '" + e->value ("destination", std::string ()) + "'";
		c.unit = "dB";
	}
	else if (c.kind == "plugin")
	{
		c.slot = ctl.value ("slot", 0);
		json p = checked (P::getPluginParams ({{"track", c.track}, {"slot", c.slot}}));
		std::vector<json> hits;
		for (auto& e : p.value ("params", json::array ()))
		{
			bool match = ctl.contains ("param_id") ? e.value ("param_id", json ()) == ctl["param_id"]
			             : ctl.contains ("index")  ? e.value ("index", -1) == ctl.value ("index", -2)
			                                       : lower (e.value ("name", std::string ())) == lower (ctl.value ("param", std::string ("~")));
			if (match)
				hits.push_back (e);
		}
		if (hits.empty ())
			throw std::runtime_error ("no such parameter in " + p.value ("plugin", std::string ()) + " (get_plugin_params lists them). Nothing was changed.");
		if (hits.size () > 1)
			throw std::runtime_error ("the parameter name is ambiguous in " + p.value ("plugin", std::string ()) + "; give index or param_id. Nothing was changed.");
		if (hits[0].value ("read_only", false))
			throw std::runtime_error ("'" + hits[0].value ("name", std::string ()) + "' is read-only (a meter or display). Nothing was changed.");
		c.param = {{"index", hits[0]["index"]}};
		c.label = "'" + hits[0].value ("name", std::string ()) + "' of " + p.value ("plugin", std::string ()) + " (insert " + std::to_string (c.slot) + ") on '" + name + "'";
		c.unit = "normalized";
	}
	else
		throw std::runtime_error ("control.kind: volume, send or plugin");
	if (c.kind != "volume")
	{ // a send or plug-in parameter that automation drives would be moved back on playback, like the fader (issue #60)
		json at = checked (P::automationTargets ({{"track", c.track}, {"limit", 1000}}));
		int points = 0;
		if (c.kind == "send")
		{
			for (auto& e : at.value ("sends", json::array ()))
				if (e["target"].value ("slot", 0) == c.slot)
					points = e.value ("points", 0);
		}
		else
			for (auto& pl : at.value ("plugins", json::array ()))
				if (pl.value ("slot", 0) == c.slot)
					for (auto& e : pl.value ("params", json::array ()))
						if (e.value ("index", -1) == c.param.value ("index", -2))
							points = e.value ("points", 0);
		if (points > 0 && at.value ("read", false))
			throw std::runtime_error (c.label + " follows its automation (" + std::to_string (points) + " points, read on): a static change "
			                          "would be overridden. Nothing was changed. Switch automation read off first, or tune another control.");
	}
	return c;
}

static json tuneToTarget (const json& a)
{
	auto tm = timeMap ();
	TuneControl c = tuneControl (a);
	const std::string project = P::projectId ();
	const double v0 = c.read ();
	if (!std::isfinite (v0))
		throw std::runtime_error (c.label + " is at -inf: there is no level to tune from. Nothing was changed.");
	// --- the plan, disclosed: what is written, what is measured, what it costs ------------------------------
	const std::string metric = a.value ("metric", "loudness");
	const std::string measure = a.value ("measure", "track");
	if (measure != "track" && measure != "mix")
		throw std::runtime_error ("measure: track (its stem) or mix");
	if (a.contains ("change") == a.contains ("target"))
		throw std::runtime_error ("give 'change' (relative to the measured baseline, e.g. -2 for 2 LU down) or 'target' (absolute)");
	const double tolerance = a.value ("tolerance", 0.5);
	if (!(tolerance > 0))
		throw std::runtime_error ("tolerance must be > 0");
	const int budget = std::clamp (a.value ("max_renders", 6), 1, 16);
	const bool mixCompare = a.value ("compare_mix", false);
	std::string spreadMode = a.value ("render_spread", std::string ("stored"));
	if (!a.contains ("render_spread") && a.contains ("repeat_baseline")) // the older form
		spreadMode = a["repeat_baseline"].is_boolean () && a["repeat_baseline"].get<bool> () ? "measure" : "off";
	if (spreadMode != "auto" && spreadMode != "stored" && spreadMode != "measure" && spreadMode != "off")
		throw std::runtime_error ("render_spread: auto, stored, measure or off");
	const int fixedBase = 1 + (mixCompare ? 2 : 0); // baseline, mix before and after
	if (budget < fixedBase + 1)
		throw std::runtime_error ("max_renders " + std::to_string (budget) + " leaves no trial: the baseline" +
		                          (mixCompare ? ", the mix before and after" : "") + " take " + std::to_string (fixedBase) + ". Nothing was changed.");
	double lo, hi;
	if (a.contains ("range"))
	{
		if (!a["range"].is_array () || a["range"].size () != 2 || !a["range"][0].is_number () || !a["range"][1].is_number ())
			throw std::runtime_error ("range: [lowest, highest] in the control's unit");
		lo = a["range"][0], hi = a["range"][1];
	}
	else if (c.kind == "plugin")
		lo = 0, hi = 1;
	else
		lo = std::max (v0 - 12.0, -60.0), hi = std::min (v0 + 12.0, 6.0);
	if (c.kind != "plugin")
		hi = std::min (hi, 6.0);
	else
		lo = std::max (lo, 0.0), hi = std::min (hi, 1.0);
	if (!(hi > lo))
		throw std::runtime_error ("the permitted range is empty");
	// the range once, in seconds: every render of the trial hears the same samples (a moved locator does not count),
	// and a stored baseline (issue #54) of exactly this passage can be found
	double rFrom, rTo;
	if (a.contains ("from") != a.contains ("to"))
		throw std::runtime_error ("give both 'from' and 'to', or neither (locators)");
	if (a.contains ("from"))
		rFrom = tm.parsePosition (a["from"]), rTo = tm.parsePosition (a["to"]);
	else
	{
		auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		rFrom = g.value ("left_locator_time", 0.0), rTo = g.value ("right_locator_time", 0.0);
	}
	if (!(rTo > rFrom))
		throw std::runtime_error ("'to' must be after 'from'. Nothing was changed.");
	auto secs = [] (double v) {
		char b[40];
		snprintf (b, sizeof b, "%.9fs", v);
		return std::string (b);
	};
	json renderArgs = {{"from", secs (rFrom)}, {"to", secs (rTo)}};
	if (measure == "track")
		renderArgs["tracks"] = json::array ({c.track});
	const json rangeLabel = {{"from", tm.format (rFrom)}, {"to", tm.format (rTo)}};
	// --- the render spread: a stored baseline of this passage and project state, else (budget permitting) one repeat ---
	const std::string spreadMetric = metric == "loudness" ? "integrated_lufs" : "band_" + metric + "_db";
	Listening::BaselineKey spreadKey;
	std::string keyError;
	Listening::Pick pick;
	json stored;
	std::optional<double> storedSpread;
	if (spreadMode != "off")
	{
		try
		{
			spreadKey = stateKey (tm, rFrom, rTo, measure == "track" ? json::array ({c.name}) : json ());
			std::lock_guard<std::mutex> l (gBaselineMutex);
			json list = loadBaselines ();
			pick = Listening::pickStored (list, spreadKey, true);
			if (pick.index >= 0)
			{
				stored = list[(size_t)pick.index];
				storedSpread = Listening::metricSpread (stored.value ("variation", json ()), spreadMetric);
				if (!storedSpread)
					pick.ignored.push_back ({{"baseline", stored.value ("id", "")},
					                         {"created", stored.value ("created", "")},
					                         {"why", "it has no spread for " + spreadMetric + " (unavailable in its passes)"}});
			}
		}
		catch (const std::exception& e)
		{
			keyError = e.what ();
		}
	}
	const Tune::SpreadPlan plan = Tune::planSpread (spreadMode, storedSpread.has_value (), budget, fixedBase);
	if (!plan.error.empty ())
		throw std::runtime_error (plan.error);
	const int fixed = fixedBase + plan.renders;
	if (a.value ("dry_run", false))
	{ // the plan before anything is rendered or written (issue #60): what is written, what is measured, what it costs
		json out = {{"dry_run", true},
		            {"control", {{"label", c.label}, {"kind", c.kind}, {"unit", c.unit}, {"now", v0}, {"range", {lo, hi}}}},
		            {"writes", "only " + c.label + ", within the range; put back on a stop that is not kept (a hand move since is left alone)"},
		            {"metric", metric},
		            {"measured_on", measure == "track" ? "the track on its own (its stem, with its sends and groups)" : "the full mix"},
		            {"passage", rangeLabel},
		            {"renders", {{"at_most", budget},
		                         {"planned", {{"baseline", 1}, {"render_spread", plan.renders}, {"mix", mixCompare ? 2 : 0}, {"trials", budget - fixed}}},
		                         {"seconds_each", std::round ((rTo - rFrom) * 10) / 10},
		                         {"audio_seconds_at_most", std::round (budget * (rTo - rFrom) * 10) / 10}}},
		            {"render_spread", storedSpread ? json ({{"from", "a stored baseline"}, {"value", std::round (*storedSpread * 100) / 100}})
		                                           : json ({{"from", plan.renders ? "a repeat render" : "none"}})},
		            {"note", "Nothing was rendered or changed. Call again without dry_run to run it."}};
		return out;
	}
	auto measureOf = [&] (const Audio::Buffer& buf, json* full = nullptr) -> std::optional<double> {
		json r = Audio::analyze (buf);
		if (full)
			*full = r;
		if (metric == "loudness")
		{
			const json& l = r["loudness"]["integrated_lufs"];
			return l.is_number () ? std::optional<double> (l.get<double> ()) : std::nullopt;
		}
		for (auto& b : r["spectrum"]["bands"])
			if (b.value ("band", "") == metric)
				return b["level_db"].is_number () ? std::optional<double> (b["level_db"].get<double> ()) : std::nullopt;
		throw std::runtime_error ("metric: loudness or a band of analyze_audio's spectrum (sub, bass, low_mid, mid, high_mid, presence, brilliance)");
	};
	const char* unitM = metric == "loudness" ? "LU" : "dB";
	int renders = 0;
	tStages = budget;
	tStage = 0;
	json trace = json::array ();
	auto render = [&] (const json& args) {
		auto r = renderMix (args, tm, "wav");
		++renders;
		tStage = renders;
		return r;
	};
	json mixBefore, mixBeforeRes;
	Audio::Buffer mixBeforeBuf;
	double lastWritten = v0;
	bool owned = true; // the control still holds what the trial wrote (or the original value)
	std::string conflict;
	auto restore = [&] () -> json {
		// only a value the trial still owns goes back; a hand move since stays
		try
		{
			double now = c.read ();
			if (std::fabs (now - lastWritten) > c.eps ())
				return {{"restored", false}, {"why", "the control was moved since the last write (" + Tune::fmt1 (now) + "): left as it is"}};
			c.write (v0);
			return {{"restored", true}, {"value", std::fabs (c.read () - v0) <= c.eps () ? json (v0) : json (c.read ())}};
		}
		catch (const std::exception& e)
		{
			return {{"restored", false}, {"why", e.what ()}};
		}
	};
	std::vector<Tune::Trial> trials;
	Tune::Spec spec;
	spec.tolerance = tolerance;
	spec.lo = lo, spec.hi = hi;
	spec.slopeGuess = c.kind == "plugin" ? 0.0 : (measure == "track" ? 1.0 : 0.5);
	spec.probeStep = c.kind == "plugin" ? 0.1 : 3.0;
	Tune::Next stop;
	json result;
	double baseline = 0, spread = -1;
	json spreadInfo = json::object ();
	try
	{
		if (mixCompare)
		{
			json m = renderArgs;
			m.erase ("tracks");
			auto r = render (m);
			mixBeforeBuf = Audio::read (r.file);
			mixBeforeRes = Audio::analyze (mixBeforeBuf);
			mixBefore = {{"file", r.file}, {"integrated_lufs", mixBeforeRes["loudness"]["integrated_lufs"]}};
		}
		auto r0 = render (renderArgs);
		Audio::Buffer buf0 = Audio::read (r0.file);
		json an0;
		auto m0 = measureOf (buf0, &an0);
		trace.push_back ({{"value", v0}, {"measured", m0 ? json (std::round (*m0 * 100) / 100) : json (nullptr)}, {"file", r0.file}, {"baseline", true}});
		if (!m0)
		{
			result = {{"stop", "silence"}, {"why", "the baseline render is silent in this range: nothing to tune. Nothing was changed."}};
			hintIfLoading (result);
			throw std::runtime_error (result["why"].get<std::string> ());
		}
		baseline = *m0;
		if (plan.renders > 0)
		{ // the baseline once more, unchanged: the spread of two passes, stored as a baseline of this passage (issue #54)
			auto r1 = render (renderArgs);
			Audio::Buffer buf1 = Audio::read (r1.file);
			json an1;
			auto m1 = measureOf (buf1, &an1);
			trace.push_back ({{"value", v0}, {"measured", m1 ? json (std::round (*m1 * 100) / 100) : json (nullptr)}, {"file", r1.file}, {"repeat", true}});
			spread = m1 ? std::fabs (*m1 - *m0) : -1;
			json copy = an1;
			json nt = Audio::compare (buf0, an0, buf1, copy);
			json variation = Audio::variation ({an0, an1}, {{{"identical", nt.value ("identical", false)}, {"difference_db", nt["difference_db"]}}});
			spreadInfo = {{"source", "measured now: the baseline rendered twice (1 of the renders)"}, {"passes", 2}};
			if (!keyError.empty ())
				spreadInfo["not_stored"] = "the project state could not be read (" + keyError + ")";
			else
			{
				Listening::BaselineKey end = stateKey (tm, rFrom, rTo, r0.tracks);
				Listening::BaselineKey k = spreadKey;
				k.tracks = canonicalTracks (r0.tracks); // as the render lists them
				std::string changed = Listening::changedDuring (spreadKey, end);
				if (!changed.empty ())
					spreadInfo["not_stored"] = changed + ": not kept as a baseline";
				else
				{
					json rec = baselineRecord ("tune_to_target", true, k, rangeLabel, variation,
					                           json::array ({{{"file", r0.file}, {"revision", r0.revision}}, {{"file", r1.file}, {"revision", r1.revision}}}));
					try
					{
						storeBaseline (rec);
						spreadInfo["baseline"] = rec["id"];
						spreadInfo["stored"] = "kept as a render-variation baseline of this passage: a later tune_to_target or analyze_audio reuses it "
						                       "while the project state matches";
					}
					catch (const std::exception& e)
					{
						spreadInfo["not_stored"] = e.what ();
					}
				}
			}
		}
		else if (plan.useStored)
		{
			spread = *storedSpread;
			spreadInfo = {{"source", "stored baseline (no render): the same project, range, tracks, plug-in routing and notes"},
			              {"baseline", stored.value ("id", "")},
			              {"created", stored.value ("created", "")},
			              {"passes", stored.value ("passes", 0)}};
		}
		if (spread >= 0)
			spec.noise = spread;
		spec.target = a.contains ("change") ? baseline + a["change"].get<double> () : a["target"].get<double> ();
		spec.maxTrials = budget - fixed;
		trials.push_back ({v0, baseline});
		for (;;)
		{
			stop = Tune::next (spec, trials);
			if (stop.stop != Tune::Stop::None)
				break;
			throwIfCancelled ();
			if (P::projectId () != project)
			{
				conflict = "another project was opened during the trial";
				owned = false;
				break;
			}
			double now = c.read ();
			if (std::fabs (now - lastWritten) > c.eps ())
			{
				conflict = "the control was moved by hand during the trial (" + Tune::fmt1 (now) + " " + c.unit + ", the trial had set " + Tune::fmt1 (lastWritten) + ")";
				owned = false;
				break;
			}
			c.write (stop.value);
			double got = c.read ();
			lastWritten = got;
			auto r = render (renderArgs);
			auto m = measureOf (Audio::read (r.file));
			trace.push_back ({{"value", std::round (got * 1000) / 1000}, {"measured", m ? json (std::round (*m * 100) / 100) : json (nullptr)}, {"file", r.file}});
			if (std::fabs (got - stop.value) > c.eps ())
				trace.back ()["note"] = "asked for " + Tune::fmt1 (stop.value) + ", the control took " + Tune::fmt1 (got);
			if (!m)
			{
				stop.stop = Tune::Stop::Unreachable;
				stop.why = "the render went silent at " + Tune::fmt1 (got) + " " + c.unit;
				break;
			}
			trials.push_back ({got, *m});
		}
	}
	catch (...)
	{ // cancelled, paused, a failed render: put back what the trial still owns, then report the failure
		if (owned && std::fabs (lastWritten - v0) > c.eps ())
		{
			json rs = restore ();
			log ("tune_to_target stopped: control %s", rs.value ("restored", false) ? "restored" : "left as it is");
		}
		throw;
	}
	// --- the outcome --------------------------------------------------------------------------------------
	const Tune::Trial& best = Tune::best (trials, spec.target);
	const bool converged = std::fabs (best.measured - spec.target) <= tolerance;
	bool belowSpread = false;
	const std::string spreadText = spread >= 0 ? Tune::spreadNote (spread, tolerance, &belowSpread) : std::string ();
	const bool keep = conflict.empty () && (converged || a.value ("keep_best", false));
	json out = {{"control", {{"label", c.label}, {"kind", c.kind}, {"unit", c.unit}, {"before", v0}, {"range", {lo, hi}}}},
	            {"metric", metric},
	            {"measured_on", measure == "track" ? "the track on its own (its stem, with its sends and groups)" : "the full mix"},
	            {"baseline", std::round (baseline * 100) / 100},
	            {"target", std::round (spec.target * 100) / 100},
	            {"tolerance", tolerance},
	            {"unit", unitM},
	            {"trace", trace},
	            {"renders", {{"used", renders},
	                         {"budget", budget},
	                         {"planned", {{"baseline", 1}, {"render_spread", plan.renders}, {"mix", mixCompare ? 2 : 0}, {"trials", budget - fixed}}}}},
	            {"best", {{"value", std::round (best.value * 1000) / 1000}, {"measured", std::round (best.measured * 100) / 100}}}};
	out["stop"] = conflict.empty () ? json ({{"reason", Tune::stopName (stop.stop)}, {"why", stop.why}}) : json ({{"reason", "conflict"}, {"why", conflict}});
	{
		json rs = spreadInfo;
		if (spread >= 0)
		{
			rs["value"] = std::round (spread * 100) / 100;
			rs["tolerance_below_spread"] = belowSpread;
			rs["note"] = spreadText.empty () ? "unchanged renders agree well within the tolerance: a change bigger than this spread is real" : spreadText;
			if (rs.value ("passes", 0) < 3)
				rs["caveat"] = "from 2 passes: a rough estimate (measure_render_variation with 3 or more renders of this passage gives a firmer one)";
		}
		else
		{
			rs["value"] = nullptr;
			rs["why"] = !plan.why.empty () ? plan.why
			          : plan.renders > 0 ? "the repeat render was silent"
			                             : "the project state could not be read (" + keyError + ")";
		}
		if (!pick.ignored.empty ())
			rs["ignored"] = pick.ignored; // stored baselines of this passage passed over, with why
		if (!keyError.empty () && spreadMode != "off")
			rs["stored_baselines"] = "not consulted: the project state could not be read (" + keyError + ")";
		out["render_spread"] = rs;
	}
	if (!conflict.empty ())
	{ // a hand move or another project: the trial owns nothing any more, nothing is written or put back
		out["final"] = {{"value", nullptr}, {"verified", false}, {"note", "left as it is: " + conflict}};
		return out;
	}
	if (keep)
	{
		if (std::fabs (lastWritten - best.value) > c.eps ())
		{
			c.write (best.value);
			lastWritten = c.read ();
		}
		double fin = c.read ();
		out["final"] = {{"value", std::round (fin * 1000) / 1000},
		                {"changed", std::fabs (fin - v0) > c.eps ()},
		                {"verified", converged && !belowSpread && std::fabs (fin - best.value) <= c.eps ()},
		                {"note", !converged      ? "keep_best: the closest value, not within the tolerance"
		                         : belowSpread ? "the value that measured within the tolerance, read back; not verified: the tolerance is below the "
		                                           "normal render variation, so that render may have landed inside by chance"
		                                       : "the value that measured within the tolerance, read back"}};
	}
	else
	{
		json rs = std::fabs (lastWritten - v0) > c.eps () ? restore () : json {{"restored", true}, {"value", v0}};
		out["final"] = {{"value", rs.value ("restored", false) ? json (v0) : json (nullptr)},
		                {"changed", false},
		                {"verified", false},
		                {"note", rs.value ("restored", false) ? "not reached: the control is back where it was" : "not reached, and " + rs.value ("why", std::string ())}};
		if (!rs.value ("restored", false))
			out["final"]["changed"] = true;
	}
	if (mixCompare && out["final"].value ("changed", false) && renders < budget)
	{ // the full mix after, the same range: what changed there
		json m = renderArgs;
		m.erase ("tracks");
		auto r = render (m);
		Audio::Buffer after = Audio::read (r.file);
		json afterRes = Audio::analyze (after);
		json cmp = Audio::compare (mixBeforeBuf, mixBeforeRes, after, afterRes);
		out["mix"] = {{"before", mixBefore},
		              {"after", {{"file", r.file}, {"integrated_lufs", afterRes["loudness"]["integrated_lufs"]}}},
		              {"change", cmp}};
	}
	out["renders"]["used"] = renders;
	out["listen"] = "analyze_audio or the companion's Listen with the same range: keep it, or revert_changes with this call's change set";
	return out;
}

//------------------------------------------------------------------------
// Song form against a reference (issue #65)
//------------------------------------------------------------------------
static std::string seconds (double s);
/** [{name, from, to}] in seconds of a file */
static std::vector<Audio::Segment> fileSections (const json& v, const char* what, double fileSeconds_)
{
	std::vector<Audio::Segment> out;
	if (!v.is_array ())
		throw std::runtime_error (std::string (what) + ": a list of {name, from, to} (seconds in the file)");
	for (auto& s : v)
	{
		if (!s.is_object () || !s.contains ("from") || !s.contains ("to"))
			throw std::runtime_error (std::string (what) + ": every section has 'from' and 'to' (seconds in the file), got " + s.dump ());
		double a = fileSeconds (s["from"], what), e = fileSeconds (s["to"], what);
		if (e <= a || a < 0 || a >= fileSeconds_)
			throw std::runtime_error (std::string (what) + ": section " + s.dump () + " is empty or outside the file (" + std::to_string ((int)fileSeconds_) + " s)");
		out.push_back ({a, std::min (e, fileSeconds_), s.value ("name", "")});
	}
	std::sort (out.begin (), out.end (), [] (auto& x, auto& y) { return x.from < y.from; });
	for (size_t i = 1; i < out.size (); ++i)
		if (out[i].from < out[i - 1].to - 1e-6)
			throw std::runtime_error (std::string (what) + ": sections overlap ('" + out[i - 1].label + "' and '" + out[i].label + "')");
	return out;
}

/** the bar of a position "bar.beat.sixteenth.tick" (atof would read "1.1.1.0" as 1.1) */
static double barNumberOf (const std::string& pos) { return (double)std::atoi (pos.c_str ()); }

static json compareStructure (const json& a)
{
	std::string refPath = a.value ("reference", "");
	if (refPath.empty ())
		throw std::runtime_error ("'reference': the path of the reference file (WAV or AIFF)");
	Audio::Buffer ref = Audio::read (refPath);
	Audio::FormOptions ro;
	ro.bpm = a.value ("reference_bpm", 0.0);
	ro.beatsPerBar = a.value ("reference_beats_per_bar", 4.0);
	if (a.contains ("reference_first_bar"))
		ro.downbeat = fileSeconds (a["reference_first_bar"], "reference_first_bar");
	if (ro.bpm < 0 || ro.bpm > 400 || ro.beatsPerBar < 1 || ro.beatsPerBar > 32)
		throw std::runtime_error ("reference_bpm: 20..400; reference_beats_per_bar: 1..32");
	if (a.contains ("reference_sections"))
		ro.sections = fileSections (a["reference_sections"], "reference_sections", ref.seconds ());
	throwIfCancelled ();

	json out;
	Audio::Buffer mix;
	Audio::FormOptions mo;
	std::optional<P::TimeMap> tm;
	double projectFrom = 0;
	if (a.contains ("file"))
	{
		mix = Audio::read (a["file"].get<std::string> ());
		mo.bpm = a.value ("bpm", 0.0);
		if (a.contains ("sections"))
			mo.sections = fileSections (a["sections"], "sections", mix.seconds ());
		out["project"] = {{"file", a["file"]}};
	}
	else
	{
		if (a.contains ("sections") || a.contains ("bpm"))
			throw std::runtime_error ("'sections' and 'bpm' describe a 'file'; for the project, the cycle markers are the sections");
		tm = timeMap ();
		json markers = P::getMarkers (*tm).value ("markers", json::array ());
		std::vector<std::pair<double, double>> cycles;
		std::vector<std::string> names;
		for (auto& m : markers)
			if (m.value ("type", "") == "cycle" && m.contains ("end"))
			{
				cycles.push_back ({tm->parsePosition (m["pos"]), tm->parsePosition (m["end"])});
				names.push_back (m.value ("name", ""));
			}
		json ra = a;
		if (!a.contains ("from") && !a.contains ("to") && !cycles.empty ())
		{ // the song: from the first section to the end of the last
			double s0 = 1e18, s1 = 0;
			for (auto& [x, y] : cycles)
				s0 = std::min (s0, x), s1 = std::max (s1, y);
			ra["from"] = seconds (s0);
			ra["to"] = seconds (s1);
		}
		auto r = renderMix (ra, *tm, "wav");
		mix = Audio::read (r.file);
		projectFrom = r.from;
		out["project"] = {{"file", r.file}, {"from", tm->format (r.from)}, {"to", tm->format (r.to)}};
		if (!r.tracks.is_null ())
			out["project"]["tracks"] = r.tracks;
		for (size_t i = 0; i < cycles.size (); ++i)
		{
			double x = std::max (cycles[i].first, r.from), y = std::min (cycles[i].second, r.to);
			if (y - x > 0.05)
				mo.sections.push_back ({x - r.from, y - r.from, names[i]});
		}
		std::sort (mo.sections.begin (), mo.sections.end (), [] (auto& x, auto& y) { return x.from < y.from; });
		for (size_t i = 1; i < mo.sections.size (); ++i) // overlapping cycle markers: the later one starts where the earlier ends
			mo.sections[i].from = std::max (mo.sections[i].from, mo.sections[i - 1].to);
		mo.sections.erase (std::remove_if (mo.sections.begin (), mo.sections.end (), [] (auto& s) { return s.to - s.from < 0.05; }), mo.sections.end ());
		mo.sectionSource = "markers";
		// bar lines of the time map, as seconds in the render
		double b = tm->barStartBeats (std::round (tm->secondsToBeats (r.from) * 480.0) / 480.0);
		if (tm->beatsToSeconds (b) < r.from - 1e-6)
			b += tm->barLengthBeats (b);
		mo.barNumber0 = barNumberOf (tm->format (tm->beatsToSeconds (b)));
		for (int guard = 0; tm->beatsToSeconds (b) < r.to - 1e-6 && guard < 20000; ++guard)
		{
			mo.barStarts.push_back (tm->beatsToSeconds (b) - r.from);
			b += tm->barLengthBeats (b);
		}
		P::TimeMap map = *tm;
		mo.position = [map, from = r.from] (double s) { return map.format (from + s); };
	}
	throwIfCancelled ();
	Audio::Form rf = Audio::form (ref, ro);
	throwIfCancelled ();
	Audio::Form mf = Audio::form (mix, mo);
	Audio::matchRepeats (rf, mf);
	throwIfCancelled ();
	Audio::measureKeysAndTempo (rf, ref);
	throwIfCancelled ();
	Audio::measureKeysAndTempo (mf, mix);
	if (tm && !mf.sections.empty ())
	{
		double bpm = 0; // the project's tempo at the start, for the tempo comparison
		double b0 = tm->secondsToBeats (projectFrom);
		bpm = 60.0 / (tm->beatsToSeconds (b0 + 1) - tm->beatsToSeconds (b0));
		mf.bpm = std::round (bpm * 10) / 10;
	}
	out["reference"] = Audio::formJson (rf);
	out["reference"]["file"] = refPath;
	json pj = Audio::formJson (mf);
	pj.update (out["project"]);
	out["project"] = pj;
	json cmp = Audio::compareForms (rf, mf);

	// --- the proposal in project terms: ranges, the parts there, and the calls that would do it (not made) ------
	if (tm && cmp.value ("comparable", false))
	{
		json tracks = P::overview (*tm).value ("tracks", json::array ());
		auto range = [&] (size_t j) { return std::make_pair (projectFrom + mf.sections[j].from, projectFrom + mf.sections[j].to); };
		auto partsIn = [&] (double x, double y, bool crossingOnly) {
			json list = json::array ();
			for (auto& t : tracks)
				for (auto& p : t.value ("parts", json::array ()))
				{
					double s = p.value ("start_s", 0.0), e = p.value ("end_s", 0.0);
					bool inside = s < y - 1e-6 && e > x + 1e-6;
					bool crossing = (s < x - 1e-6 && e > x + 1e-6) || (s < y - 1e-6 && e > y + 1e-6);
					if (crossingOnly ? crossing : inside)
						list.push_back ({{"id", p["id"]}, {"track", t.value ("name", "")}, {"start", p["start"]}, {"end", p["end"]}});
				}
			return list;
		};
		auto barsBack = [&] (double endS, double nBars) { // the position nBars before a bar line
			double b = tm->secondsToBeats (endS);
			for (int k = 0; k < (int)std::lround (nBars); ++k)
				b = tm->barStartBeats (b - 1e-6);
			return tm->beatsToSeconds (b);
		};
		auto isLowTrack = [] (const std::string& name) {
			std::string l;
			for (char c : name)
				l += (char)std::tolower ((unsigned char)c);
			for (const char* k : {"bass", "sub", "808", "kick", "bd"})
				if (l.find (k) != std::string::npos)
					return true;
			return false;
		};
		for (auto& p : cmp["proposal"])
		{
			std::string kind = p.value ("kind", "");
			if (p.contains ("project_section") && (kind == "shorten" || kind == "omit"))
			{
				size_t j = p["project_section"];
				auto [x, y] = range (j);
				double cutFrom = kind == "omit" ? x : barsBack (y, p.value ("project_bars", 0.0) - p.value ("reference_bars", 0.0));
				if (kind == "shorten" && !p.contains ("project_bars"))
					cutFrom = y - (p.value ("project_seconds", 0.0) - p.value ("reference_seconds", 0.0));
				p["range"] = {{"from", tm->format (cutFrom)}, {"to", tm->format (y)}};
				p["would_call"] = {{"tool", "edit_time"}, {"arguments", {{"action", "delete"}, {"from", tm->format (cutFrom)}, {"to", tm->format (y)}}}};
				p["at_risk"] = {{"removed_parts", partsIn (cutFrom, y, false)}, {"split_parts", partsIn (cutFrom, y, true)},
				                {"moves_earlier", "everything after " + tm->format (y) + ", markers included"}};
			}
			else if (kind == "lengthen" && p.contains ("project_section"))
			{
				size_t j = p["project_section"];
				auto [x, y] = range (j);
				p["range"] = {{"from", tm->format (x)}, {"to", tm->format (y)}};
				p["how"] = "insert time at the end of the section, then copy its last bars there (edit_time insert, edit_arrangement copy)";
				p["at_risk"] = {{"split_parts", partsIn (y, y, true)}, {"moves_later", "everything after " + tm->format (y)}};
			}
			else if (kind == "repeat")
			{
				json like = p.value ("repeat_project_section", json ());
				if (!like.is_number ())
					continue;
				auto [x, y] = range (like.get<size_t> ());
				double at = p["insert_before_project_section"].is_number () ? range (p["insert_before_project_section"].get<size_t> ()).first : projectFrom + mf.seconds;
				p["repeat_range"] = {{"from", tm->format (x)}, {"to", tm->format (y)}};
				p["insert_at"] = tm->format (at);
				p["parts_to_copy"] = partsIn (x, y, false);
				p["would_call"] = json::array ({{{"tool", "edit_time"}, {"arguments", {{"action", "insert"}, {"from", tm->format (at)}, {"to", tm->format (at + (y - x))}}}},
				                                {{"tool", "edit_arrangement"}, {"arguments", {{"op", "copy"}, {"to", tm->format (at)}, {"ids", "the ids of parts_to_copy"}}}}});
				p["at_risk"] = {{"split_parts", partsIn (at, at, true)}, {"moves_later", "everything after " + tm->format (at)},
				                {"note", "inserting time keeps tempo changes where they are in bars; parts crossing the insert point are split"}};
			}
			else if (kind == "delay_low_end" || kind == "earlier_low_end")
			{
				size_t f0 = p["from_project_section"], u = p["until_project_section"];
				double x = range (f0).first, y = range (std::min (u, mf.sections.size () - 1)).first;
				if (kind == "earlier_low_end")
					y = range (u).first;
				json parts = json::array ();
				for (auto& t : tracks)
					if (isLowTrack (t.value ("name", "")))
						for (auto& q : t.value ("parts", json::array ()))
							if (q.value ("start_s", 0.0) < y - 1e-6 && q.value ("end_s", 0.0) > x + 1e-6)
								parts.push_back ({{"id", q["id"]}, {"track", t.value ("name", "")}, {"start", q["start"]}, {"end", q["end"]}, {"muted", q.value ("muted", false)}});
				p["range"] = {{"from", tm->format (x)}, {"to", tm->format (y)}};
				if (kind == "delay_low_end")
				{
					p["low_parts_by_name"] = parts;
					if (parts.empty ())
						p["note"] = "no track is named like a bass or kick (bass, sub, 808, kick): choose the tracks";
					else
						p["would_call"] = {{"tool", "update_events"}, {"arguments", {{"changes", "[{id, muted: true}] for low_parts_by_name inside the range"}}}},
						p["note"] = "tracks chosen by name only; muting is reversible, parts crossing the range need a split first";
				}
				else
					p["note"] = "the project has no low end in this range yet: new material or copies of later bass parts would be needed";
			}
		}
	}
	out["comparison"] = cmp;
	out["note"] = "Measured values and inferred ones (tempo, boundaries, roles) are kept apart, with confidence. Nothing was "
	              "changed: the proposal only names the calls that would do it. The reference file is only read.";
	return out;
}

//------------------------------------------------------------------------
// Delivery sets (issue #66): named versions written outside the render cache, measured, with codec previews
//------------------------------------------------------------------------
#ifndef _WIN32
struct ProcessResult
{
	int status = -1;     // exit status, -1: could not start or was stopped
	std::string output;  // stderr and stdout (cut)
	bool timedOut = false;
};

/** Runs a program outside the Cubase process (posix_spawn), waits up to timeoutS; a cancelled call stops it. */
static ProcessResult runProcess (const std::vector<std::string>& argv, double timeoutS)
{
	ProcessResult r;
	char tmpl[] = "/tmp/cubase-mcp-proc-XXXXXX";
	int fd = mkstemp (tmpl);
	if (fd < 0)
	{
		r.output = "cannot create a temporary file";
		return r;
	}
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init (&fa);
	posix_spawn_file_actions_adddup2 (&fa, fd, 1);
	posix_spawn_file_actions_adddup2 (&fa, fd, 2);
	posix_spawn_file_actions_addopen (&fa, 0, "/dev/null", O_RDONLY, 0);
	std::vector<char*> args;
	for (auto& a : argv)
		args.push_back (const_cast<char*> (a.c_str ()));
	args.push_back (nullptr);
	pid_t pid = 0;
	int rc = posix_spawn (&pid, argv[0].c_str (), &fa, nullptr, args.data (), *_NSGetEnviron ()); // a bundle has no 'environ'
	posix_spawn_file_actions_destroy (&fa);
	if (rc != 0)
	{
		close (fd);
		unlink (tmpl);
		r.output = std::string ("cannot start ") + argv[0] + ": " + strerror (rc);
		return r;
	}
	auto start = std::chrono::steady_clock::now ();
	int st = 0;
	bool stopped = false;
	while (true)
	{
		pid_t w = waitpid (pid, &st, WNOHANG);
		if (w == pid)
			break;
		if (w < 0)
		{
			stopped = true;
			break;
		}
		bool late = std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count () > timeoutS;
		if (late || (tCall && tCall->cancelled))
		{
			kill (pid, SIGKILL);
			waitpid (pid, &st, 0);
			r.timedOut = late;
			stopped = true;
			break;
		}
		std::this_thread::sleep_for (std::chrono::milliseconds (40));
	}
	char buf[2048];
	lseek (fd, 0, SEEK_SET);
	ssize_t n = read (fd, buf, sizeof (buf) - 1);
	r.output = n > 0 ? Delivery::validUtf8 (std::string (buf, (size_t)n)) : ""; // goes into JSON answers
	while (!r.output.empty () && (r.output.back () == '\n' || r.output.back () == ' '))
		r.output.pop_back ();
	close (fd);
	unlink (tmpl);
	r.status = stopped ? -1 : (WIFEXITED (st) ? WEXITSTATUS (st) : -1);
	return r;
}
#endif

struct Codec
{
	const char *name, *fileType, *dataFormat, *ext;
	int bitrate;
};
static const Codec kCodecs[] = {{"aac", "m4af", "aac", "m4a", 256000}, {"mp3", "MPG3", ".mp3", "mp3", 320000}, {"opus", "caff", "opus", "caf", 160000}};

#ifndef _WIN32
static std::string afconvertPath ()
{
	const char* env = getenv ("CUBASE_MCP_AFCONVERT"); // tests: a missing encoder
	return env && *env ? env : "/usr/bin/afconvert";
}
#endif

/** Encodes one verified WAV to each codec (separate process), decodes it again and compares with the PCM
 *  source. The source is only read; previews go to previewDir, decoded copies to a temporary folder. */
/** replace: whether a file already there may be replaced (cubase-mcp's own cache, or the caller said overwrite);
 *  otherwise a preview whose name is taken is not written */
static json codecPreviews (const std::string& wav, const Audio::Buffer& src, const json& srcResult, const json& codecs, const std::string& previewDir,
                           bool replace)
{
	namespace fs = std::filesystem;
	json out = json::array ();
	std::error_code ec;
	const auto dirPath = fs::u8path (previewDir);
	const auto source = fs::u8path (wav);
	fs::create_directories (dirPath, ec);
#ifdef _WIN32
	using ProcessResult = WindowsCodec::Result;
	auto cancelled = [] { return tCall && tCall->cancelled; };
	bool haveConv = fs::is_regular_file (WindowsCodec::encoder (), ec);
	const std::string missingEncoder = "no FFmpeg encoder (set CUBASE_MCP_FFMPEG to its absolute path)";
#else
	std::string conv = afconvertPath ();
	const std::string missingEncoder = "no encoder: " + conv + " is missing (it ships with macOS)";
	bool haveConv = access (conv.c_str (), X_OK) == 0;
#endif
	for (auto& c : codecs)
	{
		std::string want = c.is_string () ? c.get<std::string> () : "";
		const Codec* k = nullptr;
		for (auto& x : kCodecs)
			if (want == x.name)
				k = &x;
		json one = {{"codec", want}};
		if (!k)
		{
			one["available"] = false, one["why"] = "unknown codec (aac, mp3 or opus)";
			out.push_back (one);
			continue;
		}
		if (!haveConv)
		{
			one["available"] = false, one["why"] = missingEncoder;
			out.push_back (one);
			continue;
		}
		throwIfCancelled ();
		// Ogg carries the Opus pre-skip and final granule position for FFmpeg.
		const char* ext = k->ext;
#ifdef _WIN32
		if (want == "opus") ext = "opus";
#endif
		auto leaf = source.stem ().u8string () + "." + ext;
		fs::path dst = dirPath / fs::u8path (leaf);
		fs::path tmp = dirPath / fs::u8path (".encoding-" + leaf);
		if (!replace && fs::exists (fs::symlink_status (dst, ec)))
		{
			one["available"] = false;
			one["why"] = "there is already a file " + dst.u8string () + ": nothing was replaced (remove it, or choose another folder)";
			out.push_back (one);
			continue;
		}
		fs::remove (tmp, ec);
		ProcessResult enc;
		int kbps = k->bitrate;
		for (int rate : {k->bitrate, k->bitrate * 3 / 4, k->bitrate / 2, k->bitrate / 4}) // low sample rates take lower bit rates
		{
			fs::remove (tmp, ec);
#ifdef _WIN32
			enc = WindowsCodec::convert (source, tmp, want, rate, cancelled);
#else
#ifdef CUBASE_MCP_LAME_EXECUTABLE
			// Local builds can select an MP3 encoder at configure time. Core Audio
			// on macOS commonly supports decoding MP3 but not encoding it.
			if (want == "mp3")
			{
				one["encoder"] = "lame";
				enc = runProcess ({CUBASE_MCP_LAME_EXECUTABLE, "--silent", "--cbr", "-b", std::to_string (rate / 1000),
				                   source.string (), tmp.string ()}, 600);
			}
			else
#endif
				enc = runProcess ({conv, "-f", k->fileType, "-d", k->dataFormat, "-b", std::to_string (rate), wav, tmp.string ()}, 600);
#endif
			throwIfCancelled ();
			kbps = rate;
			if (enc.status == 0 || enc.timedOut || enc.output.find ("fmt?") != std::string::npos)
				break; // done, or this format cannot be written at all
		}
		if (enc.status != 0 || !fs::exists (tmp, ec) || fs::file_size (tmp, ec) == 0)
		{
			fs::remove (tmp, ec);
			one["available"] = false;
			one["why"] = enc.timedOut ? "the encoder took longer than 10 minutes" : "the encoder cannot encode " + want + " here" +
			             (enc.output.empty () ? "" : " (" + utf8Prefix (enc.output, 160) + ")");
			out.push_back (one);
			continue;
		}
		bool taken = false; // a file that appeared while the encoder ran is not replaced either
		if (!replace)
		{
#ifdef _WIN32
			taken = !MoveFileExW (tmp.c_str (), dst.c_str (), MOVEFILE_COPY_ALLOWED) && GetLastError () == ERROR_ALREADY_EXISTS;
			if (!taken && fs::exists (tmp, ec))
				ec = std::make_error_code (std::errc::io_error);
#else
			if (renamex_np (tmp.c_str (), dst.c_str (), RENAME_EXCL) != 0)
				taken = errno == EEXIST, ec = std::error_code (errno, std::generic_category ());
#endif
		}
		else
			fs::rename (tmp, dst, ec);
		if (taken || ec)
		{
			one["available"] = false;
			one["why"] = taken ? "there is already a file " + dst.u8string () + ": nothing was replaced (remove it, or choose another folder)"
			                   : "cannot publish encoded file: " + ec.message ();
			fs::remove (tmp, ec);
			out.push_back (one);
			continue;
		}
		one["available"] = true;
		one["file"] = dst.u8string ();
		one["kbps"] = kbps / 1000;
#ifdef _WIN32
		auto work = windowsData () / "cache" / ("decode-" + std::to_string (GetCurrentProcessId ()) + "-" +
		            std::to_string (GetCurrentThreadId ()) + "-" + std::to_string (GetTickCount64 ()));
		fs::create_directories (work.parent_path (), ec);
		std::string dir = fs::create_directory (work, ec) ? work.u8string () : "";
#else
		char dtmpl[] = "/tmp/cubase-mcp-decode-XXXXXX";
		std::string dir = mkdtemp (dtmpl) ? dtmpl : "";
#endif
		if (dir.empty ())
		{
			one["why"] = "cannot create decoding directory";
			out.push_back (one);
			continue;
		}
		std::string decoded = dir + "/decoded.wav";
#ifdef _WIN32
		auto dec = WindowsCodec::convert (dst, fs::u8path (decoded), "wav", 0, cancelled);
#else
		auto dec = runProcess ({conv, "-f", "WAVE", "-d", "LEF32", dst.string (), decoded}, 600);
#endif
		if (dec.status != 0)
			one["why"] = "encoded, but decoding failed" + (dec.output.empty () ? std::string () : " (" + utf8Prefix (dec.output, 160) + ")");
		else
			try
			{
				Audio::Buffer d = Audio::read (decoded);
#ifdef _WIN32
				// FFmpeg can decode the final AAC-LC frame in full. Account
				// only for the exact rounding to a 1024-sample boundary.
				const auto padding = (1024 - src.frames () % 1024) % 1024;
				if (want == "aac" && padding && d.sampleRate == src.sampleRate && d.frames () == src.frames () + padding)
				{
					one["decoder_padding_samples"] = padding;
					for (auto& channel : d.channels) channel.resize (src.frames ());
				}
#endif
				one.update (Audio::compareDecoded (src, srcResult, d));
			}
			catch (const std::exception& e)
			{
				one["why"] = std::string ("the decoded preview cannot be read: ") + e.what ();
			}
		if (!dir.empty ())
			fs::remove_all (fs::u8path (dir), ec);
		throwIfCancelled ();
		out.push_back (one);
	}
	return out;
}

/** Measures one delivery file: format, length against the expected length, loudness, peaks, silence, clipping. */
static json measureDelivery (const std::string& name, const std::string& file, double expectedSeconds, Audio::Buffer& buf, json& analysis)
{
	json v = {{"name", name}, {"file", file}};
	json problems = json::array ();
	try
	{
		v["sample_format"] = Audio::fileFormat (file).sampleFormat;
		buf = Audio::read (file);
		analysis = Audio::analyze (buf);
	}
	catch (const std::exception& e)
	{
		v["verified"] = false;
		v["problems"] = json::array ({std::string ("cannot read it: ") + e.what ()});
		return v;
	}
	double secs = buf.seconds ();
	v["sample_rate"] = buf.sampleRate;
	v["channels"] = buf.channels.size ();
	v["frames"] = buf.frames ();
	v["seconds"] = std::round (secs * 1000) / 1000;
	if (expectedSeconds > 0)
	{
		v["expected_seconds"] = std::round (expectedSeconds * 1000) / 1000;
		if (std::fabs (secs - expectedSeconds) > 2.0 / buf.sampleRate + 0.001)
			problems.push_back ("length " + std::to_string (secs) + " s, expected " + std::to_string (expectedSeconds) + " s");
	}
	v["integrated_lufs"] = analysis["loudness"]["integrated_lufs"];
	v["true_peak_dbtp"] = analysis["level"]["true_peak_dbtp"];
	v["peak_dbfs"] = analysis["level"]["peak_dbfs"];
	v["clipped_samples"] = analysis["level"]["clipped_samples"];
	v["silent"] = analysis.value ("silent", false);
	if (v["silent"].get<bool> ())
		problems.push_back ("silent: is anything audible in this version (muted tracks, an instrument still loading)?");
	if (analysis["level"]["clipped_samples"].get<long> () > 0)
		problems.push_back ("clipped: " + std::to_string (analysis["level"]["clipped_samples"].get<long> ()) + " samples at full scale");
	auto tp = analysis["level"]["true_peak_dbtp"];
	if (tp.is_number () && tp.get<double> () > -1.0)
		v["note"] = "true peak above -1 dBTP: lossy versions may clip (see previews)";
	v["problems"] = problems;
	v["verified"] = problems.empty ();
	return v;
}

/** Whether every verified version lines up: same sample rate, channels and number of samples (same start). */
static json alignmentOf (const json& versions)
{
	std::set<std::string> shapes;
	for (auto& v : versions)
		if (v.value ("verified", false))
			shapes.insert (std::to_string (v.value ("sample_rate", 0.0)) + "/" + std::to_string (v.value ("channels", 0)) + "/" + std::to_string (v.value ("frames", 0)));
	if (std::any_of (versions.begin (), versions.end (), [] (const json& v) { return !v.value ("verified", false); }))
		return {{"aligned", false}, {"why", "not all versions passed verification"}};
	if (shapes.empty ())
		return {{"aligned", false}, {"why", "no verified version"}};
	if (shapes.size () == 1)
		return {{"aligned", true}, {"why", "every verified version has the same sample rate, channels and length; rendered from the same start, they line up on import"}};
	return {{"aligned", false}, {"why", "the verified versions differ in sample rate, channels or length"}};
}

// Exact reconstruction uses the written WAVs in the declared stem order.
// Never normalize, shift, fit gain or render another performance here.
static json reconstruction (const json& files)
{
	std::string mix;
	std::vector<std::string> stems;
	std::set<std::string> paths;
	for (const auto& entry : files)
	{
		if (!entry.is_object () || !entry.contains ("role")) continue;
		auto role = entry.at ("role").get<std::string> ();
		auto file = entry.at ("file").get<std::string> ();
		if (!paths.insert (std::filesystem::u8path (file).lexically_normal ().u8string ()).second)
			throw std::runtime_error ("duplicate file in reconstruction");
		if (role == "stem") stems.push_back (file);
		else if (role == "mix" && mix.empty ()) mix = file;
		else throw std::runtime_error ("use one role mix and at least two role stem files");
	}
	if (paths.empty ()) return nullptr;
	if (mix.empty () || stems.size () < 2)
		throw std::runtime_error ("reconstruction needs one mix and at least two stems");
	json result = {{"mix", mix}, {"stems", stems}, {"status", "incompatible"}, {"identical", nullptr}};
	try
	{
		auto load = [] (const std::string& path) {
			throwIfCancelled ();
			auto header = Audio::fileFormat (path);
			if (!header.floatWave32 ())
				throw std::runtime_error ("exact float stem check requires native float32 WAV files");
			return Audio::read (path);
		};
		auto sum = load (stems.front ());
		for (size_t i = 1; i < stems.size (); ++i) Audio::sumAligned (sum, load (stems[i]));
		auto ref = load (mix);
		if (sum.sampleRate != ref.sampleRate || sum.frames () != ref.frames () || sum.channels.size () != ref.channels.size ())
			throw std::runtime_error ("mix and stems must match in rate, length and channels");
		double peak = 0;
		size_t count = 0, first = ref.frames ();
		for (size_t ch = 0; ch < ref.channels.size (); ++ch)
			for (size_t i = 0; i < ref.frames (); ++i)
			{
				double d = std::abs ((double)sum.channels[ch][i] - ref.channels[ch][i]);
				if (!std::isfinite (d)) throw std::runtime_error ("non-finite sample");
				if (d != 0)
				{
					++count;
					first = std::min (first, i);
					peak = std::max (peak, d);
				}
			}
		result["identical"] = count == 0;
		result["status"] = count == 0 ? "exact" : "different";
		result["different_samples"] = count;
		result["max_abs_error"] = peak;
		if (count) result["first_difference_frame"] = first;
	}
	catch (const Cancelled&) { throw; }
	catch (const std::exception& e) { result["reason"] = e.what (); }
	return result;
}

static json checkDelivery (const json& a)
{
	if (!a.contains ("files") || !a["files"].is_array () || a["files"].empty () || a["files"].size () > 16)
		throw std::runtime_error ("'files': 1 to 16 audio files (paths, or {name, file})");
	double expected = a.contains ("expected_seconds") ? a["expected_seconds"].get<double> () : 0.0;
	json codecs = a.value ("encode", json::array ());
	std::string previewDir = a.value ("preview_folder", (renderCache ().parent_path () / "previews").u8string ());
	// The default is an internal cache. Only client-selected destinations
	// must be outside the settings tree, which also contains the Windows cache.
	if (a.contains ("preview_folder"))
		if (std::string why = outputFolderRefusal (std::filesystem::u8path (previewDir), "preview_folder"); !why.empty ())
			throw std::runtime_error (why);
	json versions = json::array ();
	for (auto& f : a["files"])
	{
		throwIfCancelled ();
		std::string file = f.is_string () ? f.get<std::string> () : f.value ("file", "");
		const auto path = std::filesystem::u8path (file);
		if (!path.is_absolute () || file.find ('\0') != std::string::npos)
			throw std::runtime_error ("files: every entry is an absolute path or {name, file}, got " + f.dump ());
		auto name = path.stem ().u8string ();
		if (f.is_object ()) name = f.value ("name", name);
		Audio::Buffer buf;
		json res;
		json v = measureDelivery (name, file, expected, buf, res);
		if (v.value ("verified", false) && !codecs.empty ())
			v["previews"] = codecPreviews (file, buf, res, codecs, previewDir, !a.contains ("preview_folder"));
		versions.push_back (v);
	}
	json out = {{"versions", versions}, {"alignment", alignmentOf (versions)}};
	auto sum = reconstruction (a.at ("files"));
	if (!sum.is_null ()) out["reconstruction"] = sum;
	if (!codecs.empty ())
		out["preview_folder"] = previewDir;
	out["note"] = "The files are only read; previews are written to preview_folder and decoded copies are removed.";
	return out;
}

static std::string nowIso ();
/** What a set wrote so far, next to the files, rewritten after every version: the outputs stay identifiable when the
 *  call is cancelled and its answer never arrives. */
static void writeManifest (const std::filesystem::path& path, const std::string& project, const json& range, const json& results)
{
	json m = {{"project", project}, {"range", range}, {"written", nowIso ()}, {"versions", json::array ()}};
	for (auto& r : results)
	{
		json v = {{"name", r.value ("name", "")}, {"file", r.value ("file", "")}, {"verified", r.value ("verified", false)}, {"status", r.value ("status", "")}};
		for (const char* k : {"seconds", "frames", "sample_rate", "sample_format", "project_sample_rate", "host_sample_rate", "host_sample_format", "resampled", "channels", "integrated_lufs", "true_peak_dbtp", "clipped_samples", "silent", "problems"})
			if (r.contains (k))
				v[k] = r[k];
		m["versions"].push_back (v);
	}
	// a temporary file of its own (mkstemp: never an existing file or a link someone placed), then renamed over
#ifdef _WIN32
	std::wstring tmp = path.wstring () + L".XXXXXX";
	int fd = _wmktemp_s (tmp.data (), tmp.size () + 1) ? -1 : _wopen (tmp.c_str (), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
	std::string tmp = path.string () + ".XXXXXX";
	int fd = mkstemp (tmp.data ());
#endif
	if (fd < 0)
		return;
	std::string text = m.dump (2) + "\n";
#ifdef _WIN32
	bool ok = _write (fd, text.data (), (unsigned)text.size ()) == (int)text.size ();
#else
	bool ok = write (fd, text.data (), text.size ()) == (ssize_t)text.size ();
#endif
	close (fd);
	std::error_code ec;
	if (ok)
		std::filesystem::rename (tmp, path, ec);
	if (!ok || ec)
		std::filesystem::remove (tmp, ec);
}

/** The mixer state a delivery must leave as it found it: mute and solo per channel. */
static json muteSoloState ()
{
	json m = json::object ();
	for (auto& c : P::getMixer (json::object ()).value ("channels", json::array ()))
		if (c.contains ("id"))
			m[c["id"].get<std::string> ()] = {{"mute", c.value ("mute", false)}, {"solo", c.value ("solo", false)}};
	return m;
}

static json exportDelivery (const json& a)
{
	namespace fs = std::filesystem;
	auto tm = timeMap ();
	json ov = P::overview (tm);
	json mixer = muteSoloState ();
	std::vector<Delivery::Track> tracks;
	for (auto& t : ov.value ("tracks", json::array ()))
	{
		Delivery::Track d {t.value ("id", ""), t.value ("name", ""), t.value ("type", ""), t.value ("index", 0L), false};
		if (mixer.contains (d.id))
			d.muted = mixer[d.id].value ("mute", false);
		tracks.push_back (d);
	}
	const json brief = P::projectBrief ();
	const std::string project = brief.value ("name", "");
	const json projectRate = brief.value ("sample_rate", json ());
	std::vector<std::string> setErrors;
	auto plan = Delivery::plan (tracks, a.value ("versions", json ()), Delivery::safeFileName (project), setErrors);
	std::set<std::string> singers;
	if (plan.size () > 1)
		for (const auto& t : tracks)
			if (t.type == "instrument" && !t.muted)
			{
				json ins = checked (P::getInserts ({{"track", t.id}}));
				const auto label = ins.value ("instrument", json ());
				if (label.is_string () && Delivery::lowerCase (label.get<std::string> ()).find ("omnivocal") != std::string::npos &&
				    std::any_of (plan.begin (), plan.end (), [&] (const auto& v) {
					    return v.fullMix || std::find (v.ids.begin (), v.ids.end (), t.id) != v.ids.end ();
				    }))
					singers.insert (t.id);
			}
	if (!singers.empty ())
	{
		auto channels = checked (P::getMixer (json::object ())).at ("channels");
		for (const auto& ch : channels)
			if (ch.value ("solo", false))
				setErrors.push_back ("Clear solo before exporting shared Omnivocal stems");
		for (const auto& t : tracks)
		{
			if (t.type == "midi" && !t.muted)
				for (const auto& tr : ov.at ("tracks"))
					if (tr.at ("id") == t.id && !tr.value ("parts", json::array ()).empty ())
						setErrors.push_back ("Cannot isolate external MIDI in a shared vocal mix: " + t.name);
			if (!Delivery::source (t.type) || t.muted)
				continue;
			for (const auto& ch : channels)
				if (ch.value ("id", "") == t.id)
					for (const auto& target : tracks)
						if ((target.type == "group" || target.type == "fx") && ch.value ("output", json ()) == target.name)
							setErrors.push_back ("Shared Omnivocal delivery needs direct outputs: " + t.name);
			for (auto& send : checked (P::getSends ({{"track", t.id}})).value ("sends", json::array ()))
				if (send.value ("on", false) && send.value ("destination", json ()).is_string ())
					setErrors.push_back ("Cannot sum shared effect paths separately: " + t.name);
		}
		for (const auto& v : plan)
			for (const auto& id : v.ids)
				for (const auto& t : tracks)
					if (t.id == id && !Delivery::source (t.type))
						setErrors.push_back ("Choose source tracks instead of a group or return for shared Omnivocal delivery");
	}
	// --- the common range: read once, so every version has the same start and end -------------------------
	double from = 0, to = 0;
	if (a.contains ("from") || a.contains ("to"))
	{
		if (!a.contains ("from") || !a.contains ("to"))
			throw std::runtime_error ("give both 'from' and 'to', or neither (locators)");
		from = tm.parsePosition (a["from"]);
		to = tm.parsePosition (a["to"]);
	}
	else
	{
		auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		from = g.value ("left_locator_time", 0.0);
		to = g.value ("right_locator_time", 0.0);
	}
	double tail = a.value ("tail_s", 0.0);
	if (tail < 0 || tail > 60)
		setErrors.push_back ("tail_s: 0 to 60 seconds after 'to' for reverb and delay tails");
	if (!(to > from))
		setErrors.push_back ("the range is empty: 'to' must be after 'from' (or set the locators)");
#ifdef _WIN32
	const std::string homeDir = envUtf8 ("USERPROFILE");
#else
	const std::string homeDir = getenv ("HOME") ? getenv ("HOME") : "";
#endif
	fs::path folder = a.contains ("folder") ? fs::u8path (a["folder"].get<std::string> ())
	                                         : fs::u8path (homeDir.empty () ? "/tmp" : homeDir) / "Music" / "Cubase MCP Deliveries" / Delivery::safeFileName (project.empty () ? "Project" : project);
	if (std::string why = outputFolderRefusal (folder, "folder"); !why.empty ())
		setErrors.push_back (why);
	std::error_code ec;
	if (folder.lexically_normal ().u8string ().rfind (renderCache ().u8string (), 0) == 0)
		setErrors.push_back ("folder: not the rolling render cache (its files are deleted after 50 renders)");
	bool overwrite = a.value ("overwrite", false);
	json soloOn = json::array ();
	for (auto& [id, st] : mixer.items ())
		if (st.value ("solo", false))
			for (auto& t : tracks)
				if (t.id == id)
					soloOn.push_back (t.name);
	json versions = json::array ();
	bool blocked = !setErrors.empty ();
	for (auto& v : plan)
	{
		fs::path file = folder / fs::u8path (v.file);
		if (fs::exists (file, ec))
			(overwrite ? v.warnings : v.errors).push_back ("'" + file.u8string () + "' exists" + (overwrite ? ": it will be replaced" : ": choose another name or folder, or overwrite: true"));
		if (v.fullMix && !soloOn.empty ())
			v.warnings.push_back ("solo is on in the mixer (" + soloOn[0].get<std::string> () + (soloOn.size () > 1 ? " and others" : "") +
			                      "): the full mix plays only the soloed tracks");
		json j = {{"name", v.name}, {"file", file.u8string ()}, {"plays", v.fullMix ? json ("the whole mix, as it is") : json (v.names)}};
		if (!v.fullMix)
			j["track_ids"] = v.ids;
		if (!v.leftOut.empty ())
			j["left_out"] = v.leftOut;
		if (v.gainDb != 0)
			j["gain_db"] = v.gainDb, j["format"] = "32-bit float WAV (the gain is applied to the rendered file, not in Cubase)";
		if (!v.warnings.empty ())
			j["warnings"] = v.warnings;
		if (!v.errors.empty ())
			j["errors"] = v.errors, blocked = true;
		versions.push_back (j);
	}
	json range = {{"from", tm.format (from)}, {"to", tm.format (to)}, {"tail_s", tail}, {"render_to", tm.format (to + tail)},
	              {"seconds", std::round ((to + tail - from) * 1000) / 1000}};
	range["project_sample_rate"] = projectRate;
	range["shared_omnivocal_tracks"] = singers;
	json out = {{"project", project}, {"range", range}, {"folder", folder.u8string ()}, {"versions", versions}};
	if (!setErrors.empty ())
		out["errors"] = setErrors;
	out["routing"] = "Each version solos its tracks for the render (groups and FX channels follow them, so a shared reverb "
	                 "carries only what they send); solo buttons are restored after each render, mutes, routing and locators "
	                 "are not touched.";
	if (!singers.empty ())
		out["routing"] = "One isolated print per Omnivocal track, summed with the selected backing in float. Use a linear output bus without master processing.";
	if (!a.value ("confirm", false) || blocked)
	{
		out["preview"] = true;
		out["next"] = blocked ? "fix the errors, then preview again" : "export_delivery with the same arguments and confirm: true renders and writes these files";
		return out;
	}

	// --- export ------------------------------------------------------------------------------------------------
	fs::create_directories (folder, ec);
	if (ec)
		throw std::runtime_error ("cannot create " + folder.u8string () + ": " + ec.message ());
	std::string before = P::fingerprint (tm);
	json results = json::array ();
	json codecs = a.value ("encode", json::array ());
	bool cancelled = false;
	// This cache belongs to one export. Never apply a version gain to an original print.
	std::map<std::vector<std::string>, Render> prints;
	std::set<std::vector<std::string>> attempted;
	auto deliveryRender = [&] (const Delivery::Version& v) {
		json ra = {{"from", seconds (from)}, {"to", seconds (to + tail)}, {"_match_project_rate", true}};
		if (!v.fullMix)
			ra["tracks"] = v.ids;
		auto parts = Delivery::partition (v, tracks, singers);
		if (P::projectId () != brief.at ("id") || P::projectBrief ().value ("sample_rate", json ()) != projectRate)
			throw std::runtime_error ("project or project rate changed during delivery");
		if (singers.empty () || parts.empty ())
			return renderMix (ra, tm, "wav");
		Render result;
		Audio::Buffer sum;
		for (const auto& ids : parts)
		{
			throwIfCancelled ();
			if (!prints.count (ids))
			{
				if (!attempted.insert (ids).second)
					throw std::runtime_error ("shared print failed earlier in this delivery");
				ra["tracks"] = ids;
				prints.emplace (ids, renderMix (ra, tm, "wav"));
			}
			const Render& part = prints.at (ids);
			if (sum.channels.empty ())
			{
				result = part;
				sum = Audio::read (part.file);
			}
			else
				Audio::sumAligned (sum, Audio::read (part.file));
		}
		result.tracks = v.fullMix ? json (nullptr) : json (v.ids);
		const auto stage = fs::path (result.file + ".sum.wav");
		try
		{
			Audio::writeFloatWav (stage.u8string (), sum);
			result.file = moveToRenderCache (stage.string ());
			writeRenderMeta (result, tm);
			tRendered.push_back (result.file);
		}
		catch (...) { fs::remove (stage, ec); throw; }
		return result;
	};
	const auto manifestPath = folder / fs::u8path (Delivery::safeFileName ((project.empty () ? "" : project + " - ") + "delivery.json"));
	tStages = (int)plan.size ();
	for (size_t i = 0; i < plan.size (); ++i)
	{
		auto& v = plan[i];
		fs::path file = folder / fs::u8path (v.file);
		json r = {{"name", v.name}, {"file", file.u8string ()}};
		if (cancelled)
		{
			r["status"] = "not rendered (cancelled)";
			results.push_back (r);
			continue;
		}
		tStage = (int)i;
		bool written = false;
		fs::path tmp = folder / fs::u8path (".writing-" + v.file);
		try
		{
			throwIfCancelled ();
			auto rendered = deliveryRender (v);
			throwIfCancelled ();
			if (!overwrite && fs::exists (file, ec))
				throw std::runtime_error ("'" + file.u8string () + "' appeared meanwhile; not replaced");
			// Keep the exact delivery in the bounded render cache, including gain.
			// Never allow preview_audio to read arbitrary delivery paths.
			bool cached = false;
			try { cachedRender (rendered.file, "file"); cached = true; }
			catch (const std::runtime_error&) {} // cache unavailable, still deliver the WAV
			if (v.gainDb != 0 && !cached)
				Audio::writeFloatWav (tmp.u8string (), Audio::withGain (Audio::read (rendered.file), v.gainDb));
			else
			{
				if (v.gainDb != 0)
				{
					Audio::writeFloatWav (rendered.file, Audio::withGain (Audio::read (rendered.file), v.gainDb));
					writeRenderMeta (rendered, tm);
				}
				fs::copy_file (rendered.file, tmp, fs::copy_options::overwrite_existing, ec);
				if (ec)
					throw std::runtime_error ("cannot write " + tmp.u8string () + ": " + ec.message ());
			}
			if (tCall && tCall->cancelled)
			{
				fs::remove (tmp, ec);
				throw Cancelled ();
			}
			fs::rename (tmp, file, ec);
			if (ec)
				throw std::runtime_error ("cannot write " + file.u8string () + ": " + ec.message ());
			written = true;
			Audio::Buffer buf;
			json res;
			r = measureDelivery (v.name, file.u8string (), to + tail - from, buf, res);
			r["host_sample_rate"] = rendered.hostRate;
			r["host_sample_format"] = rendered.hostSampleFormat;
			r["project_sample_rate"] = projectRate;
			r["resampled"] = rendered.hostRate != rendered.exportRate;
			if (projectRate.is_number () && r["sample_rate"] != projectRate)
			{
				r["verified"] = false;
				r["problems"].push_back ("file does not match project sample rate");
			}
			r["status"] = r.value ("verified", false) ? "written and verified" : "written, with problems";
			if (cached && !rendered.revision.empty ())
				r["preview_audio"] = {{"file", rendered.file}, {"revision", rendered.revision}};
			if (r.value ("verified", false) && !codecs.empty ())
				r["previews"] = codecPreviews (file.u8string (), buf, res, codecs, (folder / "previews").u8string (), overwrite);
		}
		catch (const Cancelled&)
		{
			cancelled = true;
			if (written)
			{ // the file is complete; only its check or previews were stopped
				Audio::Buffer buf;
				json res;
				r = measureDelivery (v.name, file.u8string (), to + tail - from, buf, res);
				r["status"] = "written; previews cancelled";
			}
			else
				r["status"] = "cancelled while rendering: no file";
		}
		catch (const std::exception& e)
		{
			fs::remove (tmp, ec); // never leave a half-written file behind
			r["status"] = "failed";
			r["problems"] = json::array ({e.what ()});
			r["verified"] = false;
		}
		results.push_back (r);
		// Commit the cancelled set once, including every unstarted version.
		if (!cancelled)
			writeManifest (manifestPath, project, range, results);
	}
	if (cancelled)
		writeManifest (manifestPath, project, range, results);
	tStage = 0;
	tStages = 1;
	json after;
	try
	{
		bool same = P::fingerprint (tm) == before;
		json mixNow = muteSoloState ();
		json changed = json::array ();
		for (auto& [id, st] : mixer.items ())
			if (!mixNow.contains (id) || mixNow[id] != st)
				changed.push_back (id);
		after = {{"unchanged", same && changed.empty ()}, {"content_unchanged", same}, {"mute_solo_changed", changed}};
	}
	catch (const std::exception& e)
	{
		after = {{"unchanged", nullptr}, {"why", std::string ("cannot be read: ") + e.what ()}};
	}
	json done = {{"project", project}, {"range", range}, {"folder", folder.u8string ()}, {"versions", results},
	             {"manifest", manifestPath.u8string ()},
	             {"alignment", alignmentOf (results)}, {"session", after}};
	done["shared_prints"] = json::array ();
	for (const auto& entry : prints)
		done["shared_prints"].push_back ({{"tracks", entry.first}, {"revision", entry.second.revision}});
	int ok = 0;
	for (auto& r : results)
		ok += r.value ("verified", false);
	done["summary"] = std::to_string (ok) + " of " + std::to_string (results.size ()) + " versions written and verified" +
	                  (cancelled ? "; cancelled, the files written before stay" : "");
	if (cancelled)
		done["cancelled"] = true;
	return done;
}

//------------------------------------------------------------------------
// Many times against one tempo and signature snapshot (issue #78)
//------------------------------------------------------------------------
static json mapProjectTime (const json& a)
{
	auto tm = timeMap (); // one snapshot for the whole batch
	json r = TimeBatch::map (tm, a);
	json d = tm.describe ();
	int ramps = 0;
	for (auto& t : d.value ("tempo", json::array ()))
		ramps += t.value ("ramp", false);
	r["time_map"] = {{"tempo_events", d.value ("tempo", json::array ()).size ()}, {"ramps", ramps},
	                 {"signatures", d.value ("time_signature", json::array ()).size ()},
	                 {"tempo_track", P::fixedTempo () ? "off (fixed tempo)" : "on"}};
	try
	{
		json pb = P::projectBrief ();
		if (pb.value ("open", json ()) == true)
			r["project"] = {{"id", pb["id"]}, {"name", pb["name"]}};
	}
	catch (const std::exception&)
	{
	}
	return r;
}

//------------------------------------------------------------------------
// Listening views of one passage: full mix, solos, mix-minus (issue #75)
//------------------------------------------------------------------------
static json renderContexts (const json& a)
{
	auto tm = timeMap ();
	json pb = P::projectBrief ();
	if (pb.value ("open", json ()) != true)
		throw std::runtime_error ("no project is open in Cubase");
	std::string projectId = pb.value ("id", ""), project = pb.value ("name", "");
	json ov = P::overview (tm);
	json mixer = muteSoloState ();
	std::vector<Delivery::Track> tracks;
	for (auto& t : ov.value ("tracks", json::array ()))
	{
		Delivery::Track d {t.value ("id", ""), t.value ("name", ""), t.value ("type", ""), t.value ("index", 0L), false};
		if (mixer.contains (d.id))
			d.muted = mixer[d.id].value ("mute", false);
		tracks.push_back (d);
	}
	// --- everything is checked before the first render ---------------------------------------------------------
	std::vector<std::string> errors;
	auto views = Delivery::contextViews (tracks, a.value ("views", json ()), errors);
	double from = 0, to = 0;
	if (!a.contains ("from") || !a.contains ("to"))
		errors.push_back ("give 'from' and 'to': the passage every view plays");
	else
	{
		from = tm.parsePosition (a["from"]);
		to = tm.parsePosition (a["to"]);
		if (!(to > from))
			errors.push_back ("'to' must be after 'from'");
	}
	double pre = a.value ("pre_roll_s", 0.0), tail = a.value ("tail_s", 0.0);
	if (pre < 0 || pre > 8)
		errors.push_back ("pre_roll_s: 0 to 8 seconds before 'from'");
	if (tail < 0 || tail > 10)
		errors.push_back ("tail_s: 0 to 10 seconds after 'to'");
	double start = std::max (0.0, from - pre), end = to + tail;
	if (errors.empty () && end - start > 60)
		errors.push_back ("a view is at most 60 seconds with pre-roll and tail (this one is " + std::to_string ((int)std::ceil (end - start)) +
		                  "); give a shorter passage, or use export_mix / export_delivery for longer renders");
	if (!errors.empty ())
	{
		std::string msg = "nothing rendered: ";
		for (size_t i = 0; i < errors.size (); ++i)
			msg += (i ? "; " : "") + errors[i];
		throw std::runtime_error (msg);
	}
	std::vector<std::string> soloOn;
	for (auto& [id, st] : mixer.items ())
		if (st.value ("solo", false))
			for (auto& t : tracks)
				if (t.id == id)
					soloOn.push_back (t.name);
	auto locators = [] () {
		auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		return json {{"left", g.value ("left_locator_time", 0.0)}, {"right", g.value ("right_locator_time", 0.0)}};
	};
	json locBefore = locators ();
	// side-chains of the tracks the views play: a key that is not audible in a view may be missing from it
	std::map<std::string, std::vector<std::pair<std::string, std::vector<std::string>>>> keyed; // track id -> (plug-in, key tracks)
	{
		std::set<std::string> played;
		for (auto& v : views)
			played.insert (v.ids.begin (), v.ids.end ());
		for (auto& id : played)
			try
			{
				for (auto& i : P::getInserts ({{"track", id}}).value ("inserts", json::array ()))
					if (i.contains ("sidechain") && i["sidechain"].value ("active", false))
					{
						std::vector<std::string> keys;
						for (auto& s : i["sidechain"].value ("sources", json::array ()))
							keys.push_back (s.value ("track", ""));
						keyed[id].push_back ({i.value ("plugin", std::string ("a plug-in")), keys});
					}
			}
			catch (const std::exception&)
			{ // a track without inserts to read (a group without a channel of its own): nothing to report
			}
	}
	std::string before = P::fingerprint (tm);

	// --- one render per view, all over the same range -----------------------------------------------------------
	json out = json::array ();
	std::string stopped; // why the remaining views were not rendered
	tStages = (int)views.size ();
	for (size_t i = 0; i < views.size (); ++i)
	{
		auto& v = views[i];
		json r = {{"name", v.name}};
		if (v.fullMix)
			r["plays"] = "the whole mix, as it is", r["route"] = "nothing soloed";
		else
		{
			r["plays"] = v.names, r["track_ids"] = v.ids;
			r["route"] = v.leftOut.empty () ? "solo: only these tracks; the groups and FX channels they feed follow them"
			                                 : "solo of the complement: every other audio and instrument track is soloed, so what the "
			                                   "left-out tracks send to a shared return is gone and the return keeps the rest";
			if (!v.leftOut.empty ())
				r["left_out"] = v.leftOut;
		}
		std::vector<std::string> warn = v.warnings;
		if (v.fullMix && !soloOn.empty ())
			warn.push_back ("solo is already on in the mixer (" + soloOn[0] + (soloOn.size () > 1 ? " and others" : "") +
			                "): this view plays only the soloed tracks");
		json keys = json::array ();
		for (size_t k = 0; k < v.ids.size (); ++k)
			if (keyed.count (v.ids[k]))
				for (auto& [plugin, sources] : keyed[v.ids[k]])
				{
					std::vector<std::string> missing;
					for (auto& s : sources)
						if (std::find (v.names.begin (), v.names.end (), s) == v.names.end ())
							missing.push_back (s);
					keys.push_back ({{"track", v.names[k]}, {"plugin", plugin}, {"keyed_by", sources}, {"key_not_in_view", missing}});
					if (!missing.empty ())
						warn.push_back ("the side-chain of " + plugin + " on " + v.names[k] + " is keyed by " + missing[0] +
						                (missing.size () > 1 ? " and others" : "") + ", which is not soloed in this view: compare with the "
						                "full mix before judging " + v.names[k] + "'s dynamics");
				}
		if (!keys.empty ())
			r["sidechains"] = keys;
		if (!warn.empty ())
			r["warnings"] = warn;
		if (!stopped.empty ())
		{
			r["status"] = "not rendered: " + stopped;
			out.push_back (r);
			continue;
		}
		// another project, an edit or a mute/solo change since the start would make the views disagree
		std::string why;
		try
		{
			if (P::projectBrief ().value ("id", "") != projectId)
				why = "another project is open now";
			else if (P::fingerprint (tm) != before)
				why = "the project changed after the earlier views (an edit by hand?)";
			else if (muteSoloState () != mixer)
				why = "mute or solo changed in the mixer after the earlier views";
		}
		catch (const std::exception& e)
		{
			why = std::string ("the project cannot be read: ") + e.what ();
		}
		if (!why.empty ())
		{
			stopped = why;
			r["status"] = "not rendered: " + why;
			out.push_back (r);
			continue;
		}
		tStage = (int)i;
		try
		{
			json ra = {{"from", seconds (start)}, {"to", seconds (end)}};
			if (!v.fullMix)
				ra["tracks"] = v.ids;
			Render rendered = renderMix (ra, tm, "wav");
			r["file"] = rendered.file;
			r["revision"] = rendered.revision;
			r["status"] = "rendered";
		}
		catch (const Cancelled&)
		{
			stopped = "cancelled";
			r["status"] = "cancelled while rendering: no file";
		}
		catch (const std::exception& e)
		{
			// a solo view of muted tracks only: they are not soloed (Cubase would play them), so the view is silent,
			// as the mixer has it
			if (std::string (e.what ()).rfind ("every track asked for is muted", 0) == 0)
				r["status"] = "silent: every track in this view is muted in the mixer (mute is left as it is); nothing to render";
			else
			{
				r["status"] = "failed";
				r["error"] = e.what ();
			}
		}
		out.push_back (r);
	}
	tStage = 0;
	tStages = 1;
	// --- alignment and what the calls left behind ---------------------------------------------------------------
	std::set<long long> frames;
	for (auto& r : out)
		if (r.contains ("file"))
			try
			{
				frames.insert ((long long)Audio::fileFrames (r["file"].get<std::string> ()));
			}
			catch (const std::exception&)
			{
			}
	json session;
	try
	{
		json loc = locators ();
		bool same = P::fingerprint (tm) == before && P::projectBrief ().value ("id", "") == projectId;
		bool mixSame = muteSoloState () == mixer;
		bool locSame = std::fabs (loc["left"].get<double> () - locBefore["left"].get<double> ()) < 1e-6 &&
		               std::fabs (loc["right"].get<double> () - locBefore["right"].get<double> ()) < 1e-6;
		session = {{"unchanged", same && mixSame && locSame}, {"content_unchanged", same}, {"mute_solo_unchanged", mixSame}, {"locators_unchanged", locSame}};
	}
	catch (const std::exception& e)
	{
		session = {{"unchanged", nullptr}, {"why", std::string ("cannot be read: ") + e.what ()}};
	}
	int rendered = 0;
	for (auto& r : out)
		rendered += r.contains ("file");
	json res = {{"project", project},
	            {"passage", {{"from", tm.format (from)}, {"to", tm.format (to)}}},
	            {"clip", {{"from", tm.format (start)}, {"to", tm.format (end)}, {"seconds", round3 (end - start)},
	                      {"passage_at_s", round3 (from - start)}, {"passage_to_s", round3 (to - start)}}},
	            {"views", out},
	            {"renders", rendered},
	            {"aligned", rendered > 0 && frames.size () == 1},
	            {"session", session}};
	res["summary"] = std::to_string (rendered) + " of " + std::to_string (views.size ()) + " views rendered (one render each), " +
	                 (frames.size () == 1 ? "sample-aligned: the same start and length" : "not all the same length") +
	                 (stopped.empty () ? "" : "; stopped: " + stopped);
	res["routing"] = "Views are rendered by Cubase's engine with solo, never by subtracting waveforms. A shared return "
	                 "carries only what the audible tracks send. A side-chain key from a track that is not soloed in a "
	                 "view may be missing there (each view lists its side-chains and keys not in it), so a ducking compressor can behave differently than in the full mix. "
	                 "Solo buttons are restored after each render; mutes, routing and locators are not touched.";
	res["next"] = "preview_audio with a view's file (media: true to hear it); offset_s = clip.passage_at_s skips the pre-roll";
	if (stopped == "cancelled")
		res["cancelled"] = true;
	return res;
}

//------------------------------------------------------------------------
// Opt-in review of a new recording or an edited passage (issue #63)
//------------------------------------------------------------------------
struct ArmedReview
{
	std::string project, trackId, trackName, trackType;
	double from = 0, to = 0;
	std::string cursor;              // the journal position the tracker has read up to
	Review::Tracker tracker;
	Review::Snapshot baseline;
	std::set<std::string> reviewed;  // content already reported (a repeated notification brings nothing new)
	json analyses = json::array ({"timing", "harmony"});
	std::string armedAt;
	int delivered = 0;
};
static std::mutex gReviewMutex;
static std::map<std::string, ArmedReview> gReviews; // per client connection: opt-in, one passage each

static std::string contentHash (const std::string& s)
{
	uint64_t h = 1469598103934665603ull;
	for (unsigned char c : s)
		h = (h ^ c) * 1099511628211ull;
	char b[20];
	snprintf (b, sizeof b, "%016llx", (unsigned long long)h);
	return b;
}

/** The parts and audio events of the track that overlap [from, to), by content. */
static Review::Snapshot reviewSnapshot (const std::string& trackId, const std::string& type, double from, double to, const P::TimeMap& tm)
{
	Review::Snapshot s;
	auto overlaps = [&] (const json& p) { return p.value ("start_s", 0.0) < to - 1e-6 && p.value ("end_s", 0.0) > from + 1e-6; };
	if (type == "midi" || type == "instrument")
	{
		json r = P::getNotes ({{"track", trackId}, {"_exact", true}}, tm);
		for (auto& p : r.value ("parts", json::array ()))
		{
			if (!overlaps (p))
				continue;
			std::string c;
			for (auto& n : p.value ("notes", json::array ()))
				c += std::to_string (n.value ("pitch", 0)) + "@" + std::to_string (std::lround (n.value ("beat_exact", 0.0) * 4800)) + "+" +
				     std::to_string (std::lround (n.value ("length", 0.0) * 1000)) + "v" + std::to_string (n.value ("velocity", 0)) + ";";
			Review::Part part {p.value ("id", ""), "midi", p.value ("start_s", 0.0), p.value ("end_s", 0.0), contentHash (c),
			                   (int)p.value ("notes", json::array ()).size (), p.value ("muted", false)};
			s[part.id] = part;
		}
		return s;
	}
	for (auto& t : P::overview (tm).value ("tracks", json::array ()))
		if (t.value ("id", "") == trackId)
			for (auto& p : t.value ("parts", json::array ()))
			{
				if (!overlaps (p))
					continue;
				json c = p;
				c.erase ("start");
				c.erase ("end");
				Review::Part part {p.value ("id", ""), p.value ("type", "audio"), p.value ("start_s", 0.0), p.value ("end_s", 0.0), contentHash (c.dump ()), 0,
				                   p.value ("muted", false)};
				s[part.id] = part;
			}
	return s;
}

static Review::Event reviewEvent (const Events::Event& e, const std::string& trackId)
{
	Review::Event r {e.seq, e.name, e.origin == "user", e.ms, false, false, e.origin == "unknown"};
	if (e.name == "project.edited" && !e.data.contains ("tracks"))
		r.touchesTrack = true; // a client's edit does not name its tracks: it may have touched this one (the content decides later)
	else if (e.name == "project.edited")
		for (auto& t : e.data.value ("tracks", json::array ()))
			if (t.value ("id", "") == trackId)
			{
				r.touchesTrack = true;
				r.trackRemoved = t.value ("change", "") == "removed";
			}
	return r;
}

/** Reads the journal since the review's cursor into its tracker. Caller holds gReviewMutex. */
static void reviewFeed (ArmedReview& rv)
{
	for (int page = 0; page < 20; ++page)
	{
		auto b = Events::read (rv.cursor, nullptr, 500);
		if (b.truncated)
			rv.tracker.truncated = true;
		for (auto& e : b.events)
			rv.tracker.feed (reviewEvent (e, rv.trackId));
		rv.cursor = b.cursor;
		if (!b.hasMore)
			break;
	}
}

static json partsJson (const std::vector<Review::Part>& v, const P::TimeMap& tm)
{
	json a = json::array ();
	for (auto& p : v)
	{
		json j = {{"id", p.id}, {"type", p.type}, {"start", tm.format (p.start)}, {"end", tm.format (p.end)}};
		if (p.type == "midi")
			j["notes"] = p.notes;
		if (p.muted)
			j["muted"] = true;
		a.push_back (j);
	}
	return a;
}

/** Timing of the confirmed passage: the hits (MIDI notes of the changed parts, or the audio's attacks), the worst
 *  outliers against the grid and the bar that drifts most. */
static json reviewTiming (const ArmedReview& rv, const std::vector<Review::Part>& parts, double from, double to, const P::TimeMap& tm)
{
	json a = {{"track", rv.trackId}, {"from", seconds (from)}, {"to", seconds (to)}, {"grid", "1/16"}, {"parts", "all"}};
	if (rv.trackType != "audio")
	{ // only the notes of the confirmed parts
		json ids = json::array ();
		json r = P::getNotes ({{"track", rv.trackId}, {"_exact", true}}, tm);
		for (auto& p : r.value ("parts", json::array ()))
			for (auto& q : parts)
				if (q.id == p.value ("id", ""))
					for (auto& n : p.value ("notes", json::array ()))
						if (n.value ("beat_exact", 0.0) >= tm.secondsToBeats (from) - 1e-9 && n.value ("beat_exact", 0.0) < tm.secondsToBeats (to) - 1e-9)
							ids.push_back (n["id"]);
		if (ids.empty ())
			return {{"status", "insufficient_evidence"}, {"why", "no notes in the confirmed parts inside the armed range"}};
		a["notes"] = ids;
		a.erase ("parts");
	}
	std::string kind;
	Music::BarStart bars = [&tm] (double b) { return tm.barStartBeats (b); };
	auto hits = trackHits (a["track"], a, "from", "to", tm, &kind);
	json out = {{"source", kind}, {"hits", hits.size ()}};
	if (hits.size () < 4)
	{
		out["status"] = "insufficient_evidence";
		out["why"] = kind == "audio attacks" ? "fewer than four clear attacks: a legato or quiet take gives no reliable timing evidence"
		                                     : "fewer than four notes";
		return out;
	}
	struct Off
	{
		double beat, ms;
	};
	std::vector<Off> offs;
	for (auto& h : hits)
	{
		double pos = Music::gridPosition (h.beat, 0.25, bars);
		offs.push_back ({h.beat, offsetMs (pos, h.beat - pos, tm)});
	}
	double mean = 0, m2 = 0;
	for (auto& o : offs)
		mean += o.ms, m2 += o.ms * o.ms;
	mean /= offs.size ();
	double spread = std::sqrt (std::max (0.0, m2 / offs.size () - mean * mean));
	auto sorted = offs;
	std::sort (sorted.begin (), sorted.end (), [&] (const Off& x, const Off& y) { return std::fabs (x.ms - mean) > std::fabs (y.ms - mean); });
	json outliers = json::array ();
	double limit = std::max (15.0, 2.5 * spread);
	for (auto& o : sorted)
		if (outliers.size () < 5 && std::fabs (o.ms - mean) >= limit)
			outliers.push_back ({{"pos", tm.format (tm.beatsToSeconds (o.beat))}, {"offset_ms", std::round (o.ms * 10) / 10}});
	// the bar that drifts most (mean offset per bar)
	std::map<double, std::pair<double, int>> perBar;
	for (auto& o : offs)
	{
		auto& x = perBar[tm.barStartBeats (o.beat + 1e-9)];
		x.first += o.ms, ++x.second;
	}
	double worstBar = -1, worstMs = 0;
	for (auto& [b, x] : perBar)
		if (x.second >= 2 && std::fabs (x.first / x.second) > std::fabs (worstMs))
			worstBar = b, worstMs = x.first / x.second;
	out["mean_offset_ms"] = std::round (mean * 10) / 10;
	out["spread_ms"] = std::round (spread * 10) / 10;
	out["outliers"] = outliers;
	out["outlier_limit_ms"] = std::round (limit * 10) / 10;
	if (worstBar >= 0)
	{
		double s0 = tm.beatsToSeconds (worstBar);
		out["worst_bar"] = {{"bar", tm.format (s0)}, {"mean_offset_ms", std::round (worstMs * 10) / 10}};
		// a loop with a bar of context on each side, not set: the call that would set it
		double l = tm.beatsToSeconds (tm.barStartBeats (worstBar - 1e-6)), r = tm.beatsToSeconds (worstBar + tm.barLengthBeats (worstBar));
		r = tm.beatsToSeconds (tm.secondsToBeats (r) + tm.barLengthBeats (tm.secondsToBeats (r)));
		out["loop"] = {{"from", tm.format (l)}, {"to", tm.format (r)}, {"call", {{"tool", "locators"}, {"arguments", {{"left", tm.format (l)}, {"right", tm.format (r)}}}}},
		               {"note", "the worst bar with one bar before and after; not set: call it to loop there"}};
	}
	out["status"] = "ok";
	if (kind == "audio attacks")
		out["evidence"] = "attacks found in the rendered track (as quantize_audio finds them): reliable for percussive takes, less for legato or pads";
	return out;
}

static json reviewPassage (const json& a)
{
	std::string act = a.value ("action", "");
	std::string me = clientKey ();
	if (act == "status" || act == "disarm")
	{
		std::lock_guard<std::mutex> l (gReviewMutex);
		auto it = gReviews.find (me);
		if (it == gReviews.end ())
			return {{"armed", false}, {"note", "no review armed for this client (action: arm)"}};
		json j = {{"armed", act == "status"}, {"track", it->second.trackName}, {"track_id", it->second.trackId}, {"armed_at", it->second.armedAt},
		          {"reviews_delivered", it->second.delivered}};
		if (act == "disarm")
			gReviews.erase (it), j["note"] = "review stopped";
		return j;
	}
	auto tm = timeMap ();
	if (act == "arm")
	{
		json t = findTrack (a.value ("track", json ()), tm);
		std::string type = t.value ("type", "");
		if (type != "midi" && type != "instrument" && type != "audio")
			throw std::runtime_error ("track '" + t.value ("name", "") + "' is a " + type + " track: a review needs MIDI notes or audio");
		if (!a.contains ("from") || !a.contains ("to"))
			throw std::runtime_error ("give the musical range: 'from' and 'to', or 'section' (a cycle marker)");
		ArmedReview rv;
		rv.project = P::projectId ();
		rv.trackId = t.value ("id", "");
		rv.trackName = t.value ("name", "");
		rv.trackType = type;
		rv.from = tm.parsePosition (a["from"]);
		rv.to = tm.parsePosition (a["to"]);
		if (!(rv.to > rv.from))
			throw std::runtime_error ("'to' must be after 'from'");
		if (a.contains ("analyses"))
			rv.analyses = a["analyses"];
		rv.tracker.settleMs = (long long)(std::clamp (a.value ("settle_s", 1.5), 0.5, 30.0) * 1000);
		rv.cursor = Events::cursorNow ();
		rv.baseline = reviewSnapshot (rv.trackId, type, rv.from, rv.to, tm);
		rv.armedAt = tm.format (rv.from) + " - " + tm.format (rv.to);
		json out = {{"armed", true}, {"track", rv.trackName}, {"track_id", rv.trackId}, {"from", tm.format (rv.from)}, {"to", tm.format (rv.to)},
		            {"baseline", partsJson ([&] { std::vector<Review::Part> v; for (auto& [k, p] : rv.baseline) v.push_back (p); return v; }(), tm)},
		            {"analyses", rv.analyses},
		            {"next", "record or edit in Cubase, then review_passage check (wait_s to wait for it); nothing is changed by the review"}};
		std::lock_guard<std::mutex> l (gReviewMutex);
		gReviews[me] = rv; // one passage per client: arming again replaces the earlier one
		return out;
	}
	if (act != "check")
		throw std::runtime_error ("action: arm, check, status or disarm");

	// --- check: follow the journal, wait for the passage to settle, then confirm by content -------------------------
	double waitS = std::clamp (num (a.value ("wait_s", json (0)), 0), 0.0, 600.0);
	auto until = std::chrono::steady_clock::now () + std::chrono::milliseconds ((long long)(waitS * 1000));
	CallContext* ctx = tCall;
	std::string state;
	ArmedReview snap;
	bool rebase = false, rebased = false;
	int clientEditsTaken = 0; // assistant edits already taken into the baseline during this check (the tracker restarts at 0)
	Events::ListenScope listening;
	while (true)
	{
		{
			std::lock_guard<std::mutex> l (gReviewMutex);
			auto it = gReviews.find (me);
			if (it == gReviews.end ())
				return {{"armed", false}, {"note", "no review armed for this client (action: arm)"}};
			auto& rv = it->second;
			reviewFeed (rv);
			if (pausedFor (client ()))
				rv.tracker.stop = "Cubase MCP is paused for this client";
			else if (P::projectId () != rv.project)
				rv.tracker.stop = "another project is open";
			state = rv.tracker.state (std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ());
			snap = rv;
			if (state == "stopped")
				gReviews.erase (it);
			else if (state == "idle" && rv.tracker.clientEdits > 0)
				clientEditsTaken += rv.tracker.clientEdits, rv.tracker.clientEdits = 0, rebase = true;
		}
		if (rebase)
		{ // only an assistant changed the track: its own edits are not reviewed, they become the new baseline
			rebase = false;
			auto fresh = reviewSnapshot (snap.trackId, snap.trackType, snap.from, snap.to, tm);
			std::lock_guard<std::mutex> l (gReviewMutex);
			auto it = gReviews.find (me);
			if (it != gReviews.end () && !it->second.tracker.userChanged ())
				it->second.baseline = fresh, rebased = true;
		}
		if (state == "ready" || state == "stopped" || std::chrono::steady_clock::now () >= until || (ctx && ctx->cancelled))
			break;
		if (ctx && ctx->progress)
			ctx->progress (0, 0, "review: " + state);
		Events::wait (snap.cursor, 250, nullptr, [&] { return ctx && ctx->cancelled; });
	}
	throwIfCancelled ();
	auto& tr = snap.tracker;
	json seen = {{"user_runs", tr.userRuns}, {"playback_only_stops", tr.playbackOnly}, {"edits_while_running", tr.editsDuringRun},
	             {"edits_with_a_stop", tr.editsWithStop}, {"edits_while_stopped", tr.editsWhileStopped},
	             {"assistant_edits_ignored", tr.clientEdits + clientEditsTaken}, {"other_events_ignored", tr.ignored}};
	if (tr.truncated)
		seen["events_missed"] = true;
	json out = {{"state", state}, {"track", snap.trackName}, {"range", {{"from", tm.format (snap.from)}, {"to", tm.format (snap.to)}}}, {"events", seen}};
	if (rebased)
		out["baseline_updated"] = "an assistant edited the track: its edits are not reviewed and became the new starting state";
	if (state == "stopped")
	{
		out["why"] = tr.stop;
		out["note"] = "watching ended; arm again to review another passage";
		return out;
	}
	if (state != "ready")
	{
		out["why"] = state == "idle"
		                 ? (tr.playbackOnly ? "playback ended without a change to the track: nothing to review" : "no change to the track yet")
		                 : state == "recording" ? "the transport is still running with new material: waiting for the stop" : "waiting until the edits settle";
		return out;
	}
	// ready: what changed, by content
	Review::Snapshot now = reviewSnapshot (snap.trackId, snap.trackType, snap.from, snap.to, tm);
	auto d = Review::diff (snap.baseline, now);
	std::vector<Review::Part> confirmed = d.fresh;
	confirmed.insert (confirmed.end (), d.changed.begin (), d.changed.end ());
	std::string key;
	for (auto& p : confirmed)
		key += p.id + ":" + p.content + ";";
	bool already = !key.empty () && snap.reviewed.count (key);
	{
		std::lock_guard<std::mutex> l (gReviewMutex);
		auto it = gReviews.find (me);
		if (it != gReviews.end ())
		{ // delivered: the next check starts from here (repeated notifications coalesce)
			it->second.baseline = now;
			it->second.tracker = Review::Tracker {};
			it->second.tracker.settleMs = snap.tracker.settleMs;
			it->second.cursor = snap.cursor;
			if (!key.empty ())
				it->second.reviewed.insert (key), ++it->second.delivered;
		}
	}
	out["fresh_parts"] = partsJson (d.fresh, tm);
	out["changed_parts"] = partsJson (d.changed, tm);
	if (!d.removed.empty ())
		out["removed_parts"] = partsJson (d.removed, tm);
	if (confirmed.empty ())
	{
		out["state"] = "nothing_confirmed";
		out["why"] = d.removed.empty () ? "the events named the track, but nothing in the armed range changed (an edit elsewhere on the track, or undone)"
		                                : "parts were removed, nothing new to review";
		return out;
	}
	if (already)
	{
		out["state"] = "already_reviewed";
		out["why"] = "the same content was reviewed before (a repeated notification)";
		return out;
	}
	out["provenance"] = Review::provenance (d, tr);
	double from = snap.to, to = snap.from;
	for (auto& p : confirmed)
		from = std::min (from, std::max (p.start, snap.from)), to = std::max (to, std::min (p.end, snap.to));
	out["passage"] = {{"from", tm.format (from)}, {"to", tm.format (to)}};
	json res = json::object ();
	auto wants = [&] (const char* k) {
		for (auto& x : snap.analyses)
			if (x == k)
				return true;
		return false;
	};
	if (wants ("timing"))
		try
		{
			res["timing"] = reviewTiming (snap, confirmed, from, to, tm);
		}
		catch (const std::exception& e)
		{
			res["timing"] = {{"status", "failed"}, {"why", e.what ()}};
		}
	if (wants ("harmony") && snap.trackType != "audio")
		try
		{
			json h = analyzeHarmony ({{"tracks", json::array ({snap.trackId})}, {"from", seconds (from)}, {"to", seconds (to)}, {"parts", "all"}});
			json chords = json::array ();
			for (auto& c : h.value ("chords", json::array ()))
				if (chords.size () < 16)
					chords.push_back (c);
			res["harmony"] = {{"status", h.value ("status", "")}, {"key", h.value ("key", json ())}, {"chords", chords}};
			if (h.contains ("why"))
				res["harmony"]["why"] = h["why"];
			// alternative voicings (issue #63 via #53): close and open revoicings of the passage, proposals only
			try
			{
				json v = createVariations ({{"track", snap.trackId},
				                            {"from", seconds (from)},
				                            {"to", seconds (to)},
				                            {"variations", json::array ({{{"kind", "revoice"}, {"label", "close"}},
				                                                         {{"kind", "revoice"}, {"label", "open"}, {"voicing", "open"}}})}});
				json alts = json::array ();
				for (auto& c : v.value ("candidates", json::array ()))
				{
					json d = c.value ("detail", json::object ());
					alts.push_back ({{"id", c.value ("id", json ())},
					                 {"voicing", c.value ("label", json ())},
					                 {"usable", c.value ("usable", false)},
					                 {"voices_moved", d.value ("voices_moved", json ())},
					                 {"why", c.contains ("why") ? c["why"] : json (nullptr)}});
				}
				res["harmony"]["voicings"] = {{"alternatives", alts},
				                              {"revision", v.value ("revision", json ())},
				                              {"harmony_from", v.value ("harmony", json::object ()).value ("estimated_with", json ())},
				                              {"next", "nothing was written: create_variations with the same track, range and variations "
				                                       "and preview: [ids] renders them; apply: <id> with this revision keeps one"}};
			}
			catch (const std::exception& e)
			{
				res["harmony"]["voicings"] = {{"status", "unavailable"}, {"why", e.what ()}};
			}
		}
		catch (const std::exception& e)
		{
			res["harmony"] = {{"status", "failed"}, {"why", e.what ()}};
		}
	if (wants ("levels"))
		try
		{
			auto r = renderMix ({{"from", seconds (from)}, {"to", seconds (to)}, {"tracks", json::array ({snap.trackId})}}, tm, "wav");
			json m = Audio::analyze (Audio::read (r.file));
			res["levels"] = {{"file", r.file}, {"integrated_lufs", m["loudness"]["integrated_lufs"]}, {"true_peak_dbtp", m["level"]["true_peak_dbtp"]},
			                 {"peak_dbfs", m["level"]["peak_dbfs"]}, {"clipped_samples", m["level"]["clipped_samples"]}, {"notes", m["notes"]}};
		}
		catch (const std::exception& e)
		{
			res["levels"] = {{"status", "failed"}, {"why", e.what ()}};
		}
	out["analyses"] = res;
	out["note"] = "Observational: nothing was changed. Editing (quantize_notes, transfer_groove, edit_notes) or setting the loop takes an explicit call.";
	return out;
}

//------------------------------------------------------------------------
// project_summary (issue #12): a bounded, deterministic overview of a large project
//------------------------------------------------------------------------
static json firstN (const json& list, size_t n, const char* more)
{
	json out = json::array ();
	for (size_t i = 0; i < list.size () && i < n; ++i)
		out.push_back (list[i]);
	json j = {{"count", list.size ()}, {"items", out}};
	if (list.size () > n)
		j["more"] = more;
	return j;
}

static json projectSummary (const json& a)
{
	const size_t maxTracks = (size_t)std::clamp (a.value ("max_tracks", 40), 1, 500);
	auto tm = timeMap ();
	// Collect selection while counting notes. Avoid a second traversal of every part.
	json ov = checked (P::overview (tm, true));
	json out;

	// length: the end of the last part or event
	double end = 0;
	std::map<std::string, int> byType;
	int withContent = 0;
	json rows = json::array ();
	for (auto& t : ov["tracks"])
	{
		std::string type = t.value ("type", "");
		++byType[type];
		json parts = t.value ("parts", json::array ());
		if (parts.empty ())
			continue;
		++withContent;
		double first = 1e18, last = 0;
		int notes = 0;
		for (auto& p : parts)
		{
			double ps = p.value ("start_s", 0.0), pe = p.value ("end_s", 0.0);
			first = std::min (first, ps);
			last = std::max (last, pe);
			notes += p.value ("notes", 0);
		}
		end = std::max (end, last);
		json r = {{"id", t["id"]}, {"name", t["name"]}, {"type", type}, {"parts", parts.size ()}, {"from", tm.format (first)}, {"to", tm.format (last)}};
		if (type == "midi" || type == "instrument")
			r["notes"] = notes;
		if (t.contains ("folder"))
			r["folder"] = t["folder"];
		rows.push_back (r);
	}
	std::string endPos = tm.format (end); // "bar.beat.sixteenth.tick"; ending on a bar line means the bar before is the last
	int bars = std::atoi (endPos.c_str ());
	if (endPos.size () > 2 && endPos.substr (endPos.find ('.')) == ".1.1.0")
		--bars;
	out["length"] = {{"end", endPos}, {"seconds", std::round (end * 10) / 10}, {"bars", std::max (0, bars)}};
	json types = json::object ();
	for (auto& [k, v] : byType)
		types[k] = v;
	out["tracks"] = {{"total", ov["tracks"].size ()}, {"with_content", withContent}, {"by_type", types},
	                 {"list", firstN (rows, maxTracks, "more tracks with content: project_overview lists all")}};

	json d = tm.describe ();
	out["tempo"] = firstN (d["tempo"], 8, "more tempo changes: set_tempo / the tempo track");
	out["time_signature"] = firstN (d["time_signature"], 8, "more signature changes");

	// key: what the key signature track says; nothing is guessed here
	try
	{
		auto r = musicalTrack ("Key Signature");
		json keys = json::array ();
		if (r.contains ("response") && r["response"].contains ("track"))
			for (auto& trk : r["response"]["track"])
				for (auto e : trk.value ("events", json::array ()))
				{
					if (e.contains ("start_time") && e["start_time"].is_number ())
						e["pos"] = tm.format (e["start_time"].get<double> ());
					e.erase ("start_time");
					keys.push_back (e);
				}
		out["key"] = keys.empty () ? json {{"known", false}, {"why", "the project has no key signature events"}}
		                           : json {{"known", true}, {"source", "key signature track"}, {"changes", firstN (keys, 8, "more key changes: get_chords_and_keys")}};
	}
	catch (const std::exception&)
	{
		out["key"] = {{"known", false}, {"why", "Cubase did not answer for the key signature track"}};
	}

	// sections: cycle markers (with their range), position markers as points
	json mk = P::getMarkers (tm)["markers"];
	json sections = json::array (), points = json::array ();
	for (auto& m : mk)
		(m["type"] == "cycle" ? sections : points).push_back (m);
	out["sections"] = sections.empty () ? json {{"known", false}, {"why", mk.empty () ? "no markers" : "no cycle markers (only position markers)"}}
	                                    : json {{"known", true}, {"list", firstN (sections, 32, "more sections: get_markers")}};
	if (!points.empty ())
		out["position_markers"] = firstN (points, 16, "more markers: get_markers");

	// selection and where the user is (the left locator: the play cursor cannot be read without moving it)
	const json& sel = ov.at ("selection");
	json selParts = json::array ();
	for (auto& p : sel["parts"])
		selParts.push_back (p["id"]);
	out["selection"] = {{"empty", sel["empty"]}, {"parts", firstN (selParts, 20, "get_selection lists all")}, {"notes", sel["note_count"]}};
	double focus = -1;
	try
	{
		auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		double l = g.value ("left_locator_time", 0.0), r = g.value ("right_locator_time", 0.0);
		out["locators"] = {{"left", tm.format (l)}, {"right", tm.format (r)}};
		focus = l;
	}
	catch (const std::exception&)
	{
		out["locators"] = nullptr;
	}
	if (!sel["parts"].empty ())
		focus = tm.parsePosition (sel["parts"][0]["start"]);
	json active = nullptr;
	for (auto& m : sections)
		if (focus >= 0 && tm.parsePosition (m["pos"]) <= focus + 1e-6 && focus < tm.parsePosition (m["end"]) - 1e-6)
			active = {{"id", m["id"]}, {"name", m["name"]}, {"pos", m["pos"]}, {"end", m["end"]},
			          {"by", sel["parts"].empty () ? "left locator" : "first selected part"}, {"at", tm.format (focus)}};
	out["active_section"] = active;
	out["details"] = "project_overview (every part), get_notes, get_markers, get_chords_and_keys, get_selection";
	return out;
}

static json diagnostics ();
static json featureReport (bool discover = true);
static json editionInfo ();
static json correctStretchedAttacks (const json& args, const P::TimeMap& tm, const std::vector<std::pair<double, double>>& hits,
                                     const json& renderArgs, double sensitivity, json& out);
static json editionLimitsJson ();

//------------------------------------------------------------------------
// save_project
//------------------------------------------------------------------------
/** A project file on disk: size and time, and whether it starts like one: a RIFF or
 *  RIF2 (64 bit) container of type NUND. */
static json projectFileOnDisk (const std::string& path)
{
	if (path.empty ()) return nullptr;
	char head[16] = {};
	bool complete = false;
#ifdef _WIN32
	auto p = std::filesystem::u8path (path);
	WinFiles::Handle h (WinFiles::openRead (p));
	if (!h && WinFiles::missing (GetLastError ())) return nullptr;
	BY_HANDLE_FILE_INFORMATION info {};
	if (!h || !WinFiles::regular (h.value, info)) return {{"project", false}};
	DWORD count = 0;
	complete = ReadFile (h.value, head, sizeof head, &count, nullptr) && count == sizeof head;
	auto time = info.ftLastWriteTime;
	const uint64_t ticks = WinFiles::combine (time.dwHighDateTime, time.dwLowDateTime);
	uint64_t ns = ticks > 116444736000000000ULL ? (ticks - 116444736000000000ULL) * 100 : 0; // before 1970: 0
	uint64_t inode = WinFiles::combine (info.nFileIndexHigh, info.nFileIndexLow);
	uint64_t bytes = WinFiles::combine (info.nFileSizeHigh, info.nFileSizeLow);
#else
	struct stat st {};
	// a link to the project is followed (Cubase saves through it); the size and time are those of the file read
	int fd = open (path.c_str (), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
	{
		if (errno == ENOENT || errno == ENOTDIR) return nullptr;
		if (lstat (path.c_str (), &st) != 0) return nullptr;
		return {{"project", false}};
	}
	if (fstat (fd, &st) == 0)
		complete = S_ISREG (st.st_mode) && read (fd, head, sizeof head) == sizeof head;
	close (fd);
	int64_t ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
	uint64_t inode = st.st_ino, bytes = st.st_size;
#endif
	bool container = complete && !memcmp (head, "RIF", 3) && (!memcmp (head + 8, "NUND", 4) || !memcmp (head + 12, "NUND", 4));
	return {{"bytes", bytes}, {"mtime_ns", ns}, {"inode", inode}, {"project", container}};
}

// A dangling link also occupies the destination. Fail closed on access errors.
static bool destinationExists (const std::string& path)
{
	return std::filesystem::symlink_status (std::filesystem::u8path (path)).type () != std::filesystem::file_type::not_found;
}

static json saveProjectTool (const json& a)
{
	const bool copy = flagArg (a, "copy"), dryRun = flagArg (a, "dry_run");
	const json file = P::projectFile ();
	SavePlan::State state;
	state.path = file["path"].is_string () ? file["path"].get<std::string> () : "";
	state.folder = file.value ("folder", "");
	state.otherVersion = file.value ("other_version", false);
	json out = {{"file", file["path"]}, {"modified", file["modified"]}};
	if (state.path.empty ())
		out["project_folder"] = state.folder;
	std::string refusal;
	SavePlan::Plan plan;
	try
	{
		std::string given = a.value ("path", std::string ());
		plan = SavePlan::plan (state, a.contains ("path") ? &given : nullptr, copy, destinationExists);
		if (plan.kind == SavePlan::Kind::InPlace && a.contains ("path") && !tSaveOverRefusal.empty ())
			throw std::runtime_error (tSaveOverRefusal);
#ifdef _WIN32
		SavePlan::validateWindowsPath (plan.path);
#endif
		const std::string dir = SavePlan::folderOf (plan.path);
		auto folder = std::filesystem::u8path (dir);
		if (std::string why = outputFolderRefusal (folder, "path"); !why.empty ())
			refusal = why;
		else if (!std::filesystem::is_directory (folder))
			refusal = "there is no folder " + dir;
#ifdef _WIN32
		else if (!WinFiles::writable (dir, true))
			refusal = "cannot write into " + dir;
		else if (plan.kind == SavePlan::Kind::InPlace && !WinFiles::writable (plan.path, false))
#else
		else if (access (dir.c_str (), W_OK) != 0)
			refusal = "cannot write into " + dir;
		else if (plan.kind == SavePlan::Kind::InPlace && access (plan.path.c_str (), F_OK) == 0 && access (plan.path.c_str (), W_OK) != 0)
#endif
			refusal = "the project file is write-protected: " + plan.path;
		else
		{
			// Cubase writes the new file before it removes the old one; on a full disk it would stop at a dialog
			const json old = projectFileOnDisk (state.path);
			const uint64_t need = 2 * (uint64_t)(old.is_null () ? 0 : old.value ("bytes", (int64_t)0)) + (64u << 20);
			std::error_code ec;
			auto space = std::filesystem::space (folder, ec);
			if (!ec && space.available < need)
				refusal = "not enough free space in " + dir + " to save safely (" + std::to_string (need >> 20) + " MB needed)";
		}
	}
	catch (const std::exception& e)
	{
		refusal = e.what ();
	}
	if (refusal.empty () && (rendering (0) || P::transportRunning () == 1))
		refusal = "Cubase is playing, recording or rendering: stop it first";
	if (refusal.empty () && file.value ("dialog_open", false))
		refusal = "a dialog is open in Cubase: it has to be answered or closed first";
	static const char* kinds[] = {"save", "first_save", "copy"};
	if (dryRun)
	{
		out["dry_run"] = true;
		if (refusal.empty ())
			out["would"] = {{"do", kinds[(int)plan.kind]}, {"path", plan.path}};
		else
			out["cannot"] = refusal;
		return out;
	}
	if (!refusal.empty ())
		throw std::runtime_error (refusal + ". Nothing was changed");
	const json before = projectFileOnDisk (plan.path);
	if (plan.kind == SavePlan::Kind::InPlace && !file["modified"].get<bool> () && !before.is_null ())
	{
		out["saved"] = false;
		out["why"] = "there are no unsaved changes";
		return out;
	}
	const bool ok = P::saveProject (plan.kind == SavePlan::Kind::InPlace ? "" : plan.path, copy).value ("saved", false);
	const json after = projectFileOnDisk (plan.path);
	// Cubase's word is checked against the disk
	if (!ok || after.is_null () || !after.value ("project", false) || after == before)
		throw std::runtime_error ("Cubase did not save the project to " + plan.path + (ok ? ": the file there is missing or not the new one" : "") +
		                          ". The project is open as before; the user can save it in Cubase");
	const json now = P::projectFile ();
	out = {{"saved", true}, {"did", kinds[(int)plan.kind]}, {"path", plan.path}, {"bytes", after["bytes"]}, {"file", now["path"]}, {"modified", now["modified"]}};
	if (plan.kind == SavePlan::Kind::InPlace && !before.is_null ())
		out["replaced_earlier_save"] = true;
	if (copy)
		out["note"] = "The project stays open under its own name, with its unsaved changes; the copy uses the same audio files.";
	return out;
}

//------------------------------------------------------------------------
// export_midi
//------------------------------------------------------------------------
static json exportMidi (const json& a)
{
	const std::string given = a.value ("path", std::string ());
	// only a bare name needs the project's folder; with an absolute path the project file is just the title
	json project = json::object ();
	try
	{
		project = P::projectFile ();
	}
	catch (const std::exception&)
	{
		if (!std::filesystem::u8path (given).is_absolute ())
			throw;
	}
	const std::string path = SavePlan::target (given, project.value ("folder", ""), ".mid");
	const std::string dir = SavePlan::folderOf (path);
	auto folder = std::filesystem::u8path (dir);
	if (std::string why = outputFolderRefusal (folder, "path"); !why.empty ())
		throw std::runtime_error (why);
	if (!std::filesystem::is_directory (folder))
		throw std::runtime_error ("there is no folder " + dir);
	if (destinationExists (path))
		throw std::runtime_error (path + " exists already, and export_midi never replaces a file: give another name");
	if (a.contains ("tracks") && a["tracks"].empty ())
		throw std::runtime_error ("'tracks' is empty: leave it out for all tracks with MIDI parts");
	json out;
	const auto file = P::exportMidi (a.value ("tracks", json ()), a.value ("from", json ()), a.value ("to", json ()), a.value ("controllers", true), timeMap (), out);
	out = checked (out); // a refusal comes back as its answer: nothing is written then
	std::string title = project.contains ("path") && project["path"].is_string () ? SavePlan::fileOf (project["path"].get<std::string> ()) : "";
	if (SavePlan::isCpr (title))
		title.resize (title.size () - 4);
	const std::string data = MidiFile::write (file, title);
	out["path"] = path;
	out["bytes"] = data.size ();
	if (flagArg (a, "dry_run"))
	{
		out["dry_run"] = true;
		return out;
	}
#ifdef _WIN32
	WinFiles::writeNew (path, data);
#else
	const int fd = open (path.c_str (), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644); // never an existing file
	if (fd < 0)
		throw std::runtime_error ("cannot write " + path + ": " + strerror (errno));
	size_t done = 0;
	int failed = 0;
	while (done < data.size () && !failed)
	{
		const ssize_t n = ::write (fd, data.data () + done, data.size () - done);
		if (n > 0)
			done += (size_t)n;
		else if (n == 0 || errno != EINTR)
			failed = n == 0 ? EIO : errno;
	}
	if (close (fd) != 0 && !failed)
		failed = errno;
	if (failed)
	{
		unlink (path.c_str ()); // the incomplete file made above
		throw std::runtime_error ("cannot write " + path + ": " + strerror (failed));
	}
#endif
	out["written"] = true;
	return out;
}

//------------------------------------------------------------------------
// import_midi
//------------------------------------------------------------------------
static MidiFile::File readMidiFile (const std::string& path)
{
	if (!SavePlan::absolute (path))
		throw std::runtime_error ("'path' must be an absolute path of a .mid file");
#ifdef _WIN32
	SavePlan::validateWindowsPath (path);
	WinFiles::Handle h (WinFiles::openRead (std::filesystem::u8path (path)));
	BY_HANDLE_FILE_INFORMATION info {};
	if (!h) throw std::runtime_error ("cannot read " + path);
	if (!WinFiles::regular (h.value, info)) throw std::runtime_error ("not a file: " + path);
	auto size = WinFiles::combine (info.nFileSizeHigh, info.nFileSizeLow);
	if (size > MidiFile::kMaxFileBytes) throw std::runtime_error ("the file is larger than 16 MB: " + path);
	std::vector<uint8_t> data (static_cast<size_t> (size));
	DWORD n = 0;
	if (!ReadFile (h.value, data.data (), DWORD (size), &n, nullptr) || n != size)
		throw std::runtime_error ("cannot read " + path);
#else
	int fd = open (path.c_str (), O_RDONLY | O_NONBLOCK | O_CLOEXEC); // never waits on a pipe
	if (fd < 0)
		throw std::runtime_error ("cannot read " + path + ": " + strerror (errno));
	std::unique_ptr<FILE, int (*) (FILE*)> f (fdopen (fd, "rb"), fclose);
	struct stat st {};
	if (!f || fstat (fd, &st) != 0 || !S_ISREG (st.st_mode))
		throw std::runtime_error ("not a file: " + path);
	if ((uint64_t)st.st_size > MidiFile::kMaxFileBytes)
		throw std::runtime_error ("the file is larger than 16 MB: " + path);
	std::vector<uint8_t> data ((size_t)st.st_size);
	data.resize (fread (data.data (), 1, data.size (), f.get ()));
#endif
	try
	{
		return MidiFile::parse (data.data (), data.size ());
	}
	catch (const std::exception& e)
	{
		throw std::runtime_error (path + ": " + e.what ());
	}
}

static constexpr size_t kMaxImportEvents = 20000; // written in one go on Cubase's main thread

static json importMidi (const json& a)
{
	const std::string path = a.value ("path", std::string ());
	MidiFile::File file = readMidiFile (path);
	const std::string stem = std::filesystem::u8path (path).stem ().u8string ();
	auto r3 = [] (double x) { return std::round (x * 1000.0) / 1000.0; };

	// which tracks of the file
	std::set<int> want;
	if (a.contains ("file_tracks"))
	{
		for (auto& v : a["file_tracks"])
		{
			const int n = v.is_number_integer () ? v.get<int> () : 0;
			if (n < 1 || n > (int)file.tracks.size ())
				throw std::runtime_error ("file_tracks: " + v.dump () + " is not a track of this file (1.." + std::to_string (file.tracks.size ()) + "; dry_run lists them)");
			want.insert (n);
		}
		if (want.empty ())
			throw std::runtime_error ("file_tracks is empty: leave it out for all tracks");
	}
	const bool controllers = !a.contains ("controllers") || flagArg (a, "controllers"), dryRun = flagArg (a, "dry_run"), withTempo = flagArg (a, "tempo");
	const bool lyrics = !a.contains ("lyrics") || flagArg (a, "lyrics");
	json rows = json::array ();
	std::vector<MidiFile::Track> chosen;
	size_t events = 0;
	double end = 0;
	for (auto& t : file.tracks)
	{
		json chans = json::array (), programs = json::array ();
		for (int c : t.channels)
			chans.push_back (c + 1);
		for (auto& c : t.ctls)
			if (c.type == MidiFile::CtlType::Program && programs.size () < 16 && std::find (programs.begin (), programs.end (), json (c.value)) == programs.end ())
				programs.push_back (c.value);
		json row = {{"file_track", t.index}, {"name", t.name}, {"notes", t.notes.size ()}, {"controllers", t.ctls.size ()}, {"channels", chans}, {"length_beats", r3 (t.end)}};
		if (!t.lyrics.empty ()) row["lyrics"] = t.lyrics.size ();
		if (!t.notes.empty ())
		{
			auto mm = std::minmax_element (t.notes.begin (), t.notes.end (), [] (auto& x, auto& y) { return x.pitch < y.pitch; });
			row["range"] = {P::noteName (mm.first->pitch), P::noteName (mm.second->pitch)};
		}
		if (!programs.empty ())
			row["programs"] = programs;
		if (t.unended)
			row["notes_without_end"] = t.unended;
		rows.push_back (row);
		if (!want.empty () && !want.count (t.index))
			continue;
		auto x = t;
		if (!lyrics) x.lyrics.clear ();
		if (!controllers)
		{
			x.ctls.clear ();
			x.end = 0;
			for (auto& n : x.notes)
				x.end = std::max (x.end, n.beat + n.length);
		}
		if (x.notes.empty () && x.ctls.empty ())
			continue;
		if (x.name.empty ())
			x.name = file.tracks.size () == 1 ? stem : stem + " " + std::to_string (t.index);
		events += x.notes.size () + x.ctls.size () + x.lyrics.size ();
		end = std::max (end, x.end);
		chosen.push_back (std::move (x));
	}
	auto tempi = MidiFile::tempoPlan (file);
	json tempoRows = json::array (), sigRows = json::array ();
	for (auto& t : tempi)
		if (tempoRows.size () < 50)
			tempoRows.push_back ({{"beat", r3 (t.beat)}, {"bpm", r3 (t.bpm)}});
	for (auto& g : file.signatures)
		if (sigRows.size () < 50)
			sigRows.push_back ({{"beat", r3 (g.beat)}, {"signature", std::to_string (g.num) + "/" + std::to_string (g.den)}});
	json info = {{"format", file.format}, {"length_beats", r3 (file.end)}, {"tracks", rows}, {"tempo", tempoRows}, {"time_signature", sigRows}};
	if (tempi.size () > 50)
		info["tempo_changes"] = tempi.size ();
	if (file.lyricsSkipped) info["lyrics_left_out"] = file.lyricsSkipped;
	if (file.sysex)
		info["sysex_left_out"] = file.sysex;

	const std::string tooMany = events > kMaxImportEvents ? "the import has " + std::to_string (events) + " notes, controllers and lyrics; one call takes " + std::to_string (kMaxImportEvents) +
	                                                            ": choose fewer file_tracks, or controllers: false" : "";
	if (dryRun)
	{
		json out = {{"dry_run", true}, {"file", info}, {"events", events}, {"note", "Only the file was read; nothing was changed."}};
		if (!tooMany.empty ())
			out["refused_because"] = tooMany;
		return out;
	}
	if (chosen.empty ())
		throw std::runtime_error ("the file has no notes" + std::string (controllers ? " or controllers" : "") + " to import");
	if (!tooMany.empty ())
		throw std::runtime_error (tooMany + ". Nothing was changed.");
	if (a.contains ("track") && a.contains ("type"))
		throw std::runtime_error ("give 'track' (an existing track) or 'type' (of new tracks), not both");
	const json target = a.value ("track", json ());
	const std::string type = a.value ("type", std::string ("instrument"));
	if (type != "instrument" && type != "midi")
		throw std::runtime_error ("type must be instrument or midi");

	auto tm = timeMap ();
	const double startBeat = tm.secondsToBeats (a.contains ("pos") ? tm.parsePosition (a["pos"]) : 0.0);
	if (startBeat < -1e-9)
		throw std::runtime_error ("'pos' is before the start of the project");

	// everything that can be refused is refused before anything changes
	std::vector<MidiFile::Signature> sigs;
	auto sigBeat = [] (const P::TimeMap& m, const json& g) { return m.secondsToBeats (m.parsePosition (g["bar"])); };
	if (withTempo)
	{
		sigs = MidiFile::signaturePlan (file);
		for (auto& g : sigs)
			if (g.num < 1 || g.num > 32 || g.den < 1 || g.den > 32)
				throw std::runtime_error ("the file has a time signature of " + std::to_string (g.num) + "/" + std::to_string (g.den) +
				                          "; Cubase takes 1..32 beats of 1, 2, 4, 8, 16 or 32. Nothing was changed; import without 'tempo'");
		if (!tempi.empty () && P::fixedTempo ())
			throw std::runtime_error ("the tempo track is switched off in this project (fixed tempo), so the file's tempo cannot be written. Nothing was changed; "
			                          "import without 'tempo', or switch the tempo track on in Cubase");
		if (tempi.size () > 2000)
			throw std::runtime_error ("the file has " + std::to_string (tempi.size ()) + " tempo changes (at most 2000). Nothing was changed; import without 'tempo'");
		for (auto& t : tempi)
			if (t.bpm < 30 || t.bpm > 300)
				throw std::runtime_error ("the file has a tempo of " + std::to_string (t.bpm) + " bpm; Cubase takes 30 to 300. Nothing was changed; import without 'tempo'");
		if (!sigs.empty ())
		{
			if (std::fabs (tm.barStartBeats (startBeat) - startBeat) > 1e-6)
				throw std::runtime_error ("with 'tempo' the file's time signature needs 'pos' at the start of a bar. Nothing was changed");
			for (auto& g : tm.describe ()["time_signature"])
				if (sigBeat (tm, g) > startBeat + 1e-6)
					throw std::runtime_error ("the project changes its time signature at bar " + g["bar"].dump () + ", after 'pos': the file's would shift it. Nothing was changed; import without 'tempo'");
		}
	}
	checked (P::importMidi (chosen, target, type, startBeat, tm, true));

	const int steps0 = P::undoStepsRecorded ();
	try
	{
		if (withTempo)
		{
			for (auto& g : sigs)
			{
				auto now = timeMap ();
				const double beat = startBeat + g.beat;
				const std::string sig = std::to_string (g.num) + "/" + std::to_string (g.den);
				std::string inEffect;
				for (auto& x : now.describe ()["time_signature"])
					if (inEffect.empty () || sigBeat (now, x) <= beat + 1e-6)
						inEffect = x["signature"].get<std::string> ();
				if (inEffect != sig)
					checked (P::setTimeSignature ({{"at", now.format (now.beatsToSeconds (beat))}, {"numerator", g.num}, {"denominator", g.den}}, now));
			}
			auto points = tempi;
			for (auto& t : points)
				t.beat += startBeat;
			checked (P::setTempoMap (points, startBeat + file.end, timeMap ()));
			tm = timeMap ();
		}
		json out = checked (P::importMidi (chosen, target, type, startBeat, tm, false));
		out["file"] = info;
		out["pos"] = tm.format (tm.beatsToSeconds (startBeat));
		if (withTempo)
			out = withTimeline (out);
		else if (!tempi.empty ())
			out["tempo_note"] = "the project's tempo was kept; the file's own tempo is in file.tempo (tempo: true writes it)";
		return out;
	}
	catch (const std::exception& e)
	{
		const int steps = P::undoStepsRecorded () - steps0;
		throw std::runtime_error (std::string (e.what ()) + (steps ? ". The import stopped half-way: undo with steps " + std::to_string (steps) + " takes it back" : ""));
	}
}

static std::vector<Tool> makeTools ()
{
	std::vector<Tool> t;

	// --- reading -------------------------------------------------------
	t.push_back ({"project_overview",
	              "Project overview",
	              "The open project at a glance: tempo map, time signatures and every track (id, index, name, type, folder) "
	              "with its parts (id, start/end position, note count) and, for a track with Track Versions, its versions (index, name, "
	              "id, active: the active one plays). Call this first; the ids are used by the other tools.",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) { return checked (P::overview (timeMap ())); }});

	t.push_back ({"get_notes",
	              "Read MIDI notes",
	              "MIDI notes of a track, optionally only those starting in [from, to). Per note: id, pitch (number and name, "
	              "C3 = 60), pos (bar.beat.sixteenth.tick), start (beats after 'from', or after the project start), length "
	              "(beats, 1 = quarter note), velocity, channel, lyric (when one is written). Notes are grouped by part.",
	              obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getNotes (a, timeMap ())); }});

	t.push_back ({"get_chords_and_keys",
	              "Read chord and key tracks",
	              "Events of the chord track and the key signature track, optionally in [from, to), and the MIDI and "
	              "instrument tracks that follow the chord track (followers: track, mode, voice; follow_chord_track sets it).",
	              obj ({{"from", kPos}, {"to", kPos}}),
	              {true, false, true},
	              [] (const json& a) {
		              auto tm = timeMap ();
		              double from = a.contains ("from") ? tm.parsePosition (a["from"]) : 0.0;
		              double to = a.contains ("to") ? tm.parsePosition (a["to"]) : 360000.0;
		              if (to <= from)
			              throw std::runtime_error ("'to' must be after 'from'");
		              auto collect = [&] (const char* type) {
			              json out = json::array ();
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
		              };
		              json chords = collect ("Chord");
		              json native = checked (P::chordEvents ()).value ("events", json::array ());
		              for (auto& c : chords)
			              for (auto& n : native)
				              if (c.contains ("start_time") && std::fabs (c["start_time"].get<double> () - n.value ("t", -1.0)) < 1e-4)
					              c["id"] = n["id"];
		              json out = {{"chords", chords}, {"keys", collect ("Key Signature")}};
		              try
		              {
			              json f = json::array ();
			              for (auto& x : checked (P::chordFollowers ()).value ("followers", json::array ()))
			              {
				              json j = {{"track", x["track"]}, {"track_id", x["track_id"]}};
				              j.update (followJson (x));
				              f.push_back (j);
			              }
			              out["followers"] = f;
		              }
		              catch (const std::exception& e)
		              {
			              out["followers_error"] = e.what ();
		              }
		              return out;
	              }});

	t.push_back ({"get_arranger",
	              "Read the arranger track",
	              "Cubase's arranger track (issue #69): its sections (native arranger events: id, name, from, to) in time "
	              "order, its chains (name, active, entries [{section, name, repeats}] in play order), the active chain and "
	              "whether arranger mode is on. 'track' false: the project has none (sections may still be cycle markers: get_markers).",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) {
		              auto tm = timeMap ();
		              json r = arrangerReading ();
		              for (auto& x : r["sections"])
		              {
			              x["from"] = tm.format (x["start"].get<double> ());
			              x["to"] = tm.format (x["end"].get<double> ());
			              x.erase ("start");
			              x.erase ("end");
		              }
		              r["native"] = true;
		              return r;
	              }});

	t.push_back ({"write_arranger",
	              "Add or delete arranger sections",
	              "Native arranger events on Cubase's arranger track, in one undo step: add [{name, from, to}] or "
	              "from_markers (every cycle marker becomes a section with its name and range), delete [section ids]. "
	              "Creates the arranger track when missing (an undo step of its own). A new section may not overlap an "
	              "existing one. Nothing on other tracks moves: the linear arrangement stays as it is. dry_run: the plan.",
	              obj ({{"add", {{"type", "array"}, {"items", obj ({{"name", str ("Section name")}, {"from", kPos}, {"to", kPos}}, {"name", "from", "to"})}}},
	                    {"from_markers", boolean ("Add a section for every cycle marker")},
	                    {"delete", {{"type", "array"}, {"items", str ("Section id from get_arranger")}}},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              [] (const json& a) { return writeArrangerTool (a); }});

	t.push_back ({"write_arranger_chain",
	              "Build, edit and switch arranger chains",
	              "Arranger chains (play orders) on Cubase's arranger track: which sections play in which order and how often. "
	              "chain: the chain's name (missing: it is created, empty or as a copy of copy_from; omitted: the active chain). "
	              "entries [{section (id or name from get_arranger), repeats (1..999, default 1)}] replace the chain's entries; "
	              "a section twice in a row becomes one entry with the repeats added, as in Cubase. rename, delete (not the only "
	              "chain), activate (make it the chain that plays; otherwise the active chain stays as it was) and arranger_mode "
	              "(on: playback follows the active chain). Each change is one of the arranger editor's own operations, so a "
	              "call can be several undo steps (undo_steps; the recovery takes them all back). arranger_mode is not in the "
	              "undo history; the recovery restores it. Sections and the linear arrangement stay as they are. dry_run: the plan.",
	              obj ({{"chain", str ("Chain name; created when missing. Omitted: the active chain")},
	                    {"entries", {{"type", "array"},
	                                 {"items", obj ({{"section", str ("Section id or name from get_arranger")},
	                                                 {"repeats", integer ("How often it plays, 1..999 (default 1)")}},
	                                                {"section"})}}},
	                    {"copy_from", str ("Create the chain as a copy of this chain")},
	                    {"rename", str ("New name of the chain")},
	                    {"delete", boolean ("Delete the chain")},
	                    {"activate", boolean ("Make it the active chain (the one arranger mode plays)")},
	                    {"arranger_mode", boolean ("Arranger mode on or off")},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              [] (const json& a) { return writeArrangerChainTool (a); }});

	t.push_back ({"write_chords",
	              "Write chords on the chord track",
	              "Put chords on Cubase's chord track as native chord events, in one undo step: chords [{pos, chord}] "
	              "with names such as \"Am7\", \"C/E\", \"F#m7b5\", \"Bbmaj7\", \"Gsus4\", \"Dm9\" (inversions and slash "
	              "basses with '/'), or {pos, root, intervals (semitones above the root, e.g. [4, 7, 10, 13] for a 7b9), "
	              "bass}. mode add (default) refuses a position that already has a chord; mode replace with from and to "
	              "removes the chords in [from, to) first (no chords: only clears). Chords outside the range and the key "
	              "track stay as they are. dry_run: the chords there now, what would be removed and added, and whether "
	              "the chord track would be created; nothing changes. The chord track is created when missing (an undo "
	              "step of its own). Afterwards every chord is read back from Cubase (its own name, e.g. \"Amin7/G\") and "
	              "checked (verified).",
	              obj ({{"chords", {{"type", "array"},
	                                {"items", obj ({{"pos", kPos},
	                                                {"chord", str ("Chord name: root, quality, optional /bass")},
	                                                {"root", str ("Instead of chord: the root, e.g. \"A\"")},
	                                                {"intervals", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "With root: semitones above it"}}},
	                                                {"bass", str ("With root: the bass note, e.g. \"G\"")}},
	                                               {"pos"})}}},
	                    {"mode", oneOf ({"add", "replace"}, "default add")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              [] (const json& a) { return writeChordsTool (a); }});

	t.push_back ({"follow_chord_track",
	              "Make tracks follow the chord track",
	              "Cubase's Follow Chord Track setting of MIDI and instrument tracks (the Inspector's chord track section): "
	              "tracks [{track, mode, voice}] with mode off, chords, scales, root_notes (e.g. a bass on the roots), "
	              "chords_and_scales, voicings or single_voice (voice soprano, alto, tenor or bass of the chord track's "
	              "voicings). A track that starts following has its notes transposed to the chords at once, and again by "
	              "Cubase whenever the chords change (the stored MIDI changes, not only playback). Switching between modes "
	              "recomputes the notes from the ones the track had when it started following (to or from voicings and "
	              "single_voice the track starts again from its current notes, an undo step); off keeps the notes as they "
	              "are. Switching into or out of scales uses the unchanged starting pitches tracked by MCP in this session and may add undo steps. Refused when the chord track has no chords. dry_run: each track's setting now and what would happen. "
	              "Every setting is read back (verified); notes_changed counts the notes Cubase moved. get_chords_and_keys "
	              "lists the tracks that follow. The setting is not in Cubase's undo history: undo_steps covers the "
	              "transposition when a track starts following, and the recovery switches the setting back.",
	              obj ({{"tracks", {{"type", "array"},
	                                {"items", obj ({{"track", kTrack},
	                                                {"mode", oneOf ({"off", "chords", "scales", "root_notes", "chords_and_scales", "voicings", "single_voice"},
	                                                                "Follow Chord Track mode")},
	                                                {"voice", oneOf ({"soprano", "alto", "tenor", "bass"}, "For single_voice: the voice to follow")}},
	                                               {"track", "mode"})}}},
	                    {"dry_run", boolean ("Preview only")}},
	                   {"tracks"}),
	              {false, true, false},
	              [] (const json& a) { return followChordTrackTool (a); }});

	// --- Expression maps and articulations (issue #68) -----------------
	t.push_back ({"get_expression_maps",
	              "Read expression maps",
	              "The project's expression maps (the pool) with their articulations, and which MIDI or instrument track "
	              "uses which map (track given: that track's map only). Per articulation: name, short (the text Cubase shows, "
	              "when it differs), kind and group. kind attribute: Cubase plays it for single notes that carry it; kind "
	              "direction: it applies from its position on until the next direction of the same group. Cubase sends the "
	              "keyswitches or other remotes of the map's sound slots itself when it plays them.",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              [] (const json& a) { return checked (a.contains ("track") ? P::trackExpressionMap (a["track"]) : P::expressionMaps ()); }});

	t.push_back ({"set_expression_map",
	              "Assign an expression map to a track",
	              "Choose the expression map of a MIDI or instrument track (the Inspector's Expression Map setting): map is the "
	              "name of one of the project's maps (get_expression_maps lists them), or null for none. from_instrument: "
	              "true makes a new map first from the articulations the track's instrument offers for its program (as the "
	              "Inspector's create-from-instrument; HALion Sonic presets with articulations have them) and assigns it; map "
	              "then names it (default: the track's name, made unique; created gives the name). Articulations stay with the "
	              "notes; they play again when the track gets a map that has them. Not in Cubase's undo history: the recovery "
	              "sets the previous map again (and deletes a created map). Read back (verified).",
	              obj ({{"track", kTrack},
	                    {"map", {{"type", {"string", "null"}}, {"description", "Name of an expression map of the project, or null for none; with from_instrument the new map's name"}}},
	                    {"from_instrument", {{"type", "boolean"}, {"description", "Make a new map from the instrument's articulations and assign it"}}}},
	                   {"track"}),
	              {false, false, false},
	              [] (const json& a) {
		              // A freshly loaded sampler can report no articulations until its program is ready.
		              // Wait on the request thread, outside runGuarded. Never retry a successful creation.
		              json args = a;
		              auto deadline = std::chrono::steady_clock::now () + std::chrono::seconds (6);
		              for (;;)
		              {
			              json r = checked (P::setExpressionMap (args));
			              if (!r.value ("waiting_for_articulations", false))
				              return r;
			              if (std::chrono::steady_clock::now () >= deadline)
				              throw std::runtime_error ("the instrument of track '" + r.value ("name", "") +
				                                        "' offers no articulations after 6 seconds; check the loaded program");
			              args["track"] = r.at ("track_id");
			              args["_project"] = r.at ("project_id");
			              args["_previous"] = r.at ("previous_id");
			              std::this_thread::sleep_for (std::chrono::milliseconds (250));
		              }
	              }});

	t.push_back ({"delete_expression_map",
	              "Delete an expression map",
	              "Take an expression map out of the project (the Expression Map Setup's remove): refused while a track uses it "
	              "(set_expression_map gives those tracks another map or none first). Articulations stay with the notes. Not "
	              "in Cubase's undo history, and a deleted map cannot be restored by this extension (one made with "
	              "from_instrument can be made again).",
	              obj ({{"map", str ("Name of an expression map of the project")}}, {"map"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::deleteExpressionMap (a)); }});

	t.push_back ({"get_articulations",
	              "Read articulations",
	              "The articulations on a MIDI or instrument track, as its expression map names them, optionally only in "
	              "[from, to): notes [{note, pitch, name, pos, articulations}] (only notes that carry one) and directions "
	              "[{id, pos, articulation}]. A note without an attribute plays with the direction in effect at its position "
	              "(or the map's first sound slot). other_symbols counts score symbols that are not articulations of the map.",
	              obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getArticulations (a, timeMap ())); }});

	t.push_back ({"set_articulations",
	              "Set articulations",
	              "Set articulations of the track's expression map, by name, as one undo step. notes [{note, articulations}]: "
	              "the attribute articulations of these notes (note ids from get_notes or get_articulations); the list replaces "
	              "the note's articulations of this map ([] removes them), at most one per group. directions [{pos, "
	              "articulation}]: add direction articulations at positions inside parts of the track (they apply until the "
	              "next direction of their group). remove_directions: ids from get_articulations. A name that the map does "
	              "not have, a direction given for a note or an attribute given as a direction is refused before anything "
	              "changes. Cubase plays the articulations through the map: they are never written as keyswitch notes.",
	              obj ({{"track", kTrack},
	                    {"notes", {{"type", "array"},
	                               {"items", obj ({{"note", str ("Note id")},
	                                               {"articulations", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names of attribute articulations ([] removes them)"}}}},
	                                              {"note", "articulations"})}}},
	                    {"directions", {{"type", "array"},
	                                    {"items", obj ({{"pos", kPos}, {"articulation", str ("Name of a direction articulation")}}, {"pos", "articulation"})}}},
	                    {"remove_directions", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Direction ids from get_articulations"}}}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::setArticulations (a, timeMap ())); }});

	// --- MIDI editing --------------------------------------------------
	t.push_back ({"create_part",
	              "Create an empty MIDI part",
	              "Create an empty MIDI part on a MIDI or instrument track from 'start' to 'end' (default: one bar), "
	              "optionally named. Refused where a part already is. One undo step. write_notes fills it (or creates "
	              "a part by itself).",
	              obj ({{"track", kTrack}, {"start", kPos}, {"end", kPos}, {"name", str ("Name of the part")}}, {"track", "start"}),
	              {false, false, false},
	              [] (const json& a) { return checked (P::createPart (a, timeMap ())); }});

	t.push_back (
	    {"write_notes",
	     "Write MIDI notes",
	     "Write notes onto a MIDI or instrument track. Note start is given in beats after 'start' (0, 0.5, 1.25 ...) or as an "
	     "absolute 'pos'; length in beats. The notes go into the part under 'start' or the part ending exactly there (which "
	     "is extended); otherwise a new part spanning whole bars is created. mode 'replace' first removes the notes that start "
	     "in [start, start + length) - use it to rewrite a section in place. One undo step (two when a part is created). lyric puts a "
	     "syllable on a note, as Cubase's Key Editor does: Omnivocal, the singer that comes with Cubase, sings it, and the Score Editor shows it.",
	     obj ({{"track", kTrack},
	           {"start", kPos},
	           {"length", number ("Length of the range in beats, > 0 (default: up to the end of the last note; required for replace without notes)")},
	           {"mode", oneOf ({"add", "replace"}, "add (default) or replace")},
	           {"notes",
	            {{"type", "array"},
	             {"items",
	              obj ({{"pitch", kPitch},
	                    {"start", number ("Beats after the range start (default 0)")},
	                    {"pos", kPos},
	                    {"length", number ("Beats (default 1)")},
	                    {"velocity", integer ("1-127 (default 100)")},
	                    {"channel", integer ("1-16 (default 1)")},
	                    {"lyric", str ("One syllable; a hyphen at its end joins the next one (\"ne-\", \"ver\"). Left out or \"-\": the syllable before goes on")}},
	                   {"pitch"})}}},
	           {"lyric_language", oneOf ({"en", "ja"}, "Language of the lyrics (default en)")}},
	          {"track", "start", "notes"}),
	     {false, true, false},
	     [] (const json& a) { return checked (P::writeNotes (a, timeMap ())); }});

	t.push_back ({"edit_notes",
	              "Edit or delete MIDI notes",
	              "Change or delete existing notes by id (from get_notes) in one undo step. Per change: pitch or transpose "
	              "(semitones), velocity, move (beats, +/-) or pos (absolute), length (beats). Notes whose pitch or timing "
	              "change are replaced and get new ids, returned in replaced_ids.",
	              obj ({{"changes",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"id", str ("Note id")},
	                             {"pitch", kPitch},
	                             {"transpose", integer ("Semitones, +/-")},
	                             {"velocity", integer ("1-127")},
	                             {"move", number ("Beats, +/-")},
	                             {"pos", kPos},
	                             {"length", number ("Beats")}},
	                            {"id"})}}},
	                    {"delete", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Ids of notes to delete"}}}}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::editNotes (a, timeMap ())); }});

	// --- tracks and arrangement ----------------------------------------
	t.push_back ({"project_summary",
	              "Short summary of the project",
	              "A compact, bounded summary to start from in a large project instead of reading project_overview: "
	              "length, tempo and time-signature changes, the key (from the key signature track; known: false when the "
	              "project has none, nothing is guessed), sections (cycle markers), track counts by type and the tracks that "
	              "have content (id, name, range, number of parts and notes; max_tracks, default 40), the current selection, "
	              "the locators and the section the user is in (by the first selected part, else the left locator). Lists "
	              "are cut with count and 'more' pointing to the detailed tool; ids work with every other tool. The same "
	              "project gives the same summary. Changes nothing.",
	              obj ({{"max_tracks", integer ("At most this many tracks in the list (default 40)")}}),
	              {true, false, true},
	              [] (const json& a) { return projectSummary (a); }});

	t.push_back ({"analyze_harmony",
	              "Chords and key from the notes",
	              "Estimate chords and key from the MIDI notes of a passage, for projects whose chord track is empty. "
	              "tracks (default: every MIDI and instrument track with notes), from/to, resolution: bar (default), half, "
	              "beat or a number of beats per chord. Each chord comes with confidence 0-1, its bass (inversions such "
	              "as Am/C) and alternatives that fit nearly as well (C6 / Am7/C). The key comes with candidates and "
	              "ambiguous: true when e.g. C major and A minor fit almost equally; segments when it modulates "
	              "(key_window_bars, default 4). Drum tracks (channel 10, short hits on drum-map pitches) are left out "
	              "and listed under excluded. Windows with fewer than three pitch classes say why there is no chord; "
	              "status insufficient_evidence when the passage has none at all. What the chord and key signature "
	              "tracks say is returned apart under authored. Changes nothing.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Tracks to read (default: all with notes)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"resolution", {{"type", {"string", "number"}}, {"description", "bar (default), half, beat, or beats per chord"}}},
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "unmuted (default: muted parts do not play and are left out) or all written parts. Part mute only: a muted or unsoloed track channel and its routing are not looked at"}}},
	                    {"key_window_bars", integer ("Bars per window when looking for modulations (default 4)")},
	                    {"include_unpitched", boolean ("Also use tracks that look like drums (default false)")}}),
	              {true, false, true},
	              [] (const json& a) { return analyzeHarmony (a); }});

	t.push_back ({"analyze_timing",
	              "Timing and velocity of a passage",
	              "How a MIDI or audio track sits against the grid in [from, to): mean offset and spread in ms, how many "
	              "notes are early, late or within 5 ms, swing (50 = straight, 66.7 = triplet), the velocity range, and the "
	              "groove: per grid step of the bar the mean offset (ticks, 480 per beat, and ms), its spread, hits and "
	              "mean velocity, with a confidence. Audio tracks are measured by their attacks (as quantize_audio finds "
	              "them; sensitivity). notes / pitches limit it to the selected notes or e.g. the kick. Changes nothing.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}, {"description", "Only these pitches (MIDI)"}}},
	                    {"notes", kNoteIds},
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "MIDI: unmuted (default: muted parts are left out) or all; notes given by id are read as given. Part mute only, not the channel's mute or solo"}}},
	                    {"sensitivity", number ("Audio: 0-1, default 0.5")}},
	                   {"track"}),
	              {true, false, true},
	              [] (const json& a) { return analyzeTiming (a); }});

	t.push_back ({"transfer_groove",
	              "Make notes follow another track's groove",
	              "Move the notes of a MIDI track (or only the given note ids, or [from, to)) towards the groove of a source "
	              "track, e.g. the bass onto the drums: every note goes to the source hit on the same grid position, or, "
	              "where the source plays nothing there, to that grid step's average offset; steps the source never plays "
	              "stay as they are. strength 0-1 (default 1), velocity: also take over the source's accents. Pitch and "
	              "length stay. The source is MIDI (source_pitches: e.g. only the kick) or audio (its attacks). dry_run "
	              "shows the moves first. One undo step; note ids change for moved notes.",
	              obj ({{"track", kTrack},
	                    {"source", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"source_from", kPos},
	                    {"source_to", kPos},
	                    {"source_pitches", {{"type", "array"}, {"items", kPitch}}},
	                    {"source_parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "Source parts: unmuted (default) or all; the target is not affected. Part mute only, not the channel's mute or solo"}}},
	                    {"notes", kNoteIds},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "e.g. \"1/16\", \"1/8\". Omitted: 1/16, or 1/8 when a swung "
				                                                                            "source gives more notes a groove there (the result says which)"}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"velocity", boolean ("Also follow the source's accents (default false)")},
	                    {"sensitivity", number ("Audio source: 0-1, default 0.5")},
	                    {"dry_run", boolean ("Only show the moves (default false)")}},
	                   {"track", "source"}),
	              {false, false, false},
	              [] (const json& a) { return transferGroove (a); }});

	t.push_back ({"create_variations",
	              "Propose, hear and keep variations of a MIDI part",
	              "Variations of one MIDI part, as proposals: the part's notes, controllers, tempo and meter are read and bound "
	              "to a revision; nothing is changed. Kinds: original, sparse (leave out the weakest onsets first; focus: "
	              "pitches to make space around, e.g. the snare, within 'step' beats), anticipate (move onsets on a beat, chord "
	              "changes first, 'step' beats earlier, keeping their ends), dynamics (accents, the rhythm stays), notes (a "
	              "candidate the client wrote), revoice (new inner voices for the chords: the top and bass notes and locked "
	              "notes stay exactly, close or open, within 'range', with little movement; harmony: the chord track, else an "
	              "estimate with the other tracks; an ambiguous estimate stays as played unless 'chords' chooses a reading; "
	              "detail explains each bar) and combine (a base take with ranges from other takes: earlier entries by index or "
	              "label, 'original', or a part over the same time by id; ranges as from/to or a bar pattern such as the last "
	              "beat of every fourth bar; detail lists which bars came from which take and the joins to listen to). amount "
	              "0-1 and seed make each repeatable. lock keeps notes as they are (first_of_bar, downbeats, note ids, "
	              "positions); register and min/max_length limit candidates, which are refused when they break a limit. Each "
	              "candidate has a stable id and a musical diff, and rhythm_identical_to names takes with the same onsets. "
	              "preview: [ids] with the revision writes each candidate into the part, renders it through the track's own "
	              "instrument (listen: track or mix) and undoes it, checking the part is as before (nothing is kept). apply: "
	              "<id> with the revision writes that candidate into the part by its id (one undo step; controllers stay; "
	              "verified). Both are refused when the part changed since.",
	              obj ({{"track", kTrack},
	                    {"part", str ("Part id (from project_overview); or from/to around exactly one MIDI part")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"parts", oneOf ({"unmuted", "all"}, "revoice estimates: the other tracks' unmuted parts (default) or all of them")},
	                    {"variations",
	                     {{"type", "array"},
	                      {"description", "Default: original, sparse 0.3, anticipate 0.5"},
	                      {"items", obj ({{"kind", oneOf ({"original", "sparse", "anticipate", "dynamics", "notes", "revoice", "combine"}, "What to make")},
	                                      {"label", str ("A name for it (combine refers to it)")},
	                                      {"amount", number ("0-1 (default 0.5): how much of the part changes")},
	                                      {"seed", integer ("Default 1: the same seed gives the same result")},
	                                      {"step", number ("Beats (default 0.5): how much earlier (anticipate), the space around focus notes (sparse)")},
	                                      {"focus", {{"type", "array"}, {"items", kPitch}, {"description", "sparse: make space around these pitches"}}},
	                                      {"notes", {{"type", "array"}, {"description", "kind notes: start (beats from the part start) or pos, pitch, length, velocity, channel"},
	                                                 {"items", obj ({{"pitch", kPitch}, {"start", number ("Beats from the part start")}, {"pos", kPos},
	                                                                 {"length", number ("Beats (default 1)")}, {"velocity", integer ("1-127 (default 100)")},
	                                                                 {"channel", integer ("1-16 (default 1)")}},
	                                                                {"pitch"})}}},
	                                      {"voicing", oneOf ({"close", "open"}, "revoice: close (default; within an octave below the top) or open (spread)")},
	                                      {"keep", {{"type", "array"}, {"items", oneOf ({"top", "bass"}, "")}, {"description", "revoice: outer voices kept exactly (default both)"}}},
	                                      {"range", obj ({{"low", kPitch}, {"high", kPitch}})},
	                                      {"chords", {{"type", "array"}, {"description", "revoice: the reading to use, e.g. C6 or Am7/C, from a position (until the next)"},
	                                                  {"items", obj ({{"chord", str ("Chord name: C, Am7, F#m7b5, Bb/D, C6, Am7/C, Gsus4, Cadd9")}, {"from", kPos}, {"to", kPos}}, {"chord"})}}},
	                                      {"harmony", oneOf ({"context", "part"}, "revoice estimates: with the other pitched tracks (default) or the part alone")},
	                                      {"base", {{"type", {"string", "integer"}}, {"description", "combine: the take kept outside the ranges (default 'original')"}}},
	                                      {"ranges", {{"type", "array"}, {"description", "combine: where another take is used, in order"},
	                                                  {"items", obj ({{"take", {{"type", {"string", "integer"}}, {"description", "An earlier entry (index or label), 'original' or a MIDI part id"}}},
	                                                                  {"from", kPos}, {"to", kPos},
	                                                                  {"every_bars", integer ("Bar pattern: every n-th bar of the part")},
	                                                                  {"bar", integer ("Bar pattern: the first of them (1 = the part's first bar; default every_bars)")},
	                                                                  {"beat", {{"type", {"string", "integer"}}, {"description", "Bar pattern: 1-based beat or \"last\" (default)"}}},
	                                                                  {"beats", number ("Bar pattern: how many beats (default 1)")}},
	                                                                 {"take"})}}}},
	                                     {"kind"})}}},
	                    {"lock",
	                     obj ({{"first_of_bar", boolean ("Keep the first note(s) of every bar")},
	                           {"downbeats", boolean ("Keep the notes on the first beat of a bar")},
	                           {"notes", kNoteIds},
	                           {"positions", {{"type", "array"}, {"items", kPos}, {"description", "Keep the notes starting there"}}}})},
	                    {"register", obj ({{"low", kPitch}, {"high", kPitch}})},
	                    {"min_length", number ("Beats: shortest note a candidate may have")},
	                    {"max_length", number ("Beats: longest note a candidate may have")},
	                    {"preview", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Candidate ids to hear: each is written, rendered and undone"}}},
	                    {"listen", oneOf ({"track", "mix"}, "preview: this track alone (default) or the whole mix")},
	                    {"preview_from", kPos},
	                    {"preview_to", kPos},
	                    {"apply", str ("A candidate id: write it into the part")},
	                    {"revision", str ("With apply or preview: the revision of the proposal")}},
	                   {"track"}),
	              {false, false, false},
	              [] (const json& a) { return createVariations (a); }});

	t.push_back ({"begin_changes",
	              "Start a named change set",
	              "Group the following changes under one name, e.g. \"Punchier chorus\", so they can be listed and taken "
	              "back together (revert_changes). Every change by this client goes into it until end_changes; a call "
	              "outside a named set is a change set of its own. Opening a new set finishes the open one.",
	              obj ({{"name", str ("What the changes are for, in the user's words")}}, {"name"}),
	              {false, false, true},
	              [] (const json& a) { return beginChanges (a); }});

	t.push_back ({"end_changes",
	              "Finish the change set",
	              "Finish the open change set of this client and summarize it: each change with its recovery kind and undo "
	              "steps, failures included.",
	              obj (json::object ()),
	              {false, false, true},
	              [] (const json& a) { return endChanges (a); }});

	t.push_back ({"list_changes",
	              "What was changed",
	              "The recent change sets, newest first: name, client, status (open, finished, reverted, partly "
	              "reverted, closed when another project was opened), each change in a short line with its recovery kind "
	              "and the undo steps it recorded, failures. change_set: all details of one set (arguments, recovery). "
	              "Kept in memory until Cubase quits (last 100 sets). Changes nothing.",
	              obj ({{"change_set", str ("Id of one change set for its details")}, {"limit", integer ("Number of sets (default 10)")}}),
	              {true, false, true},
	              [] (const json& a) { return listChanges (a); }});

	t.push_back ({"revert_changes",
	              "Take a change set back",
	              "Take back a change set while keeping what the user did since. First call without confirm: a plan, "
	              "per change: restore (mixer, sends, EQ, plug-in values: only where the value is still what the set "
	              "left; a value the user changed since is a conflict and stays), undo (only if nothing else changed "
	              "since: the project's content is compared with how the set left it, and later cubase-mcp undo steps "
	              "block it; never a guessed number of steps), or, when the undo history has other edits on top, "
	              "deleting just the notes, parts and tracks the set created. Discarded plug-in settings cannot come "
	              "back. confirm: true applies the plan and reports what was done, refused or skipped. A confirm applies "
	              "only the plan that was previewed: if it changed since (a change joined the set, the project changed), "
	              "nothing is applied and the new plan comes back (plan_changed) for a fresh decision.",
	              obj ({{"change_set", str ("Id from begin_changes, a change result or list_changes")}, {"confirm", boolean ("Apply the plan (default false: only show it)")},
	                    {"plan_id", str ("With confirm: the plan_id of the preview being confirmed (default: the set's last preview)")}},
	                   {"change_set"}),
	              {false, true, false},
	              [] (const json& a) { return revertChanges (a); }});

	t.push_back ({"get_selection",
	              "What is selected in Cubase",
	              "What the user has selected in Cubase right now, so \"these notes\" or \"this part\" can be worked on "
	              "without naming tracks or bars: selected parts and audio events, and the MIDI notes selected in an editor "
	              "(with their track and part), plus the locators (left/right, the range a user usually means by \"here\"). "
	              "Ids are the ones project_overview and get_notes use. To edit exactly the selected notes pass their ids as "
	              "'notes' to quantize_notes or humanize_notes, or as ids to edit_notes; parts and events go to update_events "
	              "or edit_arrangement by id. Edits never widen to the whole track: if a note has changed since, the edit is "
	              "refused. Several selected tracks can share a name: duplicate_track_names lists them, use the ids. "
	              "'unsupported' lists what cubase-mcp cannot read (selected tracks, which editor has focus, the range "
	              "tool's selection, the play cursor: read it with transport position); that is not the same as nothing "
	              "selected, which is empty: true. Changes nothing.",
	              obj ({{"max_notes", integer ("Return at most this many selected notes (default 500); note_count is always the total")}}),
	              {true, false, true},
	              [] (const json& a) {
		              json r = P::getSelection (a, timeMap ());
		              auto tm = timeMap ();
		              try
		              {
			              auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
			              double l = g.value ("left_locator_time", 0.0), rr = g.value ("right_locator_time", 0.0);
			              r["locators"] = {{"left", tm.format (l)}, {"right", tm.format (rr)}, {"left_s", std::round (l * 1000) / 1000},
			                               {"right_s", std::round (rr * 1000) / 1000}};
		              }
		              catch (const std::exception&)
		              {
			              r["locators"] = nullptr;
		              }
		              r["unsupported"] = {"tracks", "editor_focus", "selection_range", "cursor"};
		              return r;
	              }});

	t.push_back ({"get_controllers",
	              "Read MIDI controllers",
	              "Controller events of a track, optionally only those in [from, to) and of one type/controller: CC "
	              "(controller 0-127, value 0-127), pitchbend (value -8192..8191, 0 = centre), aftertouch, poly_pressure "
	              "(controller = pitch), program. Per event: id, type, pos, start (beats after 'from'), value, channel. "
	              "'lanes' counts the events per type and controller.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "Only this type")},
	                    {"controller", {{"type", {"integer", "string"}}, {"description", "Only this CC: number or name (modulation, volume, pan, expression, sustain, cutoff, ...)"}}}},
	                   {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getControllers (a, timeMap ())); }});

	{
		json ctlEvent = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "default cc")},
		                      {"controller", {{"type", {"integer", "string"}}, {"description", "CC number 0-127 or name: modulation (1), volume (7), pan (10), expression (11), sustain (64), cutoff (74) ..."}}},
		                      {"pitch", kPitch},
		                      {"value", number ("CC/aftertouch/program 0-127; pitchbend -8192..8191 (0 = centre)")},
		                      {"start", number ("Beats after the range start (default 0)")},
		                      {"pos", kPos},
		                      {"channel", integer ("1-16 (default 1)")}},
		                     {"value"});
		json ramp = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure"}, "default cc")},
		                  {"controller", {{"type", {"integer", "string"}}, {"description", "CC number or name"}}},
		                  {"pitch", kPitch},
		                  {"from_value", number ("Value at the start")},
		                  {"to_value", number ("Value at the end")},
		                  {"start", number ("Beats after the range start (default 0)")},
		                  {"pos", kPos},
		                  {"length", number ("Beats (default 4); the ramp covers [start, start + length): its end value lands one tick before the end")},
		                  {"resolution", number ("Beats between points (default 0.25)")},
		                  {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "default linear")},
		                  {"channel", integer ("1-16 (default 1)")}},
		                 {"from_value", "to_value"});
		json clear = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "default cc")},
		                   {"controller", {{"type", {"integer", "string"}}, {"description", "CC number or name (default: all CCs)"}}}});
		t.push_back ({"write_controllers",
		              "Write MIDI controllers",
		              "Write controller data onto a MIDI or instrument track: single events (CC, pitch bend, aftertouch, poly "
		              "pressure, program change) and ramps (e.g. a filter sweep or a volume swell, as points every 'resolution' "
		              "beats). Positions are beats after 'start' or absolute 'pos'. mode 'replace' first removes the existing "
		              "events of the written lanes (and of the lanes in 'clear') in [start, start + length); replace with only "
		              "'clear' deletes. Uses the part under 'start' or creates one, like write_notes. One undo step.",
		              obj ({{"track", kTrack},
		                    {"start", kPos},
		                    {"length", number ("Length of the range in beats (default: up to the last event)")},
		                    {"mode", oneOf ({"add", "replace"}, "add (default) or replace")},
		                    {"events", {{"type", "array"}, {"items", ctlEvent}}},
		                    {"ramps", {{"type", "array"}, {"items", ramp}}},
		                    {"clear", {{"type", "array"}, {"items", clear}, {"description", "Lanes to clear in replace mode"}}}},
		                   {"track", "start"}),
		              {false, true, false},
		              [] (const json& a) { return checked (P::writeControllers (a, timeMap ())); }});
	}

	t.push_back ({"quantize_notes",
	              "Quantize notes",
	              "Move note starts of a track (optionally only in [from, to) and only some pitches) towards a grid. grid: "
	              "\"1/4\", \"1/8\", \"1/16\", \"1/32\", triplets \"1/8T\", dotted \"1/8.\" or beats. strength 0-1 "
	              "(default 1 = exactly on the grid), swing 0-1 delays every second grid step (1 = triplet feel), ends: also "
	              "quantize note lengths. notes: only these note ids (e.g. what get_selection returned). Note ids change for "
	              "moved notes. One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"swing", number ("0-1, default 0")},
	                    {"ends", boolean ("Also quantize lengths (default false)")},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}, {"description", "Only these pitches (e.g. the hi-hat)"}}},
	                    {"notes", kNoteIds}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::quantizeNotes (a, timeMap ())); }});

	t.push_back ({"quantize_audio",
	              "Quantize audio (slice at attacks)",
	              "Tighten the timing of an audio track: finds the attacks (drum hits, picked notes) in what the track "
	              "plays, cuts its audio events just before each attack and moves the slices towards a grid, like "
	              "Cubase's slicing at hitpoints plus quantize. grid, strength and swing as in quantize_notes. "
	              "sensitivity 0-1 (default 0.5; higher finds quieter attacks). Slices never overlap (a slice that a later one "
	              "moves onto ends there). gaps: \"stretch\" (default) time-stretches each slice (0.5..2x, pitch unchanged) "
	              "so it ends where the next one starts, as Cubase closes gaps, its attack staying on the grid; \"silent\" "
	              "leaves the gaps. Stretching moves an attack by up to a few ms depending on Cubase's algorithm (more in "
	              "Cubase Elements): the result is rendered and checked, and while an attack is more than 0.3 ms off the "
	              "step is redone with the measured correction (timing: worst_ms, passes). Slice joints get 3 ms fades. The audio events are replaced by the slices (new ids). Only "
	              "[from, to) when given. dry_run: only report the attacks and where they would go (timing analysis). "
	              "Audio events only (not audio parts). One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"swing", number ("0-1, default 0")},
	                    {"sensitivity", number ("0-1, default 0.5")},
	                    {"gaps", oneOf ({"stretch", "silent"}, "Close gaps by stretching the slices (default) or leave them")},
	                    {"dry_run", boolean ("Only find the attacks and show the moves (default false)")}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) {
		              auto tm = timeMap ();
		              json span = checked (P::audioSpan (a, tm));
		              json ra = {{"from", std::to_string (span["from_s"].get<double> ()) + "s"},
		                         {"to", std::to_string (span["to_s"].get<double> ()) + "s"},
		                         {"tracks", json::array ({span["track"]})}};
		              auto r = renderMix (ra, tm, "wav");
		              auto buf = Audio::read (r.file);
		              double sens = std::clamp (a.value ("sensitivity", 0.5), 0.0, 1.0);
		              std::vector<std::pair<double, double>> hits;
		              for (auto& o : Audio::onsets (buf, sens))
			              hits.push_back ({r.from + o.at, o.riseDb});
		              json out = checked (P::quantizeAudio (a, tm, hits));
		              if (out.contains ("_targets") && out.value ("changed", false))
		              { // checked in a render that starts earlier: a first attack moved before the event's old start counts too
			              json check = ra;
			              check["from"] = std::to_string (std::max (0.0, span["from_s"].get<double> () - 0.1)) + "s";
			              out["timing"] = correctStretchedAttacks (a, tm, hits, check, sens, out);
		              }
		              out.erase ("_targets");
		              out["analyzed"] = {{"from", tm.format (r.from)}, {"to", tm.format (r.to)}, {"file", r.file}};
		              return out;
	              }});

	t.push_back ({"humanize_notes",
	              "Humanize notes",
	              "Add small random variations to notes of a track (optionally only in [from, to) and some pitches): timing "
	              "by up to timing_ms (default 10 ms), velocity by up to 'velocity' (default 8), length by up to length_pct "
	              "percent (default 0). notes: only these note ids (e.g. what get_selection returned). The same seed gives the "
	              "same result. Note ids change for moved notes. One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"timing_ms", number ("Maximum timing offset in milliseconds (default 10)")},
	                    {"velocity", number ("Maximum velocity change (default 8)")},
	                    {"length_pct", number ("Maximum length change in percent (default 0)")},
	                    {"seed", integer ("Random seed (default 1)")},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}}},
	                    {"notes", kNoteIds}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::humanizeNotes (a, timeMap ())); }});

	t.push_back ({"add_track",
	              "Add a track",
	              "Add an empty track at the end of the track list (one undo step). A group channel is created the way "
	              "Cubase does it, in the folder that holds the other group channels (a new folder 'Gruppen' if there is none), "
	              "and can be used as send destination right away. An FX channel (type fx) is created the way MixConsole "
	              "does it, in Cubase's FX channel folder, without the Add Track dialog and without an effect: load one "
	              "with set_insert and feed it with set_send. The result says how many undo steps it took (undo_steps: "
	              "2 when the folder had to be created or a new FX channel was renamed).",
	              obj ({{"type", oneOf ({"midi", "instrument", "audio", "folder", "group", "fx"}, "default midi")},
	                    {"name", str ("Track name")}}),
	              {false, false, false},
	              [] (const json& a) { return checked (P::addTrack (a)); }});

	t.push_back ({"duplicate_track",
	              "Duplicate a track",
	              "Copy an audio, MIDI or instrument track right below it, with everything: parts, automation, volume, pan, "
	              "EQ, strip, inserts, sends and routing, and an instrument track's own instrument with its sound. For "
	              "layering (then give the copy another sound) or trying something on a copy (mute the original). parts: "
	              "false copies only the track and its sound. Both tracks sound together: the same content twice is louder. "
	              "One undo step (two with parts: false).",
	              obj ({{"track", kTrack},
	                    {"name", str ("Name of the copy (default: the track's name with \" (D)\")")},
	                    {"parts", boolean ("Copy its parts and events too (default true)")}},
	                   {"track"}),
	              {false, false, false},
	              [] (const json& a) { return undoHintOnFailure ("The duplicate", [&] { return checked (P::duplicateTrack (a)); }); }});

	t.push_back ({"update_track",
	              "Rename, move, delete a track or switch its Track Version",
	              "Rename a track, move it into a folder track (folder: the folder's name or id; null = out of any "
	              "folder, to the top level; it goes to the end of the folder and keeps its parts and its channel), or "
	              "delete it together with all its parts (delete: true). One undo step. version: make one of the track's "
	              "Track Versions the active one (its index or name, as project_overview lists them); Cubase's own "
	              "\"Switch to Version\", for this track only, one undo step of its own.",
	              obj ({{"track", kTrack},
	                    {"name", str ("New name")},
	                    {"version", {{"type", {"integer", "string"}}, {"description", "Track Version to activate: index (1 = first) or name"}}},
	                    {"folder", {{"type", {"string", "integer", "null"}}, {"description", "Folder track to move into; null = top level"}}},
	                    {"delete", boolean ("Delete the track")}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::updateTrack (a)); }});

	// --- mixer ---------------------------------------------------------
	t.push_back ({"get_mixer",
	              "Read the mixer",
	              "Channel settings of audio, instrument and group tracks (all, or one 'track'): volume_db (fader, 0 = unity, "
	              "\"-inf\" = silent), pan (-100 = left, 0 = centre, 100 = right), mute, solo (buses show solo while a channel "
	              "feeding them is soloed), output (the group or bus the channel feeds), automation_read / automation_write "
	              "(the track's R and W buttons); follows_automation lists volume, pan or mute when R is on and the lane exists "
	              "(playback sets that value from the lane, so a value read during or after playback is the lane's). MIDI-only "
	              "tracks have no audio "
	              "channel; they are listed under no_audio_channel.",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getMixer (a)); }});

	t.push_back ({"set_mixer",
	              "Set volume, pan, mute, solo, output",
	              "Set mixer values of a track's channel; only the given fields change. volume_db: fader level in dB (at most "
	              "+6; \"-inf\" or <= -120 = silent), pan: -100 (left) .. 100 (right), mute and solo: true/false, output: "
	              "where the channel goes (a group track's name, an output bus such as \"Stereo Out\", null = not "
	              "connected; Cubase offers only routings without feedback, an error lists them). Mixer "
	              "changes are not undo steps in Cubase: the result's recovery holds the set_mixer call that puts the old "
	              "values back. automation_read / automation_write: the track's R and W buttons. While W is on, every "
	              "value of this channel that changes during playback (by a tool or by hand: fader, pan, sends, plug-in "
	              "parameters) is recorded as automation by Cubase itself, until W is switched off (to write a curve without "
	              "playback, use write_automation). Returns the new values.",
	              obj ({{"track", kTrack},
	                    {"volume_db", {{"type", {"number", "string"}}, {"description", "dB, e.g. -6.5; \"-inf\" for silence"}}},
	                    {"pan", number ("-100 (left) .. 100 (right)")},
	                    {"mute", boolean ("Mute")},
	                    {"solo", boolean ("Solo")},
	                    {"output", {{"type", {"string", "null"}}, {"description", "Output: group track or output bus name; null = not connected"}}},
	                    {"automation_read", boolean ("Automation read (R): lanes play back")},
	                    {"automation_write", boolean ("Automation write (W): changes during playback are recorded")}},
	                   {"track"}),
	              {false, true, true},
	              [] (const json& a) { return checked (P::setMixer (a)); }});

	// --- recording setup -------------------------------------------------
	t.push_back ({"get_recording_setup",
	              "Read what a recording would capture",
	              "What would happen if recording started now: the audio, MIDI and instrument tracks with armed (record "
	              "enable), monitor and input (an input bus for audio, a MIDI input otherwise; null = not connected), and the "
	              "metronome: on, while_recording and while_playing (when its click sounds), count_in and count_in_bars. "
	              "notes names what is missing, such as no armed track. With 'track': that one, with the inputs it can take "
	              "(input_choices).",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getRecordingSetup (a)); }});

	t.push_back ({"set_recording_setup",
	              "Prepare a recording",
	              "Get Cubase ready to record without starting it: arm tracks, choose their inputs, switch monitoring, and set "
	              "the metronome and the count-in. Only the given settings change; a wrong track or input changes nothing. To "
	              "record afterwards: transport locate to the place, then transport record. Check the notes of the answer "
	              "first. monitor: true lets the player hear the input through Cubase (with open speakers a microphone can "
	              "feed back). These are not undo steps in Cubase: the result's recovery holds the call that puts the old "
	              "settings back. The metronome and count-in settings belong to Cubase, not to a track. Returns the whole "
	              "setup as get_recording_setup does.",
	              obj ({{"tracks",
	                     {{"type", "array"},
	                      {"description", "The tracks to change"},
	                      {"items", obj ({{"track", kTrack},
	                                      {"armed", boolean ("Record enable")},
	                                      {"monitor", boolean ("Hear the input through Cubase")},
	                                      {"input", {{"type", {"string", "null"}}, {"description", "Input bus (audio) or MIDI input by name, as get_recording_setup lists them in input_choices; null = none"}}}},
	                                     {"track"})}}},
	                    {"disarm_others", boolean ("Disarm every track not listed in 'tracks' (default false)")},
	                    {"metronome", boolean ("Metronome on or off")},
	                    {"click_while_recording", boolean ("The metronome sounds while recording")},
	                    {"click_while_playing", boolean ("The metronome sounds during playback")},
	                    {"count_in", boolean ("Count in before the recording starts")},
	                    {"count_in_bars", {{"type", "integer"}, {"minimum", 1}, {"maximum", RecordingSetup::kMaxCountIn}, {"description", "Length of the count-in in bars; switches it on unless count_in is false"}}}}),
	              {false, false, true},
	              [] (const json& a) { return checked (P::setRecordingSetup (a)); }});

	// --- insert effects ---------------------------------------------------
	t.push_back ({"list_plugins",
	              "List available effects or instruments",
	              "kind effect (default): plug-ins that can be put into an insert slot, as \"Category/Name\" (e.g. \"Delay/StereoDelay\"), "
	              "exactly as Cubase offers them in the insert menu (instruments are not inserts). Optional 'filter' "
	              "(substring, case-insensitive) such as \"reverb\", \"comp\" or \"EQ\". kind instrument: VST instruments for "
	              "set_instrument.",
	              obj ({{"filter", str ("Substring of category or name")},
	                    {"kind", oneOf ({"effect", "instrument"}, "default effect")},
	                    {"track", kTrack}}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::listPlugins (a)); }});

	t.push_back ({"get_inserts",
	              "Read a track's insert effects",
	              "Occupied insert slots of a track's channel (audio, instrument, group): slot number, plug-in, class_id (the "
	              "plug-in's VST3 class ID: the same plug-in on every machine, also when two plug-ins share a name), bypass, "
	              "sidechain (active; when active its input and the tracks feeding it, see set_sidechain); for "
	              "instrument tracks also the loaded instrument.",
	              obj ({{"track", kTrack}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getInserts (a)); }});

	t.push_back ({"set_insert",
	              "Put an effect into an insert slot",
	              "Load an effect into insert slot 1-16 (fewer in smaller editions, see cubase_status limits) of a track ('plugin': name or \"Category/Name\" from list_plugins; "
	              "null or \"\" empties the slot), and/or switch its bypass. Not an undo step in Cubase: the result's recovery "
	              "says how to take it back. Replacing or removing a plug-in throws its settings away for good, so it is "
	              "refused unless discard: true; the same plug-in again keeps it as it is.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Insert slot 1-16")},
	                    {"plugin", {{"type", {"string", "null"}}, {"description", "Effect name, or null to empty the slot"}}},
	                    {"bypass", boolean ("Bypass the effect")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "slot"}),
	              {false, true, true},
	              [] (const json& a) { return checked (P::setInsert (a)); }});

t.push_back ({"list_presets",
	              "Find sounds and effect presets",
	              "Search Cubase's preset library (the MediaBay: factory and installed content) and the VST3 preset "
	              "folders. query matches the name, character and style (e.g. 'warm', 'Rhodes'); plugin and category "
	              "narrow it (categories such as Piano, Bass, Synth Pad, Drum&Perc, Strings). kind instrument finds "
	              "sounds for instrument tracks, effect finds insert-effect presets. The answer also counts the matches "
	              "per plug-in and category, to browse step by step. Pass a result's 'preset' to load_preset.",
	              obj ({{"query", str ("Words in the name, character or style")},
	                    {"plugin", str ("Plug-in name, e.g. HALion Sonic, Retrologue, Groove Agent SE")},
	                    {"category", str ("Instrument category, e.g. Piano, Bass, Synth Lead, Drum&Perc")},
	                    {"kind", oneOf ({"instrument", "effect", "any"}, "default any")},
	                    {"limit", integer ("Default 50, at most 500")}}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::listPresets (a)); }});

	t.push_back ({"audition_sounds",
	              "Hear a phrase with other sounds",
	              "Play a MIDI phrase ([from, to) of a MIDI or instrument track) with up to four instrument presets from "
	              "list_presets, without touching the source's instrument: each preset gets a preview instrument track with a "
	              "copy of the phrase's notes, lyrics and controllers and the source's output. Each is rendered alone (until it sounds, "
	              "at most wait_s, for samplers that load in the background; the solo file is at its own level, gain_db says the "
	              "match), its fader set to match the source's loudness, then "
	              "in the mix with the source muted and only that preview playing (context: false skips it); mute states are "
	              "put back. Results: per preset ready, loading (nothing sounds yet, not even a probe note), silent (it sounds, not with these notes) or unavailable (also a preset of a plug-in Cubase does not offer), the files and levels, and what a preview does "
	              "not copy (the source's inserts and sends). Then audition: <id> with keep: <track id or preset> keeps that "
	              "preview and removes the other previews the user did not edit: notes, lyrics, volume/pan/mute automation, name or channel (without keep, all "
	              "unedited previews go). "
	              "Cancelling removes the previews made so far.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"presets", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "1-4 'preset' values from list_presets (kind instrument)"}}},
	                    {"context", boolean ("Also render each in the mix, replacing the source (default true)")},
	                    {"wait_s", integer ("Seconds to wait for a sound that is still loading (default 20, at most 60)")},
	                    {"audition", str ("Finish an audition: its id")},
	                    {"keep", str ("With audition: the preview track (id) or preset to keep")}}),
	              {false, true, false},
	              [] (const json& a) { return auditionSounds (a); }});

	t.push_back ({"find_similar_sounds",
	              "Find sounds that sound like a reference",
	              "Rank instrument presets by how they sound compared with a reference excerpt (a WAV/AIFF file, e.g. a render "
	              "from audition_sounds): attack, decay, brightness and low end, independent of level, optionally shifted by "
	              "adjust (\"a shorter decay and less top end\": decay shorter, brightness darker). Candidates come from the "
	              "MediaBay search (query, plugin, category; at most 'limit', default 6, max 12); each one not measured before "
	              "plays one probe note on a temporary track that is deleted again (net no change; the steps are in the undo "
	              "history). Measurements are cached per preset file and probe, so a second search is fast. Results explain "
	              "the differences in words; presets that could not be measured are listed as metadata_only with the reason.",
	              obj ({{"reference", str ("WAV or AIFF file with the sound to match")},
	                    {"reference_from", {{"type", {"number", "string"}}, {"description", "Seconds in the file (75, \"1:15\")"}}},
	                    {"reference_to", {{"type", {"number", "string"}}, {"description", "Seconds in the file"}}},
	                    {"adjust", obj ({{"attack", oneOf ({"harder", "softer"}, "")},
	                                     {"decay", oneOf ({"shorter", "longer"}, "")},
	                                     {"brightness", oneOf ({"darker", "brighter"}, "")},
	                                     {"low_end", oneOf ({"less", "more"}, "")}})},
	                    {"query", str ("MediaBay text search (name, character, style)")},
	                    {"plugin", str ("Only presets of this instrument")},
	                    {"category", str ("Only this category (Piano, Bass, Synth Pad ...)")},
	                    {"limit", integer ("Candidates to measure (default 6, at most 12)")},
	                    {"probe_pitch", kPitch},
	                    {"wait_s", integer ("Seconds to wait for a sound that is still loading (default 15)")}},
	                   {"reference"}),
	              {false, false, false},
	              [] (const json& a) { return findSimilarSounds (a); }});

	t.push_back ({"load_preset",
	              "Load an instrument sound or an effect preset",
	              "Load a preset from list_presets, as dropping it in Cubase does. An instrument preset replaces the "
	              "instrument of an instrument track with the preset's plug-in and sound. An effect preset puts its "
	              "plug-in with that setting into an insert slot of any track: the given slot (replacing what is "
	              "there) or the first free one. Not an undo step in Cubase: the result's recovery says how to take it back. "
	              "Replacing a loaded instrument or an occupied insert slot throws its settings away for good, so it is "
	              "refused unless discard: true.",
	              obj ({{"track", kTrack},
	                    {"preset", str ("The 'preset' value from list_presets")},
	                    {"slot", integer ("Effect presets: insert slot 1..16; default the first free slot")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "preset"}),
	              {false, true, false},
	              [] (const json& a) {
		              presetPluginAvailable (a);
		              return noteInstrumentLoad (checked (P::loadPreset (a)));
	              }});

	t.push_back ({"sing_melody",
	              "Sing a melody with lyrics",
	              "Let Omnivocal, the singer that comes with Cubase, sing a line, to hear a melody and its words as a vocal demo: loads "
	              "it on the instrument track 'track' and writes the notes of a MIDI track (melody: track, optionally from/to) or the "
	              "given notes there, one syllable of lyrics per note. The line stays on the track as ordinary notes with lyrics and "
	              "replaces the notes it had in that range (one undo step, two when a part is created). lyrics: words split at spaces, a word into "
	              "syllables at hyphens (\"ne-ver\"); a lone \"-\" holds the syllable before over the next note, also across a "
	              "rest. Without lyrics the melody keeps the ones on its notes, else every note is sung on \"la\". One voice sings one "
	              "note at a time: overlapping notes are refused. Shape the voice with set_plugin_params (slot instrument: Singing "
	              "Style, Power, Air, Formant, vibrato). export_mix waits until the voice is ready (ready_in_s). Omnivocal is silent "
	              "until the user has accepted its terms of use once in its window. Another instrument on the track is replaced only "
	              "with discard: true.",
	              obj ({{"track", kTrack},
	                    {"melody", obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"})},
	                    {"notes", {{"type", "array"},
	                               {"items", obj ({{"start", kPos}, {"length", number ("Beats (1 = quarter note)")}, {"pitch", kPitch}, {"lyric", str ("The syllable sung on this note")}},
	                                              {"start", "length", "pitch"})}}},
	                    {"lyrics", str ("One syllable per note, in order: \"When the morn-ing comes\"")},
	                    {"language", oneOf ({"english", "japanese"}, "Language the lyrics are in (default english)")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return singMelody (a); }});

		t.push_back ({"set_instrument",
	              "Load the instrument of an instrument track",
	              "Load a VST instrument (name or \"Category/Name\" from list_plugins kind instrument) into an instrument "
	              "track, or null to remove it. Not an undo step in Cubase. Replacing or removing a loaded instrument throws "
	              "its settings away for good, so it is refused unless discard: true; the same instrument again keeps it.",
	              obj ({{"track", kTrack}, {"plugin", {{"type", {"string", "null"}}, {"description", "Instrument name, or null"}}}, {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "plugin"}),
	              {false, true, true},
	              [] (const json& a) {
		              return noteInstrumentLoad (checked (P::setInstrument (a)));
	              }});

	t.push_back ({"get_plugin_params",
	              "Read effect parameters",
	              "Parameters of the effect in an insert slot, or of the instrument of an instrument track (slot \"instrument\"): index, name, value as Cubase shows it (with unit, e.g. "
	              "\"150.0 ms\", \"On\", \"-6.0 dB\") and normalized 0..1. Optional name filter. automated: true marks a parameter "
	              "with an automation lane: while the track reads automation (automation_read) it moves by itself during playback.",
	              obj ({{"track", kTrack}, {"slot", kFxSlot}, {"filter", str ("Substring of the parameter name")}},
	                   {"track", "slot"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getPluginParams (a)); }});

	{
		json change = obj ({{"name", str ("Parameter name from get_plugin_params")},
		                    {"index", integer ("Parameter index (when names repeat)")},
		                    {"value", {{"type", {"string", "number"}}, {"description", "Value as text in the plug-in's units, e.g. \"300 ms\", 300, \"On\", \"-3 dB\""}}},
		                    {"normalized", number ("0..1")}});
		t.push_back ({"set_plugin_params",
		              "Set effect parameters",
		              "Set parameters of the effect in an insert slot or of an instrument (slot \"instrument\"), by name or index, either as a value in the plug-in's "
		              "own units (text, parsed by the plug-in) or normalized 0..1. Returns the resulting values. Not an undo "
		              "step in Cubase: the result's recovery holds the call that puts the old values back.",
		              obj ({{"track", kTrack}, {"slot", kFxSlot}, {"params", {{"type", "array"}, {"items", change}}}},
		                   {"track", "slot", "params"}),
		              {false, true, true},
		              [] (const json& a) { return checked (P::setPluginParams (a)); }});
	}

	t.push_back ({"capture_mix_setup",
	              "Save channel chains and sends as a mix setup",
	              "Capture the setup of selected channels as a versioned recipe, independent of this project's ids and of "
	              "any audio or MIDI: level, pan, output, insert plug-ins in slot order with bypass and every writable "
	              "parameter (value, unit, normalized, the plug-in's param_id), channel EQ, strip modules, sends "
	              "(destination by name, level, on, pre-fader) and side-chain state, plus what it depends on outside "
	              "itself (send destinations, outputs, side-chains) and its limits (hidden plug-in state is not in its "
	              "parameters). With 'name' it is saved locally (in the recipes folder, "
	              "overwrite: true to replace); without, it is returned. Reads only: nothing in the project changes.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 1}, {"maxItems", 32}, {"description", "Channels to capture"}}},
	                    {"name", str ("Save under this name (letters, digits, space, - and _)")},
	                    {"overwrite", boolean ("Replace a saved setup of the same name")},
	                    {"inline", boolean ("Also return the whole recipe when saving")}},
	                   {"tracks"}),
	              {false, false, true},
	              [] (const json& a) { return captureMixSetup (a); }});

	t.push_back ({"apply_mix_setup",
	              "Compare or apply a mix setup",
	              "Show what a mix setup (capture_mix_setup: a saved name or the recipe object) would change on other "
	              "channels, per explicit mapping [{from: a channel of the setup, to: a track here}]; with apply: true "
	              "run it. The plan, per channel and step: apply (with from -> to), same, skip (a missing plug-in, a "
	              "send whose FX channel or group does not exist here by name: a shared return is never created, "
	              "side-chains that depend on other tracks, instruments) or conflict (an occupied insert slot or strip "
	              "module, a send already going elsewhere: never silently replaced; replace_occupied with discard "
	              "replaces). include limits it to mixer, inserts, eq, strip, sends. The whole plan is resolved before "
	              "the first change (an unknown channel, an ambiguous or duplicate destination refuse the call). Applied "
	              "steps go through the setters with their own recovery and are verified by fresh reads; the answer "
	              "lists applied, verified, skipped and failed steps; a cancellation stops between steps and keeps the "
	              "applied ones in the recovery. Equal parameters are not proof of equal sound.",
	              obj ({{"recipe", {{"type", {"string", "object"}}, {"description", "A saved setup's name, or the recipe object"}}},
	                    {"mapping", {{"type", "array"}, {"items", obj ({{"from", str ("Channel key in the setup")}, {"to", kTrack}}, {"from", "to"})}}},
	                    {"include", {{"type", "array"}, {"items", oneOf ({"mixer", "inserts", "eq", "strip", "sends"}, "")}, {"description", "Default all"}}},
	                    {"replace_occupied", boolean ("Replace other plug-ins or modules in the same place (needs discard)")},
	                    {"discard", boolean ("Confirm that replaced plug-in settings are thrown away for good")},
	                    {"apply", boolean ("Run the plan (default: show it only)")}},
	                   {"recipe", "mapping"}),
	              {false, true, false},
	              [] (const json& a) { return applyMixSetup (a); }});

	t.push_back ({"get_channel_strip",
	              "Read a channel's EQ and dynamics",
	              "The channel strip of an audio, instrument or group track: the 4-band channel EQ (per band: on, type, "
	              "freq_hz, gain_db, q, inverted; bypass) and the strip modules by kind (gate, compressor, tools, "
	              "saturation, limiter) with the loaded module, the modules available for that slot, bypass, sidechain "
	              "(as get_inserts) and the module's parameters (as get_plugin_params; params: false leaves them out).",
	              obj ({{"track", kTrack}, {"params", boolean ("Include module parameters (default true)")}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getChannelStrip (a)); }});

	{
		json band = obj ({{"band", integer ("1 (low) .. 4 (high)")},
		                  {"on", boolean ("Band switched on")},
		                  {"type", str ("Filter type as get_channel_strip shows it for this band, e.g. \"Parametric II\", \"Low Shelf I\", \"High Pass II\"")},
		                  {"freq_hz", number ("20..20000")},
		                  {"gain_db", number ("-24..24")},
		                  {"q", number ("0.5..12")},
		                  {"inverted", boolean ("Inverted band (gain mirrored)")}},
		                 {"band"});
		t.push_back ({"set_channel_eq",
		              "Set the channel EQ",
		              "Set bands of a track's channel EQ; only the given fields change. A band is inaudible until on: true. "
		              "All values are checked before anything changes. bypass: true bypasses the whole EQ. Not an undo "
		              "step in Cubase: the result's recovery holds the call that puts the old values back. Returns the EQ.",
		              obj ({{"track", kTrack}, {"bands", {{"type", "array"}, {"items", band}}}, {"bypass", boolean ("Bypass the EQ")}},
		                   {"track"}),
		              {false, true, true},
		              [] (const json& a) { return checked (P::setChannelEq (a)); }});
	}
	{
		json change = obj ({{"name", str ("Parameter name from get_channel_strip")},
		                    {"index", integer ("Parameter index (when names repeat)")},
		                    {"value", {{"type", {"string", "number", "boolean"}}, {"description", "Value in the module's units, e.g. -20, \"10 ms\", \"On\""}}},
		                    {"normalized", number ("0..1")}});
		t.push_back ({"set_channel_strip",
		              "Gate, compressor, limiter ... of a channel",
		              "Load and set a channel-strip module of a track. module: a kind (gate, compressor, tools, saturation, "
		              "limiter) or a module name (\"Tube Compressor\" loads it in its slot). load: module name for the "
		              "kind's slot, or null to unload it. bypass: bypass the module, or all modules when no module is "
		              "given. params: [{name|index, value|normalized}] as set_plugin_params. Not an undo step in Cubase: the "
		              "result's recovery holds the call that puts the old values back. Replacing or unloading a loaded module "
		              "throws its settings away for good, so it is refused unless discard: true. Returns the module (with its "
		              "parameters or the changed ones).",
		              obj ({{"track", kTrack},
		                    {"module", str ("gate | compressor | tools | saturation | limiter, or a module name")},
		                    {"load", {{"type", {"string", "null"}}, {"description", "Module to load in that slot, or null to unload"}}},
		                    {"bypass", boolean ("Bypass the module (all modules without 'module')")},
		                    {"params", {{"type", "array"}, {"items", change}}},
		                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
		                   {"track"}),
		              {false, true, true},
		              [] (const json& a) { return checked (P::setChannelStrip (a)); }});
	}

	t.push_back ({"get_sends",
	              "Read a track's sends",
	              "Used sends of a track's channel: slot, destination (FX channel or group), on, volume_db, pre_fader.",
	              obj ({{"track", kTrack}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getSends (a)); }});

	t.push_back ({"set_send",
	              "Route and level a send",
	              "Set send 1-8 (1-4 in Cubase AI and LE) of a track: destination (name of an FX channel or group track, null to clear), volume_db, "
	              "on, pre_fader. Only the given fields change; new sends start switched off, so pass on: true. Not an undo "
	              "step in Cubase: the result's recovery holds the call that puts the old send back.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Send 1-8")},
	                    {"destination", {{"type", {"string", "null"}}, {"description", "FX channel or group track name"}}},
	                    {"volume_db", {{"type", {"number", "string"}}, {"description", "Send level in dB (at most +6)"}}},
	                    {"on", boolean ("Send active")},
	                    {"pre_fader", boolean ("Pre-fader send")}},
	                   {"track", "slot"}),
	              {false, true, true},
	              [] (const json& a) { return checked (P::setSend (a)); }});

	t.push_back ({"set_sidechain",
	              "Feed a plug-in's side-chain",
	              "Switch the side-chain input of an insert plug-in (slot) or of a channel-strip module (module: gate, "
	              "compressor ...) on or off, and choose the tracks that feed it, e.g. a kick that ducks a bass through "
	              "the bass's compressor. Each source feeds it through one of its sends (the one already going there, "
	              "else the first free one), switched on at level_db (default 0 dB); sends of tracks no longer listed are "
	              "cleared, and switching the side-chain off clears all sends that fed it. The source tracks still play "
	              "through their own output as before. Fails for plug-ins without "
	              "a side-chain input. get_inserts / get_channel_strip show the state (sidechain: active, input, sources). "
	              "Not an undo step in Cubase: the result's recovery holds the calls that restore the side-chain and the "
	              "sources' send levels.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Insert slot 1-16 of the plug-in")},
	                    {"module", str ("Channel-strip module instead of an insert: gate, compressor, ... or its name")},
	                    {"active", boolean ("Side-chain input on (default: on when sources are given)")},
	                    {"sources", {{"type", "array"}, {"items", kTrack}, {"description", "Tracks that feed the side-chain; [] = none"}}},
	                    {"level_db", number ("Send level of the sources in dB (default 0, at most +6)")},
	                    {"pre_fader", boolean ("Feed before the source's fader (the source's volume and mute do not change the side-chain level)")}},
	                   {"track"}),
	              {false, true, true},
	              [] (const json& a) {
		              if (a.contains ("slot") == a.contains ("module"))
			              throw std::runtime_error ("give either 'slot' (insert) or 'module' (channel strip)");
		              return checked (P::setSidechain (a));
	              }});

	// --- automation ------------------------------------------------------
	const json kTarget = obj ({{"kind", oneOf ({"volume", "pan", "mute", "send", "plugin"}, "What is automated")},
	                           {"slot", integer ("send: send 1-8; plugin: insert slot 1-16")},
	                           {"destination", str ("send: the FX channel or group it must go to (a different one is refused as stale)")},
	                           {"plugin", str ("plugin: the plug-in that must be in the slot (or, without slot, finds it)")},
	                           {"param", str ("plugin: parameter name (exact, or a unique part of it)")},
	                           {"index", integer ("plugin: parameter index from get_plugin_params")},
	                           {"param_id", integer ("plugin: the plug-in's own parameter id (stable across sessions)")}},
	                          {"kind"});
	t.push_back ({"list_automation_targets",
	              "What can be automated on a track",
	              "The automation targets of a track's channel, with identity, unit, range and current value: the volume, pan "
	              "and mute lanes (whether the lane exists, its points, writable), the routed sends (slot, destination) and "
	              "the parameters of its insert plug-ins (slot, plug-in, index, param_id, unit; 'filter' narrows them, "
	              "'limit' per plug-in, default 24). Each entry's 'target' can be passed to get_automation, "
	              "write_automation and automation_gesture. For sends and plug-in parameters 'lane' and 'points' say whether "
	              "Cubase has a lane; writable says whether write_automation can create and write it.",
	              obj ({{"track", kTrack}, {"filter", str ("Substring of plug-in parameter names")}, {"limit", integer ("Parameters per plug-in (default 24)")}},
	                   {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::automationTargets (a)); }});

	t.push_back ({"get_automation",
	              "Read automation",
	              "Automation points of a track's volume (dB), pan (-100..100) or mute (true/false), optionally in [from, to), "
	              "with unit and range, whether automation read is on, and without a lane the static value the channel "
	              "plays. 'target' (from list_automation_targets) instead of 'param' reads the existing lane of a send "
	              "level (dB) or plug-in parameter (the plug-in's own text, e.g. \"On\", \"-3.0 dB\"), checked first "
	              "(stale, ambiguous).",
	              obj ({{"track", kTrack}, {"param", oneOf ({"volume", "pan", "mute"}, "default volume")}, {"target", kTarget}, {"from", kPos}, {"to", kPos}},
	                   {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getAutomation (a, timeMap ())); }});

	{
		json point = obj ({{"pos", kPos},
		                   {"start", number ("Beats after 'start'")},
		                   {"value", {{"type", {"number", "string", "boolean"}}, {"description", "volume: dB (\"-inf\"), pan: -100..100, mute: true/false"}}},
		                   {"normalized", number ("Instead of value: the lane's own value 0..1 (as get_automation reports it)")}});
		json ramp = obj ({{"pos", kPos},
		                  {"start", number ("Beats after 'start'")},
		                  {"length", number ("Beats (default 4)")},
		                  {"from_value", {{"type", {"number", "string"}}}},
		                  {"to_value", {{"type", {"number", "string"}}}},
		                  {"resolution", number ("Beats between points (default 0.25)")},
		                  {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "default linear")}},
		                 {"from_value", "to_value"});
		t.push_back ({"write_automation",
		              "Write automation",
		              "Write automation points and ramps (fades, swells, pan sweeps, filter sweeps) for a track's volume, pan or "
		              "mute, or with 'target' (from list_automation_targets) a send level (dB) or an insert plug-in parameter "
		              "('value' as the plug-in shows it, e.g. \"2.5 kHz\", \"On\", or 'normalized' 0..1), in one undo step. Positions: 'pos', or 'start' beats after the top-level 'start'. mode 'replace' first removes "
		              "the existing points between the first and last written point, or in [from, to) (from alone: to the "
		              "end); with keep_outside (default) guard points hold the old curve at the edges, so the curve outside "
		              "the range stays exactly as it was, also where it was moving. replace with from and to and no points "
		              "clears that range. dry_run: the preview (points removed and added, guards, read state), nothing "
		              "changes. On an empty lane the channel's current value is anchored at the project start, so the shape "
		              "only takes effect from its first point. Switches the track's automation read (R) on so playback "
		              "and export follow it (read: false switches it off). The lane is read back afterwards (verified). A "
		              "lane the call creates has no undo step of its own: reverting the call removes it again once it is "
		              "empty. A send or plug-in target is checked first (stale, ambiguous, read-only parameters are refused).",
		              obj ({{"track", kTrack},
		                    {"param", oneOf ({"volume", "pan", "mute"}, "default volume")},
		                    {"target", kTarget},
		                    {"start", kPos},
		                    {"mode", oneOf ({"add", "replace"}, "default add")},
		                    {"from", kPos},
		                    {"to", kPos},
		                    {"keep_outside", boolean ("replace: keep the curve outside the range exactly (guard points at the edges); default true")},
		                    {"points", {{"type", "array"}, {"items", point}}},
		                    {"ramps", {{"type", "array"}, {"items", ramp}}},
		                    {"read", boolean ("Track automation read (R): on by default")},
		                    {"dry_run", boolean ("Only preview the points that would be removed and added")},
		                    {"remove_lane", boolean ("Remove the parameter's whole lane with its points (one undo step), as "
		                                             "Cubase's Remove Parameter does; no points or ramps with it")}},
		                   {"track"}),
		              {false, true, false},
		              [] (const json& a) { return checked (P::writeAutomation (a, timeMap ())); }});
	}

	t.push_back ({"automation_gesture",
	              "Delay throw, reverb swell, filter rise",
	              "A production gesture over a musical range, as editable automation on top of the curve that is already "
	              "there: throw (a send into a delay opens for the selected word or event and closes right after it, so "
	              "only its echoes ring on), swell (a reverb send rises over the range and drops back), rise / fall (a "
	              "filter cutoff ramps to 'level' and returns to the existing curve at 'to' or 'hold_until', e.g. at the "
	              "drop), dip (the track's volume down by 'amount' dB for a passage, with short ramps). Range: from/to "
	              "(bars, \"bar.beat.sixteenth.tick\", markers), 'section', or 'event' (a part or audio event id, e.g. "
	              "the selected word from get_selection); positions follow tempo changes. Without 'target' the plausible "
	              "one is found (the send into a delay or reverb, a filter cutoff); several plausible targets or none are "
	              "an error that lists them. The answer is a preview: the points with values as the target shows them "
	              "(guards keep the curve outside), what it replaces, the value right after the end, and a listening "
	              "range with pre-roll and tail. apply: true writes it in one undo step and reads the value after the end "
	              "back. A send gesture also names the return channel's volume as an alternative (which affects every track "
	              "sending there).",
	              obj ({{"track", kTrack},
	                    {"gesture", oneOf ({"throw", "swell", "rise", "fall", "dip"}, "The gesture")},
	                    {"target", kTarget},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name as the range")},
	                    {"event", str ("A part or audio event id (prt_...) as the range, e.g. a selected word")},
	                    {"level", {{"type", {"number", "string"}}, {"description", "The value at the gesture's peak: dB for volume and sends, -100..100 for pan, 0..1 for a plug-in parameter"}}},
	                    {"amount", number ("Instead of level: an offset from the existing curve (dB for volume and sends)")},
	                    {"hold_until", kPos},
	                    {"attack", number ("Beats to open (default: throw 1/32, dip 1/8)")},
	                    {"release", number ("Beats to close after the range (default: throw 1/16, swell 1/8, rise/fall one tick)")},
	                    {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "Ramp shape (default per gesture)")},
	                    {"resolution", number ("Beats between ramp points (default 0.25)")},
	                    {"pre_roll_bars", number ("Bars of pre-roll in the listening range (default 2)")},
	                    {"tail_bars", number ("Bars after the gesture in the listening range (default 2)")},
	                    {"apply", boolean ("Write it (one undo step); default: preview only")}},
	                   {"track", "gesture"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::automationGesture (a, timeMap ())); }});

	// --- markers -------------------------------------------------------
	t.push_back ({"get_markers",
	              "List markers and sections",
	              "Markers of the project, sorted by position: position markers (a point) and cycle markers (a range, used as "
	              "song sections such as Verse or Chorus). Their names work as positions elsewhere (\"marker:Chorus\", "
	              "\"marker:Chorus@end\") and cycle markers as 'section' in tools with from/to.",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) { return checked (P::getMarkers (timeMap ())); }});

	{
		json add = obj ({{"name", str ("Marker name, e.g. \"Chorus 1\"")}, {"pos", kPos}, {"end", kPos}}, {"pos"});
		json upd = obj ({{"id", str ("Marker id from get_markers")}, {"name", str ("New name")}, {"pos", kPos}, {"end", kPos}}, {"id"});
		t.push_back ({"write_markers",
		              "Add, change or delete markers",
		              "Add markers (with 'end': a cycle marker = section), move/rename/resize existing ones by id, or delete "
		              "them, in one undo step. Moving a cycle marker without 'end' keeps its length. Creates the marker track "
		              "(own undo step) when the project has none.",
		              obj ({{"add", {{"type", "array"}, {"items", add}}},
		                    {"update", {{"type", "array"}, {"items", upd}}},
		                    {"delete", {{"type", "array"}, {"items", str ("Marker id")}}}}),
		              {false, true, false},
		              [] (const json& a) { return checked (P::writeMarkers (a, timeMap ())); }});
	}

	t.push_back ({"edit_time",
	              "Insert, delete or clear time",
	              "Arrange sections across all tracks in one undo step. insert: insert empty time in [from, to) and move "
	              "everything after it back. delete: cut [from, to) out and close the gap. clear: remove the content of "
	              "[from, to) and keep the gap; parts crossing the borders are split.",
	              obj ({{"action", oneOf ({"insert", "delete", "clear"}, "What to do")}, {"from", kPos}, {"to", kPos}},
	                   {"action", "from", "to"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::editTime (a, timeMap ())); }});

	t.push_back ({"edit_arrangement",
	              "Move, copy, split or delete parts and audio events",
	              "Edit parts and audio events as a whole (ids from project_overview). move: the first to 'to', several ids "
	              "keep their distances. delete. copy: copies at 'to' (distances kept). With 'track', move and copy put them on "
	              "that track (MIDI parts on a MIDI or instrument track, audio events on an audio track; without 'to' at the "
	              "same time): the sound is then that track's, and 'overlaps' names what was there already. Parts moved to "
	              "another track get new ids. duplicate: 'times' copies back to "
	              "back right after the given block. split: at 'at'; notes that start before 'at' stay in the left part. "
	              "Audio events are split where the sound continues (clip offset follows) and keep volume and fades. The "
	              "result names the new ids and undo_steps for undo (MIDI splits take 2).",
	              obj ({{"op", oneOf ({"move", "copy", "duplicate", "split", "delete"}, "What to do")},
	                    {"ids", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Part / audio event ids"}}},
	                    {"to", kPos},
	                    {"track", {{"type", {"string", "integer"}}, {"description", "move, copy: the track to put them on (id, index or name)"}}},
	                    {"at", kPos},
	                    {"times", integer ("duplicate: number of copies (default 1)")}},
	                   {"op", "ids"}),
	              {false, true, false},
	              [] (const json& a) { return editArrangement (a); }});

	t.push_back ({"set_tempo",
	              "Set the tempo of the song or a section",
	              "Tempo in bpm (30..300) from 'at' (default: song start) to 'until' (default: song end). Tempo changes "
	              "inside the range are removed; with 'until' the tempo that was there before resumes. Bars keep their "
	              "positions (notes and parts move in time with the tempo, audio events keep their bar). With ramp: true "
	              "the tempo changes gradually from the tempo change before 'at' to bpm at 'at' (an accelerando or "
	              "ritardando; linear over the beats, as Cubase plays it). One undo step. The result shows the tempo list.",
	              obj ({{"bpm", number ("Tempo in beats per minute")}, {"at", kPos}, {"until", kPos},
	                    {"ramp", boolean ("Reach bpm gradually from the tempo change before 'at' (default false: a jump)")}},
	                   {"bpm"}),
	              {false, true, false},
	              [] (const json& a) { return withTimeline (checked (P::setTempo (a, timeMap ()))); }});

	t.push_back ({"set_time_signature",
	              "Set or remove a time signature change",
	              "Time signature from the bar 'at' (default 1) on, until the next change: numerator and denominator "
	              "(e.g. 3 and 4 for 3/4). remove: true deletes the change at that bar. Bars after it are renumbered; "
	              "events keep their time. One undo step. The result shows the time signature list.",
	              obj ({{"at", kPos},
	                    {"numerator", integer ("Beats per bar, 1..32")},
	                    {"denominator", integer ("Note value of a beat: 1, 2, 4, 8, 16 or 32")},
	                    {"remove", boolean ("Remove the time signature change at 'at'")}}),
	              {false, true, false},
	              [] (const json& a) { return withTimeline (checked (P::setTimeSignature (a, timeMap ()))); }});

	t.push_back ({"update_events",
	              "Rename, trim, mute, volume, fades, pitch and time stretch of parts and audio events",
	              "Change parts and audio events (ids from project_overview, which also shows these values): name; start and "
	              "end trim them (audio events: start and end, the audio stays where it is in the project, so a later "
	              "start cuts the beginning off and an earlier one brings back audio cut before; MIDI parts: end); muted "
	              "(parts and audio events); volume_db (-inf..+6 dB, null = silent), fade_in and fade_out (audio "
	              "events; length in beats, or seconds as \"1.5s\", 0 removes the fade); transpose (semitones, -48..48) and "
	              "fine_tune (cents, -100..100) of audio events, as in the info line: real-time pitch shift, the length "
	              "stays (an omitted one of the two keeps its value); stretch (audio events: realtime time stretch "
	              "factor relative to the original audio, 0.1..10, 1 = original speed, 2 = twice as long, pitch unchanged; "
	              "the event's length, clip offset and fades scale with it, as with Cubase's 'Sizing applies time "
	              "stretch'). All changes are one undo step.",
	              obj ({{"changes",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"id", str ("Part / audio event id")},
	                             {"start", kPos},
	                             {"end", kPos},
	                             {"muted", boolean ("Mute or unmute")},
	                             {"volume_db", {{"type", {"number", "null"}}, {"description", "Event volume in dB (0 = unchanged level)"}}},
	                             {"fade_in", {{"type", {"number", "string"}}, {"description", "Fade-in length: beats, or \"1.5s\""}}},
	                             {"fade_out", {{"type", {"number", "string"}}, {"description", "Fade-out length: beats, or \"1.5s\""}}},
	                             {"transpose", integer ("Audio event pitch in semitones (-48..48, 0 = original)")},
	                             {"name", str ("New name of the part / audio event")},
	                             {"fine_tune", integer ("Audio event fine tuning in cents (-100..100)")},
	                             {"stretch", {{"type", "number"}, {"description", "Audio event time stretch factor (0.1..10, 1 = original speed)"}}}},
	                            {"id"})}}}},
	                   {"changes"}),
	              {false, true, false},
	              [] (const json& a) { return checked (P::updateEvents (a.value ("changes", json::array ()), timeMap ())); }});

	t.push_back ({"import_audio",
	              "Import audio files",
	              "Create a new audio track with audio files (WAV/AIFF) placed at project positions. The result's recovery "
	              "says how to take it back.",
	              obj ({{"track_name", str ("Name of the new audio track")},
	                    {"files",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"path", str ("Absolute path of a WAV or AIFF file")},
	                             {"pos", kPos},
	                             {"name", str ("Event name asked for; Cubase may name the event after its file (the result's track.events says the names it has)")}},
	                            {"path"})}}}},
	                   {"files"}),
	              {false, false, false},
	              [] (const json& a) {
		              auto tm = timeMap ();
		              int channels = 1;
		              json clips = json::array (), rates = json::array ();
		              auto rate = P::projectBrief ().value ("sample_rate", json ());
		              for (auto& f : a.value ("files", json::array ()))
		              {
			              std::string path = f.value ("path", "");
			              int count = 0;
			              FILE* file = fopen (path.c_str (), "rb");
			              double len = AudioImport::seconds (file, count);
			              if (file)
				              fclose (file);
			              if (count > 2)
				              throw std::runtime_error ("import_audio supports mono and stereo only: " + path);
			              channels = std::max (channels, count);
			              if (len <= 0 || count < 1)
				              throw std::runtime_error ("not a readable WAV/AIFF file: " + path);
			              const auto sourceRate = Audio::fileRate (path);
			              rates.push_back ({{"sample_rate", sourceRate}, {"matches_project", rate.is_number () ? json (sourceRate == rate) : json (nullptr)}});
			              json c = {{"type", "Audio"},
			                        {"file_path", path},
			                        {"start_time", f.contains ("pos") ? tm.parsePosition (f["pos"]) : 0.0},
			                        {"length", len}};
			              if (f.contains ("name"))
				              c["name"] = f["name"];
			              clips.push_back (c);
		              }
		              if (clips.empty ())
			              throw std::runtime_error ("import_audio requires at least one file");
		              std::set<std::string> existing;
		              auto before = runDirect ("project_overview", json::object ());
		              for (const auto& tr : before.at ("tracks"))
			              existing.insert (tr.at ("id").get<std::string> ());
		              json track = {{"type", "Audio"}, {"clips", clips}};
		              if (a.contains ("track_name"))
			              track["name"] = a["track_name"];
		              auto r = cubase ({{"command", "CreateTracks"}, {"tracks", json::array ({track})}});
		              json out = {{"created", r.value ("tracks", json::array ())}, {"project_sample_rate", rate}, {"source_rates", rates}};
		              // Identify by ID difference. An insertion can be in the middle of the project.
		              json ov = runDirect ("project_overview", json::object ());
		              const json* added = nullptr;
		              for (const auto& tr : ov.at ("tracks"))
			              if (tr.value ("type", "") == "audio" && !existing.count (tr.at ("id").get<std::string> ()))
			              {
				              if (added)
					              throw std::runtime_error ("multiple new audio tracks after import; check the project");
				              added = &tr;
			              }
		              if (!added)
			              throw std::runtime_error ("could not identify the imported audio track; check the project");
		              out["format"] = checked (P::configureImportedAudio (added->at ("id"), channels));
		              {
			              const json& nt = *added;
			              json evs = json::array ();
			              for (auto& pt : nt.value ("parts", json::array ()))
					              evs.push_back ({{"id", pt.value ("id", "")}, {"name", pt.value ("name", "")}, {"start", pt.value ("start", json ())}});
				              out["track"] = {{"id", nt.value ("id", "")}, {"name", nt.value ("name", "")}, {"events", evs}};
				              bool renamedByFile = false;
				              for (size_t i = 0; i < clips.size () && i < evs.size (); ++i)
					              if (clips[i].contains ("name") && clips[i]["name"] != evs[i]["name"])
						              renamedByFile = true;
				              if (renamedByFile)
					              out["name_note"] = "Cubase named the events after their files; rename one with update_events (id, name)";
		              }
		              return out;
	              }});

	t.push_back ({"import_midi",
	              "Import a MIDI file",
	              "Read a Standard MIDI File (.mid, format 0 or 1) and write its notes, controllers, pitch bend, aftertouch and "
	              "program changes into the project, with the file's start at 'pos'. Each track of the file becomes a new track "
	              "with its name (a format 0 file: one per channel), or everything goes into one new part on the existing "
	              "'track'. The music is placed by beats, so it follows the project's tempo; tempo: true also writes the file's "
	              "tempo and time signatures into the project from 'pos' on (its last values stay in effect up to the project's "
	              "next change). New instrument tracks have no sound yet: load_preset gives them one. Lyric events (FF 05) at note starts become English syllables with hyphen joins. Unmatched, ambiguous or unsupported events are counted in lyrics_left_out. SysEx and markers "
	              "are left out. dry_run: what the file holds (tracks, channels, ranges, tempo), nothing is changed. A few undo "
	              "steps, whatever the size of the file; the result's recovery says how many.",
	              obj ({{"path", str ("Absolute path of the .mid file")},
	                    {"pos", kPos},
	                    {"file_tracks", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "Only these tracks of the file, numbered as dry_run lists them (default: all)"}}},
	                    {"track", kTrack},
	                    {"type", oneOf ({"instrument", "midi"}, "Kind of the new tracks (default instrument); not together with 'track'")},
	                    {"controllers", boolean ("false: only the notes (default true)")},
	                    {"lyrics", boolean ("Import lyric meta events (default true)")},
	                    {"tempo", boolean ("Also write the file's tempo and time signatures (default false)")},
	                    {"dry_run", boolean ("Only read the file and say what is in it")}},
	                   {"path"}),
	              {false, false, false},
	              [] (const json& a) { return importMidi (a); }});

	t.push_back ({"export_midi",
	              "Export a MIDI file",
	              "Write notes, UTF-8 lyric meta events, controllers, pitch bend, aftertouch and program changes of MIDI and instrument tracks into a "
	              "Standard MIDI File (.mid, format 1): one track each with its name, plus the project's tempo and time "
	              "signatures. For another program, a notation editor or a musician. Muted parts and notes are left out; track "
	              "mutes, sounds and the mixer do not matter. from / to: only this passage, which then starts the file. Never "
	              "replaces a file. dry_run: what would be written. The project is not changed.",
	              obj ({{"path", str ("File name (it goes into the project folder) or absolute path; .mid is added when missing")},
	                    {"tracks", {{"type", "array"}, {"items", {{"type", {"string", "integer"}}}}, {"description", "Only these tracks: ids, names or indexes (default: all with MIDI parts)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"controllers", boolean ("false: only the notes (default true)")},
	                    {"dry_run", boolean ("Only say what would be written where")}},
	                   {"path"}),
	              {false, false, false},
	              [] (const json& a) { return exportMidi (a); }});

	t.push_back ({"save_project",
	              "Save the project or a copy",
	              "Save the open project as File > Save does, or write a copy of it. Only when the user asks for it or agreed to "
	              "it: a save replaces the earlier state in the project's file, and undo does not bring that back. copy: true "
	              "writes the project as it is now into a new file next to it (\"Song copy.cpr\", or the name in 'path') and leaves "
	              "the project's own file and its unsaved changes alone: a way back before bigger changes. A project that was "
	              "never saved needs 'path': a file name (it goes into the project folder) or an absolute path; it is open under "
	              "that name then. Never replaces any other file. dry_run: where the project is saved, whether it has unsaved "
	              "changes, and what the call would do.",
	              obj ({{"path", str ("File name or absolute path of the .cpr file, for the first save or a copy")},
	                    {"copy", boolean ("Write a copy next to the project instead of saving it")},
	                    {"dry_run", boolean ("Only say what would be saved where")}}),
	              {false, true, false},
	              [] (const json& a) { return saveProjectTool (a); }});

	t.push_back ({"undo",
	              "Undo or redo",
	              "Undo the last edit steps in Cubase (or redo them with redo: true), e.g. to go back after listening.",
	              obj ({{"steps", integer ("Number of steps, 1..50, default 1")}, {"redo", boolean ("Redo instead of undo")}}),
	              {false, true, false},
	              [] (const json& a) {
		              int steps = (int)num (a.value ("steps", json (1)), 1);
		              if (steps < 1 || steps > 50) // never a silent clamp: 0 must not undo a step
			              throw std::runtime_error ("steps must be 1..50");
		              bool redo = a.value ("redo", false);
		              int done = 0;
		              for (; done < steps; ++done)
			              if (!Introspect::command ("Edit", redo ? "Redo" : "Undo", false).value ("executed", false))
				              break;
		              if (!done)
			              throw std::runtime_error (redo ? "nothing to redo" : "nothing to undo");
		              return json {{redo ? "redone" : "undone", done}};
	              }});

	// --- listening -----------------------------------------------------
	t.push_back ({"export_mix",
	              "Render audio to listen",
	              "Render the project mix of [from, to) (default: between the locators) to an audio file and return its path, "
	              "so the result can be listened to. Reports project, host and file rates and converts to the known project rate if the host differs. The file is kept in the local render cache (the newest 50 "
	              "renders), not in the project folder. With 'tracks' only those tracks are rendered (a stem). With "
	              "arranger_chain (a chain name, or \"\" for the active one) it renders the chain as it plays: its sections "
	              "in order with their repeats (from and to are left out; a timeline says which section is where).",
	              obj ({{"from", kPos}, {"to", kPos}, {"tracks", kTracks}, {"format", oneOf ({"wav", "aiff"}, "default wav")},
	                    {"arranger_chain", str ("Render this arranger chain as it plays (\"\": the active chain)")}}),
	              {false, false, false},
	              [] (const json& a) {
		              if (a.contains ("arranger_chain"))
			              return renderArrangerChain (a);
		              json args = a;
		              args["_match_project_rate"] = true;
		              auto r = renderMix (args, timeMap (), a.value ("format", "wav"));
		              json out = {{"file", r.file}, {"revision", r.revision}, {"format", r.format}, {"length_s", std::round ((r.to - r.from) * 1000.0) / 1000.0},
		                          {"project_sample_rate", r.projectRate ? json (r.projectRate) : json (nullptr)}, {"host_sample_rate", r.hostRate},
		                          {"sample_rate", r.exportRate}, {"resampled", r.hostRate != r.exportRate},
		                          {"host_sample_format", r.hostSampleFormat}, {"sample_format", Audio::fileFormat (r.file).sampleFormat}};
		              if (!r.tracks.is_null ())
			              out["tracks"] = r.tracks;
		              if (r.waitedForVoiceMs > 0)
			              out["waited_for_voice_s"] = std::round (r.waitedForVoiceMs / 100.0) / 10.0;
		              if (gSang && a.contains ("tracks") && Audio::analyze (Audio::read (r.file)).value ("silent", false))
		              {
			              out["silent"] = true;
			              hintIfLoading (out);
		              }
		              return out;
	              }});

	t.push_back ({"analyze_audio",
	              "Measure how it sounds",
	              "Measure a rendered section so changes can be judged by numbers: loudness (integrated LUFS, short-term and "
	              "momentary maximum, loudness range), peak and true peak, RMS, crest factor, clipping, stereo correlation, "
	              "width and RMS per channel, level per frequency band (sub, bass, low_mid, mid, high_mid, presence, brilliance) and a loudness "
	              "timeline per bar, plus plain-language notes (silence, clipping, phase problems). Without 'file' it first "
	              "renders [from, to) of the mix (default: between the locators), like export_mix; with 'tracks' only those tracks. With 'compare_to' (an "
	              "earlier render of the same range) it adds the changes: loudness, peaks, bands, stereo, per-bar change_lu, "
	              "and difference_db, the level of what changed relative to the earlier render (identical: true if nothing "
	              "did). Typical loop: analyze_audio -> edit -> analyze_audio with compare_to = the previous file. With 'baseline' (from "
	              "measure_render_variation) each metric is judged against the normal variation of unchanged renders.",
	              obj ({{"file", str ("Audio file to measure (WAV or AIFF). Default: render the mix of [from, to) now")},
	                    {"revision", str ("With file: require this exact revision from export_mix or analyze_audio. Measures that recording, independent of later project edits.")},
	                    {"windows", {{"type", "array"}, {"minItems", 1}, {"maxItems", 32},
	                                 {"description", "Measure up to 32 intervals on one shared recording, in seconds from its start. Each has independent loudness gating. Total window length at most twice the recording."},
	                                 {"items", obj ({{"from_s", number ("Start inclusive")}, {"to_s", number ("End exclusive")}}, {"from_s", "to_s"})}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks},
	                    {"compare_to", str ("Earlier render (file path) to compare with, e.g. the 'file' of a previous analyze_audio")},
	                    {"baseline", str ("A measure_render_variation baseline of the same range and tracks: classifies each metric as within the normal "
	                                      "render variation, larger, or insufficient evidence")},
	                    {"timeline", oneOf ({"bars", "even", "none"}, "Loudness timeline per bar (default when the project range is known), in even pieces, or none")}}),
	              {false, false, false},
	              [] (const json& a) {
		              json out;
		              std::vector<Audio::Segment> segs;
		              std::string mode = a.value ("timeline", "");
		              std::optional<double> projectFrom; // project position of the file start, when known
		              std::optional<Listening::BaselineKey> key; // what the render heard, for 'baseline'
		              if (a.contains ("revision") && (!a.contains ("file") || !a["revision"].is_string () || a["revision"] == ""))
		                  throw std::runtime_error ("revision requires file and a nonempty revision");
		              if (a.contains ("file") && a.contains ("tracks"))
		                  throw std::runtime_error ("tracks cannot change an existing file");
		              std::vector<std::pair<double, double>> windows;
		              if (a.contains ("windows"))
		              {
		                  const auto& list = a["windows"];
		                  if (!list.is_array () || list.empty () || list.size () > 32)
		                      throw std::runtime_error ("windows: expected 1 to 32 intervals");
		                  for (const auto& w : list)
		                  {
		                      if (!w.is_object () || w.size () != 2 || !w.contains ("from_s") || !w.contains ("to_s") ||
		                          !w["from_s"].is_number () || !w["to_s"].is_number ())
		                          throw std::runtime_error ("windows: expected numeric from_s and to_s");
		                      double start = w["from_s"], end = w["to_s"];
		                      if (!(start >= 0 && end > start)) throw std::runtime_error ("windows: require 0 <= from_s < to_s");
		                      windows.emplace_back (start, end);
		                  }
		              }
		              Audio::Buffer buf;
		              if (a.contains ("file"))
		              {
			              std::string path = a["file"].get<std::string> ();
			              if (a.contains ("to") || a.contains ("section"))
				              throw std::runtime_error ("with 'file' the whole file is measured: 'from' only says where it starts in the project "
				                                        "(for bar labels); 'to'/'section' would be ignored. To measure a stretch of a "
				                                        "file, cut it (listen.py ab FILE FILE --from S --to S --no-match) or render that "
				                                        "range of the project");
			              if (a.contains ("revision") && fileRevision (path) != a["revision"])
		                  throw std::runtime_error ("file revision mismatch before analysis");
		              buf = Audio::read (path);
		              if (a.contains ("revision"))
		              {
		                  if (fileRevision (path) != a["revision"]) throw std::runtime_error ("file revision changed during analysis");
		                  out["revision"] = a["revision"];
		              }
		              out["file"] = path;
			              if (a.contains ("baseline"))
				              key = keyOfFile (path);
			              if (a.contains ("from") && mode != "none")
			              { // 'from' = project position of the file start, for bar labels
				              auto tm = timeMap ();
				              double f = tm.parsePosition (a["from"]);
				              projectFrom = f;
				              if (mode != "even")
					              segs = barSegments (tm, f, f + buf.seconds ());
			              }
			              else if (mode != "none" && mode != "even")
			              { // a linear render of this server knows where it starts in the project
				              json m = renderMeta (path);
				              if (m.is_object () && m["from_s"].is_number () && !m.contains ("chain_bars"))
				              {
					              auto tm = timeMap ();
					              projectFrom = m["from_s"].get<double> ();
					              segs = barSegments (tm, *projectFrom, *projectFrom + buf.seconds ());
				              }
				              else if (mode == "bars")
					              out["timeline_note"] = "the bars of this file are not known (not a linear render of this server): give "
					                                     "'from' (the project position of its start) for a timeline per bar; this one is "
					                                     "in even pieces";
			              }
		              }
		              else
		              {
			              auto tm = timeMap ();
			              auto r = renderMix (a, tm, "wav");
			              buf = Audio::read (r.file);
			              out["file"] = r.file;
			              out["revision"] = r.revision;
			              if (!r.tracks.is_null ())
				              out["tracks"] = r.tracks;
			              if (a.contains ("baseline"))
				              key = stateKey (tm, r.from, r.to, r.tracks);
			              out["from"] = tm.format (r.from);
			              out["to"] = tm.format (r.to);
			              projectFrom = r.from;
			              if (mode != "even" && mode != "none")
				              segs = barSegments (tm, r.from, r.from + buf.seconds ());
		              }
		              if (segs.empty () && mode != "none")
		              {
			              segs = Audio::evenSegments (buf.seconds ());
			              if (projectFrom)
			              { // labelled with project positions, like everything else in the answer
				              auto tm = timeMap ();
				              for (auto& sg : segs)
					              sg.label = tm.format (*projectFrom + sg.from);
			              }
		              }
		              double total = 0;
		              for (auto [start, end] : windows)
		              {
		                  total += end - start;
		                  if (end > buf.seconds () || total > 2 * buf.seconds () + 1e-9 ||
		                      std::llround (end * buf.sampleRate) <= std::llround (start * buf.sampleRate))
		                      throw std::runtime_error ("windows: outside recording, empty at sample rate or excessive total duration");
		              }
		              for (auto [start, end] : windows)
		              {
		                  throwIfCancelled ();
		                  auto frameTime = [&] (double t) { return (std::llround (t * buf.sampleRate) + 0.25) / buf.sampleRate; };
		                  auto part = Audio::slice (buf, frameTime (start), frameTime (end));
		                  auto metrics = Audio::analyze (part);
		                  metrics["from_s"] = start;
		                  metrics["to_s"] = end;
		                  metrics["frames"] = part.frames ();
		                  out["windows"].push_back (std::move (metrics));
		              }
		              json res = Audio::analyze (buf, segs);
		              if (a.contains ("compare_to"))
		              {
			              std::string base = a["compare_to"].get<std::string> ();
			              auto before = Audio::read (base);
			              json baseRes = Audio::analyze (before);
			              json cmp = Audio::compare (before, baseRes, buf, res, segs);
			              cmp["compared_to"] = base;
			              res["compare"] = cmp;
		              }
		              if (a.contains ("baseline") && !a["baseline"].is_null ())
		              {
			              if (!a["baseline"].is_string ())
				              throw std::runtime_error ("baseline: the id measure_render_variation returned (a string)");
			              res["variation"] = judgeAgainst (a["baseline"].get<std::string> (), res, key);
		              }
		              out.update (res);
		              if (res.value ("silent", false))
			              hintIfLoading (out);
		              return out;
	              }});

	t.push_back ({"preview_audio",
	              "Show or play part of a render",
	              "An existing render (the 'file' of export_mix, analyze_audio, compare_tracks; nothing is rendered) as a short "
	              "audio excerpt (WAV, at most 30 s), a waveform or a spectrogram (PNG, at most 600 s) for clients that can "
	              "show images or play audio. The range is offset_s / length_s in seconds of the render, or from_bar / to_bar "
	              "when the render's bar lines are known. media: true attaches it as an MCP image or audio content block, which "
	              "then enters the chat context, and saves an audio excerpt as media.file, for clients that hear only files they open; without it only the text answer comes back: scope (mix or tracks), range, bar "
	              "lines, sample rate, loudness, peaks, loudest band and onsets of the excerpt, which every client can read. "
	              "revision pins the exact render (a replaced file is refused). Only renders of the open project.",
	              obj ({{"file", str ("A render from export_mix, analyze_audio or compare_tracks (in the local render cache)")},
	                    {"revision", str ("The render's revision (from export_mix): refuse if the file was replaced since")},
	                    {"kind", oneOf ({"audio", "waveform", "spectrogram"}, "default waveform")},
	                    {"offset_s", number ("Start in seconds from the start of the render (default 0)")},
	                    {"length_s", number ("Length in seconds (default: 10 s of audio, the whole render up to 600 s for images)")},
	                    {"from_bar", integer ("First bar (instead of offset_s), when the render's bars are known")},
	                    {"to_bar", integer ("Bar the excerpt ends at (exclusive)")},
	                    {"reference", str ("Instead of file: a reference recording the musician selected for the open project in the "
	                                       "companion (Settings > References), as its reference_id; offset_s / length_s in its own seconds, never bars")},
	                    {"audition", str ("Instead of file: an audition from audition_takes; with take, plays that take as the musician hears it "
	                                      "(the render pinned at prepare, at its matched level). While blind nothing names its source")},
	                    {"take", {{"description", "With audition: the take heard, a number (1 ...) or letter (A ...)"}}},
	                    {"segment", integer ("Arranger chain render: the timeline number of one piece (e.g. the second A of A-B-A); offset_s "
	                                         "and from_bar / to_bar then count inside it")},
	                    {"media", boolean ("Attach the media as an MCP content block (opt-in: it enters the chat context). Default false: text only")},
	                    {"result_mode", oneOf ({"mixed", "content_only"},
	                                           "How a media answer is sent. mixed (default): text, the media block and structuredContent. "
	                                           "content_only: compact text and the media block, no structuredContent, for a client that "
	                                           "keeps only one of the two and would drop the media. Needs media: true")},
	                    {"mono", boolean ("Audio: fold the channels to mono (half the size)")},
	                    {"width", integer ("Image width in pixels, 64 to 2000 (default 1000)")},
	                    {"height", integer ("Image height in pixels, 32 to 800 (default 240 waveform, 256 spectrogram)")}},
	                   {}),
	              {true, false, true},
	              [] (const json& a) { return previewAudio (a); }});

	t.push_back ({"measure_render_variation",
	              "Measure normal render variation",
	              "How much unchanged renders of one passage differ, before a small difference is taken for an edit's effect. "
	              "Renders [from, to) (default between the locators; 'tracks' for stems) 'renders' times (the budget, 2 to 8, "
	              "nothing extra by default; progress per pass, cancellable) and reports, per metric (loudness, true peak, RMS, "
	              "crest, loudness range, stereo, every band, centroid), the raw values of each pass, min, max and spread, the "
	              "metrics that could not be measured, and whether the passes were sample-identical (a failing null test is "
	              "normal for sounds with random modulation). Or 'files': 2 to 16 existing renders of the same passage, nothing "
	              "rendered. Returns a baseline for analyze_audio, watch_sound and tune_to_target, kept across restarts (the "
	              "newest 20) with its project, range, tracks, plug-in routing and project state. A hand edit during the passes "
	              "invalidates it; later another project, range, tracks or plug-in routing make it inapplicable, and every "
	              "result that ignores a stored baseline says why. list: true shows the stored baselines and whether each "
	              "applies now. Changes nothing.",
	              obj ({{"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks},
	                    {"vocal", boolean ("Compare musical consistency of isolated monophonic takes. Automatic for a single Omnivocal track")},
	                    {"renders", integer ("Number of renders, 2 to 8 (3 or more give a usable spread). Required unless 'files'")},
	                    {"files", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "2 to 16 existing renders of the same unchanged passage"}}},
	                    {"list", boolean ("List the stored baselines (newest first) and whether each applies to the open project; renders nothing")}}),
	              {false, false, false},
	              [] (const json& a) { return measureVariation (a); }});

	t.push_back ({"watch_sound",
	              "Compare a sound before and after a tweak",
	              "Keep a track's sound available while the user tweaks a plug-in by hand, then compare it with the result on the "
	              "same range. pin: renders the track over [from, to) (default between the locators) as 'before' and, with "
	              "'slot', reads the parameters of that insert plug-in ('params': name filters); says what the host can observe. "
	              "check: reads the parameters twice (no render): what changed in the plug-in's units and whether it has settled "
	              "(changes while Cubase plays may be automation and are not attributed to the user). capture: renders the same "
	              "range again and compares at matched loudness (bands, dynamics, stereo, null test; with a baseline, against "
	              "normal render variation); opaque plug-in state is compared by its sound. stop: ends the watch. Never reverts "
	              "anything; another open project stops the pin.",
	              obj ({{"action", oneOf ({"pin", "check", "capture", "stop", "list"}, "")},
	                    {"pin", str ("check, capture, stop: the pin id")},
	                    {"track", kTrack},
	                    {"slot", {{"type", {"integer", "string"}}, {"description", "pin: insert slot 1-16 of the plug-in, or \"instrument\" for the instrument of an instrument track, whose parameters to watch (optional: without it only the audio is compared)"}}},
	                    {"params", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "pin: parameter name filters (substrings); default all"}}},
	                    {"baseline", str ("pin: a measure_render_variation baseline of this track and range, to qualify small differences")},
	                    {"from", kPos},
	                    {"to", kPos}},
	                   {"action"}),
	              {false, false, false},
	              [] (const json& a) { return watchSound (a); }});

	t.push_back ({"audition_takes",
	              "Audition takes blind",
	              "Compare 2 to 8 existing renders of one passage (the original and alternatives) by ear. prepare: binds each take "
	              "to its exact render (file and revision), measures it, matches levels (every take turned down to the quietest, "
	              "never up, so nothing clips that did not), lists what limits the comparison (lengths, rates, silent takes) "
	              "and, blind (default), shuffles the takes once and hides names and metrics behind numbers (letters A, B, C "
	              "... in the companion). The musician plays and picks in the companion's blind comparison window (synchronized, "
	              "level-matched, looped); status then shows the choice, its ranking and notes, and what it was. vote: a "
	              "preference (and feedback) against the exact take heard; refused once that take's file was re-rendered; "
	              "it does not reveal. round_of prepares another round of an audition (the same takes, every one in another place); "
	              "controls adds an identical copy or a level-only copy of a take, hidden among the takes. reveal: what each take "
	              "was, with its votes, the control checks and, for rounds, whether each voter preferred the same take in every "
	              "round; a blind audition is revealed only after the musician's pick in the companion (in any round of it). "
	              "status: the same "
	              "without revealing. list: the kept auditions. Kept across restarts. Plays nothing and changes nothing in "
	              "the project.",
	              obj ({{"action", oneOf ({"prepare", "vote", "reveal", "status", "list"}, "")},
	                    {"takes", {{"type", "array"},
	                               {"items", {{"type", {"object", "string"}},
	                                          {"description", "a render path, or {file, revision, label, candidate, proposal_revision}: label names it (default: the candidate, else the file name; e.g. "
	                                                          "\"original\"), candidate is a create_variations candidate id and proposal_revision the "
	                                                          "revision that proposal gave (to keep the chosen take with create_variations apply)"}}},
	                               {"description", "prepare: 2 to 8 renders of the same passage"}}},
	                    {"blind", boolean ("prepare: hide names and metrics until reveal (default true)")},
	                    {"level_match", boolean ("prepare: match loudness by playback gain (default true)")},
	                    {"anonymous", boolean ("prepare, blind: the answer names takes only by number and letter (no file, revision, "
	                                           "gain or metrics); preview_audio with audition and take plays one as the musician hears it")},
	                    {"round_of", str ("prepare: an earlier audition's id: the same takes and controls again, blind, in an order where no take "
	                                      "is where it was (another round, to see whether a preference follows the place)")},
	                    {"controls", {{"type", "array"},
	                                  {"items", obj ({{"kind", oneOf ({"copy", "gain"}, "copy: the identical audio; gain: the same audio quieter")},
	                                                  {"of", integer ("the take's number in takes (1 = first)")},
	                                                  {"gain_db", number ("gain: -12 to -0.1")}},
	                                                 {"kind", "of"})},
	                                  {"description", "prepare, blind: controls added as further takes, hidden until the reveal; takes and controls "
	                                                  "together at most 8"}}},
	                    {"audition", str ("vote, reveal, status: the audition id")},
	                    {"take", integer ("vote: the number of the take heard")},
	                    {"feedback", str ("vote: optional words about the choice")}},
	                   {"action"}),
	              {false, false, false},
	              [] (const json& a) { return auditionTakes (a); }});

	t.push_back ({"compare_reference",
	              "Compare with a reference track",
	              "Compare a section of the mix (render of [from, to), default between the locators, or 'file') with an "
	              "excerpt of a reference recording (reference: WAV or AIFF; reference_from / reference_to in seconds of "
	              "that file, e.g. its chorus). raw: loudness and true-peak difference and the gain that would match them. "
	              "level_matched: the tonal balance per band with the level difference taken out (matched_by_db, the median "
	              "band difference: a pure gain difference shows no tonal change, an EQ on one band shows only there), dynamics (crest factor, peak to loudness, loudness range) and stereo "
	              "(correlation, side to mid). limits says what the numbers cannot tell (no time alignment, short or "
	              "silent excerpts, different sample rates, mono). Positive = the mix has more. Reads the files only; "
	              "the project and the reference stay as they are.",
	              obj ({{"reference", str ("Reference audio file (WAV or AIFF)")},
	                    {"reference_from", {{"type", {"number", "string"}}, {"description", "Start in the reference file: seconds, \"75s\" or \"1:15\" (default 0)"}}},
	                    {"reference_to", {{"type", {"number", "string"}}, {"description", "End in the reference file (default: its end)"}}},
	                    {"file", str ("Mix file to compare instead of rendering [from, to)")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks}},
	                   {"reference"}),
	              {false, false, true},
	              [] (const json& a) { return compareReference (a); }});

	t.push_back ({"compare_structure",
	              "Compare the song form with a reference",
	              "Map the form of a reference recording and of the project, align their sections and compare what happens "
	              "at each transition, e.g. why the reference chorus feels bigger. Project sections are its cycle markers (the "
	              "render covers them, or [from, to)); or give 'file' with 'sections'. Reference sections are given "
	              "(reference_sections, seconds in the file) or inferred: boundaries where the band balance, the attacks per "
	              "second or the width change (never from loudness alone: a gain or fade is listed under level_changes), each "
	              "with a confidence and 'ambiguous' for a spread-out change; tempo given (reference_bpm, reference_first_bar "
	              "for a pickup) or inferred with a confidence, a section with a tempo of its own listed under tempo.changes; "
	              "roles (intro, verse, chorus...) and keys (of the file and of each section, from the audio's pitch content; "
	              "unknown for drums or noise) inferred and marked as such; aligned sections give their key relation (same, "
	              "relative, +N semitones). "
	              "Measured values (loudness, true peak, low end, top end, attacks per second, side to mid) are kept apart from "
	              "inferred ones. transitions: per boundary in the reference and its counterpart in the project, the changes "
	              "in level, low end, top end, rhythm and width, with times and bars, the likely instruments (or unknown) and "
	              "the differences. proposal (read-only): sections to shorten, lengthen, omit or repeat, the low-end entry, "
	              "tempo; in the project with the ranges, the parts at risk and the calls that would do it, none made. Both "
	              "files are only read.",
	              obj ({{"reference", str ("Reference audio file (WAV or AIFF); only read")},
	                    {"reference_sections", {{"type", "array"}, {"items", obj ({{"name", str ("e.g. Verse, Chorus")}, {"from", {{"type", {"number", "string"}}}}, {"to", {{"type", {"number", "string"}}}}}, {"from", "to"})},
	                                            {"description", "Sections you marked in the reference (seconds, \"75s\" or \"1:15\"): used instead of inferred boundaries"}}},
	                    {"reference_bpm", number ("Tempo of the reference, if known (else inferred)")},
	                    {"reference_beats_per_bar", number ("Beats per bar of the reference (default 4)")},
	                    {"reference_first_bar", {{"type", {"number", "string"}}, {"description", "Where bar 1 starts in the reference (seconds), e.g. after a pickup"}}},
	                    {"file", str ("A mix file to compare instead of rendering the project")},
	                    {"sections", {{"type", "array"}, {"items", obj ({{"name", str ("Section name")}, {"from", {{"type", {"number", "string"}}}}, {"to", {{"type", {"number", "string"}}}}}, {"from", "to"})},
	                                  {"description", "With 'file': its sections in seconds (else inferred)"}}},
	                    {"bpm", number ("With 'file': its tempo, if known")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks}},
	                   {"reference"}),
	              {false, false, true},
	              [] (const json& a) { return compareStructure (a); }});

	t.push_back ({"export_delivery",
	              "Export a delivery set of named versions",
	              "Render named versions of the same range (e.g. full mix, instrumental, backing track) with the same start, "
	              "end and tail, write them outside the render cache and check each written file. Each version is the whole "
	              "mix, 'tracks' (only these: solo) or 'without' (every audio and instrument track but these), optionally "
	              "with gain_db applied to the written file. Without confirm: a preview that changes and writes nothing: the "
	              "range, tail, the tracks each version plays by id, output names, and errors (ambiguous or unknown tracks, "
	              "existing files, duplicate names) or warnings (muted tracks, solo already on, MIDI tracks). With confirm: "
	              "one print per active Omnivocal track reused across versions with direct routing and a linear master, otherwise per-version renders (solo buttons restored after each, mutes, routing and locators untouched); per "
	              "version the expected and actual length, sample rate, channels, integrated loudness, true peak, silence "
	              "and clipping, verified or the problems; failures do not stop the set; a cancel keeps the files written "
	              "and a manifest (delivery.json) lists them. Each preview_audio object supplies the temporary cache file and revision for listening. encode: AAC, MP3 or Opus previews made by a local encoder in its own "
	              "process into previews/, decoded again and compared with the WAV (codec delay, padding, peak, true peak, "
	              "clipping, loudness change); a codec this Mac cannot encode is reported. alignment and session (whether "
	              "the project's content, mutes and solos are as before) end the result.",
	              obj ({{"versions", {{"type", "array"}, {"minItems", 1}, {"maxItems", 8},
	                                  {"items", obj ({{"name", str ("Version name, e.g. \"Instrumental\"; it becomes the file name")},
	                                                  {"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Only these tracks (soloed)"}}},
	                                                  {"without", {{"type", "array"}, {"items", kTrack}, {"description", "Every audio and instrument track except these"}}},
	                                                  {"gain_db", number ("Gain applied to the written file (-24..+12 dB); the file becomes 32-bit float")}},
	                                                 {"name"})},
	                                  {"description", "1 to 8 versions; none of tracks/without = the whole mix"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tail_s", number ("Seconds rendered after 'to' for reverb and delay tails (0..60, default 0), the same for every version")},
	                    {"folder", str ("Output folder (absolute; default ~/Music/Cubase MCP Deliveries/<project>)")},
	                    {"overwrite", boolean ("Replace existing files of the same name (default false: refused)")},
	                    {"encode", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"aac", "mp3", "opus"}}}}, {"description", "Codec previews to make and check"}}},
	                    {"confirm", boolean ("Render and write (default false: preview only)")}},
	                   {"versions"}),
	              {false, false, false},
	              [] (const json& a) { return exportDelivery (a); }});

	t.push_back ({"map_project_time",
	              "Convert many times to bars and beats",
	              "Convert up to 2000 times (onsets, releases, beat or bar lines from a recording or a clip) against one "
	              "snapshot of the project's tempo and time signatures, with ramps, a disabled tempo track (fixed tempo) "
	              "and meter changes as Cubase plays them. unit: seconds (default), samples (with sample_rate), beats "
	              "(quarter notes from the project start) or position. origin: where time 0 of seconds or samples lies "
	              "in the project (e.g. the start of a render). An item is a time or a note {start, end}; start and end "
	              "are converted separately, so the length in beats is right across tempo changes. Each result has "
	              "seconds, beats and pos (bar.beat.sixteenth.tick), plus beats_after with relative_to (ready for "
	              "write_notes: start = relative_to, notes[].start = beats_after, length = length_beats). Results keep "
	              "the input order; a bad item gets its own error. Arranger chain times are refused: map the segment's "
	              "project range. Read-only: no render, edit or undo step.",
	              obj ({{"items", {{"type", "array"}, {"minItems", 1}, {"maxItems", 2000},
	                               {"items", json::object ({{"description", "A time (number, or a position string with unit position), or {start, end}"}})},
	                               {"description", "Times or note pairs, in 'unit'"}}},
	                    {"unit", {{"type", "string"}, {"enum", {"seconds", "samples", "beats", "position"}}, {"description", "Unit of the items (default seconds)"}}},
	                    {"origin", {{"type", {"number", "string"}}, {"description", "Project position of time 0 for seconds or samples (default the project start)"}}},
	                    {"sample_rate", number ("For unit samples: the clip's sample rate")},
	                    {"relative_to", {{"type", {"number", "string"}}, {"description", "A position; each result adds beats_after it"}}}},
	                   {"items"}),
	              {true, false, true},
	              [] (const json& a) { return mapProjectTime (a); }});

	t.push_back ({"render_contexts",
	              "Render listening views of one passage",
	              "Render up to six views of the same passage to hear them side by side: the whole mix, 'tracks' (only "
	              "these, soloed) and 'without' (mix-minus: every other audio and instrument track soloed). One project, "
	              "one range with the same pre-roll and tail for every view, checked before the first render (unknown or "
	              "ambiguous tracks, MIDI or folder tracks, empty passage, more than 60 s): nothing renders when one view "
	              "is wrong. One render per view through Cubase's engine, never waveform subtraction. Per view: its file "
	              "in the render cache and revision (for preview_audio), the tracks it plays by id, the route (solo or "
	              "solo of the complement), warnings (a muted source, solo already on). If the project, an edit, a mute "
	              "or a solo changes between views, the remaining views are not rendered and say why; a cancel keeps the "
	              "views already rendered. clip.passage_at_s is where 'from' starts in each file; aligned says whether "
	              "every file has the same length; session whether content, mutes, solos and locators are as before.",
	              obj ({{"views", {{"type", "array"}, {"minItems", 1}, {"maxItems", 6},
	                               {"items", obj ({{"name", str ("View name, e.g. \"Vocal alone\"")},
	                                               {"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Only these tracks (soloed)"}}},
	                                               {"without", {{"type", "array"}, {"items", kTrack}, {"description", "Every audio and instrument track except these (mix-minus)"}}}},
	                                              {"name"})},
	                               {"description", "1 to 6 views; none of tracks/without = the whole mix"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"pre_roll_s", number ("Seconds rendered before 'from' (0..8, default 0), the same for every view")},
	                    {"tail_s", number ("Seconds rendered after 'to' (0..10, default 0), the same for every view")}},
	                   {"views", "from", "to"}),
	              {false, false, true},
	              [] (const json& a) { return renderContexts (a); }});

	t.push_back ({"check_delivery",
	              "Check delivery files and codec previews",
	              "Measure audio files meant for delivery without rendering: per file the sample rate, channels, length "
	              "(against expected_seconds), integrated loudness, true peak, silence and clipping, verified or the problems, "
	              "and whether they line up (same rate, channels and length). encode: AAC, MP3 or Opus previews made by "
	              "a local encoder in its own process, decoded again and compared with the source (codec delay, padding, coding "
	              "error, peak, true peak, samples over full scale, loudness change); a codec this Mac cannot encode is "
	              "reported as unavailable. The files are only read.",
	              obj ({{"files", {{"type", "array"}, {"minItems", 1}, {"maxItems", 16},
	                               {"items", {{"type", {"string", "object"}}, {"description", "A path, or {name, file}"}}},
	                               {"description", "WAV or AIFF files. For exact float32 WAV reconstruction give one object role mix and at least two role stem in summation order"}}},
	                    {"expected_seconds", number ("Expected length of every file")},
	                    {"encode", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"aac", "mp3", "opus"}}}}, {"description", "Codec previews to make and check"}}},
	                    {"preview_folder", str ("Where previews go (default local previews folder)")}},
	                   {"files"}),
	              {false, false, true},
	              [] (const json& a) { return checkDelivery (a); }});

	t.push_back ({"compare_tracks",
	              "Compare tracks by frequency",
	              "Render each of the given tracks on its own over [from, to) (default: between the locators) and compare "
	              "them: loudness and level per frequency band of each track, which track leads each band (bands more than 40 dB "
	              "below the loudest band are left out), and conflicts, "
	              "the bands where two or more tracks are both strong and close in level, so one may mask the other (a "
	              "starting point for EQ cuts, panning or arrangement changes). Each conflict says when the tracks sound in that "
	              "band at the same time (overlap seconds and fraction, the strongest ranges as positions to loop); tracks that "
	              "only take turns are listed under alternating instead. Each track sounds as in the mix (with its "
	              "effects, groups and sends); the solo buttons are restored after. One render per track.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 2}, {"maxItems", 12},
	                                {"description", "2 to 12 tracks (names, ids or indexes)"}}},
	                    {"from", kPos},
	                    {"to", kPos}},
	                   {"tracks"}),
	              {false, false, true},
	              [] (const json& a) { return compareTracks (a); }});

	t.push_back ({"review_mix",
	              "Find places in the mix worth listening to",
	              "Turn measurements into a short, ranked list of findings (at most 3 of a kind), each with a range to loop. "
	              "From the mix per bar (one render): clipping, stereo cancellation risk (with the level a mono fold "
	              "loses), level spikes and jumps between bars, a build-up of low end, 2-6 kHz (harshness) or 6-20 kHz "
	              "(sibilance), a low end that drops out, the image collapsing towards mono, and peak-to-RMS squashed; "
	              "all but clipping and cancellation compare a bar with the median of the reviewed range, not with a "
	              "norm. With 'tracks' (2 to 12, one render each, like compare_tracks): competition in a band where two "
	              "tracks sound at the same time, and the track behind a finding of the mix. Each finding keeps what was "
	              "measured (with units), how sure it is and why it may be wrong ('possible masking', not proof) apart "
	              "from the suggestion and says what to listen for; listen.call sets the locators around it "
	              "(pre_roll_bars, tail_bars: default 1). Where one track can be changed, 'experiment' is a "
	              "try_mix_experiment call limited to the passage (a dip; for competition the track turned down is the one "
	              "that is not 'focus', else the louder one), with a preview of the track, parameters and time scope; "
	              "'alternatives' may change the whole track (an EQ cut) and say so. 'checked' and 'not_checked' say what "
	              "was looked at. Changes nothing; ignoring a finding changes nothing.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 2}, {"maxItems", 12}, {"description", "Tracks to compare with each other (optional)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"focus", kTrack},
	                    {"max_findings", integer ("1 to 20, default 6")},
	                    {"pre_roll_bars", integer ("Bars before a finding in its loop (default 1)")},
	                    {"tail_bars", integer ("Bars after it (default 1)")}}),
	              {false, false, true},
	              [] (const json& a) { return reviewMix (a); }});

	t.push_back ({"try_mix_experiment",
	              "Try a change on a passage, measured and reversible",
	              "An A/B experiment from a review_mix finding, measured on the mix of [from, to) before and after "
	              "(loudness change, difference_db, peak, crest, stereo correlation and, with 'band', that band's level). "
	              "kind dip (default): lower one track by 'amount' dB (default -2, -0.5 to -12) only in the passage with "
	              "volume automation (one undo step; the lane is kept outside the range). kind eq_cut: a cut of 'amount' "
	              "(default -3) at freq_hz (or the centre of 'band') on a channel EQ band, Parametric II, Q 1.4: a band "
	              "that is off; when all are on, the one doing least (smallest gain, bands 2 and 3 first, never a pass, cut or notch filter), or eq_band. A band in use is taken "
	              "over for the experiment: the preview says so and shows its setting, which revert_changes puts back "
	              "exactly. It changes the WHOLE track, so without confirm_whole_track: true it only "
	              "returns a preview and changes nothing. The answer has a loop to listen to and how to decide: keep it "
	              "(nothing to do) or revert_changes with the answer's change_set (the lane or EQ band goes back as it "
	              "was; a band changed by hand since is reported as a conflict and kept; inside begin_changes that is the "
	              "whole named set). A cancelled or failed after-render takes the change back. The numbers say what "
	              "changed, not whether it is better.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"kind", oneOf ({"dip", "eq_cut"}, "dip: level in the passage only (default); eq_cut: channel EQ, whole track")},
	                    {"amount", number ("Change in dB, -0.5 to -12 (default -2 for dip, -3 for eq_cut)")},
	                    {"band", oneOf ({"sub", "bass", "low_mid", "mid", "high_mid", "presence", "brilliance"}, "Band to report before and after (eq_cut: where to cut without freq_hz)")},
	                    {"freq_hz", number ("eq_cut: centre of the cut, 20 to 20000 Hz")},
	                    {"eq_band", integer ("eq_cut: the channel EQ band to use, 1-4 (default: a free band, else the one doing least)")},
	                    {"confirm_whole_track", boolean ("eq_cut: apply it although it changes the whole track (else a preview only)")}},
	                   {"track", "from", "to"}),
	              {false, false, false},
	              [] (const json& a) { return tryMixExperiment (a); }});

	t.push_back ({"tune_to_target",
	              "Tune a level to a measured target",
	              "Reach a measured outcome with one gain-like control, within a render budget: e.g. the bass 2 LU down in "
	              "the chorus, within 0.5 LU. control: the track's fader (default), a send level (kind send, slot) or an "
	              "insert plug-in parameter (kind plugin, slot, param / index / param_id; normalized). metric: loudness "
	              "(integrated LUFS) or a spectrum band (bass, low_mid ...); measure: the track on its own (default) or "
	              "the full mix; change (relative to the measured baseline) or target (absolute); tolerance (default 0.5); "
	              "range (default: ±12 dB around the current value, at most +6; 0..1 for a parameter). Checked before "
	              "anything changes: the parameter exists once and is writable, the fader is not driven by automation. "
	              "Then: a baseline render, bounded steps (each written, read back and measured with a new render), stop "
	              "on convergence, silence, budget, an unreachable target (range limit, saturation such as a limiter), "
	              "a response that is not monotone, cancellation, a hand move of the control or another project. Every "
	              "render counts against max_renders (default 6): the baseline, a repeat of it for the render spread and "
	              "compare_mix (the full mix before and after). render_spread: a stored measure_render_variation baseline "
	              "of the same passage and project state is reused for free (stored, the default: never an extra render; "
	              "without a matching baseline the spread stays unknown and the answer says so); auto renders the baseline "
	              "twice when no stored one matches and the budget still leaves 3 trials, and keeps it as a baseline. A tolerance below the spread is "
	              "reported and the result is then not called verified. The answer has the trace, the planned and used "
	              "renders, the best result, the final value read back and whether the target was verified. Not reached: the "
	              "control goes back (keep_best keeps the closest); cancelled or failed: it goes back if it still holds "
	              "what the trial wrote; a hand move is never overwritten. Not an undo step: the recovery puts the old "
	              "value back (revert_changes rejects the result).",
	              obj ({{"track", kTrack},
	                    {"dry_run", boolean ("Only the plan: the control, its range, what is measured and how many renders at most; nothing is rendered or changed")},
	                    {"control", obj ({{"kind", oneOf ({"volume", "send", "plugin"}, "default volume (the fader)")},
	                                      {"slot", integer ("send 1-8 or insert slot 1-16")},
	                                      {"param", str ("plugin: parameter name")},
	                                      {"index", integer ("plugin: parameter index")},
	                                      {"param_id", integer ("plugin: the plug-in's parameter id")}})},
	                    {"change", number ("Change of the measurement from the baseline (LU, or dB for a band), e.g. -2")},
	                    {"target", number ("Instead of change: the absolute measurement to reach (LUFS, or dB for a band)")},
	                    {"metric", str ("loudness (default) or a band: sub, bass, low_mid, mid, high_mid, presence, brilliance")},
	                    {"measure", oneOf ({"track", "mix"}, "default track: render the track on its own")},
	                    {"tolerance", number ("Default 0.5")},
	                    {"range", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "[lowest, highest] the control may take (its unit)"}}},
	                    {"max_renders", integer ("Every render counts (default 6, at most 16)")},
	                    {"render_spread", oneOf ({"auto", "stored", "measure", "off"},
	                                             "How the normal render variation is known. stored (default): a matching stored baseline, never an "
	                                             "extra render; auto: else one repeat render if the budget leaves 3 trials; measure: always one "
	                                             "repeat render; off")},
	                    {"repeat_baseline", boolean ("Older form: true = render_spread measure, false = off")},
	                    {"compare_mix", boolean ("Render the full mix before and after (two more renders)")},
	                    {"keep_best", boolean ("Keep the closest value when the target is not reached (default: put the control back)")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name as the range")}},
	                   {"track"}),
	              {false, true, false},
	              [] (const json& a) { return tuneToTarget (a); }});

	t.push_back ({"locators",
	              "Get or set the locators",
	              "Get the left and right locators, or set them when both 'left' and 'right' are given.",
	              obj ({{"left", kPos}, {"right", kPos}}),
	              {false, true, true},
	              [] (const json& a) {
		              auto tm = timeMap ();
		              if (a.contains ("left") || a.contains ("right"))
		              {
			              if (!a.contains ("left") || !a.contains ("right"))
				              throw std::runtime_error ("give both 'left' and 'right'");
			              double l = tm.parsePosition (a["left"]), r = tm.parsePosition (a["right"]);
			              if (r < l)
				              throw std::runtime_error ("'right' must not be before 'left'");
			              cubase ({{"command", "Locators"}, {"action", "Set"}, {"left_locator_time", l}, {"right_locator_time", r}});
		              }
		              auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		              double l = g.value ("left_locator_time", 0.0), r = g.value ("right_locator_time", 0.0);
		              return json {{"left", tm.format (l)}, {"right", tm.format (r)}, {"left_s", l}, {"right_s", r}};
	              }});

	t.push_back ({"transport",
	              "Transport and play position",
	              "Start or stop playback, switch recording or cycle on or off, move the project cursor (locate: to 'at'), "
	              "or just read where the cursor is (position). Every answer includes the cursor position. The locators are "
	              "left as they were.",
	              obj ({{"action", oneOf ({"play", "stop", "record", "cycle", "locate", "position"}, "What to do")},
	                    {"state", boolean ("For record/cycle: on (default) or off")},
	                    {"at", kPos}},
	                   {"action"}),
	              {false, false, false},
	              [] (const json& a) {
		              std::string act = a.value ("action", "");
		              static const std::map<std::string, std::string> m = {{"play", "Start"}, {"stop", "Stop"}, {"record", "Record"}, {"cycle", "Cycle"}};
		              auto tm = timeMap ();
		              // The cursor is read and set through the left locator (Transport commands 'Set Left Locator' and
		              // 'To Left Locator'); the locators are restored afterwards.
		              auto run = [] (const char* name) {
			              auto r = Introspect::command ("Transport", name, false);
			              if (r.contains ("error") || (r.contains ("executed") && !r["executed"].get<bool> ()))
				              throw std::runtime_error (std::string ("Cubase did not run Transport/") + name);
		              };
		              auto g = cubase ({{"command", "Locators"}, {"action", "Get"}});
		              double l0 = g.value ("left_locator_time", 0.0), r0 = g.value ("right_locator_time", 0.0);
		              auto restore = [&] {
			              cubase ({{"command", "Locators"}, {"action", "Set"}, {"left_locator_time", l0}, {"right_locator_time", r0}});
		              };
		              double pos = 0;
		              try
		              {
			              if (act == "locate")
			              {
				              if (!a.contains ("at"))
					              throw std::runtime_error ("locate needs 'at'");
				              double at = tm.parsePosition (a["at"]);
				              if (at < 0)
					              throw std::runtime_error ("'at' is before the project start");
				              cubase ({{"command", "Locators"}, {"action", "Set"}, {"left_locator_time", at}, {"right_locator_time", std::max (r0, at)}});
				              run ("To Left Locator");
			              }
			              else if (act != "position")
			              {
				              if (!m.count (act))
					              throw std::runtime_error ("action must be play, stop, record, cycle, locate or position");
				              cubase ({{"command", "Transport"}, {"action", m.at (act)}, {"state", a.value ("state", true)}});
			              }
			              run ("Set Left Locator");
			              pos = cubase ({{"command", "Locators"}, {"action", "Get"}}).value ("left_locator_time", 0.0);
		              }
		              catch (...)
		              {
			              restore ();
			              throw;
		              }
		              restore ();
		              return json {{"action", act}, {"done", true}, {"position", tm.format (pos)}, {"position_s", pos}};
	              }});

	// --- Cubase commands -----------------------------------------------
	t.push_back ({"run_command",
	              "Run a Cubase command",
	              "Execute any Cubase command from the Key Commands catalogue (English internal names, see list_commands), "
	              "e.g. {category: 'Edit', name: 'Split At Cursor'} or {category: 'MIDI', name: 'Quantize'}. Commands act on "
	              "the current selection and cursor like the menu item, in the Cubase window that has the focus, like a key "
	              "command (the result names it as window: after a project is opened the Pool may have it, and Select All "
	              "then selects in the Pool; while Cubase is not the active app, its front window, and Cubase stays in the "
	              "background). in: 'project' first gives the focus to the project window, for commands on "
	              "parts, tracks and the arrangement; leave it out for a command meant for an editor you opened. Commands "
	              "that open dialogs wait for the user. check_only reports whether the command is currently available "
	              "without running it.",
	              obj ({{"category", str ("Command category")}, {"name", str ("Command name")}, {"check_only", boolean ("Only check")},
	                    {"in", {{"type", "string"}, {"enum", {"focused", "project"}}, {"description", "Window the command acts in: the focused one (default) or the project window"}}}},
	                   {"category", "name"}),
	              {false, true, false},
	              [] (const json& a) {
		              std::string in = a.value ("in", "focused");
		              if (in != "focused" && in != "project")
			              throw std::runtime_error ("in: 'focused' or 'project'");
		              std::string project = in == "project" ? P::projectBrief ().value ("name", "") : std::string ();
		              if (in == "project" && project.empty ())
			              throw std::runtime_error ("no project is open; nothing was run");
		              long target = 0;
		              std::string why;
		              if (in == "project")
		              { // focus first (Cubase follows the key window on the next turn of the run loop), checked again at dispatch
			              bool answered = MacUI::runOnMainAnyMode ([&] {
				              if ((target = MacUI::projectWindow (project, &why)) && !MacUI::makeKey (target))
					              why = "the project window of '" + project + "' could not be brought to the front";
			              }, 2000);
			              if (!answered)
				              throw std::runtime_error ("Cubase's main thread did not answer within 2 s (a dialog open?); nothing was run");
			              if (!why.empty ())
				              throw std::runtime_error (why + "; nothing was run");
		              }
		              else if (!MacUI::runOnMainAnyMode ([&] { target = MacUI::focusFrontWindow (); }, 2000))
			              throw std::runtime_error ("Cubase's main thread did not answer within 2 s (a dialog open?); nothing was run");
		              std::string window;
		              auto r = Introspect::command (a.value ("category", ""), a.value ("name", ""), a.value ("check_only", false), [&] () -> std::string {
			              window = MacUI::focusWindowTitle ();
			              if (target && MacUI::focusWindowNumber () != target)
				              return (in == "project" ? "the focus moved away from the project window of '" + project + "'"
				                                      : std::string ("the focus moved to another window")) +
				                     " (now: '" + window + "') before the command ran; nothing was run";
			              return {};
		              });
		              if (r.contains ("error"))
			              throw std::runtime_error (r["error"].get<std::string> ());
		              if (r.contains ("executed") && !r["executed"].get<bool> ())
			              throw std::runtime_error ("Cubase did not execute the command (unknown or not available now" +
			                                        (window.empty () ? std::string (")") : "; the focused window is '" + window + "')"));
		              if (!window.empty ())
			              r["window"] = window;
		              return r;
	              }});

	t.push_back ({"list_commands",
	              "Search Cubase commands",
	              "Search the Key Commands catalogue (category + name) for run_command.",
	              obj ({{"filter", str ("Case-insensitive substring, e.g. 'split' or 'quantize'")}, {"limit", integer ("Default 100")}}),
	              {true, false, true},
	              [] (const json& a) { return checked (Introspect::listCommands (a.value ("filter", ""), (int)num (a.value ("limit", json (100)), 100))); }});

	t.push_back ({"cubase_status",
	              "Connection status",
	              "Version of the extension, whether it is connected to Cubase, which Cubase build and edition runs and the "
	              "edition's limits (insert slots and sends per channel, tracks per type; Cubase Elements has 8 insert slots), how the Cubase "
	              "internals used so far were found in it (exact, moved to another vtable slot, similar code, or missing), and "
	              "per feature whether it is verified, untested or unavailable on this build (details: diagnostics).",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) {
		              // answered even while Cubase's main thread is blocked: then only what needs no main thread
		              const auto mt = CubaseMcp::Introspect::mainThreadState ();
		              json main = {{"responding", mt.silentMs < CubaseMcp::Introspect::kMainStalledMs}, {"silent_s", mt.silentMs / 1000}};
		              if (mt.ownOperationMs > 0)
			              main["own_operation_s"] = mt.ownOperationMs / 1000;
		              if (!main["responding"].get<bool> ())
			              return json {{"version", CUBASE_MCP_VERSION_STR},
			                           {"connected", HostBridge::instance ().connected ()},
			                           {"main_thread", main},
			                           {"note", CubaseMcp::Introspect::mainThreadRefusal () +
			                                        " Calls that need Cubase are refused until it answers; calls on files (audition_takes, "
			                                        "analyze_audio of a render) still work."}};
		              auto& bridge = HostBridge::instance ();
		              json r = {{"version", CUBASE_MCP_VERSION_STR}, {"connected", bridge.connected ()}, {"debug_tools", debugEnabled ()}, {"main_thread", main}};
		              r["watcher"] = Watch::status ();
		              r["host_interfaces"] = {{"IHostClasses", bridge.hasHostClasses ()}, {"IProjectPluginHost", bridge.hasHost ()}};
		              r.update (Compat::report ());
#ifdef _WIN32
		              r["cubase"].update (json {{"major", 16}, {"pid", GetCurrentProcessId ()}, {"entry", "project"}});
#endif
		              r["cubase"].update (editionInfo ());
		              r["cubase"]["limits"] = editionLimitsJson ();
		              r["parameter_names"] = ProjectApi::parameterNameSources ();
		              json feats = json::object ();
		              for (auto& f : featureReport (false))
			              feats[f["id"].get<std::string> ()] = f["status"];
		              r["features"] = feats;
		              r["access"] = accessJson ();
		              r["clients"] = clientActivity ();
		              if (r.value ("cubase", json::object ()).value ("running_in_cubase", false))
			              r["project"] = P::projectBrief ();
#ifdef _WIN32
		              Steinberg::CubaseHost::ProjectStatus status;
		              if (Windows::sync ([&] {
			              status = Steinberg::CubaseHost::readProject (Introspect::lookup ("context"), [] (auto, auto) {});
		              }, 1500))
		              {
			              r["host_interfaces"]["IProjectInformation"] = status.information;
			              r["host_interfaces"]["IProjectObject2"] = status.root;
			              if (status.count >= 0) r["project"]["count"] = status.count;
		              }
#endif
		              return r;
	              }});

	t.push_back ({"diagnostics",
	              "Diagnostic report",
	              "A report to attach to a bug or compatibility report: extension, Cubase and macOS versions, which features "
	              "are verified, untested or unavailable on this Cubase build (with the reason and what to do), how the Cubase "
	              "internals were found, and how often each tool was called and failed. It contains no project or track "
	              "names, file paths, musical content, tool arguments or error texts. Show it to the user before they share "
	              "it. Changes nothing.",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) { return diagnostics (); }});

	// --- debug (reverse engineering) -----------------------------------
#ifndef _WIN32
	t.push_back ({"debug_runloop",
	              "Main run loop mode (debug)",
	              "Reverse-engineering aid, runs off the main thread: the main run loop's current mode and, with probe, "
	              "whether a timer in that mode (and in the common modes) runs within 2 s.",
	              obj ({{"probe", {{"type", "boolean"}}}}),
	              {true, false, false},
	              [] (const json& a) {
		              CFRunLoopRef rl = CFRunLoopGetMain ();
		              CFStringRef m = CFRunLoopCopyCurrentMode (rl);
		              json r = {{"mode", nullptr}};
		              if (m)
		              {
			              char buf[256] = {};
			              CFStringGetCString (m, buf, sizeof (buf), kCFStringEncodingUTF8);
			              r["mode"] = buf;
		              }
		              if (a.value ("probe", false))
		              {
			              auto fire = [] (CFRunLoopTimerRef, void* info) { static_cast<std::atomic<bool>*> (info)->store (true); };
			              for (int common = 0; common < 2; ++common)
			              {
				              if (!common && !m)
					              continue;
				              auto* flag = new std::atomic<bool> (false); // leaked on purpose if the timer never runs
				              CFRunLoopTimerContext ctx = {0, flag, nullptr, nullptr, nullptr};
				              CFRunLoopTimerRef tm = CFRunLoopTimerCreate (nullptr, CFAbsoluteTimeGetCurrent (), 0, 0, 0, fire, &ctx);
				              CFRunLoopAddTimer (rl, tm, common ? kCFRunLoopCommonModes : m);
				              CFRunLoopWakeUp (rl);
				              bool ran = false;
				              for (int i = 0; i < 40 && !(ran = flag->load ()); ++i)
					              std::this_thread::sleep_for (std::chrono::milliseconds (50));
				              CFRunLoopTimerInvalidate (tm);
				              CFRelease (tm);
				              r[common ? "ran_common" : "ran_in_mode"] = ran;
				              if (ran)
					              delete flag;
			              }
		              }
		              if (m)
			              CFRelease (m);
		              return r;
	              },
	              true});
	t.push_back ({"debug_windows",
	              "Cubase's windows (debug)",
	              "Reverse-engineering aid: Cubase's windows front to back (number, title, class, key, main, size); with "
	              "make_key, makes that window key first.",
	              obj ({{"make_key", {{"type", "integer"}}}}),
	              {false, false, false},
	              [] (const json& a) {
		              json r = json::array ();
		              bool done = false;
		              const long makeKey = a.contains ("make_key") ? a["make_key"].get<long> () : 0; // parsed here, not on the main thread
		              MacUI::runOnMainAnyMode ([&] {
			              if (makeKey)
				              done = MacUI::makeKey (makeKey);
			              for (auto& w : MacUI::windows ())
				              r.push_back ({{"number", w.number}, {"title", w.title}, {"class", w.cls}, {"key", w.key}, {"main", w.main},
				                            {"visible", w.visible}, {"size", {w.width, w.height}}});
		              }, 2000);
		              return json {{"windows", r}, {"made_key", done}};
	              },
	              true});
	t.push_back ({"debug_inspect",
	              "Inspect host objects (debug)",
	              "Reverse-engineering aid: inspect live Cubase objects. action describe(handle) | qi(handle, iids[]) | "
	              "vtable(handle, first, count) | call(handle, slot, args[], ret) | call(function, handle|'none', args[], ret) | "
	              "adopt(address) | read(address, size) | write(address, hex) | create(cid) | project | children(handle, count) | "
	              "watch(handle) / unwatch(handle) (IUpdateHandler dependency) | events(count) (updates received since the last read). "
	              "Roots: context, host, plugin, handler. call args: numbers, '#N', "
	              "'str:..', 'str16:..', 'buf:N', 'uid:XXXXXXXX-...', 'hex:0a1b..', 'f:1.0' (double), 'f32:1.0' (float); ret: u64|i32|double|float|obj|void. Calls are guarded against crashes "
	              "but can corrupt Cubase's state.",
	              obj ({{"action", oneOf ({"describe", "qi", "vtable", "call", "adopt", "read", "write", "create", "project", "children", "watch", "unwatch", "events"}, "")},
	                    {"handle", {{"type", "string"}}},
	                    {"iids", {{"type", "array"}, {"items", {{"type", "string"}}}}},
	                    {"first", {{"type", "integer"}}},
	                    {"count", {{"type", "integer"}}},
	                    {"slot", {{"type", "integer"}}},
	                    {"args", {{"type", "array"}}},
	                    {"ret", {{"type", "string"}}},
	                    {"address", {{"type", "string"}}},
	                    {"size", {{"type", "integer"}}},
	                    {"hex", {{"type", "string"}}},
	                    {"cid", {{"type", "string"}}},
	                    {"function", str ("Static (unslid) code address in the Cubase executable; this = handle (or 'none')")},
	                    {"force", boolean ("Allow release/destructor slots")}},
	                   {"action"}),
	              {false, true, false},
	              [] (const json& a) {
		              namespace I = CubaseMcp::Introspect;
		              std::string act = a.value ("action", "describe");
		              std::string h = a.value ("handle", "context");
		              json out;
		              if (act == "describe") out = I::describe (h);
		              else if (act == "qi") out = I::queryInterfaces (h, a.value ("iids", json::array ()));
		              else if (act == "vtable") out = I::vtable (h, a.value ("first", 0), a.value ("count", 16));
		              else if (act == "call") out = I::call (h, a.value ("slot", 0), a.value ("args", json::array ()), a.value ("ret", "u64"), a.value ("function", ""), a.value ("force", false));
		              else if (act == "adopt") out = I::adopt (a.value ("address", ""));
		              else if (act == "read") out = I::readMemory (a.value ("address", ""), a.value ("size", 64));
		              else if (act == "write") out = I::writeMemory (a.value ("address", ""), a.value ("hex", ""));
		              else if (act == "create") out = I::create (a.value ("cid", ""));
		              else if (act == "project") out = I::project ();
		              else if (act == "children") out = I::children (h, a.value ("count", 200));
		              else if (act == "watch") out = I::watch (h, true);
		              else if (act == "unwatch") out = I::watch (h, false);
		              else if (act == "events") out = I::events (a.value ("count", 200));
		              else throw std::runtime_error ("unknown action");
		              if (!out.is_object ())
			              out = json {{"result", out}};
		              return checked (out);
	              },
	              true});
#endif

	t.push_back ({"review_passage",
	              "Review a new recording or an edited passage (opt-in)",
	              "Opt in to a review of one passage of one track for this client: action arm (track, from/to or section; "
	              "analyses: timing, harmony, levels; settle_s) captures the parts there by id and content. check (wait_s up "
	              "to 600 to wait for it) follows Cubase's events: playback that only ended, the assistant's own edits, "
	              "renders, other tracks and duplicate events after a reconnection are ignored; after the user's stop or edit "
	              "it waits until the track settles, then confirms fresh, changed and removed parts by id and content and "
	              "says where they came from (recording, edit or uncertain, with why). Only the confirmed passage is "
	              "analyzed: timing outliers and the bar that drifts most (MIDI notes, or the attacks of an audio track, "
	              "with insufficient evidence named), chords with alternatives, levels, and a loop with a bar of context "
	              "as a locators call that is not made. A delivered review is not repeated; watching ends on a project "
	              "switch, a deleted track, a pause or disarm. status shows it. Observational: nothing is ever changed.",
	              obj ({{"action", oneOf ({"arm", "check", "status", "disarm"}, "arm a passage, check it, show or stop the review")},
	                    {"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name instead of from/to")},
	                    {"analyses", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"timing", "harmony", "levels"}}}},
	                                  {"description", "What a review analyzes (default timing and harmony; levels renders the track)"}}},
	                    {"settle_s", number ("Quiet time after the last change before reviewing (0.5..30, default 1.5)")},
	                    {"wait_s", number ("check: wait up to this long for a change to review (0..600, default 0)")}},
	                   {"action"}),
	              {false, false, false},
	              [] (const json& a) { return reviewPassage (a); }});

	t.push_back ({"get_events",
	              "What happened in Cubase",
	              "A log of what happened in Cubase, not the project's parts or audio events (those are in project_overview). "
	              "Events in Cubase that you did not cause: the user edited the project by hand (tracks, parts, notes, "
	              "markers, tempo; with the change sets it may conflict with), moved faders, mute/solo, inserts, sends, the EQ or strip modules, started or "
	              "stopped playback, opened or closed a project, changed the selection; another MCP client changed something or finished a render. Without cursor: the latest "
	              "events; with the cursor of an earlier answer: what came after it. Every other tool result already "
	              "lists what happened since your previous call (since_your_last_call). Changes nothing.",
	              obj ({{"cursor", str ("From an earlier get_events or wait_for_event answer: only what came after it")},
	                    {"types", {{"type", "array"},
	                               {"items", {{"type", "string"}, {"enum", {"project.edited", "project.opened", "project.closed", "selection.changed", "mixer.changed", "transport.started", "transport.stopped", "render.finished"}}}},
	                               {"description", "Only these event types (default: all)"}}},
	                    {"limit", integer ("Most events to return (default 20, at most 200)")}}),
	              {true, false, true},
	              [] (const json& a) { return getEvents (a); }});

	t.push_back ({"wait_for_event",
	              "Wait for the user",
	              "Wait until something happens in Cubase that you did not cause: the user edits the project, changes the "
	              "mixer, selects something, starts or stops playback, opens another project; another client changes something or finishes a render. Use it when "
	              "the user says they will do something in Cubase first (\"I'll select the notes\", \"tell me when I've "
	              "recorded the take\"). Returns the event(s) and a cursor, or timed_out. Waiting changes nothing and can "
	              "be cancelled.",
	              obj ({{"types", {{"type", "array"},
	                               {"items", {{"type", "string"}, {"enum", {"project.edited", "project.opened", "project.closed", "selection.changed", "mixer.changed", "transport.started", "transport.stopped", "render.finished"}}}},
	                               {"description", "Only these event types (default: all)"}}},
	                    {"cursor", str ("Wait for what comes after this cursor (from get_events or an earlier wait); default: from now")},
	                    {"timeout_s", number ("Longest wait in seconds (default 120, at most 600)")}}),
	              {true, false, false},
	              [] (const json& a) { return waitForEvent (a); }});

	t.push_back ({"debug_event",
	              "Record an event (debug)",
	              "Puts an event into the event journal as if Cubase or another client had caused it (tests of event delivery).",
	              obj ({{"name", str ("Event type")}, {"data", {{"type", "object"}}}, {"origin", str ("\"user\" (default) or a client label")},
	                    {"connection", str ("Which instance of that client (default: the last one that called)")}}, {"name"}),
	              {false, false, false},
	              [] (const json& a) {
		              json d = a.value ("data", json::object ());
		              if (!d.contains ("summary"))
			              d["summary"] = "test event";
		              std::string origin = a.value ("origin", "user");
		              Events::emit (a.value ("name", ""), d, origin, a.value ("connection", connectionOf (origin)));
		              return json {{"recorded", true}, {"cursor", Events::cursorNow ()}};
	              },
	              true});

	t.push_back ({"raw_request",
	              "Raw project plug-in request (debug)",
	              "Send a raw JSON request to Cubase's project plug-in service (command: CreateTracks | ExportMix | Transport | "
	              "Locators | GetMusicalTrack). payload_version is added automatically.",
	              obj ({{"payload", {{"type", "object"}}}, {"timeout_s", number ("Default 60")}}, {"payload"}),
	              {false, true, false},
	              [] (const json& a) { return cubase (a.value ("payload", json::object ()), num (a.value ("timeout_s", json (60)), 60)); },
	              true});
	static const json kSection = {{"type", "string"},
	                              {"description", "Cycle marker name: its range instead of from/to"}};
	for (auto& x : t)
	{
		if (x.debug || !x.input.contains ("properties"))
			continue;
		auto& pr = x.input["properties"];
		if ((pr.contains ("from") && pr.contains ("to")) || (pr.contains ("left") && pr.contains ("right")))
		{
			pr["section"] = kSection;
			// a section stands for the range: the range ends are no longer required by the schema
			// (checkArgs asks for one of the two)
			if (x.input.contains ("required"))
			{
				json req = json::array ();
				for (auto& r : x.input["required"])
					if (r != "from" && r != "to" && r != "left" && r != "right")
						req.push_back (r);
					else
						x.rangeRequired = true;
				x.input["required"] = req;
			}
		}
	}
	return t;
}

static const std::vector<Tool>& tools ()
{
	static const std::vector<Tool> t = [] {
        auto definitions = makeTools ();
        std::set<std::string> names;
        for (auto& tool : definitions) {
            if (!names.insert(tool.name).second) throw std::logic_error("Duplicate tool definition: " + tool.name);
            tool.contract = ToolContract::forTool(tool.name, tool.hints.readOnly, tool.debug);
            if (auto recovery = recoveries().find(tool.name); recovery != recoveries().end()) tool.recovery = &recovery->second;
        }
        for (const auto& recovery : recoveries())
            if (!names.count(recovery.first)) throw std::logic_error("Recovery without tool: " + recovery.first);
        return definitions;
    } ();
	return t;
}

//------------------------------------------------------------------------
// Marker names as positions: "marker:Name" (start), "marker:Name@end" (end of a cycle marker), and
// "section": "Name" (a cycle marker's range) for tools with from/to (or left/right).
//------------------------------------------------------------------------
static std::string seconds (double s)
{
	char b[48];
	snprintf (b, sizeof (b), "%.9fs", s);
	return b;
}

static void resolveMarkerRefs (json& v)
{
	if (v.is_object () || v.is_array ())
	{
		for (auto& x : v)
			resolveMarkerRefs (x);
		return;
	}
	if (!v.is_string ())
		return;
	std::string s = v.get<std::string> ();
	if (s.rfind ("marker:", 0) != 0)
		return;
	std::string name = s.substr (7);
	bool atEnd = name.size () > 4 && name.compare (name.size () - 4, 4, "@end") == 0;
	if (atEnd)
		name.resize (name.size () - 4);
	double st = 0, en = 0;
	if (!P::findMarker (name, st, en))
		throw std::runtime_error ("no marker named '" + name + "' (see get_markers)");
	if (atEnd && en <= st)
		throw std::runtime_error ("marker '" + name + "' is a position marker; @end needs a cycle marker");
	v = seconds (atEnd ? en : st);
}

/** Top-level argument check against the tool's schema: unknown names and missing required
 *  arguments are errors, so a misspelled argument never silently does something else. */
/** whether a value has one of a schema's types ("number" takes integers, "integer" takes 3.0) */
static bool hasSchemaType (const json& v, const json& type)
{
	auto one = [&v] (const std::string& t) {
		if (t == "string") return v.is_string ();
		if (t == "boolean") return v.is_boolean ();
		if (t == "number") return v.is_number ();
		if (t == "integer") return v.is_number_integer () || (v.is_number_float () && std::isfinite (v.get<double> ()) && v.get<double> () == std::floor (v.get<double> ()));
		if (t == "array") return v.is_array ();
		if (t == "object") return v.is_object ();
		if (t == "null") return v.is_null ();
		return true;
	};
	if (type.is_string ())
		return one (type.get<std::string> ());
	if (type.is_array ())
	{
		for (auto& t : type)
			if (!t.is_string () || one (t.get<std::string> ()))
				return true;
		return false;
	}
	return true;
}

/** The arguments as the handlers get them: unknown and missing ones refused, each one of its schema's type (a flag
 *  given as "true" or 1 is refused, not read as false); null where the schema has no null counts as left out. */
static json checkArgs (const Tool& t, const json& given)
{
	const json& props = t.input.value ("properties", json::object ());
	json a = given.is_object () ? given : json::object ();
	for (auto it = a.begin (); it != a.end ();)
	{
		const json* p = props.contains (it.key ()) ? &props[it.key ()] : nullptr;
		if (it->is_null () && p && p->contains ("type") && !hasSchemaType (*it, (*p)["type"]))
			it = a.erase (it);
		else
			++it;
	}
	for (auto& [k, v] : a.items ())
		if (props.contains (k) && props[k].contains ("type") && !hasSchemaType (v, props[k]["type"]))
		{
			const json& type = props[k]["type"];
			std::string want = type.is_string () ? type.get<std::string> () : std::string ();
			if (type.is_array ())
				for (auto& x : type)
					want += (want.empty () ? "" : " or ") + (x.is_string () ? x.get<std::string> () : std::string ("?"));
			throw std::runtime_error ("argument '" + k + "' must be " + (want == "integer" || want == "array" || want == "object" ? "an " : "a ") + want +
			                          ", got " + utf8Prefix (v.dump (), 60));
		}
	for (auto& [k, v] : a.items ())
		if (!props.contains (k) && !(k.size () > 1 && k[0] == '_' && debugEnabled ())) // '_' arguments: reverse-engineering aids, debug only
		{
			std::string known;
			for (auto& [pk, pv] : props.items ())
				known += (known.empty () ? "" : ", ") + pk;
			throw std::runtime_error ("unknown argument '" + k + "' (accepted: " + known + ")");
		}
	for (auto& r : t.input.value ("required", json::array ()))
		if (!a.contains (r.get<std::string> ()))
			throw std::runtime_error ("missing required argument '" + r.get<std::string> () + "'");
	if (t.rangeRequired && !a.contains ("section"))
	{
		bool lr = props.contains ("left");
		const char* x = lr ? "left" : "from";
		const char* y = lr ? "right" : "to";
		if (!a.contains (x) || !a.contains (y))
			throw std::runtime_error (std::string ("give '") + x + "' and '" + y + "', or 'section' (a cycle marker's name)");
	}
	return a;
}

static json withMarkers (const Tool& t, json a)
{
	if (a.contains ("section") && a["section"].is_string ())
	{
		std::string name = a["section"].get<std::string> ();
		bool lr0 = t.input.contains ("properties") && t.input["properties"].contains ("left");
		for (const char* k : {lr0 ? "left" : "from", lr0 ? "right" : "to"})
			if (a.contains (k) && !a[k].is_null ())
				throw std::runtime_error (std::string ("give 'section' or '") + (lr0 ? "left" : "from") + "'/'" +
				                          (lr0 ? "right" : "to") + "', not both: '" + k + "' would be ignored for the range of '" + name + "'");
		double st = 0, en = 0;
		if (!P::findMarker (name, st, en))
			throw std::runtime_error ("no marker named '" + name + "' (see get_markers)");
		if (en <= st)
			throw std::runtime_error ("'" + name + "' is a position marker; a section needs a cycle marker");
		bool lr = t.input.contains ("properties") && t.input["properties"].contains ("left");
		a[lr ? "left" : "from"] = seconds (st);
		a[lr ? "right" : "to"] = seconds (en);
		a.erase ("section");
	}
	resolveMarkerRefs (a);
	return a;
}

//------------------------------------------------------------------------
// Features: what works with the running Cubase build (issue #5). Each feature names its tools, the Cubase
// internals they need and a read-only probe. Status:
//   verified     this Cubase build passed the live suite with this extension build: version and sources (Compat::verifiedBuild)
//   untested     what the feature needs was found, but this build was not checked with the live suite
//   unavailable  something it needs is missing in this build (its tools refuse to run; the others work)
//------------------------------------------------------------------------
struct Feature
{
	const char* id;
	const char* title;
	std::vector<std::string> tools;
	std::vector<std::string> internals; // code patterns and virtual methods (abi_resolver ids)
	std::function<void ()> probe;       // read-only; throws when the feature cannot work
};

static const std::vector<Feature>& features ()
{
	static const std::vector<Feature> f = {
	    {"read_project", "Read the project", {"project_overview", "get_notes", "get_controllers", "get_markers", "get_automation", "get_chords_and_keys", "get_arranger", "export_midi"},
	     {"IProjectInformation::activeProject", "IProjectObject2::name", "IProjectObject2::children", "IProjectIterator::next", "IMidiEvent::pitch"},
	     [] { P::overview (timeMap ()); }},
	    {"edit_midi", "Write and edit MIDI", {"create_part", "write_notes", "edit_notes", "quantize_notes", "humanize_notes", "write_controllers", "create_variations", "import_midi"},
	     {"MContext::editTarget", "ProjectEdit::addCommand", "IProjectEdit::commit", "IProjectEdit::insert", "IProjectEdit::remove", "IMidiEvent::setVelocity",
	      "IMidiPart::initContent"},
	     nullptr},
	    {"save", "Save the project", {"save_project"},
	     {"GApplication::instance", "GApplication::activeDocument", "GApplication::saveDocument", "PArrangement::setPath", "PArrangement::isModified",
	      "PArrangement::project", "PArrangement::fileVersion", "PSequencerApplication::writeProject", "PAppVersion::programName",
	      "PAppVersion::programVersion", "PAppVersion::isSame", "SaveMode::flags", "UDesktop::instance", "UDesktop::isModal", "MProject::folder", "GDocument::path", "FNPath::FNPath",
	      "FNPath::size", "FNPath::name", "FNPath::folder", "projectOf(MTrackEvent)"},
	     [] { P::projectFile (); }},
	    {"articulations", "Expression maps and articulations", {"get_expression_maps", "set_expression_map", "delete_expression_map", "get_articulations", "set_articulations"},
	     {"CmAttributes::find", "MMidiTrack::setExpressionMap", "ExpressionMapPool::get", "ExpressionMapPool::createFromTrack", "ExpressionMapPool::remove", "ExpressionMap::articulationAt", "USlotVisuals::makeAttribute",
	      "USlotVisuals::matches", "PExpressionMapDevice::directionEvent", "MAddData::MAddData", "MRemoveData::MRemoveData", "MAddData::size",
	      "MRemoveData::size", "MTrackEvent::track", "MTrack::root", "MMidiTrack::expressionDevice", "PExpressionMapDevice::map",
	      "CmObject::attributes", "ExpressionMapPool::count", "ExpressionMapPool::maps", "ExpressionMap::name", "ExpressionMap::articulations",
	      "USlotVisuals::display", "USlotVisuals::text", "USlotVisuals::kind", "USlotVisuals::description", "USlotVisuals::group",
	      "CmArray::count", "CmArray::items", "ProjectEdit::addCommand", "IProjectEdit::commit", "IProjectEdit::insert", "IProjectEdit::remove"},
	     [] { P::expressionMaps (); }},
	    {"lyrics", "Lyrics on notes, sung lines", {"sing_melody"},
	     {"MScoreEvent::MScoreEvent", "MScoreEvent::size", "MScoreEvent::addAttribute", "ScLyricAttrib::ScLyricAttrib", "ScLyricAttrib::size",
	      "ScLyricAttrib::text", "ScLyricAttrib::tail", "ScLyricAttrib::tailPosition", "ScLyricAttrib::language", "CmAttributes::find", "CmObject::attributes"},
	     nullptr},
	    {"tracks", "Add, duplicate, rename, move and delete tracks", {"add_track", "duplicate_track", "update_track"},
	     {"MMacroCommand::MMacroCommand", "MMacroCommand::size", "FolderGroup::Services::createTrack", "CommandManager::registerExecuted",
	      "projectOf(MTrackEvent)", "ResourceString::get", "AddTrack FX Channel drop", "AddTrack undo name", "GAction::GAction", "GAction::setInt",
	      "GAction::interpret", "GAction::size", "IProject4::createTrack"},
	     nullptr},
	    {"arrangement", "Arrangement, time, tempo, markers, automation, audio events",
	     {"edit_time", "edit_arrangement", "update_events", "set_tempo", "set_time_signature", "write_markers", "write_chords", "follow_chord_track", "write_arranger", "write_arranger_chain", "write_automation", "map_project_time",
	      "automation_gesture", "import_audio", "quantize_audio"},
	     {"MAudioEvent::setVolume", "MAudioEvent::clone", "MMidiPartEvent::clone", "MAudioEvent::pitchFactor", "MAudioEvent::stretchFactor", "PAudioPitchCommand::PAudioPitchCommand",
	      "PAudioPitchCommand::size", "PAudioStretchCommand::PAudioStretchCommand", "PAudioStretchCommand::size", "IProjectEdit::insertTime",
	      "IProjectEdit::deleteTime", "ITempoObject::setBpm", "ISignatureObject::set", "IAudioEvent2::setVolume", "IAutomation::trackFor",
	      "IAutomationEx::laneFor", "IChordEvent::structure", "IChordEvent::keyNote", "IChordEvent::bassNote", "IChordEvent::setStructure",
	      "IChordEvent::setKeyNote", "IChordEvent::setBassNote", "MPlayRangeEvent::create", "PlayOrder::newChain", "PlayOrder::duplicateChain",
	      "PlayOrder::removeActiveChain", "PlayOrder::renameActiveChain", "PlayOrder::appendSection", "PlayOrder::setRepeats",
	      "PlayOrder::removeEntry", "MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand",
	      "MPlayOrderChangeActiveListCommand::size", "MPlayOrderList::name", "CmLinkedList::at", "MPlayRangeTrackEvent::chains",
	      "MPlayRangeTrackEvent::activeChain", "MPlayRangeListItem::event", "MPlayRangeListItem::repeats", "MPlayRangeListItem::fraction",
	      "ArrangerImpl::activate", "MEvent::controller", "IValue2::getInt", "MEvent::controllerCreate",
	      "PChordTrackAtrributesController::setFollow", "MProject::undoManager", "PTrackController::chordTrackSettings",
	      "PChordTrackAtrributesController::follower", "PChordTrackParam::voice", "PChordTrackParam::flags", "PChordTrackParam::mode",
	      "MTrackEvent::chordTrackParam", "GActionNode::previous", "GUndoManager::current"},
	     [] { timeMap (); }},
	    {"mixer", "Mixer: volume, pan, mute, solo, routing, sends, side-chains", {"get_mixer", "set_mixer", "get_sends", "set_send", "set_sidechain", "list_automation_targets"},
	     {"Binding::Value::beginEdit", "Binding::Value::performEdit", "Binding::Value::endEdit", "VSTVolumeValue::setGain", "VSTVolumeValue::dbToPosition"},
	     [] { P::getMixer (json::object ()); }},
	    {"recording", "Recording setup: arm, monitor, input, metronome, count-in", {"get_recording_setup", "set_recording_setup"},
	     {"Binding::Value::beginEdit", "Binding::Value::performEdit", "Binding::Value::endEdit", "Binding::ValueProxy::target",
	      "TMetronomeController::create", "UMenuValue::populateMenu", "UMenuValue::updateRange", "UCommandMenuItem::tag"},
	     [] { P::getRecordingSetup (json::object ()); }},
	    {"effects", "Insert effects, plug-in parameters, channel strip, instruments",
	     {"list_plugins", "get_inserts", "set_insert", "get_plugin_params", "set_plugin_params", "get_channel_strip", "set_channel_eq", "set_channel_strip", "set_instrument",
	      "capture_mix_setup", "apply_mix_setup"},
	     {"VstParamValue::plugin", "VstParamValue::index", "PlugIn::parameterHost", "ParameterHost::editController", "UMenuValue::populateMenu", "UMenuValue::updateRange", "UCommandMenuItem::tag"},
	     [] { P::listPlugins (json::object ()); }},
	    {"presets", "Sounds and effect presets (MediaBay)", {"list_presets", "load_preset", "audition_sounds", "find_similar_sounds"},
	     {"FNPath::FNPath", "FNPath::size", "PathToVstPresetMedium::convert", "VstPresetMedium::VstPresetMedium", "VstPresetMedium::size",
	      "VstPresetMedium::kind", "ObjectList::init", "ObjectList::append", "ObjectList::destroy", "MediaApplier::instance", "MediaApplier::apply",
	      "VSTChannel::ofTrack", "VSTChannel::inserts", "InsertSlots::firstFree", "InsertSlots::loadPreset"},
	     [] { P::listPresets ({{"limit", 1}}); }},
	    {"render", "Render and analyze audio", {"export_mix", "analyze_audio", "compare_tracks", "measure_render_variation", "watch_sound", "compare_structure", "export_delivery", "render_contexts", "tune_to_target", "review_mix", "try_mix_experiment"},
	     {"FNPath::FNPath", "FNPath::size", "FNPath::name", "FNPath::folder"},
	     [] {
		     if (!HostBridge::instance ().hasHost ())
			     throw std::runtime_error ("not connected to Cubase");
	     }},
	    {"transport", "Transport, locators, undo, Cubase commands", {"transport", "locators", "undo", "run_command", "list_commands"}, {},
	     [] { cubase ({{"command", "Locators"}, {"action", "Get"}}); }},
	    // no tools of their own to refuse: get_events and wait_for_event work without these, only some events are missing
	    {"events", "Events from Cubase: edits by hand, mixer, playback, selection (get_events, wait_for_event, events/stream)", {},
	     {"IProjectObject2::isSelected", "ITransportDevice3::isRunning"},
	     [] {
		     if (P::transportRunning () < 0)
			     throw std::runtime_error ("Cubase internal 'ITransportDevice3::isRunning' cannot be read: no playback events");
	     }},
	};
	return f;
}

/** Metadata preflight only: never execute or replay a host edit to discover its dependencies. */
static std::vector<std::pair<std::string, json>> recoveryOperations (const json& args);
static std::vector<std::string> metadataFor (const std::string& tool, const json& args = json::object ()) {
    if (tool == "revert_changes") {
        std::set<std::string> ids;
        for (const auto& operation : recoveryOperations (args)) {
            if (operation.first == "revert_changes") continue;
            const auto required = metadataFor (operation.first, operation.second);
            ids.insert (required.begin (), required.end ());
        }
        return {ids.begin (), ids.end ()};
    }
    std::set<std::string> groups;
    for (const auto& f : features ())
        if (std::find (f.tools.begin (), f.tools.end (), tool) != f.tools.end ()) groups.insert (f.id);
    static const std::set<std::string> projectReads = {"project_summary", "get_selection", "analyze_midi", "analyze_structure", "get_track_versions"};
    if (groups.empty () && projectReads.count (tool)) groups.insert ("read_project");
    // Composite tools can call several native subsystems. Their preflight includes
    // those subsystems; simple mixer/read/file requests do not pay for them.
    if (groups.empty () || tool == "create_variations" || tool == "sing_melody" ||
        tool == "audition_sounds" || tool == "find_similar_sounds")
        for (const auto& f : features ()) groups.insert (f.id);
    if (groups.count ("render") || groups.count ("presets") || groups.count ("effects")) {
        groups.insert ("mixer"); groups.insert ("effects");
    }
    if (groups.count ("tracks") || tool == "import_audio" || tool == "import_midi") {
        groups.insert ("mixer"); groups.insert ("effects"); groups.insert ("recording"); groups.insert ("articulations");
    }
    if (tool == "quantize_audio") groups.insert ("render");
    if (tool == "export_midi") groups.insert ("save"); // the default file name comes from the project's file
    if (tool == "follow_chord_track") groups.insert ("edit_midi");
    if (tool == "get_automation" || tool == "write_automation" || tool == "automation_gesture" || tool == "list_automation_targets" ||
        tool == "set_sidechain")
        groups.insert ("effects"); // values of plug-in parameters; what set_sidechain takes back needs the inserts
    if (groups.count ("edit_midi")) groups.insert ("lyrics");
    groups.insert ("read_project"); // recovery and validation read the project, too
    std::set<std::string> ids = {
        "operator new", "MContext::editTarget", "ProjectEdit::addCommand",
        "MTrackList::removeCommand", "MTrackList::insertCommand",
        "TrackVersions::count", "TrackVersions::at", "TrackVersions::active",
        "MAudioEvent::pitchFactor", "MAudioEvent::stretchFactor",
        "CmAttributes::find", "CmObject::attributes", "ScLyricAttrib::text",
        "ScLyricAttrib::tail", "ScLyricAttrib::tailPosition", "ScLyricAttrib::language",
        "CmArray::count", "CmArray::items"
    };
    // Platform resolvers prepare search anchors transitively through these dependencies.
    for (const auto& f : features ())
        if (groups.count (f.id)) ids.insert (f.internals.begin (), f.internals.end ());
    if (groups.count ("tracks") || tool == "create_variations")
        for (auto id : {"MMacroCommand::add", "TrackVersions::activateCommand", "TrackVersions::activateSize", "Switch to Version undo name"}) ids.insert (id);
    if (groups.count ("arrangement"))
        for (auto id : {"MPlayOrderChangeActiveListCommand::create", "MPlayOrderChangeActiveListCommand::track", "MPlayOrderChangeActiveListCommand::chain"}) ids.insert (id);
    if (groups.count ("arrangement"))
        for (auto id : {"projectOf(MTrackEvent)", "CommandManager::registerExecuted"}) ids.insert (id);
    if (groups.count ("edit_midi")) // a note's articulations and lyric go with it
        for (auto id : {"MAddData::MAddData", "MAddData::size"}) ids.insert (id);
    if (tool == "get_chords_and_keys")
        for (auto id : {"MTrackEvent::chordTrackParam", "PChordTrackParam::flags", "PChordTrackParam::mode", "PChordTrackParam::voice"}) ids.insert (id);
    if (tool == "get_arranger" || tool == "export_mix") // export_mix renders an arranger chain, too
        for (auto id : {"MPlayOrderList::name", "CmLinkedList::at", "MPlayRangeTrackEvent::chains",
             "MPlayRangeTrackEvent::activeChain", "MPlayRangeListItem::event", "MPlayRangeListItem::repeats",
             "MPlayRangeListItem::fraction", "MEvent::controller", "IValue2::getInt"}) ids.insert (id);
    if (groups.count ("articulations")) ids.insert ("ExpressionMapPool::list");
    return {ids.begin (), ids.end ()};
}

/** messages that may name the user's tracks or files are not passed on; the resolver's own are */
static std::string safeReason (const std::string& msg)
{
	if (msg.rfind ("Cubase internal '", 0) == 0 || msg.find ("not connected") != std::string::npos)
		return msg;
	return "the read-only check of this feature failed";
}

/** The Cubase edition that runs (edition.h): read once from the application menu and the window titles on the main
 *  thread, kept once it is known. {"edition": "pro"|"artist"|"elements"|"ai"|"le"|"unknown", "why"?}. In the test
 *  host CUBASE_MCP_TEST_EDITION stands in for it (null without it). */
static json editionInfo ()
{
	static std::mutex m;
	static std::string known;
	std::lock_guard<std::mutex> lock (m);
	if (!Compat::build ().inCubase)
	{
		const char* e = getenv ("CUBASE_MCP_TEST_EDITION");
		return {{"edition", e && *e ? json (e) : json (nullptr)}};
	}
	if (!known.empty ())
		return {{"edition", known}};
	std::vector<std::string> menu, windows;
	bool answered = MacUI::runOnMainAnyMode ([&] {
		menu = MacUI::appMenuTitles ();
		for (auto& w : MacUI::windows ())
			windows.push_back (w.title);
	}, 1000);
	std::string why;
	std::string e = answered ? Edition::fromMenuAndWindows (menu, windows, &why) : "unknown";
	if (!answered)
		why = "Cubase's main thread did not answer within 1 s";
	if (e != "unknown")
	{
		known = e;
		return {{"edition", e}};
	}
	return {{"edition", "unknown"}, {"why", why}};
}

static json featureReport (bool discover)
{
	const json ed = editionInfo ().value ("edition", json ());
	const std::string edition = ed.is_string () ? ed.get<std::string> () : "";
	const Compat::Verified* verified = Compat::verifiedBuild (edition);
	const auto& b = Compat::build ();
	json out = json::array ();
	const auto lacks = Edition::lacks (edition);
    const auto resolved = discover ? json::object () : Abi::report ().value ("resolved", json::object ());
	for (auto& f : features ())
	{
		json e = {{"id", f.id}, {"title", f.title}, {"tools", f.tools}};
		if (!b.inCubase)
		{
			e["status"] = "unavailable";
			e["reason"] = "not running in Cubase (test host)";
			out.push_back (e);
			continue;
		}
		json states = json::object ();
        if (discover) states = Abi::probe (f.internals);
        else {
            for (const auto& id : f.internals) {
                auto entry = resolved.find (id);
                states[id] = entry != resolved.end () ? entry->value ("state", "not_used_yet") : "not_used_yet";
            }
        }
		std::vector<std::string> missing;
		for (auto& [id, st] : states.items ())
			if (st == "missing")
				missing.push_back (id);
		std::string probeError;
		if (discover && f.probe)
		{
			std::string err;
			try
			{
				f.probe ();
			}
			catch (const std::exception& x)
			{
				probeError = safeReason (x.what ());
			}
		}
		std::string lacking;
		for (auto& l : lacks)
			if (l.feature == f.id)
				lacking = l.reason;
		if (!lacking.empty ())
		{
			e["status"] = "unavailable";
			e["reason"] = lacking;
		}
		else if (!missing.empty ())
		{
			std::string list;
			for (auto& m : missing)
				list += (list.empty () ? "" : ", ") + m;
#ifdef _WIN32
			e["status"] = "partial";
			e["missing"] = missing;
			e["reason"] = "Only some operations have a Windows implementation. Unavailable dependencies: " + list;
#else
			e["status"] = "unavailable";
			e["reason"] = "This Cubase build (" + b.version + ") changed what the feature needs (" + list + "). Its tools refuse to run "
			              "instead of guessing; all other features keep working. Report it with the 'Cubase version report' issue "
			              "form and this diagnostics output; an update of cubase-mcp brings it back.";
#endif
		}
		else if (!probeError.empty ())
		{
			e["status"] = "unavailable";
			e["reason"] = probeError;
		}
		else if (verified)
		{
			e["status"] = "verified";
			e["evidence"] = std::string (verified->suite) + " (cubase-mcp " + verified->extension + " at " + verified->commit + ", " +
			                verified->date + ")";
		}
        else if (!discover)
        {
            e["status"] = "untested";
            e["reason"] = "Passive status: cached dependency results only; run diagnostics for active feature checks.";
        }
		else if (const Compat::Verified* other = Compat::verifiedOtherVersion (edition))
		{ // the same Cubase build, checked with another version of the extension (issue #43) or in another edition
			e["status"] = "untested";
			std::string where = Edition::displayName (other->edition);
			std::string here = Edition::displayName (edition);
			std::string passed = "Everything this feature needs was found. This Cubase build (" + b.version + ") passed the live suite " +
			                     (where.empty () ? std::string () : "in Cubase " + where + " ") + "with cubase-mcp " + other->extension +
			                     " from sources " + other->source + " (" + other->commit + ", " + other->date + ")";
			if (edition != other->edition)
				e["reason"] = passed + ", not in " + (here.empty () ? std::string ("this edition (not recognised)") : "Cubase " + here) +
				              ": every edition runs the same program, but what an edition offers differs.";
			else
				e["reason"] = passed + ", not with this build (" CUBASE_MCP_VERSION_STR ", sources " + std::string (Compat::sourceHash ()) + ").";
		}
		else
		{
			e["status"] = "untested";
			e["reason"] = "Everything this feature needs was found in this Cubase build (" + b.version + "), but the build has not been "
			              "checked with the live suite yet. It most likely works; please report how it does with the 'Cubase "
			              "version report' issue form.";
		}
		json found = json::object ();
		for (auto& [id, st] : states.items ())
			if (st != "not_used_yet")
				found[id] = st;
		e["internals"] = found;
		out.push_back (e);
	}
	return out;
}

/** quantize_audio with stretched slices: Cubase's time stretch moves an attack by up to a few ms, and not in proportion
 *  to the ratio (élastique in Cubase Pro: under 0.5 ms; Cubase Elements' algorithm: up to 1.6 ms). Render the result,
 *  find each stretched slice's attack, and while one is more than 0.3 ms off: undo the step and quantize again with
 *  the measured shifts (at most 3 passes; the best pass is kept). Stays one undo step. Nothing is undone when the
 *  project changed meanwhile (not by this call). {"worst_ms", "passes", "note"?} */
static json correctStretchedAttacks (const json& args, const P::TimeMap& tm, const std::vector<std::pair<double, double>>& hits,
                                     const json& renderArgs, double sensitivity, json& out)
{
	const double tolerance = 0.0003;
	auto measure = [&] (const json& targets) {
		auto rr = renderMix (renderArgs, tm, "wav");
		auto onsets = Audio::onsets (Audio::read (rr.file), sensitivity);
		std::vector<double> shift;
		for (auto& t : targets)
		{
			double target = t.get<double> (), best = 0, dist = 0.006;
			for (auto& o : onsets)
				if (double d = std::fabs (rr.from + o.at - target); d < dist)
					dist = d, best = target - (rr.from + o.at);
			shift.push_back (best);
		}
		return shift;
	};
	auto worstOf = [] (const std::vector<double>& v) {
		double w = 0;
		for (double x : v)
			w = std::max (w, std::fabs (x));
		return w;
	};
	json targets = out["_targets"];
	std::map<double, double> total; // attack target -> shift applied so far
	std::vector<double> shift = measure (targets);
	double worst = worstOf (shift), first = worst, bestWorst = worst;
	json history = json::array ({std::round (worst * 10000) / 10});
	std::map<double, double> best = total;
	int passes = 0;
	std::string note;
	std::string fpAfter = P::fingerprint (tm); // the project as this call left it
	auto reapply = [&] (const std::map<double, double>& corr) {
		if (P::fingerprint (tm) != fpAfter)
			return std::string ("the project changed during the check (not by this call): nothing was undone, the result stays as it is");
		if (!Introspect::command ("Edit", "Undo", false).value ("executed", false))
			return std::string ("the undo before a correction pass was not executed; the first result stays");
		P::uncountUndoStep (); // the pass replaces the step it took back: one step in Cubase's history
		json a2 = args;
		a2["_corrections"] = json::array ();
		for (auto& [t, s] : corr)
			a2["_corrections"].push_back ({t, s});
		json again = P::quantizeAudio (a2, tm, hits);
		if (again.contains ("error"))
			throw std::runtime_error ("quantize_audio: a correction pass failed after the undo: " + again["error"].get<std::string> () +
			                          " (redo in Cubase brings the first result back)");
		out = again;
		fpAfter = P::fingerprint (tm);
		return std::string ();
	};
	while (worst > tolerance && passes < 3)
	{
		for (size_t i = 0; i < shift.size () && i < targets.size (); ++i)
			total[targets[i].get<double> ()] += shift[i];
		if (note = reapply (total); !note.empty ())
			break;
		++passes;
		targets = out["_targets"];
		shift = measure (targets);
		worst = worstOf (shift);
		history.push_back (std::round (worst * 10000) / 10);
		if (worst < bestWorst)
			bestWorst = worst, best = total;
	}
	if (note.empty () && worst > bestWorst + 1e-4)
	{ // a later pass was worse: back to the best one
		if (note = reapply (best); note.empty ())
		{
			targets = out["_targets"];
			worst = worstOf (measure (targets));
		}
	}
	json t = {{"worst_ms", std::round (worst * 10000) / 10}, {"passes", passes}};
	if (passes)
		t["before_correction_ms"] = std::round (first * 10000) / 10, t["passes_worst_ms"] = history;
	if (!note.empty ())
		t["note"] = note;
	return t;
}

/** The running edition's limits (edition.h): insert slots and sends per channel, tracks per type (null: no limit). */
static json editionLimitsJson ()
{
	const json ed = editionInfo ().value ("edition", json ());
	auto l = Edition::limits (ed.is_string () ? ed.get<std::string> () : "");
	auto n = [] (int v) { return v < 0 ? json (nullptr) : json (v); };
	return {{"insert_slots", l.inserts}, {"sends", l.sends},
	        {"tracks", {{"audio", n (l.audio)}, {"midi", n (l.midi)}, {"instrument", n (l.instrument)}, {"group", n (l.group)}}}};
}

/** Why the running Cubase edition cannot run this tool, or "" (also for an unknown edition: nothing is blocked). */
static std::string editionRefusal (const std::string& tool)
{
	const json ed = editionInfo ().value ("edition", json ());
	const auto lacks = Edition::lacks (ed.is_string () ? ed.get<std::string> () : "");
	if (lacks.empty ())
		return {};
	for (auto& f : features ())
		if (std::find (f.tools.begin (), f.tools.end (), tool) != f.tools.end ())
			for (auto& l : lacks)
				if (l.feature == f.id)
					return l.reason + " Nothing was changed.";
	return {};
}

/** Calls and failures per tool since Cubase started (no arguments, no messages: they may name the user's work). */
static std::mutex gStatsMutex;
static std::map<std::string, std::pair<int, int>> gToolStats;
static std::map<std::string, std::pair<std::string, std::string>> gClientActivity; // client -> last successful call (UTC), its tool

/** cubase_status "clients": who called successfully, newest first (names only, no arguments) */
static json clientActivity ()
{
	std::lock_guard<std::mutex> lock (gStatsMutex);
	json out = json::array ();
	for (auto& [n, v] : gClientActivity)
		out.push_back ({{"name", n}, {"last_success", v.first}, {"last_tool", v.second}});
	std::sort (out.begin (), out.end (), [] (const json& a, const json& b) { return a["last_success"].get<std::string> () > b["last_success"].get<std::string> (); });
	return out;
}

#ifndef _WIN32
static std::string macosVersion ()
{
	char buf[64] = {0};
	size_t n = sizeof (buf);
	return sysctlbyname ("kern.osproductversion", buf, &n, nullptr, 0) == 0 ? buf : "";
}
#endif

static json diagnostics ()
{
	const auto& b = Compat::build ();
	const json ed = editionInfo ().value ("edition", json ());
	const Compat::Verified* v = Compat::verifiedBuild (ed.is_string () ? ed.get<std::string> () : "");
	json usage = json::object ();
	{
		std::lock_guard<std::mutex> lock (gStatsMutex);
		for (auto& [name, c] : gToolStats)
			usage[name] = {{"calls", c.first}, {"failed", c.second}};
	}
	json feats = featureReport ();
	json summary = json::object ();
	for (auto& f : feats)
		summary[f["id"].get<std::string> ()] = f["status"];
	return {{"watcher", Watch::status ()}, {"cubase_mcp", CUBASE_MCP_VERSION_STR},
	        {"source_hash", Compat::sourceHash ()},
	        {"cubase", {{"version", b.inCubase ? json (b.version) : json (nullptr)}, {"build_uuid", b.uuid}, {"arch", b.arch}, {"edition", editionInfo ()["edition"]}, {"verified_build", v != nullptr},
	                      {"verified_with", v ? json ({{"edition", v->edition}, {"extension", v->extension}, {"commit", v->commit}, {"source", v->source}, {"date", v->date}, {"suite", v->suite}}) : json (nullptr)}}},
#ifdef _WIN32
	        {"platform", b.platform},
#else
	        {"macos", macosVersion ()},
#endif
	        {"connected", HostBridge::instance ().connected ()},
	        {"debug_tools", debugEnabled ()},
	        {"summary", summary},
	        {"features", feats},
	        {"parameter_names", ProjectApi::parameterNameSources ()},
	        {"tool_usage", usage},
	        {"contains", "versions, feature checks, which Cubase internals were found and how, tool call counts. No project or "
	                     "track names, file paths, musical content, tool arguments or error texts."}};
}

//------------------------------------------------------------------------
// Recovery: what a change did to the project and how to take it back. Every successful call of a tool that can
// change the project gets a "recovery" object:
//   kind        undo       only steps in Cubase's undo history: `undo` with steps = undo_steps takes it back
//               restore    not in the undo history; the calls in "restore" put the previous values back
//               partial    "restore" puts back only what "note" says
//               lost       something listed in "lost" cannot be reconstructed (any undo steps / restore calls
//                          still take back the rest)
//               unchanged  the call changed nothing
//               unknown    the effect on the project is not known (e.g. run_command)
//   undo_steps  steps this call actually added to Cubase's undo history (counted, also when it failed half-way)
//   restore     [{tool, arguments}] to run in this order
//   lost        what cannot be restored
//------------------------------------------------------------------------


static json restoreCall (const char* tool, json args) { return {{"tool", tool}, {"arguments", std::move (args)}}; }

/** the element of a list whose 'key' is 'value' (a copy: callers pass temporaries) */
static std::optional<json> findIn (const json& list, const char* key, const json& value)
{
	if (list.is_array ())
		for (auto& e : list)
			if (e.is_object () && e.contains (key) && e[key] == value)
				return e;
	return std::nullopt;
}

static void addRestore (json& rec, json call)
{
	if (!rec.contains ("restore"))
		rec["restore"] = json::array ();
	rec["restore"].push_back (std::move (call));
	if (rec.value ("kind", "") != "lost" && rec.value ("kind", "") != "partial")
		rec["kind"] = "restore";
}

static void addLost (json& rec, const std::string& what)
{
	if (!rec.contains ("lost"))
		rec["lost"] = json::array ();
	rec["lost"].push_back (what);
	rec["kind"] = "lost";
}

static std::string lower (std::string s);

/** old parameter values for the changed ones: [{index, normalized}]. Names match as applyParams matches them (case
    ignored); a changed parameter without an old value makes the recovery partial. */
static json oldParams (const json& before, const json& changes, json& rec)
{
	json out = json::array ();
	for (auto& c : changes)
	{
		std::optional<json> p;
		if (c.contains ("index"))
			p = findIn (before, "index", c["index"]);
		else if (c.contains ("name") && c["name"].is_string () && before.is_array ())
			for (auto& e : before)
				if (e.is_object () && e.contains ("name") && e["name"].is_string () && lower (e["name"]) == lower (c["name"]))
				{
					p = e;
					break;
				}
		if (p && p->contains ("normalized"))
			out.push_back ({{"index", (*p)["index"]}, {"normalized", (*p)["normalized"]}});
		else
		{
			if (!rec.contains ("lost"))
				rec["lost"] = json::array ();
			rec["lost"].push_back ("the old value of parameter " + c.value ("name", json (c.value ("index", json ()))).dump ());
			rec["kind"] = "partial";
		}
	}
	return out;
}

/** the lane a write_automation call addresses, as {track, param} (param from 'param' or target.kind), or
 *  {track, target} for a send level or plug-in parameter */
static json autoLane (const json& a)
{
	if (a.contains ("target") && a["target"].is_object ())
	{
		std::string k = a["target"].value ("kind", "");
		if (k == "send" || k == "plugin")
			return {{"track", a.value ("track", json ())}, {"target", a["target"]}};
	}
	std::string param = a.value ("param", "");
	if (param.empty () && a.contains ("target") && a["target"].is_object ())
		param = a["target"].value ("kind", "");
	return {{"track", a.value ("track", json ())}, {"param", param.empty () ? "volume" : param}};
}

/** the lane an applied automation_gesture wrote: the target's lane (a dip without target: volume) */
static json gestureLane (const json& a)
{
	if (a.contains ("target") && a["target"].is_object ())
	{
		std::string k = a["target"].value ("kind", "");
		if (k == "send" || k == "plugin")
			return {{"track", a.value ("track", json ())}, {"target", a["target"]}};
	}
	std::string kind = a.contains ("target") && a["target"].is_object () ? a["target"].value ("kind", "") : (a.value ("gesture", "") == "dip" ? "volume" : "");
	return {{"track", a.value ("track", json ())}, {"param", kind.empty () ? "volume" : kind}};
}

/** the whole lane, exact: to spot a later hand edit of it, and to write it back when undo is unsafe */
static json autoLaneBefore (const json& a)
{
	if (a.value ("dry_run", false))
		return json ();
	json q = autoLane (a);
	q["_exact"] = true;
	json r = checked (P::getAutomation (q, timeMap ()));
	json pts = json::array ();
	for (auto& p : r.value ("points", json::array ()))
		pts.push_back ({{"t", p.value ("t", 0.0)}, {"normalized", p.value ("normalized", 0.0)}});
	json out = {{"lane", r.contains ("lane")}, {"read", r.value ("read", false)}, {"points", pts}};
	if (!r.contains ("lane"))
	{ // the value the channel plays without a lane: playback of a new lane moves it, a revert puts it back
		const json tg = r.value ("target", json::object ());
		if (q.contains ("target") && tg.value ("kind", "") == "plugin" && tg.contains ("index") && tg.contains ("normalized"))
			out["static"] = {{"tool", "set_plugin_params"},
			                 {"arguments", {{"track", q["track"]}, {"slot", tg["slot"]}, {"params", json::array ({{{"index", tg["index"]}, {"normalized", tg["normalized"]}}})}}}};
		else if (q.contains ("target") && tg.value ("kind", "") == "send" && r.contains ("static_value"))
			out["static"] = {{"tool", "set_send"}, {"arguments", {{"track", q["track"]}, {"slot", tg["slot"]}, {"volume_db", r["static_value"]}}}};
		else if (!q.contains ("target") && (q.value ("param", "") == "volume" || q.value ("param", "") == "pan") && r.contains ("static_value"))
			out["static"] = {{"tool", "set_mixer"},
			                 {"arguments", {{"track", q["track"]}, {q["param"] == "volume" ? "volume_db" : "pan", r["static_value"]}}}};
	}
	// Cubase can provide an empty default volume lane. Reading the
	// first automation point moves the fader even without playback.
	if (q.value ("param", "") == "volume" && pts.empty () && !r.value ("read", false))
	{
		auto m = checked (P::getMixer ({{"track", q.at ("track")}, {"_exact", true}})).at ("channels").at (0);
		out["static"] = {{"tool", "set_mixer"}, {"arguments", {{"track", m.at ("id")}, {"volume_db", m.at ("volume_db")}}}};
	}
	return out;
}

static void autoLaneAfter (const json& args, const json& b, const json& out, json& rec)
{
	if (out.value ("dry_run", false))
	{
		rec = nullptr; // a preview changes nothing
		return;
	}
	const json lane = autoLane (args);
	if (b.is_object () && b.contains ("points") && b["points"].size () <= 500 && !out.contains ("lane_removed"))
	{ // when undo is unsafe later (other edits on top): write the old points back, if the lane is still as left
		json pts = json::array ();
		for (auto& p : b["points"])
			pts.push_back ({{"pos", seconds (p.value ("t", 0.0))}, {"normalized", p.value ("normalized", 0.0)}});
		json r = lane;
		r.update ({{"mode", "replace"}, {"from", "0s"}, {"to", "999999s"}, {"keep_outside", false}, {"read", b.value ("read", true)}});
		if (!pts.empty ())
			r["points"] = pts;
		rec["selective"] = json::array ({restoreCall ("write_automation", r)});
	}
	if (out.contains ("read_before") && out.contains ("read") && out["read_before"] != out["read"])
	{
		json r = lane;
		r["read"] = out["read_before"];
		if (rec.value ("kind", "") == "undo" || rec.value ("undo_steps", 0) > 0)
			rec["after_undo"] = json::array ({restoreCall ("write_automation", r)});
		else
			addRestore (rec, restoreCall ("write_automation", r));
	}
	if (!out.value ("lane_created", false) && out.value ("read", false) && b.contains ("static") &&
	    b.at ("static").at ("arguments").contains ("volume_db") && rec.contains ("after_undo"))
	{
		rec["after_undo"].push_back (b.at ("static"));
		if (rec.contains ("selective"))
			rec["selective"].push_back (b.at ("static"));
	}
	if (out.value ("lane_created", false))
	{ // not in the undo history: removed after the whole revert (the removal is an undo step of its own,
	  // which must not land between the undo batches), and only while the lane is still empty
		json r = lane;
		r["remove_lane"] = true;
		r["_if_empty"] = true;
		json cleanup = json::array ({restoreCall ("write_automation", r)});
		if (b.is_object () && b.contains ("static"))
		{
#ifdef _WIN32
			// A mixer edit can create an empty automation lane on Windows,
			// even when the value is unchanged. Remove the empty lane last.
			cleanup.insert (cleanup.begin (), b["static"]);
#else
			cleanup.push_back (b["static"]);
#endif
		}
		rec["after_revert"] = std::move (cleanup);
	}
}

//------------------------------------------------------------------------
// Mix findings and experiments (issue #59)
//------------------------------------------------------------------------
/** a listening loop around [from, to): whole bars, pre-roll and tail in bars, ready for the locators */
static json listenLoop (const P::TimeMap& tm, const json& from, const json& to, int pre, int tail)
{
	double a = tm.secondsToBeats (tm.parsePosition (from)), b = tm.secondsToBeats (tm.parsePosition (to));
	double l = tm.barStartBeats (a + 1e-6);
	for (int i = 0; i < pre && l > 0; ++i)
		l = tm.barStartBeats (std::max (0.0, l - 1e-6));
	double r = tm.barStartBeats (b - 1e-6);
	if (r < b - 1e-6)
		r += tm.barLengthBeats (r);
	for (int i = 0; i < tail; ++i)
		r += tm.barLengthBeats (r);
	json left = tm.format (tm.beatsToSeconds (std::max (0.0, l))), right = tm.format (tm.beatsToSeconds (r));
	return {{"left", left}, {"right", right}, {"call", restoreCall ("locators", {{"left", left}, {"right", right}})}};
}

/** a try_mix_experiment call from an experiment of mix_review.h, with its preview */
static json experimentCall (const json& e)
{
	json args = {{"track", e["track"]}, {"from", e["from"]}, {"to", e["to"]}, {"amount", e["amount"]}};
	if (e.value ("kind", "dip") != "dip")
		args["kind"] = e["kind"];
	for (const char* k : {"band", "freq_hz"})
		if (e.contains (k))
			args[k] = e[k];
	return {{"tool", "try_mix_experiment"}, {"arguments", args}, {"why", e["why"]}, {"preview", e.value ("preview", json ())}};
}

static json reviewMix (const json& a)
{
	auto tm = timeMap ();
	const int pre = std::clamp (a.value ("pre_roll_bars", 1), 0, 8), tail = std::clamp (a.value ("tail_bars", 1), 0, 8);
	json range = json::object ();
	for (const char* k : {"from", "to"})
		if (a.contains (k))
			range[k] = a[k];
	const bool withTracks = a.contains ("tracks") && a["tracks"].is_array () && a["tracks"].size () >= 2;
	if (a.contains ("tracks") && !withTracks)
		throw std::runtime_error ("tracks: 2 to 12 tracks to look for competition between (each one is a render), or leave it out");
	// the mix, per bar: clipping, stereo, level, band balance, crest
	auto r = renderMix (range, tm, "wav");
	Audio::Buffer buf = Audio::read (r.file);
	auto segs = barSegments (tm, r.from, r.from + buf.seconds ());
	if (segs.empty ())
		segs = Audio::evenSegments (buf.seconds ());
	auto stats = Audio::segmentStats (buf, segs);
	Audio::BandFrames mixFrames = Audio::bandFrames (buf);
	auto mixBands = Audio::segmentBands (mixFrames, segs);
	auto bandMap = [] (const std::vector<std::string>& names, const std::vector<double>& v) {
		std::map<std::string, double> m;
		for (size_t j = 0; j < names.size () && j < v.size (); ++j)
			m[names[j]] = v[j];
		return m;
	};
	std::vector<MixReview::Bar> bars;
	for (size_t i = 0; i < segs.size (); ++i)
		bars.push_back ({tm.format (r.from + segs[i].from), tm.format (r.from + segs[i].to), stats[i], bandMap (mixFrames.bands, mixBands[i])});
	json mixRes = Audio::analyze (buf);
	throwIfCancelled ();
	// the tracks against each other (one render each), measured over the same bars
	json cmp;
	std::map<std::string, std::string> ids;
	std::vector<MixReview::TrackBars> trackBars;
	if (withTracks)
	{
		json c = a;
		c["from"] = tm.format (r.from);
		c["to"] = tm.format (r.to);
		for (const char* k : {"focus", "max_findings", "pre_roll_bars", "tail_bars"})
			c.erase (k);
		std::vector<TrackSegments> per;
		cmp = compareTracks (c, &segs, &per);
		const json& tracks = cmp["tracks"];
		for (size_t k = 0; k < tracks.size () && k < a["tracks"].size (); ++k)
		{
			std::string name = tracks[k]["track"].get<std::string> ();
			std::string id = a["tracks"][k].is_string () ? a["tracks"][k].get<std::string> () : a["tracks"][k].dump ();
			ids[name] = id;
			if (k < per.size ())
			{
				MixReview::TrackBars tb {name, id, per[k].stats, {}};
				for (auto& v : per[k].bands)
					tb.bands.push_back (bandMap (per[k].bandNames, v));
				trackBars.push_back (std::move (tb));
			}
		}
	}
	MixReview::Options o;
	o.maxFindings = (size_t)std::clamp (a.value ("max_findings", 6), 1, 20);
	if (a.contains ("focus"))
		o.focus = a["focus"].is_string () ? a["focus"].get<std::string> () : a["focus"].dump ();
	json res = MixReview::findings (bars, cmp, ids, o, trackBars);
	for (auto& f : res["findings"])
	{
		f["listen"] = listenLoop (tm, f["range"]["from"], f["range"]["to"], pre, tail);
		if (f.value ("experiment", json ()).is_object ())
			f["experiment"] = experimentCall (f["experiment"]);
		if (f.contains ("alternatives"))
			for (auto& e : f["alternatives"])
				e = experimentCall (e);
	}
	json checked = json::array ({"clipping per bar of the mix", "stereo correlation and width per bar of the mix",
	                             "level spikes and jumps between bars (RMS)", "low end, 2-6 kHz and 6-20 kHz share per bar against the range's median",
	                             "peak-to-RMS per bar against the range's median"});
	if (withTracks)
		checked.push_back ("competition in a frequency band where the given tracks sound at the same time, and which of them carries a finding");
	json out = {{"from", tm.format (r.from)}, {"to", tm.format (r.to)},
	            {"mix", {{"file", r.file}, {"integrated_lufs", mixRes["loudness"]["integrated_lufs"]}, {"peak_dbfs", mixRes["level"]["peak_dbfs"]}}},
	            {"findings", res["findings"]},
	            {"checked", checked},
	            {"not_checked", json::array ({"tonal balance against a reference (compare_reference)", "arrangement, timing, tuning",
	                                          "masking inside a single track", "true peaks between samples"})}};
	if (!withTracks)
		out["hint"] = "tracks: [two or more tracks] also looks for band competition between them and names the track behind a finding "
		              "(one render each), so more findings get an experiment";
	if (bars.size () < MixReview::kMinBarsForBaseline)
		out["baseline"] = "fewer than " + std::to_string (MixReview::kMinBarsForBaseline) +
		                  " bars: the comparisons with the rest of the range (tonal build-up, width, dynamics) need a longer range";
	if (res["more"].get<int> () > 0)
		out["more"] = res["more"];
	out["note"] = res["findings"].empty () ? "Nothing to report in what was checked; that is not a verdict on the mix."
	                                       : "Findings are ordered by how much they stand out; each has a loop to listen to "
	                                         "(listen.call sets the locators), what to listen for and, where one track can be "
	                                         "changed, a reversible experiment with a preview of what it touches (experiment: only "
	                                         "the passage; alternatives may change the whole track and say so). Measured facts and "
	                                         "suggestions are kept apart; the suggestions are judgment calls. Ignoring a finding "
	                                         "changes nothing.";
	return out;
}

/** the channel EQ of a track, exact (for the eq_cut experiment and its recovery) */
static json channelEqExact (const json& track)
{
	return checked (P::getChannelStrip ({{"track", track}, {"params", false}, {"_exact", true}})).value ("eq", json::object ());
}

/** a band type that removes a range (high or low pass, cut, notch): taking it over would lose far more than a
 *  bell, and its gain says nothing about what it does */
static bool eqFilterBand (const json& b)
{
	std::string t = lower (b.value ("type", std::string ()));
	return t.find ("pass") != std::string::npos || t.find ("cut") != std::string::npos || t.find ("notch") != std::string::npos;
}

/** the band an eq_cut experiment takes: one that is off first (2 and 3, the parametric middle, then 1 and 4); when
 *  all four are on, the one that does least now (smallest |gain|) among the middle bands, then among 1 and 4 (which
 *  may not offer Parametric II); never a pass, cut or notch filter. Its old setting is put back exactly by the
 *  recovery. 0 = none can be taken. */
static int eqCutBand (const json& eq, bool* occupied)
{
	const json bands = eq.value ("bands", json::array ());
	*occupied = false;
	for (int n : {2, 3, 1, 4})
		if (auto b = findIn (bands, "band", n); b && !b->value ("on", true))
			return n;
	for (auto group : {std::vector<int> {2, 3}, std::vector<int> {1, 4}})
	{
		int best = 0;
		double least = 1e9;
		for (int n : group)
			if (auto b = findIn (bands, "band", n); b && !eqFilterBand (*b))
			{
				double g = std::fabs (b->value ("gain_db", 0.0));
				if (g < least - 1e-9)
					least = g, best = n;
			}
		if (best)
		{
			*occupied = true;
			return best;
		}
	}
	return 0;
}

constexpr double kExperimentQ = 1.4; // about one octave: wide enough to be heard as tone, narrow enough to stay in the band

/** One reversible experiment, measured on the mix of [from, to) before and after: a section-local level dip
 *  (volume automation) or a cut on a free band of the channel EQ (whole track: previewed until confirmed). */
static json tryMixExperiment (const json& a)
{
	const std::string kind = a.value ("kind", std::string ("dip"));
	if (kind != "dip" && kind != "eq_cut")
		throw std::runtime_error ("kind: dip (a level dip in the passage) or eq_cut (a cut on a channel EQ band, whole track)");
	if (!a.contains ("track") || !a.contains ("from") || !a.contains ("to"))
		throw std::runtime_error ("track, from and to (or section): the passage to try it in");
	double amount = a.value ("amount", kind == "dip" ? -2.0 : -3.0);
	if (!(amount >= -12 && amount <= -0.5))
		throw std::runtime_error ("amount: a dip of -0.5 to -12 dB (a boost is not offered as an experiment)");
	std::string band = a.value ("band", std::string ());
	double freq = 0;
	if (kind == "eq_cut")
	{
		if (a.contains ("freq_hz"))
			freq = a["freq_hz"].get<double> ();
		else if (!band.empty ())
			freq = MixReview::cutHz (band);
		else
			throw std::runtime_error ("eq_cut needs 'band' or 'freq_hz': where to cut");
		if (!(freq >= 20 && freq <= 20000))
			throw std::runtime_error ("freq_hz: 20 to 20000");
	}
	const bool confirmed = flagArg (a, "confirm_whole_track");
	auto tm = timeMap ();
	json range = {{"from", a["from"]}, {"to", a["to"]}};
	const std::string fromS = tm.format (tm.parsePosition (a["from"])), toS = tm.format (tm.parsePosition (a["to"]));

	// eq_cut: the band it would take, and a preview that changes nothing until confirmed
	json eqBefore, change, oldBand;
	int eqBand = 0;
	if (kind == "eq_cut")
	{
		eqBefore = channelEqExact (a["track"]);
		if (eqBefore.value ("bypass", false))
			throw std::runtime_error ("the channel EQ of this track is bypassed: a cut there would not be heard. Nothing was changed");
		bool occupied = false;
		if (a.contains ("eq_band"))
		{ // the client's choice (e.g. the musician names the band to use)
			eqBand = (int)num (a["eq_band"], 0);
			if (eqBand < 1 || eqBand > 4 || !findIn (eqBefore.value ("bands", json::array ()), "band", eqBand))
				throw std::runtime_error ("eq_band: 1 to 4, a band of the channel EQ. Nothing was changed");
			occupied = findIn (eqBefore["bands"], "band", eqBand)->value ("on", false);
			if (occupied && eqFilterBand (*findIn (eqBefore["bands"], "band", eqBand)))
				throw std::runtime_error ("eq_band " + std::to_string (eqBand) + " is a " + findIn (eqBefore["bands"], "band", eqBand)->value ("type", std::string ("filter")) +
				                          " in use: the experiment does not take over a pass, cut or notch filter. Nothing was changed");
		}
		else
			eqBand = eqCutBand (eqBefore, &occupied);
		if (!eqBand)
			throw std::runtime_error ("no band of this track's channel EQ can be used: every band is on and is a pass, cut or notch filter "
			                          "(or the EQ could not be read). Nothing was changed; try kind dip");
		oldBand = *findIn (eqBefore["bands"], "band", eqBand);
		change = {{"band", eqBand}, {"on", true}, {"type", "Parametric II"}, {"freq_hz", freq}, {"gain_db", amount}, {"q", kExperimentQ}};
		json shownOld = oldBand;
		shownOld.erase ("_normalized");
		json preview = {{"kind", "eq_cut"},
		                {"track", a["track"]},
		                {"would_set", change},
		                {"band_now", shownOld},
		                {"replaces_band_in_use", occupied},
		                {"scope", "WHOLE TRACK: the channel EQ acts on every bar, not only " + fromS + " to " + toS + " (only that range is measured)"},
		                {"measured_range", {{"from", fromS}, {"to", toS}}}};
		if (occupied)
			preview["band_note"] = "All bands are on (or this band was asked for): band " + std::to_string (eqBand) +
			                       " is taken over while the experiment lasts, so its current setting (band_now) is not heard "
			                       "and the measurement includes losing it. revert_changes puts it back exactly.";
		if (!confirmed)
			return {{"applied", false},
			        {"preview", preview},
			        {"note", "Nothing was changed. This experiment changes the whole track, not only the passage: call again with "
			                 "confirm_whole_track: true to try it (renders before and after; revert_changes takes it back), or use "
			                 "kind dip for a change limited to the passage."}};
	}

	tStages = 3;
	tStage = 0;
	auto measure = [&] (json& res) {
		auto r = renderMix (range, tm, "wav");
		Audio::Buffer b = Audio::read (r.file);
		res = Audio::analyze (b);
		res["file"] = r.file;
		++tStage;
		return b;
	};
	json resB, resA;
	Audio::Buffer before = measure (resB);
	throwIfCancelled ();
	json g, lane, laneBefore;
	if (kind == "dip")
	{
		lane = gestureLane ({{"track", a["track"]}, {"gesture", "dip"}});
		laneBefore = autoLaneBefore (lane);
		g = runDirect ("automation_gesture", {{"track", a["track"]}, {"gesture", "dip"}, {"from", a["from"]}, {"to", a["to"]}, {"amount", amount}, {"apply", true}});
	}
	else
		g = runDirect ("set_channel_eq", {{"track", a["track"]}, {"bands", json::array ({change})}});
	Audio::Buffer afterBuf;
	try
	{
		throwIfCancelled ();
		afterBuf = measure (resA);
	}
	catch (...)
	{ // not measured: the change is taken back, so a cancelled or failed experiment leaves nothing behind
		std::vector<json> calls;
		if (kind == "dip")
		{
			json rec = json::object ();
			autoLaneAfter (lane, laneBefore, g.value ("written", json::object ()), rec);
			for (auto& c : rec.value ("selective", json::array ()))
				calls.push_back (c);
		}
		else
			calls.push_back (restoreCall ("set_channel_eq", {{"track", a["track"]}, {"bands", json::array ({oldBand})}}));
		for (auto& c : calls)
			try
			{
				runDirect (c["tool"], c["arguments"]);
			}
			catch (const std::exception&)
			{
			}
		throw;
	}
	json cmp = Audio::compare (before, resB, afterBuf, resA);
	auto bandLevel = [&] (const json& res) -> json {
		for (auto& b : res["spectrum"]["bands"])
			if (b.value ("band", "") == band)
				return b["level_db"];
		return nullptr;
	};
	auto at = [] (const json& res, const char* group, const char* key) { return res.value (group, json::object ()).value (key, json ()); };
	json measured = {{"loudness_change_lu", cmp.value ("loudness_lu", json ())},
	                 {"mix_before", {{"file", resB["file"]}, {"integrated_lufs", resB["loudness"]["integrated_lufs"]}}},
	                 {"mix_after", {{"file", resA["file"]}, {"integrated_lufs", resA["loudness"]["integrated_lufs"]}}},
	                 {"difference_db", cmp.value ("difference_db", json ())},
	                 {"peak_dbfs", {{"before", at (resB, "level", "peak_dbfs")}, {"after", at (resA, "level", "peak_dbfs")}}},
	                 {"crest_db", {{"before", at (resB, "level", "crest_db")}, {"after", at (resA, "level", "crest_db")}}}};
	if (resB.contains ("stereo") && resA.contains ("stereo"))
		measured["stereo_correlation"] = {{"before", at (resB, "stereo", "correlation")}, {"after", at (resA, "stereo", "correlation")}};
	if (!band.empty ())
		measured["band"] = {{"band", band}, {"before_db", bandLevel (resB)}, {"after_db", bandLevel (resA)}};
	json exp = {{"kind", kind}, {"track", a["track"]}, {"from", fromS}, {"to", toS}, {"amount_db", amount}};
	json written;
	json limits = json::array ();
	if (kind == "dip")
	{
		written = g.value ("written", json ());
		exp["scope"] = "only the passage (volume automation; the lane is kept outside it)";
		limits.push_back ("a dip lowers the whole track in this passage, in every band, not only where it competed");
	}
	else
	{
		written = {{"eq_band", eqBand}, {"set", change}, {"eq", g.value ("eq", json ())}};
		exp["freq_hz"] = freq;
		exp["scope"] = "WHOLE TRACK: the channel EQ acts on every bar; only the passage was measured";
		limits.push_back ("the cut acts on the whole track: listen to other passages too before keeping it");
	}
	limits.push_back ("the numbers say what changed in the mix, not whether it sounds better: listen to the loop");
	json out = {{"experiment", exp},
	            {"written", written},
	            {"measured", measured},
	            {"listen", listenLoop (tm, a["from"], a["to"], 1, 1)},
	            {"decide", {{"keep", kind == "dip" ? "nothing to do: the dip stays" : "nothing to do: the EQ band stays on"},
	                        {"discard", kind == "dip" ? "revert_changes with this answer's change_set: the volume lane goes back as it was (inside begin_changes that is the whole named set)"
	                                                  : "revert_changes with this answer's change_set: the EQ band goes back exactly as it was before the experiment; "
	                                                    "if the band was changed by hand since, the revert reports a conflict and keeps it"}}},
	            {"limits", limits}};
	if (kind == "dip")
		for (const char* k : {"lane_created", "read", "verified"})
			if (g.contains (k))
				out[k] = g[k];
	return out;
}

static const std::map<std::string, Recovery>& recoveries ()
{
	static const std::map<std::string, Recovery> m = {
	    {"save_project", // writes a file; the open project's content stays as it is
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (!out.value ("saved", false))
			      return;
		      rec["note"] = out.value ("replaced_earlier_save", false)
		                        ? "The project itself did not change. The earlier state of its file was replaced, and undo does not bring that back."
		                        : "The project itself did not change; a new file was written.";
	      }}},
	    {"set_mixer",
	     {[] (const json& a) { return P::getMixer ({{"track", a["track"]}, {"_exact", true}})["channels"].at (0); },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      json r = {{"track", b["id"]}};
		      for (const char* f : {"volume_db", "pan", "mute", "solo", "output", "automation_read", "automation_write"})
			      if (a.contains (f))
				      r[f] = b.value (f, json ());
		      addRestore (rec, restoreCall ("set_mixer", r));
	      }}},
	    {"set_recording_setup",
	     {[] (const json&) { return P::getRecordingSetup (json::object ()); },
	      [] (const json&, const json& b, const json& out, json& rec) {
		      json r = RecordingSetup::restoring (b, out);
		      if (r.empty ())
			      rec["kind"] = "unchanged";
		      else
			      addRestore (rec, restoreCall ("set_recording_setup", r));
	      }}},
	    {"set_send",
	     {[] (const json& a) { return P::getSends ({{"track", a["track"]}, {"_exact", true}}); },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      auto old = findIn (b.value ("sends", json ()), "slot", a["slot"]);
		      json r = {{"track", a["track"]}, {"slot", a["slot"]}};
		      if (old)
			      for (const char* f : {"destination", "volume_db", "on", "pre_fader"})
				      r[f] = old->value (f, json ());
		      else
			      r["destination"] = nullptr;
		      addRestore (rec, restoreCall ("set_send", r));
	      }}},
	    {"set_channel_eq",
	     {[] (const json& a) { return P::getChannelStrip ({{"track", a["track"]}, {"params", false}, {"_exact", true}})["eq"]; },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      json r = {{"track", a["track"]}};
		      if (a.contains ("bands"))
		      {
			      json bands = json::array ();
			      for (auto& band : a["bands"])
				      if (auto old = findIn (b.value ("bands", json ()), "band", band.value ("band", json ())))
					      bands.push_back (*old);
			      r["bands"] = bands;
		      }
		      if (a.contains ("bypass"))
			      r["bypass"] = b.value ("bypass", false);
		      addRestore (rec, restoreCall ("set_channel_eq", r));
	      }}},
	    {"set_plugin_params",
	     {[] (const json& a) { return P::getPluginParams ({{"track", a["track"]}, {"slot", a["slot"]}, {"_exact", true}}); },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      json old = oldParams (b.value ("params", json ()), a["params"], rec);
		      addRestore (rec, restoreCall ("set_plugin_params", {{"track", a["track"]}, {"slot", a["slot"]}, {"params", old}}));
	      }}},
	    {"set_channel_strip",
	     {[] (const json& a) { return P::getChannelStrip ({{"track", a["track"]}, {"params", true}, {"_exact", true}}); },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (!out.contains ("module")) // bypass of all modules
		      {
			      addRestore (rec, restoreCall ("set_channel_strip", {{"track", a["track"]}, {"bypass", b.value ("modules_bypass", false)}}));
			      return;
		      }
		      std::string kind = out["module"].value ("kind", "");
		      auto old = findIn (b.value ("modules", json ()), "kind", kind);
		      json was = old ? old->value ("module", json ()) : json ();
		      json now = out["module"].value ("module", json ());
		      if (was != now)
		      {
			      if (was.is_null ())
			      {
				      addRestore (rec, restoreCall ("set_channel_strip", {{"track", a["track"]}, {"module", kind}, {"load", nullptr}, {"discard", true}}));
				      if (b.contains ("modules_bypass"))
					      addRestore (rec, restoreCall ("set_channel_strip", {{"track", a["track"]}, {"bypass", b.at ("modules_bypass")}}));
			      }
			      else
				      addLost (rec, "the settings of the " + was.get<std::string> () + " module (" + kind + ")");
			      return;
		      }
		      json r = {{"track", a["track"]}, {"module", kind}};
		      if (a.contains ("bypass") && old)
			      r["bypass"] = old->value ("bypass", false);
		      if (a.contains ("params") && old)
			      r["params"] = oldParams (old->value ("params", json ()), a["params"], rec);
		      if (r.size () > 2)
			      addRestore (rec, restoreCall ("set_channel_strip", r));
	      }}},
	    {"set_insert",
	     {[] (const json& a) {
		      json state = checked (P::getInserts ({{"track", a["track"]}}));
		      // Removing a newly added processor also discards its settings.
		      // Do not compare display strings, meters or read-only parameters.
		      if (a.contains ("plugin") && !a["plugin"].is_null ())
			      for (auto& slot : state.at ("inserts"))
				      if (slot.at ("slot") == a.at ("slot"))
				      {
					      json params = P::getPluginParams ({{"track", a["track"]}, {"slot", a["slot"]}, {"_exact", true}});
					      if (!params.contains ("params"))
						      throw std::runtime_error ("cannot verify insert parameters");
					      for (auto& p : params.at ("params"))
						      if (!p.value ("read_only", false))
							      slot["settings"].push_back ({p.at ("index"), p.at ("normalized")});
				      }
		      return state;
	      },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      auto old = findIn (b.value ("inserts", json ()), "slot", a["slot"]);
		      auto now = findIn (out.value ("inserts", json ()), "slot", a["slot"]);
		      json was = old ? old->value ("plugin", json ()) : json ();
		      json is = now ? now->value ("plugin", json ()) : json ();
		      if (was != is)
		      {
			      if (was.is_null ())
				      addRestore (rec, restoreCall ("set_insert", {{"track", a["track"]}, {"slot", a["slot"]}, {"plugin", nullptr}, {"discard", true}}));
			      else
				      addLost (rec, "the settings of " + was.get<std::string> () + " in insert slot " + a["slot"].dump ());
			      return;
		      }
		      if (a.contains ("bypass") && old)
			      addRestore (rec, restoreCall ("set_insert", {{"track", a["track"]}, {"slot", a["slot"]}, {"bypass", old->value ("bypass", false)}}));
	      }}},
	    {"load_preset",
	     {[] (const json& a) { return P::getInserts ({{"track", a["track"]}}); },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (out.contains ("slot"))
		      {
			      auto old = findIn (b.value ("inserts", json ()), "slot", out["slot"]);
			      if (old && !old->value ("plugin", json ()).is_null ())
				      addLost (rec, "the settings of " + (*old)["plugin"].get<std::string> () + " in insert slot " + out["slot"].dump ());
			      else
				      addRestore (rec, restoreCall ("set_insert", {{"track", a["track"]}, {"slot", out["slot"]}, {"plugin", nullptr}, {"discard", true}}));
			      return;
		      }
		      json was = b.value ("instrument", json ());
		      if (!was.is_null ())
			      addLost (rec, "the instrument " + was.get<std::string> () + " and its sound");
		      else
			      addRestore (rec, restoreCall ("set_instrument", {{"track", a["track"]}, {"plugin", nullptr}, {"discard", true}}));
	      }}},
	    {"sing_melody", // the notes are undo steps, the instrument is not
	     {[] (const json& a) { return P::getInserts ({{"track", a["track"]}}); },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      json was = b.value ("instrument", json ());
		      if (was.is_null ())
			      addRestore (rec, restoreCall ("set_instrument", {{"track", a["track"]}, {"plugin", nullptr}, {"discard", true}}));
		      else if (was != kSinger)
			      addLost (rec, "the instrument " + was.get<std::string> () + " and its sound");
	      }}},
	    {"set_instrument",
	     {[] (const json& a) { return P::getInserts ({{"track", a["track"]}}); },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (out.value ("unchanged", false))
			      return;
		      json was = b.value ("instrument", json ());
		      if (!was.is_null ())
			      addLost (rec, "the instrument " + was.get<std::string> () + " and its settings");
		      else
			      addRestore (rec, restoreCall ("set_instrument", {{"track", a["track"]}, {"plugin", nullptr}, {"discard", true}}));
	      }}},
	    {"set_sidechain",
	     {[] (const json& a) {
		      if (a.contains ("slot"))
		      {
			      auto e = findIn (P::getInserts ({{"track", a["track"]}})["inserts"], "slot", a["slot"]);
			      return e && e->contains ("sidechain") ? (*e)["sidechain"] : json ();
		      }
		      json strip = P::getChannelStrip ({{"track", a["track"]}, {"params", false}});
		      std::string want = a.value ("module", "");
		      for (auto& m : strip.value ("modules", json::array ()))
			      if (m.value ("kind", "") == want || (m.value ("module", json ()).is_string () && m["module"] == want))
				      return m.value ("sidechain", json ());
		      return json ();
	      },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      if (!b.is_object ())
		      {
			      rec["kind"] = "unknown";
			      rec["note"] = "the side-chain state before the call could not be read";
			      return;
		      }
		      json r = {{"track", a["track"]}, {"active", b.value ("active", false)}};
		      r[a.contains ("slot") ? "slot" : "module"] = a.contains ("slot") ? a["slot"] : a["module"];
		      // Reopen the input without auto-allocating a source in the
		      // first free slot. Restore each feed in its original slot by ID.
		      if (b.value ("active", false) && b.value ("input", json ()).is_string ())
			      r["sources"] = json::array ();
		      addRestore (rec, restoreCall ("set_sidechain", r));
		      for (auto& src : b.value ("sources", json::array ()))
			      addRestore (rec, restoreCall ("set_send", {{"track", src.at ("track_id")}, {"slot", src.at ("slot")},
			                                                 {"destination", b.at ("input")}, {"volume_db", src.at ("volume_db")},
			                                                 {"on", src.at ("on")}, {"pre_fader", src.at ("pre_fader")}}));
	      }}},
	    {"locators",
	     {[] (const json& a) {
		      if (!a.contains ("left"))
			      return json ();
		      json state = cubase ({{"command", "Locators"}, {"action", "Get"}});
		      auto tm = timeMap ();
		      for (auto k : {"left", "right"})
			      state[k] = std::llround (tm.secondsToBeats (state.at (std::string (k) + "_locator_time").get<double> ()) * MidiFile::kWritePpq);
		      return state;
	      },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      if (!a.contains ("left"))
		      {
			      rec = nullptr; // only read
			      return;
		      }
		      addRestore (rec, restoreCall ("locators", {{"left", std::to_string (b.value ("left_locator_time", 0.0)) + "s"},
		                                                 {"right", std::to_string (b.value ("right_locator_time", 0.0)) + "s"}}));
	      }}},
	    {"set_expression_map", // the Inspector's map choice is not an undo step
	     {[] (const json& a) { return checked (P::trackExpressionMap (a.at ("track"))); },
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (!out.value ("changed", false))
		      {
			      rec["kind"] = "unchanged";
			      return;
		      }
		      addRestore (rec, restoreCall ("set_expression_map", {{"track", out.value ("track_id", "")}, {"map", out.value ("previous", json ())}}));
		      if (out.contains ("created")) // after the track has its previous map again, the new one is unused
			      addRestore (rec, restoreCall ("delete_expression_map", {{"map", out["created"]}}));
	      }}},
	    {"delete_expression_map",
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      addLost (rec, "the expression map " + out.value ("deleted", std::string ()) + " with its " +
		                        std::to_string (out.value ("articulations", 0)) + " articulations");
	      }}},
	    {"follow_chord_track", // the transposition when a track starts following is an undo step; the setting is not
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (out.value ("dry_run", false))
		      {
			      rec = nullptr;
			      return;
		      }
		      if (!out.contains ("previous"))
			      return;
		      json call = restoreCall ("follow_chord_track", {{"tracks", out["previous"]}});
		      if (rec.value ("kind", "") == "undo" || rec.value ("undo_steps", 0) > 0)
		      { // a track that still follows when its transposition is undone gets the notes from Cubase's follow reference
			      // again (after a restart that is the transposed notes): switch it off first, so the undo restores them
			      json off = json::array ();
			      for (auto& t : out.value ("tracks", json::array ()))
				      if (t.value ("undo_steps", 0) > 0)
					      off.push_back ({{"track", t.value ("track_id", "")}, {"mode", "off"}});
			      if (!off.empty ())
				      rec["before_undo"] = json::array ({restoreCall ("follow_chord_track", {{"tracks", off}})});
			      rec["after_undo"] = json::array ({call});
		      }
		      else
			      addRestore (rec, call);
	      }}},
	    {"write_arranger_chain", // the chain edits are undo steps; arranger mode is not in the undo history
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (out.value ("dry_run", false))
		      {
			      rec = nullptr;
			      return;
		      }
		      const json prev = out.contains ("previous") ? out["previous"].value ("arranger_mode", json ()) : json ();
		      if (!prev.is_boolean () || out.value ("arranger_mode", json ()) == prev)
			      return;
		      json call = restoreCall ("write_arranger_chain", {{"arranger_mode", prev}});
		      if (rec.value ("kind", "") == "undo" || rec.value ("undo_steps", 0) > 0)
			      rec["after_undo"] = json::array ({call});
		      else
			      addRestore (rec, call);
	      }}},
	    {"set_tempo",
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (out.contains ("previous_fixed_tempo"))
			      addRestore (rec, restoreCall ("set_tempo", {{"bpm", out["previous_fixed_tempo"]}}));
	      }}},
	    {"undo",
	     {nullptr,
	      [] (const json& a, const json&, const json& out, json& rec) {
		      bool redo = a.value ("redo", false);
		      int n = out.value (redo ? "redone" : "undone", 0);
		      if (n > 0)
			      addRestore (rec, restoreCall ("undo", {{"steps", n}, {"redo", !redo}}));
	      }}},
	    {"write_automation", {autoLaneBefore, autoLaneAfter}}, // the points are one undo step; read (R) is not in the undo history
	    {"automation_gesture", // a gesture that was applied is a write_automation on the target's lane
	     {[] (const json& a) {
		      if (!a.value ("apply", false))
			      return json ();
		      json lane = gestureLane (a);
		      if (!a.contains ("target") && a.value ("gesture", "") != "dip")
		      { // the target is found by the gesture: ask it first (a preview changes nothing)
			      json q = a;
			      q["apply"] = false;
			      json pv = P::automationGesture (q, timeMap ());
			      if (pv.contains ("error") || !pv.contains ("target"))
				      return json ();
			      json id = json::object ();
			      for (const char* k : {"kind", "slot", "destination", "plugin", "index", "param_id"})
				      if (pv["target"].contains (k))
					      id[k] = pv["target"][k];
			      lane = id["kind"] == "volume" || id["kind"] == "pan" ? json {{"track", a.value ("track", json ())}, {"param", id["kind"]}}
			                                                          : json {{"track", a.value ("track", json ())}, {"target", id}};
		      }
		      json b = autoLaneBefore (lane);
		      if (b.is_object ())
			      b["_lane"] = lane;
		      return b;
	      },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (!out.contains ("written"))
		      {
			      rec = nullptr; // a preview
			      return;
		      }
		      autoLaneAfter (b.is_object () && b.contains ("_lane") ? b["_lane"] : gestureLane (a), b, out["written"], rec);
	      }}},
	    {"try_mix_experiment", // a dip on the volume lane, like an applied automation_gesture; or a channel EQ band,
	                           // like set_channel_eq (not an undo step: the old band is put back with its setter)
	     {[] (const json& a) {
		      if (a.value ("kind", std::string ("dip")) == "eq_cut")
			      return flagArg (a, "confirm_whole_track") ? json {{"eq", channelEqExact (a.value ("track", json ()))}} : json ();
		      return autoLaneBefore (gestureLane ({{"track", a.value ("track", json ())}, {"gesture", "dip"}}));
	      },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (a.value ("kind", std::string ("dip")) == "eq_cut")
		      {
			      if (!out.contains ("written"))
			      {
				      rec = nullptr; // a preview changes nothing
				      return;
			      }
			      auto old = findIn (b.value ("eq", json::object ()).value ("bands", json::array ()), "band", out["written"].value ("eq_band", json ()));
			      if (old)
				      addRestore (rec, restoreCall ("set_channel_eq", {{"track", a["track"]}, {"bands", json::array ({*old})}}));
			      else
				      addLost (rec, "the EQ band's values before the experiment (not read)");
			      return;
		      }
		      autoLaneAfter (gestureLane ({{"track", a.value ("track", json ())}, {"gesture", "dip"}}), b, out.value ("written", json::object ()), rec);
	      }}},
	    {"tune_to_target", // mixer and plug-in values are not undo steps: the old value is put back with its setter
	     {[] (const json& a) { return json {{"value", tuneControl (a).read ()}}; },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (!out.value ("final", json::object ()).value ("changed", false))
			      return; // not reached and put back, or left alone after a hand move: nothing of the trial's remains
		      addRestore (rec, tuneControl (a).restoreCall (b["value"].get<double> ()));
	      }}},
	    {"apply_mix_setup", // each applied step carries its own setter's recovery; they run newest first
	     {[] (const json& a) {
		      json chans = json::array ();
		      if (a.value ("apply", false))
			      for (auto& m : a.value ("mapping", json::array ()))
				      chans.push_back (captureChannel (m.value ("to", json ())));
		      return json {{"channels", chans}};
	      },
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (!out.contains ("applied"))
		      {
			      rec = nullptr; // a plan only
			      return;
		      }
		      const json& chans = out.value ("channels", json::array ());
		      json parts = json::array (); // per applied step, newest first: a revert compares each on its own (#61)
		      for (auto c = chans.rbegin (); c != chans.rend (); ++c)
		      {
			      const json& steps = (*c).value ("steps", json::array ());
			      for (auto st = steps.rbegin (); st != steps.rend (); ++st)
			      {
				      if ((*st).value ("status", std::string ()) != "applied")
					      continue;
				      parts.push_back ({{"channel", chans.size () - 1 - (size_t)(c - chans.rbegin ())},
				                        {"area", (*st).value ("area", std::string ())},
				                        {"slot", (*st).value ("slot", json ())},
				                        {"what", (*st).value ("what", std::string ())},
				                        {"restore", (*st).value ("restore", json::array ())}});
				      for (auto& r : (*st).value ("restore", json::array ()))
					      addRestore (rec, r);
				      for (auto& l : (*st).value ("lost", json::array ()))
					      addLost (rec, l.get<std::string> ());
			      }
		      }
		      if (!rec.is_null () && !parts.empty ())
			      rec["parts"] = parts;
	      }}},
	    {"create_variations", // a preview writes each candidate and undoes it: only what could not be undone stays
	     {nullptr,
	      [] (const json&, const json&, const json& out, json& rec) {
		      if (!out.contains ("previews"))
			      return;
		      int left = out.value ("history_steps_left", 0);
		      rec["undone_in_call"] = out.value ("undone_in_call", 0);
		      if (left == 0 && out.value ("all_restored", false))
			      rec = {{"kind", "unchanged"}, {"undo_steps", 0}, {"note", "previews were written, rendered and undone"}};
		      else
		      {
			      rec["kind"] = "undo";
			      rec["undo_steps"] = left;
			      rec["note"] = "a preview could not be undone safely: its write and the restore stay in Cubase's history";
		      }
	      }}},
	    {"import_audio", // Cubase's CreateTracks service records one undo step (checked with Cubase 16.0.5); the
	                     // counter only sees the extension's own transactions
	     {nullptr,
	      [] (const json&, const json&, const json&, json& rec) {
		      rec["undo_steps"] = rec.value ("undo_steps", 0) + 1;
		      rec["kind"] = "undo";
	      }}},
	    {"transport",
	     {nullptr,
	      [] (const json& a, const json&, const json&, json& rec) {
		      if (a.value ("action", "") != "record")
		      {
			      rec = nullptr; // playing and moving the cursor change nothing in the project
			      return;
		      }
		      rec["kind"] = "unknown";
		      rec["note"] = "what gets recorded becomes an undo step in Cubase when recording stops";
	      }}},
	    {"run_command",
	     {nullptr,
	      [] (const json& a, const json&, const json&, json& rec) {
		      if (a.value ("check_only", false))
		      {
			      rec = nullptr;
			      return;
		      }
		      rec["kind"] = "unknown";
		      rec["note"] = "Cubase commands act on the selection; whether this one is an undo step depends on the command "
		                    "(Cubase's Edit menu shows the next undo step)";
	      }}},
	};
	return m;
}

/** Tools that never change the project (renders restore what they solo; transport only plays and moves the cursor). */
static bool flagArg (const json& a, const char* key);
static std::string stringArg (const json& a, const char* key);

/** One change at a time: undo steps counted across a call belong to it. */
static std::timed_mutex gChangeMutex;

//------------------------------------------------------------------------
bool debugEnabled ()
{
#ifdef _WIN32
	return false; // no raw debug calls on Windows
#else
	if (const char* e = getenv ("CUBASE_MCP_DEBUG"))
		if (*e && strcmp (e, "0") != 0)
			return true;
	const char* home = getenv ("HOME");
	if (!home)
		return false;
	// a regular file of the user's (not a folder, not a link): no tool can create one there (outputFolderRefusal),
	// so a client cannot switch the debug tools on for itself
	struct stat st {};
	return lstat ((std::string (home) + "/Library/Application Support/cubase-mcp/debug").c_str (), &st) == 0 && S_ISREG (st.st_mode) &&
	       st.st_uid == getuid ();
#endif
}

json list ()
{
	json out = json::array ();
	bool dbg = debugEnabled ();
	for (auto& t : tools ())
	{
		if (t.debug && !dbg)
			continue;
		if (t.name == "sing_melody" && !pluginBundleInstalled (kSinger, true))
			continue;
		out.push_back ({{"name", t.name},
		                {"title", t.title},
		                {"description", t.description},
		                {"inputSchema", t.input},
		                {"annotations",
		                 {{"readOnlyHint", t.hints.readOnly},
		                  {"destructiveHint", t.hints.destructive},
		                  {"idempotentHint", t.hints.idempotent},
		                  {"openWorldHint", false}}}});
	}
	return out;
}

//------------------------------------------------------------------------
// Change sets and activity history (issues #9, #10). Local, in memory, bounded; nothing leaves the machine.
//------------------------------------------------------------------------
struct ChangeRecord
{
	int seq = 0;
	std::string time, client, project, tool, title, set;
	std::string connection; // the instance of the client that made it
	json args, fullArgs, scope;
	json recovery = json::object (), result = json::object (); // result: ids the call created (note_ids, part_id, id)
	json afterSnap;               // the values the call left (for restore-kind records), to spot later hand edits
	bool hasAfter = false, ok = true, reverted = false;
	std::set<int> restoredParts; // completed apply_mix_setup steps survive a partial revert
	bool revertedByUndo = false;  // reverted by undoing its steps (else they are still in Cubase's history)
	std::string error;
	int undo = 0;
	std::string fpAfter;          // project content fingerprint after the call
	unsigned long long handEdits = 0; // Watch::handEdits after the call: a later hand edit makes undo unsafe
};

struct ChangeSet
{
	std::string id, name, client, project, status = "open", started, finished;
	std::string connection; // which instance of the client owns it while open (issue #33)
	bool named = false;
	std::vector<int> records; // seqs
	std::string previewedPlan; // the plan the last revert preview showed (issue #24): a confirm of another plan is refused
};

static std::mutex gHistMutex;
static std::deque<ChangeRecord> gHistory;
static std::deque<ChangeSet> gSets;
static std::map<std::string, std::string> gOpenSet; // client connection (clientKey) -> named set id
static int gSeq = 0, gSetSeq = 0;
thread_local std::string tClient = "unknown client";
thread_local std::string tConnection;
static thread_local std::string tClientKey;
void setClientKey (const std::string& key) { tClientKey = key; }
static std::mutex gConnectionsMutex;
static std::map<std::string, std::string> gLastConnection; // client label -> the connection that called last
void setClient (const std::string& name, const std::string& connection)
{
	tClient = name.empty () ? "unknown client" : name;
	tConnection = connection.empty () || connection == tClient ? tClient : tClient + " @ " + connection;
	std::lock_guard<std::mutex> l (gConnectionsMutex);
	gLastConnection[tClient] = tConnection;
}
/** the connection that called last under this label (debug_event's default), or the label */
static std::string connectionOf (const std::string& label)
{
	std::lock_guard<std::mutex> l (gConnectionsMutex);
	auto it = gLastConnection.find (label);
	return it == gLastConnection.end () ? label : it->second;
}
std::string clientKey () { return tConnection.empty () ? tClient : tConnection; }
std::string client () { return tClient; }

static std::string nowIso ()
{
	time_t t = time (nullptr);
	char b[32];
	strftime (b, sizeof (b), "%Y-%m-%dT%H:%M:%S", localtime (&t));
	return b;
}

static ChangeSet* findSet (const std::string& id)
{
	for (auto& c : gSets)
		if (c.id == id)
			return &c;
	return nullptr;
}
static ChangeRecord* findRecord (int seq)
{
	for (auto& r : gHistory)
		if (r.seq == seq)
			return &r;
	return nullptr;
}

// Copy the operations while holding the history mutex; resolve metadata only
// after releasing it. Restore-only previews must not prepare unrelated editing APIs.
static std::vector<std::pair<std::string, json>> recoveryOperations (const json& args) {
    std::vector<std::pair<std::string, json>> out;
    std::lock_guard<std::mutex> lock (gHistMutex);
    if (const auto* set = findSet (args.value ("change_set", ""))) {
        for (int seq : set->records) if (const auto* r = findRecord (seq); r && !r->reverted) {
            out.emplace_back (r->tool, r->fullArgs);
            for (auto key : {"restore", "before_undo"})
                for (const auto& call : r->recovery.value (key, json::array ()))
                    if (call.contains ("tool")) out.emplace_back (call.at ("tool"), call.value ("arguments", json::object ()));
        }
    }
    return out;
}

/** compact, musician-readable arguments: big lists are counted, not copied */
static json briefArgs (const json& a)
{
	json o = json::object ();
	for (auto& [k, v] : a.items ())
		if (v.is_array () && v.size () > 4)
			o[k] = std::to_string (v.size ()) + " items";
		else if (v.is_object () && v.dump ().size () > 120)
			o[k] = "{...}";
		else
			o[k] = v;
	return o;
}

static std::string recordSummary (const ChangeRecord& r)
{
	std::string s = r.title;
	for (const char* k : {"track", "name", "tracks", "bpm", "volume_db", "pan", "from", "to", "start", "plugin", "slot", "strength", "grid"})
		if (r.args.contains (k))
			s += std::string (" ") + k + "=" + (r.args[k].is_string () ? r.args[k].get<std::string> () : r.args[k].dump ());
	if (!r.ok)
		s += " (failed)";
	return s;
}

static json setJson (const ChangeSet& c, bool details)
{
	json recs = json::array ();
	int undo = 0;
	std::set<std::string> kinds;
	for (int seq : c.records)
		if (auto r = findRecord (seq))
		{
			undo += r->undo;
			kinds.insert (r->recovery.value ("kind", r->ok ? "unknown" : "failed"));
			json j = {{"seq", r->seq}, {"summary", recordSummary (*r)}, {"title", r->title}, {"scope", r->scope}, {"recovery", r->recovery.value ("kind", "")}, {"undo_steps", r->undo}};
			if (!r->ok)
				j["error"] = r->error;
			if (r->reverted)
				j["reverted"] = true;
			if (details)
			{
				j["tool"] = r->tool;
				j["arguments"] = r->args;
				j["time"] = r->time;
				if (!r->recovery.is_null ())
					j["recovery_details"] = r->recovery;
			}
			recs.push_back (j);
		}
	json j = {{"change_set", c.id}, {"name", c.name}, {"status", c.status}, {"client", c.client}, {"project", c.project}, {"started", c.started}, {"changes", recs.size ()},
	          {"undo_steps", undo}, {"recovery_kinds", kinds}};
	if (recs.size () < c.records.size ())
	{ // issue #25: the history keeps the last 500 changes; older ones of this set are gone and cannot be taken back here
		j["missing_from_history"] = c.records.size () - recs.size ();
		j["recovery_incomplete"] = true;
	}
	if (!c.finished.empty ())
		j["finished"] = c.finished;
	j["records"] = recs;
	return j;
}

// A track undo would discard non-undoable mixer edits. Compare the whole
// imported channel, including writable insert parameters and automation switches.
// Keep the expensive per-channel plug-in reads outside the history lock. The
// native batch resolves recording, mixer and expression-map state in one session.
using Owners = std::map<std::string, bool>;
static json ownedChannels (const Owners& targets)
{
    json result = json::object ();
    for (auto it = targets.begin (); it != targets.end (); )
    {
        Owners batch;
        while (it != targets.end () && batch.size () < RecoverySnapshot::channelBatch)
            batch.insert (*it++);
        auto rows = P::recoveryChannels (batch);
        for (const auto& target : batch)
        {
            const auto& id = target.first;
            result[id] = nullptr;
            if (!rows.contains (id)) continue;
            try
            {
                result[id] = captureChannel (id, &rows.at (id));
            }
            catch (const std::exception&) {} // fail closed for this channel
        }
    }
    return result;
}

static json ownedChannelState (const std::string& id, bool instrument = false)
{
    return ownedChannels ({{id, instrument}}).at (id);
}

// Only touched by serialized project mutations under gChangeMutex. The cached
// values never participate in a live read for undo, rendering or analysis.
static RecoverySnapshot::Notes gExpectedNotes;

/** Called for every call that can change the project, after it ran. */
static std::string recordChange (const Tool& t, const json& a, const Result& res, int undo, const json& afterSnap, bool hasAfter,
                                 const std::string& setAtStart = "")
{
	ChangeRecord r;
	r.time = nowIso ();
	r.client = tClient;
	r.connection = clientKey ();
	r.tool = t.name;
	r.title = t.title;
	r.args = briefArgs (a);
	r.scope = CubaseMcp::changeScope (a); // before history-size limits abbreviate arrays
	json slim = a; // an inline mix setup is not needed to check or take the change back (the mapping is)
	if (slim.contains ("recipe") && slim["recipe"].is_object ())
		slim["recipe"] = "(inline)";
	std::string full = slim.dump ();
	r.fullArgs = full.size () <= 4000 ? slim : r.args;
	r.ok = !res.isError;
	r.error = res.isError ? utf8Prefix (res.text, 300) : "";
	r.undo = undo;
	r.afterSnap = afterSnap;
	r.hasAfter = hasAfter;
	if (!res.isError)
	{
		r.recovery = res.structured.value ("recovery", json::object ());
		// steps Cubase records that the extension's counter does not see (import_audio: Cubase's CreateTracks service)
		// steps the call took back itself (create_variations previews) are not in Cubase's history any more
		if (r.recovery.contains ("undone_in_call") && r.recovery["undone_in_call"].is_number_integer ())
			r.undo = std::max (0, r.undo - r.recovery["undone_in_call"].get<int> ());
		if (r.recovery.contains ("undo_steps") && r.recovery["undo_steps"].is_number_integer ())
			r.undo = std::max (r.undo, r.recovery["undo_steps"].get<int> ());
		if (!r.recovery.is_object ())
			r.recovery = json::object ();
		for (const char* k : {"note_ids", "part_id", "part_created", "id", "mode", "removed"})
			if (res.structured.contains (k))
				r.result[k] = res.structured[k];
		auto own = [&] (const std::string& id, bool instrument = false) {
			if (!id.empty ())
				r.result["owned_channels"][id] = ownedChannelState (id, instrument);
		};
		if (t.name == "import_audio" && res.structured.contains ("track"))
		{
			r.result["id"] = res.structured.at ("track").value ("id", "");
			own (r.result["id"]);
		}
		if (t.name == "import_midi" && !a.contains ("track") && a.value ("type", "instrument") == "instrument")
			for (auto& tr : res.structured.value ("tracks", json::array ()))
				own (tr.value ("track_id", ""), true);
		if (t.name == "add_track" || t.name == "duplicate_track")
		{
			auto type = res.structured.value ("type", a.value ("type", ""));
			if (type == "audio" || type == "instrument" || type == "group" || type == "fx")
				own (res.structured.value ("id", ""), type == "instrument");
			if (res.structured.contains ("created_folder_id"))
				r.result["created_folder_id"] = res.structured.at ("created_folder_id");
		}
		if (t.name == "set_expression_map" && res.structured.contains ("created"))
			r.result["created"] = res.structured.at ("created");
	}
	try
	{
		r.project = P::projectId ();
		if (RevertPlan::needsFingerprint (r.undo))
        {
            auto tm = timeMap ();
            auto written = t.name == "write_notes" ? res.structured.value ("track_id", "") : std::string ();
            if (r.ok && !setAtStart.empty () && (t.name == "add_track" || !written.empty ()))
            {
                gExpectedNotes.prepare (r.project, setAtStart, tm.describe ().dump (), Watch::handEdits (false), written);
                r.fpAfter = P::fingerprint (tm, false, &gExpectedNotes);
            }
            else
            {
                gExpectedNotes = {};
                r.fpAfter = P::fingerprint (tm);
            }
        }
        r.handEdits = Watch::handEdits (false);
        if (r.ok && t.name == "write_notes" && res.structured.contains ("written_notes")) {
            r.result["notes"] = res.structured.at ("written_notes");
            r.result["track"] = res.structured.value ("track_id", "");
        }
	}
    catch (const std::exception&)
    {
        gExpectedNotes = {};
    }
    std::lock_guard<std::mutex> lock (gHistMutex);
    r.seq = ++gSeq;
	ChangeSet* set = nullptr;
	if (!setAtStart.empty ())
	{ // the set that was open when the call began, even if it was ended meanwhile
		set = findSet (setAtStart);
		if (set && set->project != r.project && !r.project.empty ())
			set = nullptr;
	}
	if (auto o = gOpenSet.find (r.connection); !set && o != gOpenSet.end ())
	{
		set = findSet (o->second);
		if (set && set->project != r.project && !r.project.empty ())
		{ // another project is open now: the set ends with the project it was made in
			set->status = "closed: another project was opened";
			set->finished = r.time;
			gOpenSet.erase (o);
			set = nullptr;
		}
	}
	if (!set)
	{ // a call outside a named set is a change set of its own
		ChangeSet c;
		c.id = "cs_" + std::to_string (++gSetSeq);
		c.name = t.title;
		c.client = r.client;
		c.connection = r.connection;
		c.project = r.project;
		c.started = c.finished = r.time;
		c.status = "finished";
		gSets.push_back (c);
		set = &gSets.back ();
	}
	r.set = set->id;
	set->records.push_back (r.seq);
	if (r.ok)
	{
		json ev = {{"by", "client"}, {"client", r.client}, {"tool", r.tool}, {"change_set", set->id}, {"summary", r.client + ": " + recordSummary (r)}};
		if (!r.project.empty ())
			ev["project"] = {{"id", r.project}};
		if (set->named)
			ev["change_set_name"] = set->name;
		Events::emit ("project.edited", ev, r.client, r.connection);
	}
	std::string setId = set->id;
	gHistory.push_back (std::move (r));
	while (gHistory.size () > 500)
		gHistory.pop_front ();
	while (gSets.size () > 100)
	{
		if (gSets.front ().status == "open")
			gOpenSet.erase (gSets.front ().connection);
		gSets.pop_front ();
	}
	return setId;
}

static json beginChanges (const json& a)
{
	std::string name = a.value ("name", "");
	if (name.empty ())
		throw std::runtime_error ("'name': what the changes are for, e.g. \"Punchier chorus\"");
	std::string project;
	try
	{
		project = P::projectId ();
	}
	catch (const std::exception&)
	{
	}
	std::lock_guard<std::mutex> lock (gHistMutex);
	json out;
	if (auto o = gOpenSet.find (clientKey ()); o != gOpenSet.end ())
		if (auto prev = findSet (o->second))
		{
			prev->status = "finished";
			prev->finished = nowIso ();
			out["finished_previous"] = prev->id;
		}
	ChangeSet c;
	c.id = "cs_" + std::to_string (++gSetSeq);
	c.name = name;
	c.client = tClient;
	c.connection = clientKey ();
	c.project = project;
	c.started = nowIso ();
	c.named = true;
	gSets.push_back (c);
	gOpenSet[clientKey ()] = c.id;
	out["change_set"] = c.id;
	out["name"] = name;
	out["note"] = "Changes by this client now go into this set until end_changes. revert_changes takes the set back as a whole.";
	return out;
}

static json endChanges (const json&)
{
	// Never call the host with the history mutex held.
	std::vector<std::pair<int, json>> imports;
	{
		std::lock_guard<std::mutex> lock (gHistMutex);
		if (auto o = gOpenSet.find (clientKey ()); o != gOpenSet.end ())
			if (auto* set = findSet (o->second))
				for (int seq : set->records)
					if (auto* r = findRecord (seq); r && r->result.contains ("owned_channels"))
						imports.emplace_back (seq, r->result.at ("owned_channels"));
	}
    Owners targets;
    for (const auto& entry : imports)
        for (const auto& ch : entry.second.items ())
            targets[ch.key ()] |= ch.value ().contains ("expression_map");
    const auto fresh = ownedChannels (targets);
    for (auto& entry : imports)
        for (auto& ch : entry.second.items ())
            if (!ch.value ().is_null ()) ch.value () = fresh.at (ch.key ());
	std::lock_guard<std::mutex> lock (gHistMutex);
	auto o = gOpenSet.find (clientKey ());
	if (o == gOpenSet.end ())
		throw std::runtime_error ("no change set is open for this client (begin_changes starts one)");
	ChangeSet* c = findSet (o->second);
	gOpenSet.erase (o);
	if (!c)
		throw std::runtime_error ("the change set was dropped from the history (too old)");
	for (auto& entry : imports)
		if (auto* r = findRecord (entry.first); r && r->set == c->id)
			r->result["owned_channels"] = std::move (entry.second);
	c->status = "finished";
	c->finished = nowIso ();
	return setJson (*c, false);
}

static json listChanges (const json& a)
{
	std::lock_guard<std::mutex> lock (gHistMutex);
	if (a.contains ("change_set"))
	{
		ChangeSet* c = findSet (a["change_set"].get<std::string> ());
		if (!c)
			throw std::runtime_error ("unknown change set " + a["change_set"].dump ());
		return setJson (*c, true);
	}
	int limit = std::clamp (a.value ("limit", 10), 1, 100);
	json sets = json::array ();
	for (auto it = gSets.rbegin (); it != gSets.rend () && (int)sets.size () < limit; ++it)
	{
		json j = setJson (*it, false);
		if (j["records"].size () > 6)
		{
			json first = json::array ();
			for (size_t i = 0; i < 6; ++i)
				first.push_back (j["records"][i]);
			j["records"] = first;
			j["more_records"] = "list_changes with change_set for all";
		}
		sets.push_back (j);
	}
	return {{"change_sets", sets}, {"total", gSets.size ()}, {"kept", "the last 100 change sets and 500 changes, in memory until Cubase quits"}};
}

/** runs a tool's handler directly: no recording, no lock (the revert holds it) */
static const std::vector<Tool>& tools ();
static json runDirect (const std::string& name, const json& args)
{
	auto it = std::find_if (tools ().begin (), tools ().end (), [&] (const Tool& t) { return t.name == name; });
	if (it == tools ().end ())
		throw std::runtime_error ("internal: no tool " + name);
	return it->run (withMarkers (*it, checkArgs (*it, args)));
}

//------------------------------------------------------------------------
// Mix setups (issue #61): capture channels as a local recipe, plan and apply it on other channels
//------------------------------------------------------------------------
/** One channel as a mix setup holds it: level, pan, output, inserts with their writable parameters, EQ, strip modules,
 *  sends; exact values (for restores and comparisons). Read only. */
static json captureChannel (const json& track, const json* owner)
{
    json m = owner ? owner->at ("mixer") : checked (P::getMixer ({{"track", track}, {"_exact", true}}))["channels"].at (0);
	json ch = {{"key", m.value ("track", std::string ())},
	           {"id", m.value ("id", std::string ())},
	           {"mixer", {{"volume_db", m.value ("volume_db", json ())}, {"pan", m.value ("pan", json ())}, {"output", m.value ("output", json ())}}}};
	json ins = checked (P::getInserts ({{"track", track}}));
	json inserts = json::array ();
	for (auto& i : ins.value ("inserts", json::array ()))
	{
		json e = {{"slot", i["slot"]}, {"plugin", i.value ("plugin", json ())}, {"bypass", i.value ("bypass", false)}};
		if (i.contains ("class_id"))
			e["class_id"] = i["class_id"]; // the plug-in's identity (issue #61)
		json ps = json::array ();
		for (auto& p : checked (P::getPluginParams ({{"track", track}, {"slot", i["slot"]}, {"_exact", true}})).value ("params", json::array ()))
			if (!p.value ("read_only", false))
			{
				json q = {{"index", p["index"]}, {"name", p.value ("name", std::string ())}, {"normalized", p["normalized"]}, {"value", p.value ("value", json ())}};
				for (const char* k : {"param_id", "units"})
					if (p.contains (k))
						q[k] = p[k];
				ps.push_back (q);
			}
		e["params"] = ps;
		if (i.contains ("sidechain"))
			e["sidechain"] = i["sidechain"];
		inserts.push_back (e);
	}
	ch["inserts"] = inserts;
	if (ins.value ("instrument", json ()).is_string ())
		ch["instrument"] = ins["instrument"];
	json strip = checked (P::getChannelStrip ({{"track", track}, {"params", true}, {"_exact", true}}));
	if (owner)
    {
        for (auto key : {"mute", "solo", "automation_read", "automation_write"})
            if (m.contains (key)) ch["mixer"][key] = m[key];
        for (auto key : {"recording", "expression_map"})
            if (owner->contains (key)) ch[key] = owner->at (key);
        ch["modules_bypass"] = strip.value ("modules_bypass", false);
    }
    ch["eq"] = strip.value ("eq", json::object ());
	json mods = json::array ();
	for (auto& md : strip.value ("modules", json::array ()))
	{
		json e = {{"kind", md.value ("kind", std::string ())}, {"module", md.value ("module", json ())}};
		if (md.value ("module", json ()).is_string ())
		{
			e["bypass"] = md.value ("bypass", false);
			json ps = json::array ();
			for (auto& p : md.value ("params", json::array ()))
				if (!p.value ("read_only", false))
					ps.push_back ({{"index", p["index"]}, {"name", p.value ("name", std::string ())}, {"normalized", p["normalized"]}, {"value", p.value ("value", json ())}});
			e["params"] = ps;
			if (md.contains ("sidechain"))
				e["sidechain"] = md["sidechain"];
		}
		mods.push_back (e);
	}
	ch["strip"] = mods;
	ch["sends"] = checked (P::getSends ({{"track", track}, {"_exact", true}})).value ("sends", json::array ());
	return ch;
}

static std::filesystem::path recipeDir ()
{
#ifdef _WIN32
	return windowsData () / "recipes";
#else
	const char* home = getenv ("HOME");
	return std::filesystem::path (home ? home : "/tmp") / "Library/Application Support/cubase-mcp/recipes";
#endif
}

/** the lanes of a channel that have automation points: volume, pan, mute, "send 2", "StereoDelay: Mix" (#61) */
static std::vector<std::string> automatedLanes (const json& track)
{
	std::vector<std::string> out;
	try
	{
		json at = runDirect ("list_automation_targets", {{"track", track}, {"limit", 500}});
		for (auto& l : at.value ("lanes", json::array ()))
			if (l.value ("points", 0) > 0)
				out.push_back (l["target"].value ("kind", std::string ("lane")));
		for (auto& l : at.value ("sends", json::array ()))
			if (l.value ("points", 0) > 0)
				out.push_back ("send " + l["target"].value ("slot", json (0)).dump ());
		for (auto& pl : at.value ("plugins", json::array ()))
			for (auto& pp : pl.value ("params", json::array ()))
				if (pp.value ("points", 0) > 0)
					out.push_back (pl.value ("plugin", std::string ()) + ": " + pp.value ("name", std::string ()));
	}
	catch (...)
	{ // not readable: nothing said
	}
	return out;
}

static json captureMixSetup (const json& a)
{
	if (!a.contains ("tracks") || !a["tracks"].is_array () || a["tracks"].empty () || a["tracks"].size () > 32)
		throw std::runtime_error ("tracks: 1 to 32 channels (names, ids or indexes)");
	json channels = json::array ();
	std::set<std::string> keys;
	for (auto& t : a["tracks"])
	{
		json ch = captureChannel (t);
		auto automated = automatedLanes (ch["id"]);
		if (!automated.empty ()) // the recipe keeps the values at the playhead, not the automation that moves them
			ch["automated"] = automated;
		if (!keys.insert (ch["key"].get<std::string> ()).second)
			ch["key"] = ch["key"].get<std::string> () + " (" + ch["id"].get<std::string> () + ")"; // two tracks of one name stay apart
		channels.push_back (ch);
	}
	// what the channels depend on outside themselves: send destinations and outputs not among the captured channels
	std::set<std::string> deps;
	for (auto& ch : channels)
	{
		for (auto& s : ch["sends"])
			if (s.value ("destination", json ()).is_string ())
				deps.insert ("send to " + s["destination"].get<std::string> ());
		if (ch["mixer"].value ("output", json ()).is_string ())
			deps.insert ("output " + ch["mixer"]["output"].get<std::string> ());
		for (auto& i : ch["inserts"])
			if (i.contains ("sidechain") && i["sidechain"].value ("active", false))
				deps.insert ("side-chain of " + i.value ("plugin", std::string ()) + " on " + ch["key"].get<std::string> ());
	}
	std::string name = a.value ("name", std::string ());
	json recipe = {{"format", MixSetup::kFormat}, {"version", MixSetup::kVersion}, {"name", name}, {"captured", nowIso ()},
	               {"source", {{"project", P::projectBrief ().value ("name", json ())}}}, {"channels", channels},
	               {"depends_on", json (std::vector<std::string> (deps.begin (), deps.end ()))}, {"limits", MixSetup::limits ()}};
	for (auto& ch : recipe["channels"])
		ch.erase ("id"); // project ids mean nothing elsewhere
	json brief = json::array ();
	for (auto& ch : channels)
	{
		brief.push_back ({{"key", ch["key"]}, {"track_id", ch["id"]}, {"inserts", ch["inserts"].size ()}, {"sends", ch["sends"].size ()},
		                  {"strip_modules", std::count_if (ch["strip"].begin (), ch["strip"].end (), [] (const json& m) { return m["module"].is_string (); })}});
		if (ch.contains ("automated"))
			brief.back ()["automated"] = {{"lanes", ch["automated"]},
			                              {"note", "automation is not part of the setup: these values are where the automation stands now"}};
	}
	json out = {{"channels", brief}, {"depends_on", recipe["depends_on"]}, {"limits", recipe["limits"]}};
	if (!name.empty ())
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		fs::create_directories (recipeDir (), ec);
		fs::path file = recipeDir () / MixSetup::fileName (name);
		if (fs::exists (file, ec) && !a.value ("overwrite", false))
			throw std::runtime_error ("a mix setup named '" + name + "' exists; overwrite: true replaces it");
		std::ofstream f (file);
		f << recipe.dump (1);
		if (!f)
			throw std::runtime_error ("could not write " + file.string ());
		out["saved"] = file.string ();
		out["name"] = name;
	}
	if (name.empty () || a.value ("inline", false))
		out["recipe"] = recipe;
	out["note"] = "Read only: nothing in the project changed. apply_mix_setup shows what it would change on other channels.";
	return out;
}

/** a recipe by name (saved) or inline */
static json loadRecipe (const json& r)
{
	if (r.is_object ())
		return MixSetup::checkRecipe (r);
	if (!r.is_string ())
		throw std::runtime_error ("recipe: the name of a saved mix setup or the recipe object");
	std::ifstream f (recipeDir () / MixSetup::fileName (r.get<std::string> ()));
	if (!f)
		throw std::runtime_error ("no saved mix setup '" + r.get<std::string> () + "' (capture_mix_setup with a name saves one)");
	json j = json::parse (f, nullptr, false);
	if (j.is_discarded ())
		throw std::runtime_error ("the saved mix setup '" + r.get<std::string> () + "' is not valid JSON");
	return MixSetup::checkRecipe (j);
}

/** the plan for every mapped channel; throws for an unknown source key or an ambiguous destination */
static json mixSetupPlan (const json& a, json& recipe, std::vector<json>& destIds)
{
	recipe = loadRecipe (a.value ("recipe", json ()));
	if (!a.contains ("mapping") || !a["mapping"].is_array () || a["mapping"].empty ())
	{
		json keys = json::array ();
		for (auto& ch : recipe["channels"])
			keys.push_back (ch["key"]);
		throw std::runtime_error ("mapping: [{from: a channel of the setup, to: a track here}], explicit; the setup has " + keys.dump ());
	}
	MixSetup::Options o;
	if (a.contains ("include"))
	{
		o.include.clear ();
		for (auto& i : a["include"])
			o.include.insert (i.get<std::string> ());
	}
	o.replaceOccupied = a.value ("replace_occupied", false);
	if (o.replaceOccupied && !a.value ("discard", false))
		throw std::runtime_error ("replace_occupied throws the replaced plug-ins' settings away for good: it needs discard: true");
	MixSetup::Env env;
	for (auto& p : checked (P::listPlugins (json::object ())).value ("effects", json::array ()))
	{
		std::string n = p.is_string () ? p.get<std::string> () : std::string ();
		env.plugins.insert (MixSetup::lower (n.substr (n.rfind ('/') == std::string::npos ? 0 : n.rfind ('/') + 1)));
	}
	auto tm = timeMap ();
	for (auto& t : P::overview (tm).value ("tracks", json::array ()))
	{
		std::string type = t.value ("type", std::string ());
		if (type == "fx" || type == "group")
			env.returns.push_back (t.value ("name", std::string ()));
	}
	json plans = json::array ();
	std::set<std::string> seen;
	for (auto& m : a["mapping"])
	{
		std::string from = m.value ("from", std::string ());
		const json* src = nullptr;
		for (auto& ch : recipe["channels"])
			if (ch["key"] == from)
				src = &ch;
		if (!src)
			throw std::runtime_error ("the setup has no channel '" + from + "'");
		json dst = captureChannel (m.value ("to", json ())); // an ambiguous name is refused here (names both ids)
		std::string id = dst["id"];
		if (!seen.insert (id).second)
			throw std::runtime_error ("two mappings go to the same track '" + dst["key"].get<std::string> () + "'");
		destIds.push_back (id);
		// the outputs this channel offers: a recipe's output that is not among them is skipped, not tried (#61)
		env.outputs.clear ();
		try
		{
			json mx = checked (P::getMixer ({{"track", id}}));
			for (auto& c : mx.value ("channels", json::array ()))
				for (auto& x : c.value ("output_choices", json::array ()))
					env.outputs.push_back (x.get<std::string> ());
		}
		catch (...)
		{ // not read: not checked (empty)
		}
		json steps = MixSetup::planChannel (*src, dst, id, o, env);
		plans.push_back ({{"from", from}, {"to", {{"track", dst["key"]}, {"id", id}}}, {"steps", steps}, {"summary", MixSetup::summary (steps)}});
		auto automated = automatedLanes (id);
		if (!automated.empty ()) // a value set where automation reads is moved again by it on playback
			plans.back ()["automation"] = {{"lanes", automated},
			                               {"note", "these are automated on the destination: while automation reads, it overrides the values set here"}};
		if (src->contains ("automated"))
			plans.back ()["source_automation"] = {{"lanes", (*src)["automated"]}, {"note", "automated in the source: not copied, only the value it had"}};
	}
	return plans;
}

static json applyMixSetup (const json& a)
{
	json recipe;
	std::vector<json> ids;
	json plans = mixSetupPlan (a, recipe, ids);
	const bool apply = a.value ("apply", false);
	json out = {{"setup", recipe.value ("name", std::string ())}, {"channels", plans}, {"limits", recipe["limits"]}};
	if (!apply)
	{
		out["note"] = "Nothing was changed. apply: true runs the steps marked 'apply' (conflicts and skips stay as they are).";
		return out;
	}
	// run the steps through the setters, each with the recovery its tool gives; stop at a cancellation
	bool interrupted = false;
	int applied = 0, failed = 0, toRun = 0, ran = 0;
	for (auto& ch : out["channels"])
		for (auto& st : ch["steps"])
			toRun += st["status"] == "apply";
	for (auto& ch : out["channels"])
	{
		std::set<std::string> broken; // a failed plug-in load: its parameter and bypass steps are skipped
		for (auto& st : ch["steps"])
		{
			if (st["status"] != "apply")
				continue;
			std::string key = st.value ("area", std::string ()) + "|" + st.value ("slot", json ()).dump ();
			if (interrupted || broken.count (key))
			{
				st["status"] = interrupted ? "not run" : "skip";
				st["why"] = interrupted ? "interrupted before this step" : "the plug-in it belongs to could not be loaded";
				continue;
			}
			if (tCall && tCall->progress) // progress per step: a client sees how far it got and can stop between steps
				tCall->progress (ran * 100.0 / std::max (toRun, 1), 100,
				                 "step " + std::to_string (ran + 1) + " of " + std::to_string (toRun) + ": " + st.value ("what", std::string ()));
			++ran;
			try
			{
				throwIfCancelled ();
			}
			catch (const std::exception&)
			{
				interrupted = true;
				st["status"] = "not run";
				st["why"] = "interrupted before this step";
				continue;
			}
			std::string tool = st["tool"];
			const json args = st["arguments"];
			const Recovery* rec = nullptr;
			if (auto f = recoveries ().find (tool); f != recoveries ().end ())
				rec = &f->second;
			json before;
			bool haveBefore = false;
			if (rec && rec->before)
				try
				{
					before = rec->before (args);
					haveBefore = true;
				}
				catch (const std::exception&)
				{
				}
			try
			{
				json r = runDirect (tool, args);
				json sr = {{"kind", "unchanged"}};
				if (rec && rec->after && (haveBefore || !rec->before))
					rec->after (args, before, r, sr);
				st["status"] = "applied";
				if (sr.is_object () && sr.contains ("restore"))
					st["restore"] = sr["restore"];
				if (sr.is_object () && sr.contains ("lost"))
					st["lost"] = sr["lost"];
				++applied;
			}
			catch (const std::exception& e)
			{
				st["status"] = "failed";
				st["why"] = e.what ();
				++failed;
				if (tool == "set_insert" && args.contains ("plugin"))
					broken.insert (key);
			}
		}
	}
	// verify by fresh reads: plan again against the channels as they are now; what is the same now is verified
	recipe = json ();
	std::vector<json> again;
	json now;
	try
	{
		json recheck = a;
		now = mixSetupPlan (recheck, recipe, again);
	}
	catch (const std::exception&)
	{
	}
	int verified = 0;
	for (size_t c = 0; c < out["channels"].size (); ++c)
	{
		json& steps = out["channels"][c]["steps"];
		for (auto& st : steps)
		{
			if (st["status"] != "applied")
				continue;
			// verified: read fresh, nothing of this area (and slot) differs from the setup any more
			bool ok = now.is_array () && c < now.size ();
			if (ok)
				for (auto& n : now[c]["steps"])
					if (n["area"] == st["area"] && n.value ("slot", json ()) == st.value ("slot", json ()) &&
					    (n["status"] == "apply" || n["status"] == "conflict"))
						ok = false;
			// a step whose area still differs for another reason (another step of it failed) is not verified
			st["verified"] = ok;
			verified += ok;
		}
		out["channels"][c]["summary"] = MixSetup::summary (steps);
	}
	out["applied"] = applied;
	out["verified"] = verified;
	if (failed)
		out["failed"] = failed;
	if (interrupted)
		out["interrupted"] = "stopped at a cancellation: the steps before it stay applied and are in this call's recovery";
	out["note"] = "Each applied step lists the calls that put it back (restore); revert_changes with this call's change set runs them, "
	              "newest first, and keeps a value changed by hand since.";
	return out;
}


static json revertChanges (const json& a);
static std::string connectionOf (const std::string& label);
static json clientActivity ();

/** a snapshot without what moves by itself (meters and displays of plug-ins): only what a change set can leave */
static json comparable (const json& j)
{
	if (j.is_array ())
	{
		json out = json::array ();
		for (auto& e : j)
			if (!(e.is_object () && e.value ("read_only", false)))
				out.push_back (comparable (e));
		return out;
	}
	if (j.is_object ())
	{
		json out = json::object ();
		for (auto& [k, v] : j.items ())
			out[k] = comparable (v);
		return out;
	}
	return j;
}

/** whether what a restore-kind change left is still there (nobody changed it again since) */
/** The piece of a captured channel (apply_mix_setup's before/after: {"channels": [...]}) one applied step touched. */
static json mixSetupPiece (const json& snap, const json& part)
{
	size_t ci = part.value ("channel", (size_t)0);
	const json& chans = snap.contains ("channels") ? snap["channels"] : json::array ();
	if (!chans.is_array () || ci >= chans.size ())
		return nullptr;
	const json& ch = chans[ci];
	const std::string area = part.value ("area", std::string ());
	auto bySlot = [&] (const char* key) -> json {
		if (ch.contains (key) && ch[key].is_array ())
			for (auto& e : ch[key])
				if (e.value ("slot", json ()) == part.value ("slot", json ()))
					return e;
		return nullptr;
	};
	if (area == "mixer")
	{
		json fields = {{"id", ch.at ("id")}};
		for (auto& call : part.at ("restore"))
			for (auto& arg : call.at ("arguments").items ())
				if (arg.key () != "track")
					fields[arg.key ()] = ch.at ("mixer").at (arg.key ());
		return fields;
	}
	if (area == "insert")
		return bySlot ("inserts");
	if (area == "send")
		return bySlot ("sends");
	if (area == "eq")
		return ch.value ("eq", json ());
	if (area == "strip")
		return ch.value ("strip", json ());
	return ch;
}

static bool stillAsLeft (const ChangeRecord& r)
{
	if (!r.hasAfter)
		return r.tool != "set_insert" && r.tool != "locators" && r.tool != "set_expression_map" && r.tool != "set_sidechain";
	auto f = recoveries ().find (r.tool);
	if (f == recoveries ().end () || !f->second.before)
		return true;
	try
	{
		// Deactivation clears the destination's source list. A newly
		// occupied send on an old source is invisible in that list.
		if (r.tool == "set_sidechain")
			for (auto& call : r.recovery.at ("restore"))
				if (call.at ("tool") == "set_send")
				{
					const auto& args = call.at ("arguments");
					auto sends = checked (P::getSends ({{"track", args.at ("track")}}));
					auto occupied = findIn (sends.at ("sends"), "slot", args.at ("slot"));
					if (occupied && occupied->at ("destination") != args.at ("destination"))
						return false;
				}
		auto scope = [&] (const json& state) -> json {
			// Compare only controls that the restore will write. Other mixer fields
			// (insert count, automation state, sidechains) can change independently.
			if (r.tool == "set_expression_map")
				return json::array ({state.at ("track_id"), state.at ("map")});
			if (r.tool == "locators")
				return json::array ({state.at ("left"), state.at ("right")});
			if (r.tool == "set_mixer")
			{
				json fields = {{"id", state.at ("id")}};
				for (auto key : {"volume_db", "pan", "mute", "solo", "output", "automation_read", "automation_write"})
					if (r.fullArgs.contains (key))
						fields[key] = state.at (key);
				return fields;
			}
			if (r.tool == "set_channel_eq" || (r.tool == "try_mix_experiment" && r.fullArgs.value ("kind", "") == "eq_cut"))
			{
				const auto& eq = r.tool == "set_channel_eq" ? state : state.at ("eq");
				const auto& restore = r.recovery.at ("restore").at (0).at ("arguments");
				json fields = json::object ();
				if (restore.contains ("bypass"))
					fields["bypass"] = eq.at ("bypass");
				for (const auto& band : restore.value ("bands", json::array ()))
				{
					auto current = findIn (eq.at ("bands"), "band", band.at ("band"));
					if (!current)
						throw std::runtime_error ("missing EQ band");
					fields["bands"].push_back (*current);
				}
				return fields;
			}
			if (r.tool == "set_channel_strip" && !r.fullArgs.contains ("module"))
				return state.at ("modules_bypass");
			if (r.tool == "set_channel_strip")
				return settledStrip (state);
			if (r.tool == "set_insert")
			{
				for (auto& slot : state.at ("inserts"))
					if (slot.at ("slot") == r.fullArgs.at ("slot"))
						return slot;
				return nullptr;
			}
			return state;
		};
		const auto expected = comparable (scope (r.afterSnap));
		// After changing or undoing a tempo ramp, Cubase publishes the
		// new map before converting locator seconds on its next idle turn.
		// Re-read on the worker, never set either locator to force a match.
		const auto deadline = std::chrono::steady_clock::now () + std::chrono::milliseconds (250);
		for (;;)
		{
			if (comparable (scope (f->second.before (r.fullArgs))) == expected)
				return true;
			if (r.tool != "locators" || std::chrono::steady_clock::now () >= deadline)
				return false;
			std::this_thread::sleep_for (std::chrono::milliseconds (10));
		}
	}
	catch (const std::exception&)
	{
		return false;
	}
}

static json revertChanges (const json& a)
{
	std::string id = a.value ("change_set", "");
	const bool confirm = a.value ("confirm", false);
	auto tm = timeMap ();
	std::string projectNow = P::projectId ();
	std::string fpNow;
	std::vector<ChangeRecord> recs;
	bool setOpen = false;
	size_t missing = 0, recorded = 0; // records of the set the history no longer holds (issue #25)
	RevertPlan::UndoCheck uc;
	{
		std::lock_guard<std::mutex> lock (gHistMutex);
		ChangeSet* c = findSet (id);
		if (!c)
			throw std::runtime_error ("unknown change set '" + id + "' (list_changes shows them)");
		if (c->status == "reverted")
			throw std::runtime_error ("change set " + id + " is already reverted");
		if (!c->project.empty () && c->project != projectNow)
			throw std::runtime_error ("change set " + id + " was made in another project (or this one was closed and opened "
			                          "again): nothing was changed. Its edits can only be taken back in that project.");
		setOpen = c->status == "open";
		recorded = c->records.size ();
		for (int seq : c->records)
			if (auto r = findRecord (seq))
				recs.push_back (*r);
			else
				++missing;
		// whether undoing this set's steps undoes exactly them (issue #22: also across another client's undo or
		// run_command between its changes); pure, in revert_plan.h
		auto plain = [] (const ChangeRecord& r) {
			RevertPlan::Rec x;
			x.seq = r.seq, x.set = r.set, x.project = r.project, x.tool = r.tool, x.recoveryKind = r.recovery.value ("kind", "");
			x.undo = r.undo, x.reverted = r.reverted, x.revertedByUndo = r.revertedByUndo, x.hasRestore = r.recovery.contains ("restore");
			x.fpAfter = r.fpAfter, x.handEdits = r.handEdits;
			return x;
		};
		std::vector<RevertPlan::Rec> mine, all;
		for (auto& r : recs)
			mine.push_back (plain (r));
		for (auto& r : gHistory)
			all.push_back (plain (r));
		uc = RevertPlan::undoCheck (id, mine, all, projectNow);
	}
	if (RevertPlan::needsFingerprint (uc.undoSteps)) fpNow = P::fingerprint (tm);
	const bool laterUndo = uc.laterUndo;
	const std::string laterSet = uc.laterSet;
	const int firstUndo = uc.firstUndo;
	const std::string fpEnd = uc.fpEnd;
	// an edit by hand since the set's first undo step is in the undo history even when it left the content as it
	// was (moved and moved back, an undo and a redo in Cubase), also between two of the set's changes (issue #22):
	// undoing would take it back instead of one of this set's steps
	const bool handEdited = firstUndo != INT_MAX && Watch::handEdits (true) > uc.handEditsStart;
	// a gap (records evicted from the history) hides what those changes did to the undo history: never undo across it
	const bool historyClean = RevertPlan::historyClean (uc, missing, handEdited, fpNow);
	std::string whyNotUndo = missing ? std::to_string (missing) + " of this set's changes are no longer in cubase-mcp's history, so what is "
	                                   "in Cubase's undo history cannot be checked"
	                         : laterUndo ? (laterSet == id ? std::string ("a change of this set was already taken back by deleting what it wrote, so "
	                                                                    "its undo steps are no longer the newest")
	                                                     : "other changes by cubase-mcp (" + laterSet + ") put undo steps among or on top of this set's")
	                                   : "the project changed since this change set (a hand edit or another program): Cubase's "
	                                     "undo history ends with those edits, and undoing would take them back";

	// the plan, newest change first
	struct Item
	{
		int seq;
		std::string summary, action, status, why;
		std::vector<json> calls; // tool calls that do it (restore, delete)
		const ChangeRecord* rec = nullptr;
		bool recheck = false;    // a newer change of this set to the same target is restored first: compare then
		bool covered = false;    // nothing of its own to do: an older change's revert brings it back (follow settings)
		int setupPart = -1;
	};
	std::vector<Item> plan;
	std::map<std::string, json> projectedMixer;
	std::map<std::string, std::string> targetStatus; // tool + target -> status of the newest restore of this set
	std::set<std::string> createdParts;
	for (auto& r : recs)
		if (r.result.value ("part_created", false))
			createdParts.insert (r.result.value ("part_id", ""));
	for (auto it = recs.rbegin (); it != recs.rend (); ++it)
	{
		auto& r = *it;
		Item item {r.seq, recordSummary (r), "", "", "", {}, &r, false};
		std::string kind = r.recovery.value ("kind", r.ok ? "unknown" : "failed");
		if (r.reverted)
			continue;
		if (r.tool == "apply_mix_setup" && r.recovery.contains ("parts") && (kind == "restore" || kind == "lost"))
		{ // step by step: a part of the channel changed since keeps its value, the other steps are taken back (#61)
			json now;
			bool haveNow = false;
			if (r.hasAfter)
				try
				{
					now = recoveries ().at ("apply_mix_setup").before (r.fullArgs);
					haveNow = true;
				}
				catch (const std::exception&)
				{
				}
			int index = -1;
			for (auto& p : r.recovery["parts"])
			{
				if (r.restoredParts.count (++index))
					continue;
				Item part {r.seq, item.summary + ": " + p.value ("what", std::string ()), "restore the values before the change", "", "", {}, &r, false};
				part.setupPart = index;
				bool same = r.hasAfter && (haveNow && comparable (mixSetupPiece (now, p)) == comparable (mixSetupPiece (r.afterSnap, p)));
				if (!same)
				{
					part.status = "conflict";
					part.why = "changed again since (by hand or by another call): the current value is kept";
				}
				else
				{
					part.status = "will do";
					for (auto& c : p.value ("restore", json::array ()))
						part.calls.push_back (c);
				}
				plan.push_back (part);
			}
			if (kind == "lost")
				plan.push_back ({r.seq, item.summary, "settings that were discarded", "unsupported",
				                 "Cubase keeps no copy of them: " + r.recovery.value ("lost", json::array ()).dump (), {}});
			continue;
		}
		if (historyClean && r.undo == 0 && r.recovery.contains ("restore"))
		{ // taken back by an older change's undo (revert_plan.h): restoring it first would make that undo be refused
			auto str = [] (const json& v) { return v.is_string () ? v.get<std::string> () : std::string (); };
			std::vector<std::string> targets;
			if (r.tool == "follow_chord_track")
			{
				for (auto& c : r.recovery["restore"])
					for (auto& t : c.value ("arguments", json::object ()).value ("tracks", json::array ()))
						targets.push_back (str (t.value ("track", json ())));
			}
			else if (r.fullArgs.contains ("track"))
				targets.push_back (str (r.fullArgs["track"]));
			std::vector<RevertPlan::Older> older;
			for (auto& o : recs)
			{
				RevertPlan::Older x;
				x.seq = o.seq, x.tool = o.tool, x.undo = o.undo, x.reverted = o.reverted;
				if (o.tool == "add_track")
					x.keys = {str (o.fullArgs.value ("name", json ())), str (o.result.value ("id", json ()))};
				else if (o.tool == "import_audio")
					x.keys = {str (o.result.value ("id", json ()))};
				else if (o.tool == "follow_chord_track")
					for (auto& b : o.recovery.value ("before_undo", json::array ()))
						for (auto& t : b.value ("arguments", json::object ()).value ("tracks", json::array ()))
							x.keys.push_back (str (t.value ("track", json ())));
				older.push_back (x);
			}
			if (RevertPlan::coveredByOlder (r.tool, r.seq, targets, older, r.result.contains ("created")))
			{
				item.action = r.tool == "follow_chord_track"
				                  ? "nothing of its own: taking back the older change that started these tracks following switches them back"
				                  : "nothing of its own: the track goes when the older change that added it is taken back";
				item.status = "will do";
				item.covered = true;
				plan.push_back (item);
				continue;
			}
		}
		if (kind == "restore" || (kind == "lost" && r.recovery.contains ("restore")) || (r.recovery.contains ("restore") && r.undo == 0))
		{
			item.action = "restore the values before the change";
			std::string key = r.tool + "|" + r.fullArgs.value ("track", json ()).dump () + "|" + r.fullArgs.value ("slot", json ()).dump ();
			bool same = true;
			if (r.tool == "set_mixer")
			{
				// Simulate earlier values field by field. A pan restore cannot hide
				// a later external fader edit, even if both target the same channel.
				try
				{
					const auto& prior = r.recovery.at ("restore").at (0).at ("arguments");
					auto& state = projectedMixer[prior.at ("track").get<std::string> ()];
					if (state.is_null ())
						state = recoveries ().at ("set_mixer").before (r.fullArgs);
					same = state.at ("id") == r.afterSnap.at ("id");
					for (auto& field : prior.items ())
						if (field.key () != "track" &&
						    comparable (state.at (field.key ())) != comparable (r.afterSnap.at (field.key ())))
							same = false;
					if (same)
					{
						item.recheck = true;
						for (auto& field : prior.items ())
							if (field.key () != "track")
								state[field.key ()] = field.value ();
					}
				}
				catch (const std::exception&) { same = false; }
			}
			else if (auto t = targetStatus.find (key); t != targetStatus.end ())
			{ // the newer change of this set brings the target back to what this one left: compared when it ran
				same = t->second == "will do";
				item.recheck = same;
			}
			else if (r.tool == "set_insert" && std::any_of (plan.begin (), plan.end (), [&] (const Item& newer) {
				         return newer.rec && (newer.rec->tool == "set_sidechain" || newer.rec->tool == "set_plugin_params") && newer.status == "will do" &&
				                newer.rec->fullArgs.value ("track", json ()) == r.fullArgs.value ("track", json ()) &&
				                newer.rec->fullArgs.value ("slot", json ()) == r.fullArgs.value ("slot", json ());
			         }))
				item.recheck = true; // compare after the same set restores routing and parameters
			else if (r.tool == "set_plugin_params" && r.hasAfter)
			{ // parameter by parameter: one changed since keeps its value, the others are taken back
				json now;
				try
				{
					now = recoveries ().at (r.tool).before (r.fullArgs).value ("params", json::array ());
				}
				catch (const std::exception&)
				{
					now = nullptr;
				}
				json kept = json::array (), back = json::array ();
				json left = r.afterSnap.value ("params", json::array ());
				for (auto& c : r.recovery.value ("restore", json::array ()))
					for (auto& pr : c.value ("arguments", json ()).value ("params", json::array ()))
					{
						auto a1 = findIn (left, "index", pr["index"]);
						auto n1 = now.is_array () ? findIn (now, "index", pr["index"]) : std::nullopt;
						if (a1 && n1 && comparable (a1->value ("normalized", json ())) == comparable (n1->value ("normalized", json ())))
							back.push_back (pr);
						else
							kept.push_back (n1 ? n1->value ("name", json (pr["index"])) : pr["index"]);
					}
				same = !back.empty ();
				if (same && !kept.empty ())
				{ // only the parameters still as the call left them
					json c = r.recovery["restore"][0];
					c["arguments"]["params"] = back;
					item.status = "will do";
					item.why = "changed again since, kept as they are now: " + kept.dump ();
					item.calls.push_back (c);
					targetStatus.emplace (key, "conflict"); // older calls on this plug-in compare against a changed state
					plan.push_back (item);
					if (kind == "lost")
						plan.push_back ({r.seq, item.summary, "settings that were discarded", "unsupported",
						                 "Cubase keeps no copy of them: " + r.recovery.value ("lost", json::array ()).dump (), {}});
					continue;
				}
			}
			else
			{
				same = stillAsLeft (r);
				// Earlier undo blocks can change the tempo map between planning and execution.
				item.recheck = same && r.tool == "locators";
			}
			targetStatus.emplace (key, same ? "will do" : "conflict");
			if (!same)
			{
				item.status = "conflict";
				item.why = "changed again since (by hand or by another call): the current value is kept";
			}
			else
			{
				item.status = "will do";
				for (auto& c : r.recovery.value ("restore", json::array ()))
					item.calls.push_back (c);
			}
			plan.push_back (item);
			if (kind == "lost")
				plan.push_back ({r.seq, item.summary, "settings that were discarded", "unsupported",
				                 "Cubase keeps no copy of them: " + r.recovery.value ("lost", json::array ()).dump (), {}});
			continue;
		}
		if (kind == "undo" || (!r.ok && r.undo > 0))
		{
			if (historyClean)
			{
				item.action = "undo (" + std::to_string (r.undo) + " step" + (r.undo == 1 ? "" : "s") + ")";
				if (!r.recovery.value ("after_revert", json::array ()).empty ())
					item.action += ", then remove the automation lane it created if it is empty";
				item.status = "will do";
				plan.push_back (item);
				continue;
			}
			// the undo history has other edits on top: take back only what this call created, if it is still as it was
			if (r.tool == "write_notes" && r.result.contains ("note_ids") && r.result.value ("removed", 0) == 0)
			{
				item.action = "delete the notes it wrote";
				item.status = "will do";
				item.calls.push_back ({{"tool", "edit_notes"},
				                       {"arguments", {{"delete", r.result["note_ids"]}}},
				                       {"optional", true},
				                       {"content", r.result.value ("notes", json::array ())},
				                       {"track", r.result.value ("track", "")}});
				if (r.result.value ("part_created", false))
					item.calls.push_back ({{"tool", "#delete_part_if_empty"}, {"arguments", {{"part", r.result["part_id"]}}}});
				item.why = whyNotUndo + "; so only the notes it wrote are deleted (notes changed since stay)";
			}
			else if (r.tool == "add_track" && r.result.contains ("id"))
			{
				item.action = "delete the track it added";
				item.status = "will do";
				item.calls.push_back ({{"tool", "#delete_track_if_ours"}, {"arguments", {{"track", r.result["id"]}}}});
				item.why = whyNotUndo + "; the track is deleted only if nothing but this change set's parts are on it";
			}
			else if ((r.tool == "write_automation" || r.tool == "automation_gesture" || r.tool == "try_mix_experiment") && r.recovery.contains ("selective"))
			{ // automation points: undo is unsafe, but the lane can be put back as it was if nobody changed it since (the
			  // event stream says that something was edited, not which parameter: the lane itself is compared)
				if (stillAsLeft (r))
				{
					item.action = "write the automation lane back as it was before the change";
					item.status = "will do";
					for (auto& c : r.recovery["selective"])
						item.calls.push_back (c);
					for (auto& c : r.recovery.value ("after_revert", json::array ()))
					{
						json internal = c;
						internal["internal"] = true;
						item.calls.push_back (internal);
					}
					item.why = whyNotUndo + "; the lane is as this change left it, so its old points are written back (a new undo step)";
				}
				else
				{
					item.action = "write the automation lane back";
					item.status = "conflict";
					item.why = whyNotUndo + "; and the lane was changed since (by hand or by another call), so it is left as it is";
				}
			}
			else if (r.tool == "create_part" && r.result.contains ("id"))
			{
				item.action = "delete the part it created";
				item.status = "will do";
				item.calls.push_back ({{"tool", "#delete_part_if_empty"}, {"arguments", {{"part", r.result["id"]}}}});
			}
			else
			{
				item.action = "undo";
				item.status = "refused";
				item.why = whyNotUndo + ". Nothing is undone by guessing; take it back in Cubase (Edit > History) if you want";
			}
			plan.push_back (item);
			continue;
		}
		if (kind == "unchanged")
			continue;
		plan.push_back ({r.seq, item.summary, "", "unsupported", kind == "failed" ? "the call failed before it changed anything"
		                                                                          : "cubase-mcp cannot tell what this changed (" + kind + ")", {}});
	}

	if (missing)
		plan.push_back ({0, std::to_string (missing) + " of the set's " + std::to_string (recorded) + " changes (the oldest)", "", "unsupported",
		                 "no longer in cubase-mcp's history (it keeps the last 500 changes): they cannot be taken back here and the set "
		                 "cannot be reverted completely; Cubase's Edit > History still lists them",
		                 {}});
	// Cubase undo is a stack. Skipping a protected import while executing
    // older steps would undo that import anyway. Block the entire plan.
    Owners ownedTargets;
    for (const auto& r : recs)
        if (!r.reverted && r.result.contains ("owned_channels"))
            for (const auto& ch : r.result.at ("owned_channels").items ())
                ownedTargets[ch.key ()] |= ch.value ().contains ("expression_map");
    const auto currentOwners = ownedChannels (ownedTargets);
	for (const auto& r : recs)
		if (!r.reverted && r.result.contains ("owned_channels"))
		{
			const auto& expected = r.result.at ("owned_channels");
			bool safe = true;
			for (auto& ch : expected.items ())
				if (ch.value ().is_null () || ch.value () != currentOwners.at (ch.key ()))
					safe = false;
			if (safe)
				continue;
			for (auto& i : plan)
				if (i.status == "will do")
				{
					i.status = "conflict";
					i.why = "the newly created channel changed or cannot be verified; undo would discard its current mixer or recording settings";
				}
			break;
		}
	json items = json::array ();
	int doable = 0;
	for (auto& i : plan)
	{
		json j = {{"seq", i.seq}, {"change", i.summary}, {"status", i.status}};
		if (!i.action.empty ())
			j["action"] = i.action;
		if (!i.why.empty ())
			j["why"] = i.why;
		items.push_back (j);
		doable += i.status == "will do";
	}
	json out = {{"change_set", id}, {"plan", items}};
	// what the plan is, to tell a confirm of what was previewed from one of a plan that changed since (issue #24):
	// a change joined the open set, another client or a hand edit turned an undo into a conflict
	std::string planKey;
	for (auto& i : plan)
		planKey += json::array ({i.seq, i.action, i.status, i.why, i.calls, i.covered, i.recheck, i.setupPart}).dump ();
	planKey = std::to_string (std::hash<std::string> {}(planKey));
	out["plan_id"] = planKey;
	{
		std::lock_guard<std::mutex> lock (gHistMutex);
		ChangeSet* c = findSet (id);
		std::string expected = a.contains ("plan_id") && a["plan_id"].is_string () ? a["plan_id"].get<std::string> ()
		                       : c ? c->previewedPlan : std::string ();
		if (confirm && !expected.empty () && expected != planKey)
		{ // nothing applied, the set stays as it is: the client decides again on the plan as it is now
			if (c)
				c->previewedPlan = planKey;
			out["applied"] = false;
			out["plan_changed"] = true;
			if (setOpen)
				out["set_open"] = true;
			out["note"] = "The plan changed since it was previewed (a change joined the set, or the project or its history changed): "
			              "nothing was applied. This is the plan now; confirm again (with this plan_id) to apply it.";
			return out;
		}
		if (c && !confirm)
			c->previewedPlan = planKey;
		if (c && confirm)
		{
			c->previewedPlan.clear ();
			if (c->status == "open")
			{ // only a confirmed revert closes the set: a preview changes nothing, so the client can keep adding to it
				c->status = "finished";
				c->finished = nowIso ();
				gOpenSet.erase (c->connection);
			}
		}
	}
	if (!confirm)
	{
		out["applied"] = false;
		if (setOpen)
			out["set_open"] = true; // still open: later calls of the client join it; a confirmed revert closes it
		out["note"] = std::string ("Nothing changed yet. confirm: true applies the ") + std::to_string (doable) +
		              " items marked 'will do'; conflicts, refused and unsupported items stay as they are. "
		              "To be safe with discarded settings, save a new version of the project first (File > Save New Version).";
		return out;
	}

	// apply, newest change first (as the plan lists them): restores and selective deletions run tool calls, a run
	// of undo-kind changes is undone together, each checked right before it runs
	int done = 0, failed = 0;
	std::vector<int> revertedSeqs, undoneSeqs;
	std::vector<std::pair<size_t, json>> afterRevert; // plan index, call: once every undo batch has run
	const int stepsAtStart = P::undoStepsRecorded ();
	// runs an item's calls; returns what it deliberately left in place (changed since, ambiguous, not empty)
	// Only skip per-track cleanup when this undo removed the exact track
	// that this set created. An unrelated missing track is still an error.
	std::set<std::string> removedByUndo;
	auto removedTarget = [&] (const json& args) {
		const auto id = args.value ("track", json ());
		return id.is_string () && removedByUndo.count (id.get<std::string> ()) != 0;
	};
	auto runCalls = [&] (Item& i) {
		std::vector<std::string> kept;
		for (auto& c : i.calls)
		{
			std::string tool = c["tool"];
			json args = c["arguments"];
			if (tool == "edit_notes" && c.value ("optional", false))
			{ // only notes that are still exactly as written (issue #23): a note found by its id is compared with what
			  // was written too (a velocity edit keeps the id); after undo/redo gave them new ids, by identical content
			  // on the same track, and only where that is unambiguous
				std::string track = c.value ("track", "");
				json content = c.value ("content", json::array ());
				if (content.empty ())
				{
					kept.push_back ("what it wrote could not be recorded, so nothing is deleted by guessing");
					continue;
				}
				struct Now { json note; std::string part; };
				std::vector<Now> now;
				if (!track.empty ())
					for (auto& p : P::getNotes ({{"track", track}}, tm).value ("parts", json::array ()))
						for (auto& n : p.value ("notes", json::array ()))
							now.push_back ({n, p.value ("id", "")});
				auto same = [] (const json& n, const json& w) {
					return n["pitch"] == w["pitch"] && n["pos"] == w["pos"] && n["length"] == w["length"] && n["velocity"] == w["velocity"] &&
					       n["channel"] == w["channel"];
				};
				auto describe = [] (const json& w) { return "the note " + w["pitch"].dump () + " at " + w.value ("pos", std::string ()); };
				json del = json::array ();
				std::set<std::string> used;
				std::vector<const json*> byContent;
				for (auto& w : content)
				{
					auto it = std::find_if (now.begin (), now.end (), [&] (const Now& n) { return n.note.value ("id", "") == w.value ("id", "~"); });
					if (it == now.end ())
					{
						byContent.push_back (&w);
						continue;
					}
					used.insert (it->note["id"]);
					if (same (it->note, w) && (w.value ("part", "").empty () || it->part == w.value ("part", "")))
						del.push_back (it->note["id"]);
					else
						kept.push_back (describe (w) + " was changed since (" + it->note["pitch"].dump () + " at " + it->note.value ("pos", std::string ()) +
						                ", velocity " + it->note["velocity"].dump () + ")");
				}
				for (const json* w : byContent)
				{
					std::vector<const Now*> cand;
					for (auto& n : now)
						if (!used.count (n.note.value ("id", "")) && same (n.note, *w))
							cand.push_back (&n);
					if (cand.size () == 1)
					{
						used.insert (cand[0]->note["id"]);
						del.push_back (cand[0]->note["id"]);
					}
					else if (cand.size () > 1)
						kept.push_back (describe (*w) + " is there " + std::to_string (cand.size ()) + " times: which one it wrote is ambiguous");
				}
				if (!del.empty ())
					runDirect ("edit_notes", {{"delete", del}});
				continue;
			}
			if (tool == "#delete_part_if_empty")
			{
				std::string part = args["part"];
				for (auto& t : json (P::overview (tm)["tracks"])) // a copy: the overview is a temporary
					for (auto& p : t.value ("parts", json::array ()))
						if (p["id"] == part)
						{
							if (p.value ("notes", 0) == 0 && p.value ("controller_events", 0) == 0)
								checked (P::deleteEvents (json::array ({part})));
							else
								kept.push_back ("the part it created still holds " + std::to_string (p.value ("notes", 0)) + " notes and " +
								                std::to_string (p.value ("controller_events", 0)) + " controller events");
						}
				continue;
			}
			if (tool == "#delete_track_if_ours")
			{ // read again now, after the newer items deleted what they could: anything left on it is kept with it
				json t = findTrack (args["track"], tm);
				auto parts = t.value ("parts", json::array ());
				if (!parts.empty ())
				{
					int theirs = 0;
					for (auto& p : parts)
						theirs += !createdParts.count (p.value ("id", ""));
					kept.push_back ("the track it added stays: " + std::to_string (parts.size ()) + " part" + (parts.size () == 1 ? "" : "s") +
					                " still on it" + (theirs ? " (" + std::to_string (theirs) + " not made by this change set)" : std::string (" with material in them")));
					continue;
				}
				// no parts, but work may be on its channel: automation written or inserts loaded since (issue #23)
				std::vector<std::string> onIt;
				try
				{
					json at = runDirect ("list_automation_targets", {{"track", args["track"]}, {"limit", 200}});
					int lanes = 0;
					for (auto& l : at.value ("lanes", json::array ()))
						lanes += l.value ("points", 0) > 0;
					for (auto& l : at.value ("sends", json::array ()))
						lanes += l.value ("points", 0) > 0;
					for (auto& pl : at.value ("plugins", json::array ()))
						for (auto& pp : pl.value ("params", json::array ()))
							lanes += pp.value ("points", 0) > 0;
					if (lanes)
						onIt.push_back (std::to_string (lanes) + " automation lane" + (lanes == 1 ? "" : "s") + " with points");
				}
				catch (...)
				{
				}
				try
				{
					size_t inserts = runDirect ("get_inserts", {{"track", args["track"]}}).value ("inserts", json::array ()).size ();
					if (inserts)
						onIt.push_back (std::to_string (inserts) + " insert effect" + (inserts == 1 ? "" : "s"));
				}
				catch (...)
				{ // a MIDI track has no insert slots of its own here
				}
				if (!onIt.empty ())
				{
					std::string what;
					for (auto& w : onIt)
						what += (what.empty () ? "" : " and ") + w;
					kept.push_back ("the track it added stays: it has " + what + " on it now");
					continue;
				}
				runDirect ("update_track", {{"track", args["track"]}, {"delete", true}});
				continue;
			}
			if (c.value ("internal", false))
			{ // internal arguments ("_if_empty") are not in the tool's schema
				auto it = std::find_if (tools ().begin (), tools ().end (), [&] (const Tool& t) { return t.name == tool; });
				if (it == tools ().end ())
					throw std::runtime_error ("internal: no tool " + tool);
				json r = it->run (args);
				if (r.contains ("lane_kept"))
					kept.push_back ("the automation lane it created stays: " + r["lane_kept"].get<std::string> ());
				continue;
			}
			auto restored = runDirect (tool, args);
			if (i.rec && i.rec->tool == "set_sidechain" && tool == "set_send")
				for (auto key : {"destination", "slot", "on", "volume_db", "pre_fader"})
					if (restored.at ("send").at (key) != args.at (key))
						throw std::runtime_error ("side-chain feed did not restore its original send settings");
		}
		return kept;
	};
	auto isUndo = [] (const Item& i) { return i.status == "will do" && i.calls.empty () && i.action.rfind ("undo", 0) == 0; };
	for (size_t k = 0; k < plan.size (); ++k)
	{
		auto& i = plan[k];
		if (i.status != "will do")
			continue;
		if (i.covered)
		{
			i.status = "done";
			++done;
			revertedSeqs.push_back (i.seq);
			continue;
		}
		if (isUndo (i))
		{
			size_t e = k;
			int steps = 0;
			while (e < plan.size () && (isUndo (plan[e]) || plan[e].covered || plan[e].status != "will do"))
			{
				if (isUndo (plan[e]))
					steps += plan[e].rec->undo;
				++e;
			}
			std::string why;
			try
			{ // what has to change before Cubase's undo can restore (a track that follows the chord track: off first)
				for (size_t m = k; m < e; ++m)
					if (isUndo (plan[m]))
						for (auto& c : plan[m].rec->recovery.value ("before_undo", json::array ()))
							runDirect (c["tool"], c["arguments"]);
			}
			catch (const std::exception& ex)
			{
				why = std::string ("preparing the undo failed: ") + ex.what ();
			}
			if (!why.empty ())
			{ // keep that reason
			}
			else if (P::undoStepsRecorded () != stepsAtStart)
				why = "reverting put steps of its own into Cubase's undo history; undoing now would take those back";
			// A preceding undo block can have restored the old tempo or meter.
			// Compare against the live map, never the one from preview/start.
			else if (i.rec->fpAfter.empty () || P::fingerprint (timeMap ()) != i.rec->fpAfter)
				why = "the project is not as this change left it (" + whyNotUndo + ")";
			int undone = 0;
			if (why.empty ())
			{
				try
				{
					while (undone < steps)
					{ // the undo tool does at most 50 steps per call and stops when Cubase has nothing left
						int n = std::min (50, steps - undone);
						int got = runDirect ("undo", {{"steps", n}}).value ("undone", 0);
						undone += got;
						if (got < n)
							break;
					}
				}
				catch (const std::exception& ex)
				{
					if (!undone)
						why = ex.what ();
				}
				if (why.empty () && undone < steps)
					why = "Cubase undid only " + std::to_string (undone) + " of " + std::to_string (steps) + " steps";
			}
			// what the undo history does not hold (automation read, follow settings), newest change first. A call whose
			// arguments list "tracks" by "track" is merged with the same tool's other calls, the oldest value of each
			// track winning, so no track passes through a newer state on its way back (a track that starts following
			// again would be transposed)
			std::map<size_t, std::string> afterUndoFailed;
			if (why.empty ())
			{
				for (size_t m = k; m < e; ++m)
					if (isUndo (plan[m]))
					{
						const auto& rec = *plan[m].rec;
						if ((rec.tool == "import_audio" || rec.tool == "add_track") && rec.result.contains ("id"))
							removedByUndo.insert (rec.result.at ("id").get<std::string> ());
					}
				std::vector<std::pair<size_t, json>> calls;
				std::map<std::string, size_t> merged; // tool -> index in calls
				for (size_t m = k; m < e; ++m)
					if (isUndo (plan[m]))
						for (auto& c : plan[m].rec->recovery.value ("after_undo", json::array ()))
						{
							const std::string tool = c.value ("tool", "");
							const json& a = c.value ("arguments", json::object ());
							bool byTrack = a.size () == 1 && a.contains ("tracks") && a["tracks"].is_array () &&
							               std::all_of (a["tracks"].begin (), a["tracks"].end (), [] (const json& x) { return x.is_object () && x.contains ("track"); });
							auto it = merged.find (tool);
							if (!byTrack || it == merged.end ())
							{
								if (byTrack)
									merged[tool] = calls.size ();
								calls.push_back ({m, c});
								continue;
							}
							json& into = calls[it->second].second["arguments"]["tracks"];
							for (auto& x : a["tracks"])
							{
								auto same = std::find_if (into.begin (), into.end (), [&] (const json& y) { return y["track"] == x["track"]; });
								if (same != into.end ())
									*same = x; // older wins
								else
									into.push_back (x);
							}
						}
				for (auto& [m, c] : calls)
					try
					{
						json args = c["arguments"];
						if (removedTarget (args))
							continue;
						if (args.contains ("tracks") && args["tracks"].is_array ())
						{ // a setting of a track that the same undo removed (the set added it) has nothing left to restore
							std::set<std::string> ids;
							try
							{
								for (auto& t : runDirect ("project_overview", json::object ()).value ("tracks", json::array ()))
									ids.insert (t.value ("id", std::string ()));
							}
							catch (const std::exception&)
							{
							}
							json keep = json::array ();
							for (auto& t : args["tracks"])
							{
								const json id = t.is_object () ? t.value ("track", json ()) : json ();
								if (ids.empty () || !id.is_string () || id.get<std::string> ().rfind ("trk_", 0) != 0 || ids.count (id.get<std::string> ()))
									keep.push_back (t);
							}
							if (keep.empty ())
								continue;
							args["tracks"] = keep;
						}
						runDirect (c["tool"], args);
					}
					catch (const std::exception& ex)
					{
						afterUndoFailed[m] = ex.what ();
					}
			}
			for (size_t m = k; m < e; ++m)
				if (plan[m].covered && plan[m].status == "will do")
				{ // brought back by the undo of this run (or not, with it)
					plan[m].status = why.empty () ? "done" : "refused";
					if (why.empty ())
						++done, revertedSeqs.push_back (plan[m].seq);
					else
						plan[m].why = why, ++failed;
				}
				else if (isUndo (plan[m]))
				{
					if (why.empty ())
					{
						plan[m].status = "done";
						for (auto& c : plan[m].rec->recovery.value ("after_revert", json::array ()))
							afterRevert.push_back ({m, c});
						if (afterUndoFailed.count (m))
						{
							plan[m].status = "failed";
							plan[m].why = "undone, but: " + afterUndoFailed[m];
						}
						if (plan[m].status == "done")
							++done;
						else
							++failed;
						revertedSeqs.push_back (plan[m].seq);
						undoneSeqs.push_back (plan[m].seq);
					}
					else
					{
						plan[m].status = undone ? "failed" : "refused";
						plan[m].why = why;
						++failed;
					}
				}
			k = e - 1;
			continue;
		}
		try
		{
			if (i.recheck && !stillAsLeft (*i.rec))
			{
				i.status = "conflict";
				i.why = "changed again since (by hand or by another call): the current value is kept";
				continue;
			}
			auto kept = runCalls (i);
			if (kept.empty ())
			{
				i.status = "done";
				++done;
			}
			else
			{ // an explicit conflict: what was left in place and why; the set is not reported as fully reverted
				i.status = "conflict";
				std::string why;
				for (auto& k : kept)
					why += (why.empty () ? "" : "; ") + k;
				i.why = why + (i.why.empty () ? "" : " (" + i.why + ")");
			}
			revertedSeqs.push_back (i.seq);
		}
		catch (const std::exception& e)
		{
			i.status = "failed";
			i.why = e.what ();
			++failed;
		}
	}
	for (auto& [m, c] : afterRevert)
	{ // internal calls (arguments like "_if_empty" are not part of the tool's schema)
		try
		{
			if (removedTarget (c["arguments"]))
				continue;
			const auto& name = c["tool"];
			auto it = std::find_if (tools ().begin (), tools ().end (), [&] (const Tool& t) { return t.name == name; });
			if (it == tools ().end ())
				throw std::runtime_error ("internal: no tool " + c["tool"].get<std::string> ());
			json r = it->run (c["arguments"]);
			if (r.contains ("lane_kept"))
				plan[m].why += (plan[m].why.empty () ? "" : "; ") + std::string ("the automation lane it created stays: ") +
				               r["lane_kept"].get<std::string> ();
		}
		catch (const std::exception& ex)
		{
			plan[m].why += (plan[m].why.empty () ? "" : "; ") + std::string ("the automation lane it created stays: ") + ex.what ();
		}
	}
	// Undoing a nested automation set can add lane cleanup steps to Cubase's
	// history. Never pop extra unknown steps. Verify identity and remove only
	// this set's unchanged group, empty audio track or empty folder.
	for (auto& i : plan)
	{
		if (i.status != "done" || !i.rec || i.rec->tool != "add_track" || !i.rec->result.contains ("id"))
			continue;
		const auto& result = i.rec->result;
		try
		{
			auto present = [] (const json& id) {
				auto ids = checked (P::trackIds ());
				return std::find (ids.begin (), ids.end (), id) != ids.end ();
			};
			const auto& track = result.at ("id");
			if (present (track))
			{
				const auto type = i.rec->fullArgs.value ("type", "");
				if ((type != "group" && type != "audio") || !historyClean ||
				    !result.contains ("owned_channels") || ownedChannelState (track.get<std::string> ()) != result.at ("owned_channels").at (track.get<std::string> ()))
					throw std::runtime_error ("created track still present after undo");
				if (type == "audio")
				{
					// Nested lane removal has its own undo step. Only delete the
					// original empty track after checking parts, inserts and lanes.
					Item cleanup = i;
					cleanup.calls = {json {{"tool", "#delete_track_if_ours"}, {"arguments", {{"track", track}}}}};
					auto kept = runCalls (cleanup);
					if (!kept.empty ())
						throw std::runtime_error (kept.front ());
				}
				else
					checked (P::updateTrack ({{"track", track}, {"delete", true}}));
				if (present (track))
					throw std::runtime_error ("track still present after removal");
			}
			if (result.contains ("created_folder_id") && present (result.at ("created_folder_id")))
			{
				const auto& folder = result.at ("created_folder_id");
				checked (P::updateTrack ({{"track", folder}, {"delete", true}, {"_empty_folder", true}}));
				if (present (folder))
					throw std::runtime_error ("created folder still present after removal");
			}
		}
		catch (const std::exception& ex)
		{
			i.status = "failed";
			i.why = ex.what ();
			--done;
			++failed;
			revertedSeqs.erase (std::remove (revertedSeqs.begin (), revertedSeqs.end (), i.seq), revertedSeqs.end ());
		}
	}
	items = json::array ();
	for (auto& i : plan)
	{
		json j = {{"seq", i.seq}, {"change", i.summary}, {"status", i.status}};
		if (!i.action.empty ())
			j["action"] = i.action;
		if (!i.why.empty ())
			j["why"] = i.why;
		items.push_back (j);
	}
	bool complete = true;
	for (auto& i : plan)
		complete &= i.status == "done";
	{
		std::lock_guard<std::mutex> lock (gHistMutex);
		for (auto& i : plan)
			if (i.setupPart >= 0 && i.status == "done")
				if (auto r = findRecord (i.seq))
					r->restoredParts.insert (i.setupPart);
		for (int seq : revertedSeqs)
			if (auto r = findRecord (seq))
				r->reverted = r->tool != "apply_mix_setup" || !r->recovery.contains ("parts") ||
				              r->restoredParts.size () == r->recovery.at ("parts").size ();
		for (int seq : undoneSeqs)
			if (auto r = findRecord (seq))
				r->revertedByUndo = true;
		if (auto c = findSet (id))
			c->status = complete ? "reverted" : (done ? "partly reverted" : c->status);
	}
	out["applied"] = true;
	out["plan"] = items;
	out["done"] = done;
	if (failed)
		out["failed"] = failed;
	out["complete"] = complete;
	return out;
}

//------------------------------------------------------------------------
// Access modes (issue #8). The user sets them in ~/Library/Application Support/cubase-mcp/access.json; no tool
// writes that file. Checked on every call, for HTTP and stdio alike. A client names itself, so a name alone may
// only lower its rights below the default: a mode above the default needs the key the file holds for that name
// (header X-Cubase-MCP-Key), or any client could call itself "claude-code" and take its rights.
//------------------------------------------------------------------------
enum class Access { Paused, Observe, Assist, Full };

static const char* accessName (Access a)
{
	switch (a)
	{
		case Access::Paused: return "paused";
		case Access::Observe: return "observe";
		case Access::Assist: return "assist";
		default: return "full";
	}
}

struct AccessConfig
{
	bool paused = false;
	Access fallback = Access::Full;
	std::vector<std::pair<std::string, Access>> clients; // lower-case name prefix -> mode
	std::map<std::string, std::string> keys;             // lower-case name prefix -> key proving it
	std::set<std::string> allow;                         // consent in assist: "run_command", "record", "discard", "save"
	std::string source = "default (no access.json)", error;
};

static std::string accessPath ()
{
#ifdef _WIN32
	return (windowsData () / "access.json").string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/access.json";
#endif
}

static std::optional<Access> parseAccess (const std::string& v)
{
	if (v == "paused") return Access::Paused;
	if (v == "observe") return Access::Observe;
	if (v == "assist") return Access::Assist;
	if (v == "full") return Access::Full;
	return std::nullopt;
}

static std::string lower (std::string v)
{
	for (auto& c : v)
		c = (char)tolower ((unsigned char)c);
	return v;
}

/** read again when the file changes (mtime), at most every call */
static AccessConfig accessConfig ()
{
	static std::mutex m;
	static AccessConfig cached;
	static struct timespec seen {-1, 0};
	static bool existed = false;
	std::lock_guard<std::mutex> lock (m);
#ifdef _WIN32
	WinFileStat st {};
	std::string path = accessPath ();
	bool exists = winFileStat (path, st);
#else
	struct stat st {};
	std::string path = accessPath ();
	bool exists = stat (path.c_str (), &st) == 0;
#endif
	if (exists == existed && (!exists || (st.st_mtimespec.tv_sec == seen.tv_sec && st.st_mtimespec.tv_nsec == seen.tv_nsec)) && seen.tv_sec != -1)
		return cached;
	existed = exists;
	seen = exists ? st.st_mtimespec : timespec {0, 0};
	AccessConfig c;
	if (exists)
	{
		std::ifstream f (path);
		json j = json::parse (f, nullptr, false);
		c.source = path;
		if (j.is_discarded () || !j.is_object ())
		{ // a broken file must not open everything: observe until it is fixed
			c.fallback = Access::Observe;
			c.error = "access.json is not valid JSON: every client may only read until it is fixed";
		}
		else
		{
			// a value of the wrong type is a mistake in the file like an unknown mode: observe until it is fixed
			c.paused = j.contains ("paused") && j["paused"].is_boolean () && j["paused"].get<bool> ();
			if (j.contains ("paused") && !j["paused"].is_boolean ())
				c.fallback = Access::Observe, c.error = "\"paused\" must be true or false: observe";
			else if (j.contains ("default") && !j["default"].is_string ())
				c.fallback = Access::Observe, c.error = "\"default\" must be a mode name (paused, observe, assist, full): observe";
			else if (auto d = parseAccess (j.contains ("default") ? j["default"].get<std::string> () : std::string ("full")))
				c.fallback = *d;
			else
				c.fallback = Access::Observe, c.error = "unknown default mode '" + j["default"].get<std::string> () + "' (paused, observe, assist, full): observe";
			if (j.contains ("clients") && j["clients"].is_object ())
				for (auto& [k, v] : j["clients"].items ())
					if (v.is_string ())
					{
						auto a = parseAccess (v.get<std::string> ());
						c.clients.push_back ({lower (k), a ? *a : Access::Observe});
					}
			// longest prefix first
			std::sort (c.clients.begin (), c.clients.end (), [] (auto& x, auto& y) { return x.first.size () > y.first.size (); });
			if (j.contains ("keys") && j["keys"].is_object ())
				for (auto& [k, v] : j["keys"].items ())
					if (v.is_string () && v.get<std::string> ().size () >= 16) // a short key could be guessed
						c.keys[lower (k)] = v.get<std::string> ();
			for (auto& a : j.value ("allow", json::array ()))
				if (a.is_string ())
					c.allow.insert (a.get<std::string> ());
		}
	}
	if (const char* e = getenv ("CUBASE_MCP_ACCESS")) // headless setups and tests: overrides the default mode
		if (auto a = parseAccess (e))
			c.fallback = *a, c.source += " + CUBASE_MCP_ACCESS";
	cached = c;
	return cached;
}

/** compares in constant time: how long a wrong key took tells nothing about the right one */
static bool sameKey (const std::string& a, const std::string& b)
{
	unsigned char diff = a.size () != b.size ();
	for (size_t i = 0; i < a.size (); ++i)
		diff |= (unsigned char)(a[i] ^ (i < b.size () ? b[i] : 0));
	return diff == 0;
}

/** 'unproven' (if given): the name has a mode above the default in the file, but the request lacks its key */
static Access accessFor (const AccessConfig& c, const std::string& client, const std::string& key, std::string* unproven = nullptr)
{
	if (c.paused)
		return Access::Paused;
	std::string l = lower (client);
	for (auto& [k, a] : c.clients)
		if (l.rfind (k, 0) == 0)
		{
			if (a <= c.fallback) // lowering needs no proof: a client that renames itself only gets the default
				return a;
			auto it = c.keys.find (k);
			if (it != c.keys.end () && !key.empty () && sameKey (key, it->second))
				return a;
			if (unproven)
				*unproven = "access.json gives '" + k + "' the mode " + accessName (a) + ", but a mode above the default (" +
				            accessName (c.fallback) + ") counts only with that client's key (header X-Cubase-MCP-Key, " +
				            "or CUBASE_MCP_KEY for the stdio bridge; README, Security)" +
				            (it == c.keys.end () ? ": the file has no key for it yet" : "");
			return c.fallback;
		}
	return c.fallback;
}

static bool accessPaused () { const auto c = accessConfig (); return c.paused || c.fallback == Access::Paused; }
bool paused () { return accessPaused (); }
bool pausedFor (const std::string& client) { return accessFor (accessConfig (), client, client == tClient ? tClientKey : "") == Access::Paused; }

static json accessJson ()
{
	auto c = accessConfig ();
	std::string unproven;
	Access mode = accessFor (c, tClient, tClientKey, &unproven);
	json j = {{"client", tClient}, {"mode", accessName (mode)}, {"paused", c.paused}, {"set_in", c.source},
	          {"modes", {{"paused", "nothing but cubase_status and diagnostics"},
	                     {"observe", "read and listen (renders, analysis); no changes"},
	                     {"assist", "changes that can be taken back (undo or restore); arbitrary Cubase commands, recording, "
	                                "throwing settings away (discard) and saving over the project's file (save) only with the user's consent in 'allow'"},
	                     {"full", "everything"}}}};
	if (!c.allow.empty ())
		j["allow"] = c.allow;
	if (!c.error.empty ())
		j["error"] = c.error;
	if (!unproven.empty ())
		j["unproven"] = unproven;
	return j;
}

/** empty: allowed; otherwise why not */
/** a boolean argument; anything that is not a boolean counts as false (read outside the handlers, so it must not throw) */
static bool flagArg (const json& a, const char* key) { return a.is_object () && a.contains (key) && a[key].is_boolean () && a[key].get<bool> (); }
static std::string stringArg (const json& a, const char* key)
{
	return a.is_object () && a.contains (key) && a[key].is_string () ? a[key].get<std::string> () : std::string ();
}

static std::string accessRefusal (const Tool& t, const CallEffects& effects)
{
	tSaveOverRefusal.clear ();
	if (effects.diagnostic)
		return "";
	auto c = accessConfig ();
	std::string unproven;
	Access mode = accessFor (c, tClient, tClientKey, &unproven);
	std::string who = "the access mode '" + std::string (accessName (mode)) + "' the user set for this client (" + tClient + ")";
	std::string fix = " Nothing was changed. The user decides this in " + accessPath () + "." + (unproven.empty () ? "" : " Note: " + unproven + ".");
	if (mode == Access::Paused)
		return std::string ("cubase-mcp is paused") + (c.paused ? " by the user" : " for this client (" + tClient + ")") + "." + fix;
	bool reads = !effects.changesProject;
	if (t.debug && mode != Access::Full) // arbitrary calls into Cubase: as much as any change, and more
		return "Refused by " + who + ": the debug tools need the mode full." + fix;
	if (mode == Access::Observe && !reads)
		return "Refused by " + who + ": " + t.name + " changes the project; this client may only read and listen." + fix;
	// files written where the client says (not cubase-mcp's own caches): the user's files, so not for observe

	if (mode == Access::Observe && effects.writesFiles)
		return "Refused by " + who + ": " + t.name + " writes files into a folder of yours; this client may only read and listen." + fix;
	if (mode == Access::Assist)
	{
        const auto& need = effects.consent;
        if (effects.saveOver && !c.allow.count ("save"))
			tSaveOverRefusal = "Refused by " + who + ": 'path' names the project's own file, and saving over it needs the user's consent (add \"save\" "
			                   "to \"allow\", or mode full). The user decides this in " + accessPath ();
		if (!need.empty () && !c.allow.count (need))
			return "Refused by " + who + ": '" + need + "' needs the user's consent (add \"" + need + "\" to \"allow\", or mode full)." + fix;
	}
	return "";
}

//------------------------------------------------------------------------
// Events (events.h): what happened that the calling client did not cause
//------------------------------------------------------------------------
static json eventBrief (const Events::Event& e)
{
	json j = {{"type", e.name}, {"time", e.time}, {"by", e.origin}, {"summary", e.data.value ("summary", "")}};
	for (const char* k : {"tracks", "channels", "may_conflict_with", "change_set", "project", "empty", "parts", "note_count", "file", "files", "from", "to", "client", "tool", "observation_gap", "attribution"})
		if (e.data.contains (k))
			j[k] = e.data[k];
	return j;
}

/** Every result tells the client what happened since its previous call (the user's edits above all). */
static void addSinceLastCall (Result& r)
{
	size_t total = 0;
	auto evs = Events::unseenBy (clientKey (), 12, &total);
	if (evs.empty ())
		return;
	json list = json::array ();
	const Events::Event* lastSel = nullptr;
	for (auto& e : evs)
		if (e.name == "selection.changed")
			lastSel = &e; // only the selection as it is now
	for (auto& e : evs)
		if (e.name != "selection.changed" || &e == lastSel)
			list.push_back (eventBrief (e));
	std::string line = "Since your last call: ";
	for (size_t i = 0; i < list.size (); ++i)
		line += (i ? "; " : "") + list[i].value ("summary", "");
	if (total > evs.size ())
		line += "; and " + std::to_string (total - evs.size ()) + " more (get_events)";
	json since = {{"events", list}, {"note", line}};
	if (total > evs.size ())
		since["more"] = total - evs.size ();
	if (r.isError)
		r.text += "\n" + line;
	else
	{
		r.structured["since_your_last_call"] = since;
		r.text = r.structured.dump (1);
	}
}

static std::function<bool (const Events::Event&)> eventFilter (const json& a, const std::string& client)
{
	std::set<std::string> types;
	if (a.contains ("types") && a["types"].is_array ())
		for (auto& t : a["types"])
			if (t.is_string ())
			{
				if (!Events::known (t))
					throw std::runtime_error ("unknown event type '" + t.get<std::string> () + "'");
				types.insert (t);
			}
	return [types, client] (const Events::Event& e) { return (types.empty () || types.count (e.name)) && e.instance != client; };
}

static json getEvents (const json& a)
{
	Events::touch ();
	auto filter = eventFilter (a, clientKey ());
	size_t limit = (size_t)std::clamp (a.value ("limit", 20), 1, 200);
	std::string cursor = a.value ("cursor", "");
	auto b = cursor.empty () ? Events::latest (filter, limit) : Events::read (cursor, filter, limit);
	json list = json::array ();
	for (auto& e : b.events)
		list.push_back (eventBrief (e));
	Events::unseenBy (clientKey (), 0, nullptr); // the client has seen everything up to now
	json r = {{"events", list}, {"cursor", b.cursor}};
	if (b.truncated)
		r["truncated"] = "events from before this cursor are gone (Cubase restarted or too many events since)";
	if (b.hasMore)
		r["more"] = true;
	if (list.empty ())
		r["note"] = cursor.empty () ? "nothing happened that you did not do yourself" : "nothing new since that cursor";
	return r;
}

static json waitForEvent (const json& a)
{
	auto filter = eventFilter (a, clientKey ());
	double timeout = std::clamp (num (a.value ("timeout_s", json (120)), 120), 1.0, 600.0);
	std::string cursor = a.value ("cursor", "");
	if (cursor.empty ())
		cursor = Events::cursorNow ();
	Events::ListenScope listening; // the selection is watched while somebody waits
	CallContext* ctx = tCall;
	auto start = std::chrono::steady_clock::now ();
	int lastBeat = 0;
	auto stop = [&] {
		if (ctx && ctx->cancelled)
			return true;
		if (accessPaused ())
			return true;
		int s = (int)std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
		if (ctx && ctx->progress && s / 10 > lastBeat)
		{ // a heartbeat: clients keep the call open while progress comes
			lastBeat = s / 10;
			ctx->progress (s, timeout, "waiting for Cubase (" + std::to_string (s) + " s)");
		}
		return false;
	};
	bool got = Events::wait (cursor, (int)(timeout * 1000), filter, stop);
	if (ctx && ctx->cancelled)
		throw std::runtime_error ("cancelled");
	if (accessPaused ())
		throw std::runtime_error ("the user paused Cubase MCP while you waited");
	if (!got)
		return {{"timed_out", true}, {"cursor", cursor}, {"note", "nothing happened within " + std::to_string ((int)timeout) + " s"}};
	auto b = Events::read (cursor, filter, 20);
	json list = json::array ();
	for (auto& e : b.events)
		list.push_back (eventBrief (e));
	Events::unseenBy (clientKey (), 0, nullptr);
	json r = {{"timed_out", false}, {"events", list}, {"cursor", b.cursor}};
	if (b.hasMore)
		r["more"] = true; // more than 20 came: the cursor stops after the last one returned
	if (b.truncated)
		r["truncated"] = "events from before this cursor are gone (Cubase restarted or too many events since)";
	return r;
}

std::timed_mutex& changeMutex () { return gChangeMutex; }

bool rendering (int graceMs) { return gRendering > 0 || steadyNowMs () - gRenderEndMs < graceMs; }

long long steadyMs () { return steadyNowMs (); }

TransportClaims::Owner takeTransportClaim (bool running, const TransportClaims::Window& window)
{
	return gTransportClaims.take (running, steadyNowMs (), window);
}

namespace {
/** Claims the start or stop a transport call is about to cause, before the watcher can see it. A call that fails, or
 *  leaves by an exception, gives the claim back. */
class TransportCall
{
public:
	TransportCall (const std::string& tool, const json& args)
	{
		const std::string action = tool == "transport" ? stringArg (args, "action") : "";
		if (action == "play" || action == "stop" || action == "record")
			id = gTransportClaims.begin (action != "stop", {tClient, clientKey ()});
	}
	~TransportCall () { finish (false, 0); }
	explicit operator bool () const { return id != 0; }
	void finish (bool succeeded, int leadMs)
	{
		if (id)
			gTransportClaims.end (id, succeeded, steadyNowMs (), leadMs);
		id = 0;
	}

private:
	unsigned long long id = 0;
};
} // namespace

P::TimeMap watchTimeMap () { return timeMap (); }

json digestNow () { return P::digest (timeMap ()); }

json selectionNow (int maxNotes) { return P::getSelection ({{"max_notes", maxNotes}}, timeMap ()); }

json mayConflict (const std::vector<std::string>& trackIds, const std::vector<std::string>& trackNames, const std::string& project)
{
	json out = json::array ();
	std::lock_guard<std::mutex> lock (gHistMutex);
	for (auto it = gSets.rbegin (); it != gSets.rend (); ++it) // newest first: the first named is the latest
	{
		auto& c = *it;
		if (c.status.rfind ("reverted", 0) == 0 || (!project.empty () && !c.project.empty () && c.project != project))
			continue;
		bool hit = trackIds.empty () && trackNames.empty (); // an observation gap can affect any change in this project
		for (int seq : c.records)
			if (auto r = findRecord (seq))
			{
				std::string args = r->fullArgs.dump ();
				for (auto& id : trackIds)
					hit = hit || (!id.empty () && args.find ("\"" + id + "\"") != std::string::npos);
				for (auto& n : trackNames)
					hit = hit || (!n.empty () && args.find ("\"" + n + "\"") != std::string::npos);
			}
		if (hit)
			out.push_back (c.id);
	}
	return out;
}

static Result callTool (const std::string& name, const json& args, CallContext* ctx);

/** A tool call; nothing may escape from here (it runs on a connection thread, where an exception ends Cubase). */
Result call (const std::string& name, const json& args, CallContext* ctx)
{
	try
	{
		return callTool (name, args, ctx);
	}
	catch (const std::exception& e)
	{
		log ("tool %s failed outside its handler: %s", name.c_str (), e.what ());
		Result r;
		r.isError = true;
		r.text = std::string ("internal error: ") + e.what ();
		return r;
	}
	catch (...)
	{
		log ("tool %s failed outside its handler", name.c_str ());
		Result r;
		r.isError = true;
		r.text = "internal error";
		return r;
	}
}

static Result callTool (const std::string& name, const json& args, CallContext* ctx)
{
	Result r;
	struct Scope
	{
		Scope (CallContext* c) { tCall = c; tStage = 0; tStages = 1; tRendered.clear (); tMedia.clear (); tContentOnly = false; }
		~Scope () { tCall = nullptr; tMedia.clear (); tContentOnly = false; }
	} scope (ctx);
#ifdef _WIN32
	// Cancellation notifications and the render watcher use their own
	// paths. Wait here only for tool requests that can re-enter Cubase.
	if (name != "cubase_status" && name != "diagnostics")
	{
		std::unique_lock<std::timed_mutex> idle (gExportMutex, std::defer_lock);
		while (!idle.try_lock_for (std::chrono::milliseconds (100))) throwIfCancelled ();
	}
#endif
	auto it = std::find_if (tools ().begin (), tools ().end (), [&] (const Tool& t) { return t.name == name; });
	if (it == tools ().end () || (it->debug && !debugEnabled ()))
	{
		r.known = false;
		return r;
	}
	if (!args.is_object ())
	{
		r.isError = true;
		r.text = "arguments must be an object";
		return r;
	}
	// Cached clients can still call an unlisted tool. Refuse before any project or recovery work.
	if (name == "sing_melody" && !pluginBundleInstalled (kSinger, true))
	{
		r.isError = true;
		r.text = singerMissing () + " Nothing was changed.";
		return r;
	}
	if (std::string why = editionRefusal (name); !why.empty ())
	{
		r.isError = true;
		r.text = why;
		log ("tool %s refused: edition", name.c_str ());
		return r;
	}
	{
		const json ed = editionInfo ().value ("edition", json ());
		P::setEdition (ed.is_string () ? ed.get<std::string> () : "");
	}
	const auto effects = it->contract.evaluate (args);
	bool changes = effects.changesProject;
	if (std::string why = accessRefusal (*it, effects); !why.empty ())
	{
		r.isError = true;
		r.text = why;
		log ("tool %s refused: access mode", name.c_str ());
		return r;
	}
	// Pure immutable metadata preparation runs on this request worker, before any edit.
    // Never replay an edit to discover another dependency after a partial mutation.
    // Validate arguments before any potentially expensive metadata work.
    try {
        if (!it->debug) checkArgs (*it, args);
        const bool fileOnly = (name == "analyze_audio" && args.contains ("file")) || name == "check_delivery";
        if (it->contract.nativePreparation && !fileOnly && Compat::build ().inCubase)
            Abi::prepareMetadata (metadataFor (name, args), [&] {
                if (ctx && ctx->cancelled) throw std::runtime_error ("cancelled before native preparation: nothing was changed");
            });
    } catch (const std::exception& e) { r.isError = true; r.text = e.what (); return r; }
    std::unique_lock<std::timed_mutex> changeLock (gChangeMutex, std::defer_lock);
    std::optional<Events::ClientChange> clientChange;
	if (changes)
	{
		// one change at a time; but never waiting without end behind a call that hangs in a blocked Cubase
		while (!changeLock.try_lock_for (std::chrono::milliseconds (200)))
		{
			std::string why = Introspect::mainThreadRefusal ();
			if (why.empty () && !(ctx && ctx->cancelled))
				continue;
			r.isError = true;
			r.text = why.empty () ? "cancelled before it started: nothing was changed" : why;
			log ("tool %s refused: %s", name.c_str (), why.empty () ? "cancelled" : "main thread blocked");
			return r;
		}
		if (!RecoverySnapshot::Notes::supported (name)) gExpectedNotes = {};
		try { Watch::observeProject (); }
		catch (const std::exception& e) { log ("tool %s: the project is not observed: %s", name.c_str (), e.what ()); }
		clientChange.emplace (); // pending user edits are recorded first; completion also runs on exceptions
	}
	int stepsBefore = P::undoStepsRecorded ();
	std::string setAtStart; // the client's open change set when the call began: the call belongs to it even if
	if (changes)            // end_changes arrives while the call still runs (a cancelled call finishing its step)
	{
		std::lock_guard<std::mutex> lock (gHistMutex);
		if (auto o = gOpenSet.find (clientKey ()); o != gOpenSet.end ())
			setAtStart = o->second;
	}
	const Recovery* rec = changes ? it->recovery : nullptr;
	json before, afterSnap, called = args;
	bool haveBefore = false, haveAfter = false;
	TransportCall transport (name, args);
	// metadataFor names what a tool needs. What it misses is prepared here: a read then runs again, an edit never does
	std::set<std::string> unprepared;
	BackgroundRead::CollectUnprepared collect (&unprepared);
	const auto prepare = [&] (const std::set<std::string>& ids) {
		std::string list;
		for (const auto& id : ids)
			list += (list.empty () ? "" : ", ") + id;
		log ("tool %s: prepared late: %s", name.c_str (), list.c_str ());
		Abi::prepareMetadata ({ids.begin (), ids.end ()}, throwIfCancelled);
	};
	std::set<std::string> late; // what a step swallowed: at least the next call has it
	const auto keepLate = [&] { late.insert (unprepared.begin (), unprepared.end ()); unprepared.clear (); };
	try
	{
		json a = it->debug ? args : withMarkers (*it, checkArgs (*it, args));
		// Record and execute against one identity. Names and indices can point to
		// different channels by the time a restore is previewed or confirmed.
		if (changes && rec && a.contains ("track") && it->contract.canonicalTrack)
			a["track"] = P::trackId (a.at ("track"));
		called = a;
		if (rec && rec->before)
		{
			try
			{
				before = BackgroundRead::withPreparation (unprepared, [&] { return rec->before (a); }, prepare);
				haveBefore = true;
			}
			catch (const std::exception&) // the call itself reports what is wrong (no such track, slot ...)
			{
			}
		}
		keepLate ();
		json out = changes || effects.writesFiles
		               ? it->run (a)
		               : BackgroundRead::withPreparation (unprepared, [&] {
			                 tMedia.clear ();
			                 tRendered.clear ();
			                 tContentOnly = false;
			                 return it->run (a);
		                 }, prepare);
		keepLate ();
		r.structured = out.is_object () ? out : json {{"result", out}};
		r.media = std::move (tMedia); // only a successful call attaches media (preview_audio with media: true)
		tMedia.clear ();
		r.contentOnly = tContentOnly && !r.media.empty ();
		if (changes && rec && rec->before)
		{
			try
			{
				afterSnap = BackgroundRead::withPreparation (unprepared, [&] { return rec->before (a); }, prepare);
				haveAfter = true;
			}
			catch (const std::exception&)
			{
			}
		}
		if (changes)
		{
			int steps = P::undoStepsRecorded () - stepsBefore;
			json rc = {{"kind", steps > 0 ? "undo" : "unchanged"}, {"undo_steps", steps}};
			if (rec && rec->after && (haveBefore || !rec->before))
				rec->after (a, before, r.structured, rc);
			else if (rec && rec->before && !haveBefore)
				rc = {{"kind", "unknown"}, {"undo_steps", steps}, {"note", "the state before the call could not be read"}};
			if (r.structured.contains ("undo_steps"))
				r.structured["undo_steps"] = steps;
			if (!rc.is_null ()) // null: the call only read
				r.structured["recovery"] = rc;
		}
		r.text = r.contentOnly ? r.structured.dump () : r.structured.dump (1);
	}
	catch (const std::exception& e)
	{
		r.isError = true;
		r.text = std::string ("Error: ") + e.what ();
		if (changes)
		{
			int steps = P::undoStepsRecorded () - stepsBefore;
			if (steps > 0)
				r.text += "\nRecovery: this call recorded " + std::to_string (steps) + " undo step(s) before it failed; undo with steps: " +
				          std::to_string (steps) + " takes them back.";
			else if (std::string (e.what ()).find ("Nothing was changed") != std::string::npos)
				r.text += "\nRecovery: nothing to take back.";
			else if (rec && haveBefore && !before.is_null ())
				r.text += "\nRecovery: no undo step was recorded. If anything changed, these were the values before the call: " + before.dump ();

		}
	}
	if (changes && name != "revert_changes")
	{
		int steps = P::undoStepsRecorded () - stepsBefore;
        if (r.isError || setAtStart.empty ()) gExpectedNotes = {};
        bool dry = flagArg (called, "dry_run") || flagArg (called, "check_only");
		std::string kind = r.isError ? "" : r.structured.value ("recovery", json::object ()).value ("kind", "");
		// a refused call, a dry run, a call that only read or changed nothing are not changes
		if (!dry && ((!r.isError && !kind.empty () && kind != "unchanged") || (r.isError && steps > 0)))
		{
			std::string setId = recordChange (*it, called, r, steps, afterSnap, haveAfter, setAtStart);
			if ((name == "try_mix_experiment" || (name == "create_variations" && r.structured.contains ("previews"))) && !r.isError)
			{ // the experiment is decided by its change set: keep it, or revert_changes with this id; a preview that left
			  // steps in the history names the set they are recorded in (issue #50)
				r.structured["change_set"] = setId;
				r.text = r.structured.dump (1);
			}
		}
		if (name == "create_variations" && !r.isError && r.structured.contains ("previews") && !r.structured.contains ("change_set"))
		{ // every candidate was undone: no change was recorded, and the preview says so
			r.structured["change_set"] = nullptr;
			r.text = r.structured.dump (1);
		}
	}
	if (changes)
		clientChange.reset (); // finish attribution before transport events and response delivery
	keepLate ();
	if (!late.empty ())
		try
		{
			prepare (late);
		}
		catch (const std::exception&) // cancelled: the next call prepares it
		{
		}
	if (transport && !r.isError)
	{ // play, stop, record: a transport event that is still to come is this client's (reading the cursor is no reason)
		int lead = 0;
		if (stringArg (called, "action") == "record")
		{
			const json m = P::getRecordingSetup (json::object ()).value ("metronome", json::object ());
			if (m.value ("count_in", false))
			{ // the count-in's bars as long as the bar at the record position: tempo and time signature there
				const auto tm = timeMap ();
				const double at = tm.secondsToBeats (r.structured.value ("position_s", 0.0));
				const double bar = tm.beatsToSeconds (at + tm.barLengthBeats (at)) - tm.beatsToSeconds (at);
				lead = (int)std::clamp (m.value ("count_in_bars", 0) * bar * 1000.0 + 1000.0, 0.0, 120000.0);
			}
		}
		transport.finish (true, lead);
	}
	if (!r.isError && !tRendered.empty ())
	{ // only a call that rendered (renderMix records it), never one that only read files (compare_reference with 'file');
	  // the paths as the result gives them: at the top (export_mix, analyze_audio), under 'mix' (compare_reference) or per track
		json files = json::array ();
		if (r.structured.contains ("file") && r.structured["file"].is_string ())
			files.push_back (r.structured["file"]);
		else if (r.structured.contains ("mix") && r.structured["mix"].is_object () && r.structured["mix"].contains ("file") && r.structured["mix"]["file"].is_string ())
			files.push_back (r.structured["mix"]["file"]);
		else if (r.structured.contains ("tracks") && r.structured["tracks"].is_array ())
			for (auto& t : r.structured["tracks"])
				if (t.is_object () && t.contains ("file") && t["file"].is_string ())
					files.push_back (t["file"]);
		if (files.empty ())
			for (auto& f : tRendered)
				files.push_back (f);
		if (!files.empty ())
		{
			json ev = {{"client", tClient}, {"tool", name}, {"file", files[0]}};
			if (files.size () > 1)
				ev["files"] = files;
			for (const char* k : {"from", "to"})
				if (r.structured.contains (k) && r.structured[k].is_string ())
					ev[k] = r.structured[k];
			ev["summary"] = tClient + " rendered " + (ev.contains ("from") ? ev["from"].get<std::string> () + "-" + ev.value ("to", "") : std::string ("a range")) +
			                " (" + name + ")";
			Events::emit ("render.finished", ev, tClient, clientKey ());
		}
	}
	if (name != "get_events" && name != "wait_for_event" && !it->debug)
		addSinceLastCall (r);
	{
		std::lock_guard<std::mutex> lock (gStatsMutex);
		auto& c = gToolStats[name];
		++c.first;
		c.second += r.isError ? 1 : 0;
		if (!r.isError && !it->debug)
		{ // which clients answered successfully, for the companion's setup check (a read counts as much as a write)
			auto now = std::chrono::system_clock::now ();
			std::time_t tt = std::chrono::system_clock::to_time_t (now);
			int ms = (int)(std::chrono::duration_cast<std::chrono::milliseconds> (now.time_since_epoch ()).count () % 1000);
			std::tm g {};
#ifdef _WIN32
			gmtime_s (&g, &tt);
#else
			gmtime_r (&tt, &g);
#endif
			char buf[40];
			snprintf (buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, ms);
			gClientActivity[tClient] = {buf, name};
			while (gClientActivity.size () > 20) // the newest 20 clients (labels come from the clients themselves)
				gClientActivity.erase (std::min_element (gClientActivity.begin (), gClientActivity.end (),
				                                         [] (const auto& x, const auto& y) { return x.second.first < y.second.first; }));
		}
	}
	log ("tool %s -> %s", name.c_str (), r.isError ? r.text.c_str () : "ok");
	return r;
}

const char* instructions ()
{
	return "cubase-mcp edits the project that is open in Cubase, live. Typical loop: project_summary (project_overview in small "
	       "projects) -> read with get_notes -> change with write_notes / edit_notes / edit_time -> export_mix or analyze_audio the section -> take it back "
	       "(see recovery) if it is worse. When the user says \"this\", \"these notes\" or \"here\", read get_selection and "
	       "pass the ids it returns. Formats used by all tools: a position is a bar number (1 = project start, 9.5 = middle of bar 9), "
	       "\"bar.beat.sixteenth.tick\" (\"5.3.1.0\", 120 ticks per sixteenth), seconds (\"12.5s\") or a marker "
	       "(\"marker:Chorus\" = its start, \"marker:Chorus@end\" = the end of a cycle marker). A track is its id from "
	       "project_overview (\"trk_...\"), its 1-based index or its exact name. Note starts and lengths are in beats "
	       "(quarter notes); pitches are MIDI numbers or names with C3 = 60. Ids (trk_, prt_, note_) stay valid while the "
	       "objects exist; re-read after undo. Every result of a change carries 'recovery': kind 'undo' = only steps in "
	       "Cubase's undo history (undo with steps = undo_steps takes it back; run the calls in 'before_undo' first and "
	       "those in 'after_undo' after it when there are any); 'restore' = not in the undo history (mixer, "
	       "effects, sends, EQ): run the calls in 'restore' to put the old values back; 'lost' = the settings listed in "
	       "'lost' cannot be reconstructed; 'unchanged'; 'unknown'. Tools refuse to throw settings away (replacing a "
	       "plug-in or instrument) unless the call passes discard: true. For a request with several edits, call "
	       "begin_changes with the user's words first and end_changes after; revert_changes takes a set back with Cubase's "
	       "undo only if nothing else happened in between, otherwise selectively, which can be partial and can delete "
	       "what the user edited inside the set's own notes or tracks: show the user the plan first. A refusal that "
	       "names the access mode is the user's decision: tell them, do not work around it. The user works in Cubase too: a result's since_your_last_call lists what happened "
	       "that you did not do (edits by hand, another project opened, a new selection, another client's change); "
	       "re-read what it names before you change it again. When the user wants to do something in Cubase first, "
	       "wait_for_event waits for it. Agent Skills for this server (listening, mixing, arranging, writing) are its skill:// "
	       "resources: when the client does not have them as skills, read skill://cubase-tool-guide/SKILL.md (which tool for "
	       "which task, and which skill takes over) before the first change and skill://cubase-listening/SKILL.md before you "
	       "judge sound.";
}

} // namespace CubaseMcp::Tools
