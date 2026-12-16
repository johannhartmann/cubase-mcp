// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "tools.h"
#include "events.h"
#include "compat.h"
#include "abi_resolver.h"
#include "audio_analysis.h"
#include "music_analysis.h"
#include "note_selection.h"
#include "variations.h"
#include "tune_search.h"
#include "mix_setup.h"
#include "mix_review.h"
#include "automation_shapes.h"
#include "host_bridge.h"
#include "introspect.h"
#include "macui.h"
#include "project_api.h"
#include "version.h"
#include "watch.h"

#include <fstream>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <libproc.h>
#include <CoreFoundation/CoreFoundation.h>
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
#include <optional>
#include <stdexcept>
#include <vector>

using json = nlohmann::json;

namespace CubaseMcp::Tools {

namespace P = CubaseMcp::ProjectApi;

static const char* kPayloadVersion = "2026.10.01"; // format ^\d{4}\.\d{2}\.\d{2}$ (projectplugin.bundle)

//------------------------------------------------------------------------
// Audio file length (seconds) from WAV/RF64/AIFF headers; < 0 if unknown.
//------------------------------------------------------------------------
static uint32_t le32 (const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16 (const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t be32 (const unsigned char* p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

static double audioFileSeconds (const std::string& path)
{
	FILE* f = fopen (path.c_str (), "rb");
	if (!f)
		return -1;
	unsigned char hdr[12];
	double result = -1;
	if (fread (hdr, 1, 12, f) == 12)
	{
		bool riff = !memcmp (hdr, "RIFF", 4) || !memcmp (hdr, "RF64", 4);
		bool aiff = !memcmp (hdr, "FORM", 4) && (!memcmp (hdr + 8, "AIFF", 4) || !memcmp (hdr + 8, "AIFC", 4));
		uint64_t ds64Data = 0;
		uint32_t byteRate = 0;
		unsigned char ch[8];
		while (result < 0 && fread (ch, 1, 8, f) == 8)
		{
			uint32_t size = riff ? le32 (ch + 4) : be32 (ch + 4);
			long next = ftell (f) + (long)size + (size & 1);
			if (riff && !memcmp (ch, "ds64", 4))
			{
				unsigned char b[16];
				if (fread (b, 1, 16, f) == 16)
					ds64Data = (uint64_t)le32 (b + 8) | ((uint64_t)le32 (b + 12) << 32);
			}
			else if (riff && !memcmp (ch, "fmt ", 4))
			{
				unsigned char b[16];
				if (fread (b, 1, 16, f) == 16)
					byteRate = le32 (b + 8);
			}
			else if (riff && !memcmp (ch, "data", 4) && byteRate)
			{
				uint64_t dataSize = (size == 0xFFFFFFFF && ds64Data) ? ds64Data : size;
				result = (double)dataSize / byteRate;
			}
			else if (aiff && !memcmp (ch, "COMM", 4))
			{
				unsigned char b[18];
				if (fread (b, 1, 18, f) == 18)
				{
					uint32_t frames = be32 (b + 2);
					// 80-bit IEEE extended sample rate
					int exp = ((b[8] & 0x7F) << 8) | b[9];
					uint64_t mant = 0;
					for (int i = 0; i < 8; ++i)
						mant = (mant << 8) | b[10 + i];
					double rate = ldexp ((double)mant, exp - 16383 - 63);
					if (rate > 0)
						result = frames / rate;
				}
			}
			if (fseek (f, next, SEEK_SET) != 0)
				break;
		}
	}
	fclose (f);
	return result;
}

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
	try
	{
		return {{"response", cubase ({{"command", "GetMusicalTrack"},
		                              {"type", type},
		                              {"range", {{"mode", "Seconds"}, {"start_time", from}, {"duration", duration}}}},
		                             10.0)}};
	}
	catch (const std::exception&)
	{
		return json::object (); // the time map falls back to 120 bpm, 4/4
	}
}

/** With the tempo track switched off Cubase plays one fixed tempo, whatever the tempo track holds. */
static P::TimeMap timeMap ()
{
	json tempo = musicalTrack ("Tempo");
	if (auto f = P::fixedTempo ())
		tempo = {{"response", {{"track", {{{"events", {{{"start_time", 0.0}, {"tempo", *f}}}}}}}}}};
	else
	{ // ramps: GetMusicalTrack lists the events without their type
		std::vector<double> ramps;
		try
		{
			ramps = P::tempoRampTimes ();
		}
		catch (const std::exception&)
		{
		}
		if (!ramps.empty () && tempo.contains ("response") && tempo["response"].contains ("track"))
			for (auto& t : tempo["response"]["track"])
				if (t.contains ("events"))
					for (auto& e : t["events"])
						for (double r : ramps)
							if (std::fabs (e.value ("start_time", -1.0) - r) < 1e-4)
								e["ramp"] = true;
	}
	return P::TimeMap::fromCubase (tempo, musicalTrack ("Bar Signature"));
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
	if (op == "delete")
		return checked (P::deleteEvents (ids));
	if (op == "move")
	{
		double to = tm.secondsToBeats (tm.parsePosition (a.value ("to", json ())));
		json moves = json::array ();
		for (auto& id : ids)
			moves.push_back ({{"id", id}, {"to", at (id, to)}});
		return checked (P::moveEvents (moves, tm));
	}
	if (op == "copy" || op == "duplicate")
	{
		// copy: one copy at 'to'; duplicate: 'times' copies back to back after the given block
		int times = op == "copy" ? 1 : std::clamp (a.value ("times", 1), 1, 64);
		double base = op == "copy" ? tm.secondsToBeats (tm.parsePosition (a.value ("to", json ()))) : last;
		json copies = json::array ();
		for (int i = 0; i < times; ++i)
			for (auto& id : ids)
				copies.push_back ({{"id", id}, {"to", at (id, base + i * (last - first))}});
		return checked (P::copyParts (copies, tm));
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

struct Tool
{
	std::string name, title, description;
	json input;
	Hints hints;
	std::function<json (const json&)> run;
	bool debug = false;
	bool rangeRequired = false; // from/to (left/right) or a section must be given
};

// change sets (defined near call ())
static json captureMixSetup (const json& a);
static json reviewMix (const json& a);
static json runDirect (const std::string& name, const json& args);
static json tryMixExperiment (const json& a);
static json applyMixSetup (const json& a);
static json captureChannel (const json& track);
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

static json noteInstrumentLoad (json r)
{
	if (r.contains ("slot")) // an effect preset into an insert slot: nothing to load in the background
		return r;
	gInstrumentLoadedAt = nowMs ();
	r["note"] = "The instrument loads its samples in the background (drum kits about 15 s): a render right away can be "
	            "silent. Wait about 20 s before export_mix / analyze_audio.";
	return r;
}

/** for a silent render: a hint when an instrument was loaded moments ago */
static void hintIfLoading (json& out)
{
	int64_t since = nowMs () - gInstrumentLoadedAt.load ();
	if (gInstrumentLoadedAt.load () != 0 && since < kSampleLoadMs)
		out["hint"] = "Silent, but an instrument was loaded " + std::to_string (since / 1000) +
		              " s ago and may still be loading its samples: wait a few seconds and render again.";
}

//------------------------------------------------------------------------
// Rendering and analysis
//------------------------------------------------------------------------
// Progress and cancellation of the running tool call (one per server thread)
//------------------------------------------------------------------------
static thread_local CallContext* tCall = nullptr;
static thread_local int tStage = 0, tStages = 1; // renders of a call with several (compare_tracks)
static thread_local std::vector<std::string> tRendered; // files this call rendered (render.finished reports only these)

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
	return {};
}

/** How far a render is: Cubase writes the WAV header first, then the samples in order. -1 if unknown. */
static double renderFraction (const std::string& dir, std::filesystem::file_time_type since, double seconds)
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
	FILE* f = fopen (best.c_str (), "rb");
	if (!f)
		return -1;
	unsigned char h[512];
	size_t n = fread (h, 1, sizeof (h), f);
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
	auto size = fs::file_size (best, ec);
	if (ec || size < dataAt)
		return -1;
	return std::clamp ((double)(size - dataAt) / (seconds * byteRate), 0.0, 1.0);
}

static std::atomic<int> gRendering {0};
static std::atomic<long long> gRenderEndMs {0};
static std::atomic<long long> gTransportCallMs {0};
static std::mutex gTransportClientMutex;
static std::string gTransportClient, gTransportKey;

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
	RenderWatch (double seconds) : ctx (tCall), stage (tStage), stages (tStages), seconds (seconds)
	{
		if (!ctx)
			return;
		{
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
		stop = true;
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
				std::this_thread::sleep_for (std::chrono::milliseconds (250));
			}
			catch (...)
			{
				std::this_thread::sleep_for (std::chrono::milliseconds (250));
			}
	}
	void watchLoop (std::chrono::steady_clock::time_point start)
	{
		while (!stop)
		{
			std::this_thread::sleep_for (std::chrono::milliseconds (250));
			if (stop)
				break;
			if (!ctx->cancelled && accessPaused ())
				ctx->cancelled = true; // the user paused cubase-mcp: stop the render (Cubase removes the partial file)
			if (ctx->cancelled && !pressed && ++attempts <= 40)
				MacUI::runOnMainAnyMode ([this] { pressed = MacUI::pressSoleButtonOfNewWindow (before); }, 1000);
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
	std::string dir;
	std::filesystem::file_time_type since;
	std::vector<long> before;
	std::thread thread;
	std::atomic<bool> stop {false}, pressed {false};
	int attempts = 0;
};

//------------------------------------------------------------------------
struct Render
{
	std::string file, format;
	double from = 0, to = 0; // project seconds
	nlohmann::json tracks;   // the tracks heard, when not the whole mix
};

/** Cubase always renders into the project's MixDown folder (a path in the request is ignored). Renders are
 *  working files, not mixdowns: they go to ~/Library/Caches/cubase-mcp/renders, which keeps the newest kKeepRenders,
 *  so the user's project folder stays as it was. */
static constexpr size_t kKeepRenders = 50;

static std::filesystem::path renderCache ()
{
	const char* home = getenv ("HOME");
	return std::filesystem::path (home ? home : "/tmp") / "Library/Caches/cubase-mcp/renders";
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
	std::vector<std::pair<fs::file_time_type, fs::path>> files;
	for (auto& e : fs::directory_iterator (dir, ec))
		if (e.is_regular_file () && e.path ().filename ().string ().rfind ("render-", 0) == 0)
			files.push_back ({e.last_write_time (), e.path ()});
	if (files.size () > kKeepRenders)
	{
		std::sort (files.begin (), files.end ());
		for (size_t i = 0; i + kKeepRenders < files.size (); ++i)
			fs::remove (files[i].second, ec);
	}
	return dst.string ();
}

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
	// Cubase hands some edits to the engine on its next idle pass (audio event fades, undo of event volume):
	// a render that starts right after an edit can play the old state. One pass takes well under 50 ms.
	std::this_thread::sleep_for (std::chrono::milliseconds (150));
	std::string fmt = format == "aiff" ? "AIFF" : "WAV";
	throwIfCancelled ();
	RenderingScope rendering; // the event watcher leaves the mixer and the transport alone meanwhile
	json solo; // with 'tracks': only those are audible during the render, the solo state is restored after
	if (a.contains ("tracks"))
	{
		solo = P::soloOnly (a["tracks"]);
		if (solo.is_object () && solo.contains ("error")) // never render the whole mix in place of the tracks asked for
			throw std::runtime_error (solo["error"].is_string () ? solo["error"].get<std::string> () : std::string ("cannot solo those tracks"));
	}
	json resp;
	bool cancelled = false;
	try
	{
		RenderWatch watch (r.to - r.from);
		resp = cubase ({{"command", "ExportMix"},
		                {"file_type", fmt},
		                {"range", {{"mode", "Seconds"}, {"start_time", r.from}, {"duration", r.to - r.from}}}},
		               600.0);
		cancelled = tCall && tCall->cancelled;
	}
	catch (...)
	{
		if (!solo.is_null ())
			P::restoreSolo (solo);
		throw;
	}
	if (!solo.is_null ())
	{
		P::restoreSolo (solo);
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
			std::filesystem::remove (r.file, ec);
		throw Cancelled ();
	}
	if (r.file.empty ())
		throw std::runtime_error ("Cubase did not report the rendered file");
	if (!std::filesystem::exists (r.file, ec))
		throw std::runtime_error ("the render was cancelled in Cubase (no file)");
	r.file = moveToRenderCache (r.file);
	tRendered.push_back (r.file);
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

/** compare_tracks: each track rendered on its own, bands, leaders, conflicts with when they overlap (issue #47) */
static json compareTracks (const json& a)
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
	for (auto& id : a["tracks"])
	{
			              json one = a;
			              one["tracks"] = json::array ({id});
			              auto r = renderMix (one, tm, "wav");
			              from = tm.format (r.from);
			              to = tm.format (r.to);
			              fromS = r.from;
			              Audio::Buffer buf = Audio::read (r.file);
			              frames.push_back (Audio::bandFrames (buf));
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
						                                {"track_ids", {a["tracks"][members[x]], a["tracks"][members[y]]}},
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
	                        "its own loudest moment there (about 93 ms frames, 46 ms apart); overlap_fraction = time both "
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
	int mutedParts = 0, mutedNotes = 0; // left out because their part is muted (issue #48)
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
		for (auto& p : r.value ("parts", json::array ()))
		{
			if (!all && p.value ("muted", false))
			{
				++tn.mutedParts;
				tn.mutedNotes += (int)p.value ("notes", json::array ()).size ();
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
	auto r = musicalTrack (type, from, std::max (0.0, to - from));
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
		mutedParts += t.mutedParts;
		mutedNotes += t.mutedNotes;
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
		std::remove (r.file.c_str ());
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
			if (mutedLeftOut)
				*mutedLeftOut += (int)p.value ("notes", json::array ()).size ();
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
	out["status"] = "ok";
	return out;
}

static json transferGroove (const json& a)
{
	auto tm = timeMap ();
	Music::BarStart bars = [&tm] (double b) { return tm.barStartBeats (b); };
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
	auto g = Music::extractGroove (hits, grid, bars);
	if (g.confidence <= 0)
		throw std::runtime_error ("the source has no usable groove here (" + (g.why.empty () ? std::string ("too few hits") : g.why) + "). Nothing was changed.");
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
	            {"changed", changes.size ()}, {"matched_source_hits", exactHits}, {"strength", strength}};
	if (noData)
		out["unchanged_no_groove_data"] = noData; // grid steps the source never plays
	out["preview"] = preview;
	if (a.value ("dry_run", false) || changes.empty ())
	{
		out["dry_run"] = a.value ("dry_run", false);
		return out;
	}
	json r = checked (P::editNotes ({{"changes", changes}}, tm));
	out["undo_steps"] = r.value ("undo_steps", 1);
	out["note_ids_changed"] = true;
	return out;
}

//------------------------------------------------------------------------
// Variations of one MIDI part (issue #49): proposals change nothing; apply writes one of them back
//------------------------------------------------------------------------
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
	const double ps = part["start_s"].get<double> (), pe = part["end_s"].get<double> ();
	for (auto& p : parts)
		if (p["id"] != part["id"] && p.value ("end_s", 0.0) > ps + 1e-6 && p.value ("start_s", 0.0) < pe - 1e-6)
			throw std::runtime_error ("part " + p.value ("id", "") + " overlaps " + part.value ("id", "") +
			                          ": a variation would also replace its notes. Move or shorten one of them first");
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
	json ctl = P::getControllers ({{"track", t["id"]}, {"from", part["start"]}, {"to", part["end"]}}, tm);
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
	std::string revSrc = t.value ("id", "") + "|" + part.value ("id", "") + "|" + std::to_string (std::lround (ps * 1000)) + "|" +
	                     std::to_string (std::lround (pe * 1000)) + "|" + V::canonical (src) + "|" + ctlEvents.dump () + "|" + meter.dump () + "|" +
	                     tm.format (ps) + "|" + std::to_string (std::lround (tm.secondsToBeats (pe) * 480));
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
		m.cand = V::transform (sp, src, bars, c);
		if (m.cand.refused.empty ())
			V::check (m.cand, src, bars, c, pos);
		m.id = "var_" + V::hex (V::fnv (revision + "|" + V::canonical (m.cand.notes)));
		m.label = js.value ("label", sp.kind);
		m.spec = js;
		made.push_back (std::move (m));
	}

	// apply: the same request again, bound to the revision it was proposed for
	if (a.contains ("apply"))
	{
		std::string want = a["apply"].get<std::string> ();
		if (a.value ("revision", "") != revision)
			throw std::runtime_error ("the part changed since the proposal (revision " + a.value ("revision", std::string ("missing")) + ", now " + revision +
			                          "): propose again and choose from the new candidates. Nothing was changed");
		const Made* pick = nullptr;
		for (auto& m : made)
			if (m.id == want)
				pick = &m;
		if (!pick)
			throw std::runtime_error ("this request does not produce " + want + ": send the same variations and constraints as the proposal. Nothing was changed");
		if (!pick->cand.refused.empty ())
			throw std::runtime_error (want + " breaks the constraints: " + pick->cand.refused.front () + ". Nothing was changed");
		if (V::canonical (pick->cand.notes) == V::canonical (src))
			return {{"applied", want}, {"changed", false}, {"why", "this candidate is the part as it is"}, {"recovery", {{"kind", "unchanged"}}}};
		json notes = json::array ();
		for (auto& n : pick->cand.notes)
			notes.push_back ({{"pitch", n.pitch}, {"start", n.start}, {"length", n.length}, {"velocity", n.velocity}, {"channel", n.channel}});
		json r = checked (P::writeNotes ({{"track", t["id"]}, {"start", part["start"]}, {"length", b1 - b0}, {"mode", "replace"}, {"notes", notes}}, tm));
		json out = {{"applied", want}, {"label", pick->label}, {"part", part["id"]}, {"notes", notes.size ()},
		            {"controllers", "unchanged"}, {"undo_steps", r.value ("undo_steps", 1)}, {"note_ids_changed", true}};
		if (r.contains ("note_ids"))
			out["note_ids"] = r["note_ids"];
		out["recovery"] = {{"kind", "undo"}};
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
	return {{"source", {{"track", t.value ("name", "")}, {"track_id", t["id"]}, {"part", part["id"]}, {"from", part["start"]}, {"to", part["end"]},
	                    {"bars", bars.size ()}, {"meter", meter}, {"notes", src.size ()}, {"controller_events", ctlEvents.size ()},
	                    {"locked_notes", lockedOut}}},
	        {"revision", revision},
	        {"candidates", cands},
	        {"edits", 0},
	        {"next", "Nothing was changed. To use one: the same call with apply: <candidate id> and revision: " + revision +
	                     " (one undo step; controllers stay). A candidate's notes start in beats from the part start."}};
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
	const bool repeat = a.value ("repeat_baseline", false), mixCompare = a.value ("compare_mix", false);
	const int fixed = 1 + (repeat ? 1 : 0) + (mixCompare ? 2 : 0); // baseline, its repeat, mix before and after
	if (budget < fixed + 1)
		throw std::runtime_error ("max_renders " + std::to_string (budget) + " leaves no trial: the baseline" + (repeat ? ", its repeat" : "") +
		                          (mixCompare ? ", the mix before and after" : "") + " take " + std::to_string (fixed) + ". Nothing was changed.");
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
	json renderArgs = json::object ();
	for (const char* k : {"from", "to"})
		if (a.contains (k))
			renderArgs[k] = a[k];
	if (measure == "track")
		renderArgs["tracks"] = json::array ({c.track});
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
		auto m0 = measureOf (Audio::read (r0.file));
		trace.push_back ({{"value", v0}, {"measured", m0 ? json (std::round (*m0 * 100) / 100) : json (nullptr)}, {"file", r0.file}, {"baseline", true}});
		if (!m0)
		{
			result = {{"stop", "silence"}, {"why", "the baseline render is silent in this range: nothing to tune. Nothing was changed."}};
			hintIfLoading (result);
			throw std::runtime_error (result["why"].get<std::string> ());
		}
		baseline = *m0;
		if (repeat)
		{
			auto m1 = measureOf (Audio::read (render (renderArgs).file));
			spread = m1 ? std::fabs (*m1 - *m0) : -1;
			spec.noise = std::max (spread, 0.0);
		}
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
	const bool keep = conflict.empty () && (converged || a.value ("keep_best", false));
	json out = {{"control", {{"label", c.label}, {"kind", c.kind}, {"unit", c.unit}, {"before", v0}, {"range", {lo, hi}}}},
	            {"metric", metric},
	            {"measured_on", measure == "track" ? "the track on its own (its stem, with its sends and groups)" : "the full mix"},
	            {"baseline", std::round (baseline * 100) / 100},
	            {"target", std::round (spec.target * 100) / 100},
	            {"tolerance", tolerance},
	            {"unit", unitM},
	            {"trace", trace},
	            {"renders", {{"used", renders}, {"budget", budget}}},
	            {"best", {{"value", std::round (best.value * 1000) / 1000}, {"measured", std::round (best.measured * 100) / 100}}}};
	out["stop"] = conflict.empty () ? json ({{"reason", Tune::stopName (stop.stop)}, {"why", stop.why}}) : json ({{"reason", "conflict"}, {"why", conflict}});
	if (spread >= 0)
		out["render_spread"] = {{"value", std::round (spread * 100) / 100},
		                        {"note", spread > tolerance / 2 ? "two renders of the same state differ by more than half the tolerance: the output varies "
		                                                          "(random modulation, a sampler's round robin); a measured change this small is not proof"
		                                                        : "two renders of the same state agree; a change bigger than this spread is real"}};
	else
		out["render_spread"] = "not measured (repeat_baseline: true measures it with one more render; issue #54 would give it without one)";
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
		                {"verified", converged && std::fabs (fin - best.value) <= c.eps ()},
		                {"note", converged ? "the value that measured within the tolerance, read back" : "keep_best: the closest value, not within the tolerance"}};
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
	json ov = P::overview (tm);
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
	json sel = P::getSelection ({{"max_notes", 0}}, tm);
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
static json featureReport ();

static std::vector<Tool> makeTools ()
{
	std::vector<Tool> t;

	// --- reading -------------------------------------------------------
	t.push_back ({"project_overview",
	              "Project overview",
	              "The open project at a glance: tempo map, time signatures and every track (id, index, name, type, folder) "
	              "with its parts (id, start/end position, note count). Call this first; the ids are used by the other tools.",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) { return checked (P::overview (timeMap ())); }});

	t.push_back ({"get_notes",
	              "Read MIDI notes",
	              "MIDI notes of a track, optionally only those starting in [from, to). Per note: id, pitch (number and name, "
	              "C3 = 60), pos (bar.beat.sixteenth.tick), start (beats after 'from', or after the project start), length "
	              "(beats, 1 = quarter note), velocity, channel. Notes are grouped by part.",
	              obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getNotes (a, timeMap ())); }});

	t.push_back ({"get_chords_and_keys",
	              "Read chord and key tracks",
	              "Events of the chord track and the key signature track, optionally in [from, to).",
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
		              return json {{"chords", collect ("Chord")}, {"keys", collect ("Key Signature")}};
	              }});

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
	     "in [start, start + length) - use it to rewrite a section in place. One undo step (two when a part is created).",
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
	                    {"channel", integer ("1-16 (default 1)")}},
	                   {"pitch"})}}}},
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
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "unmuted (default: muted parts do not play and are left out) or all written parts"}}},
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
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "MIDI: unmuted (default: muted parts are left out) or all; notes given by id are read as given"}}},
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
	                    {"source_parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "Source parts: unmuted (default) or all; the target is not affected"}}},
	                    {"notes", kNoteIds},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"velocity", boolean ("Also follow the source's accents (default false)")},
	                    {"sensitivity", number ("Audio source: 0-1, default 0.5")},
	                    {"dry_run", boolean ("Only show the moves (default false)")}},
	                   {"track", "source"}),
	              {false, false, false},
	              [] (const json& a) { return transferGroove (a); }});

	t.push_back ({"create_variations",
	              "Propose variations of a MIDI part",
	              "Variations of one MIDI part, as proposals: the part's notes, controllers, tempo and meter are read and bound "
	              "to a revision; nothing is changed. Kinds: original, sparse (leave out the weakest onsets first; focus: "
	              "pitches to make space around, e.g. the snare, within 'step' beats), anticipate (move onsets on a beat, chord "
	              "changes first, 'step' beats earlier, keeping their ends), dynamics (accents, the rhythm stays) and notes (a "
	              "candidate the client wrote). amount 0-1 and seed make each repeatable. lock keeps notes as they are "
	              "(first_of_bar, downbeats, note ids, positions); register and min/max_length limit candidates, which are "
	              "refused when they break a limit. Each candidate has a stable id and a musical diff (notes moved, added, "
	              "removed, pitches, onsets, density per bar, velocity), and rhythm_identical_to names takes with the same "
	              "onsets. apply: <id> with the revision writes that candidate into the part (one undo step; controllers stay); "
	              "it is refused when the part changed since.",
	              obj ({{"track", kTrack},
	                    {"part", str ("Part id (from project_overview); or from/to around exactly one MIDI part")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"variations",
	                     {{"type", "array"},
	                      {"description", "Default: original, sparse 0.3, anticipate 0.5"},
	                      {"items", obj ({{"kind", oneOf ({"original", "sparse", "anticipate", "dynamics", "notes"}, "What to make")},
	                                      {"label", str ("A name for it")},
	                                      {"amount", number ("0-1 (default 0.5): how much of the part changes")},
	                                      {"seed", integer ("Default 1: the same seed gives the same result")},
	                                      {"step", number ("Beats (default 0.5): how much earlier (anticipate), the space around focus notes (sparse)")},
	                                      {"focus", {{"type", "array"}, {"items", kPitch}, {"description", "sparse: make space around these pitches"}}},
	                                      {"notes", {{"type", "array"}, {"description", "kind notes: start (beats from the part start) or pos, pitch, length, velocity, channel"},
	                                                 {"items", obj ({{"pitch", kPitch}, {"start", number ("Beats from the part start")}, {"pos", kPos},
	                                                                 {"length", number ("Beats (default 1)")}, {"velocity", integer ("1-127 (default 100)")},
	                                                                 {"channel", integer ("1-16 (default 1)")}},
	                                                                {"pitch"})}}}},
	                                     {"kind"})}}},
	                    {"lock",
	                     obj ({{"first_of_bar", boolean ("Keep the first note(s) of every bar")},
	                           {"downbeats", boolean ("Keep the notes on the first beat of a bar")},
	                           {"notes", kNoteIds},
	                           {"positions", {{"type", "array"}, {"items", kPos}, {"description", "Keep the notes starting there"}}}})},
	                    {"register", obj ({{"low", kPitch}, {"high", kPitch}})},
	                    {"min_length", number ("Beats: shortest note a candidate may have")},
	                    {"max_length", number ("Beats: longest note a candidate may have")},
	                    {"apply", str ("A candidate id: write it into the part")},
	                    {"revision", str ("With apply: the revision of the proposal")}},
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
	              "back. confirm: true applies the plan and reports what was done, refused or skipped.",
	              obj ({{"change_set", str ("Id from begin_changes, a change result or list_changes")}, {"confirm", boolean ("Apply the plan (default false: only show it)")}},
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
		                  {"length", number ("Beats (default 4)")},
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
	              "leaves the gaps. Slice joints get 3 ms fades. The audio events are replaced by the slices (new ids). Only "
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

	t.push_back ({"update_track",
	              "Rename, move into a folder, or delete a track",
	              "Rename a track, move it into a folder track (folder: the folder's name or id; null = out of any "
	              "folder, to the top level; it goes to the end of the folder and keeps its parts and its channel), or "
	              "delete it together with all its parts (delete: true). One undo step.",
	              obj ({{"track", kTrack},
	                    {"name", str ("New name")},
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
	              "feeding them is soloed), output (the group or bus the channel feeds). MIDI-only tracks have no audio "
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
	              "values back. Returns the new values.",
	              obj ({{"track", kTrack},
	                    {"volume_db", {{"type", {"number", "string"}}, {"description", "dB, e.g. -6.5; \"-inf\" for silence"}}},
	                    {"pan", number ("-100 (left) .. 100 (right)")},
	                    {"mute", boolean ("Mute")},
	                    {"solo", boolean ("Solo")},
	                    {"output", {{"type", {"string", "null"}}, {"description", "Output: group track or output bus name; null = not connected"}}}},
	                   {"track"}),
	              {false, true, true},
	              [] (const json& a) { return checked (P::setMixer (a)); }});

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
	              "Occupied insert slots of a track's channel (audio, instrument, group): slot number, plug-in, bypass, "
	              "sidechain (active; when active its input and the tracks feeding it, see set_sidechain); for "
	              "instrument tracks also the loaded instrument.",
	              obj ({{"track", kTrack}}, {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::getInserts (a)); }});

	t.push_back ({"set_insert",
	              "Put an effect into an insert slot",
	              "Load an effect into insert slot 1-16 of a track ('plugin': name or \"Category/Name\" from list_plugins; "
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
	              [] (const json& a) { return noteInstrumentLoad (checked (P::loadPreset (a))); }});

		t.push_back ({"set_instrument",
	              "Load the instrument of an instrument track",
	              "Load a VST instrument (name or \"Category/Name\" from list_plugins kind instrument) into an instrument "
	              "track, or null to remove it. Not an undo step in Cubase. Replacing or removing a loaded instrument throws "
	              "its settings away for good, so it is refused unless discard: true; the same instrument again keeps it.",
	              obj ({{"track", kTrack}, {"plugin", {{"type", {"string", "null"}}, {"description", "Instrument name, or null"}}}, {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "plugin"}),
	              {false, true, true},
	              [] (const json& a) { return noteInstrumentLoad (checked (P::setInstrument (a))); }});

	t.push_back ({"get_plugin_params",
	              "Read effect parameters",
	              "Parameters of the effect in an insert slot: index, name, value as Cubase shows it (with unit, e.g. "
	              "\"150.0 ms\", \"On\", \"-6.0 dB\") and normalized 0..1. Optional name filter.",
	              obj ({{"track", kTrack}, {"slot", integer ("Insert slot 1-16")}, {"filter", str ("Substring of the parameter name")}},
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
		              "Set parameters of the effect in an insert slot, by name or index, either as a value in the plug-in's "
		              "own units (text, parsed by the plug-in) or normalized 0..1. Returns the resulting values. Not an undo "
		              "step in Cubase: the result's recovery holds the call that puts the old values back.",
		              obj ({{"track", kTrack}, {"slot", integer ("Insert slot 1-16")}, {"params", {{"type", "array"}, {"items", change}}}},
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
	              "parameters). With 'name' it is saved locally (~/Library/Application Support/cubase-mcp/recipes, "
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
	              "Set send 1-8 of a track: destination (name of an FX channel or group track, null to clear), volume_db, "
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
	              "write_automation and automation_gesture. Sends and plug-in parameters are checked and described as "
	              "targets but their lanes cannot be read or written yet (see limits).",
	              obj ({{"track", kTrack}, {"filter", str ("Substring of plug-in parameter names")}, {"limit", integer ("Parameters per plug-in (default 24)")}},
	                   {"track"}),
	              {true, false, true},
	              [] (const json& a) { return checked (P::automationTargets (a)); }});

	t.push_back ({"get_automation",
	              "Read automation",
	              "Automation points of a track's volume (dB), pan (-100..100) or mute (true/false), optionally in [from, to), "
	              "with unit and range, whether automation read is on, and without a lane the static value the channel "
	              "plays. 'target' (from list_automation_targets) instead of 'param': a send or plug-in target is checked "
	              "(stale, ambiguous, read-only) and then refused, because its lane cannot be reached yet.",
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
		              "Write automation points and ramps (fades, swells, pan sweeps) for a track's volume, pan or mute, in one "
		              "undo step. Positions: 'pos', or 'start' beats after the top-level 'start'. mode 'replace' first removes "
		              "the existing points between the first and last written point, or in [from, to) (from alone: to the "
		              "end); with keep_outside (default) guard points hold the old curve at the edges, so the curve outside "
		              "the range stays exactly as it was, also where it was moving. replace with from and to and no points "
		              "clears that range. dry_run: the preview (points removed and added, guards, read state), nothing "
		              "changes. On an empty lane the channel's current value is anchored at the project start, so the shape "
		              "only takes effect from its first point. Switches the track's automation read (R) on so playback "
		              "and export follow it (read: false switches it off). The lane is read back afterwards (verified). A "
		              "lane the call creates has no undo step of its own: reverting the call removes it again once it is "
		              "empty. Send and plug-in targets are refused (see list_automation_targets).",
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
	              "back. Only volume and pan lanes can be written today: send and plug-in targets are previewed, and a "
	              "send gesture offers the return channel's volume as an alternative (which affects every track sending there).",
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
	              "keep their distances. delete. copy: copies at 'to' (distances kept). duplicate: 'times' copies back to "
	              "back right after the given block. split: at 'at'; notes that start before 'at' stay in the left part. "
	              "Audio events are split where the sound continues (clip offset follows) and keep volume and fades. The "
	              "result names the new ids and undo_steps for undo (MIDI copies and splits take 2).",
	              obj ({{"op", oneOf ({"move", "copy", "duplicate", "split", "delete"}, "What to do")},
	                    {"ids", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Part / audio event ids"}}},
	                    {"to", kPos},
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
	                             {"name", str ("Event name")}},
	                            {"path"})}}}},
	                   {"files"}),
	              {false, false, false},
	              [] (const json& a) {
		              auto tm = timeMap ();
		              json clips = json::array ();
		              for (auto& f : a.value ("files", json::array ()))
		              {
			              std::string path = f.value ("path", "");
			              double len = audioFileSeconds (path);
			              if (len <= 0)
				              throw std::runtime_error ("not a readable WAV/AIFF file: " + path);
			              json c = {{"type", "Audio"},
			                        {"file_path", path},
			                        {"start_time", f.contains ("pos") ? tm.parsePosition (f["pos"]) : 0.0},
			                        {"length", len}};
			              if (f.contains ("name"))
				              c["name"] = f["name"];
			              clips.push_back (c);
		              }
		              json track = {{"type", "Audio"}, {"clips", clips}};
		              if (a.contains ("track_name"))
			              track["name"] = a["track_name"];
		              auto r = cubase ({{"command", "CreateTracks"}, {"tracks", json::array ({track})}});
		              return json {{"created", r.value ("tracks", json::array ())}};
	              }});

	t.push_back ({"undo",
	              "Undo or redo",
	              "Undo the last edit steps in Cubase (or redo them with redo: true), e.g. to go back after listening.",
	              obj ({{"steps", integer ("Number of steps, default 1")}, {"redo", boolean ("Redo instead of undo")}}),
	              {false, true, false},
	              [] (const json& a) {
		              int steps = std::clamp ((int)num (a.value ("steps", json (1)), 1), 1, 50);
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
	              "so the result can be listened to. The file is kept in ~/Library/Caches/cubase-mcp/renders (the newest 50 "
	              "renders), not in the project folder. With 'tracks' only those tracks are rendered (a stem).",
	              obj ({{"from", kPos}, {"to", kPos}, {"tracks", kTracks}, {"format", oneOf ({"wav", "aiff"}, "default wav")}}),
	              {false, false, false},
	              [] (const json& a) {
		              auto r = renderMix (a, timeMap (), a.value ("format", "wav"));
		              json out = {{"file", r.file}, {"format", r.format}, {"length_s", std::round ((r.to - r.from) * 1000.0) / 1000.0}};
		              if (!r.tracks.is_null ())
			              out["tracks"] = r.tracks;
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
	              "did). Typical loop: analyze_audio -> edit -> analyze_audio with compare_to = the previous file.",
	              obj ({{"file", str ("Audio file to measure (WAV or AIFF). Default: render the mix of [from, to) now")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks},
	                    {"compare_to", str ("Earlier render (file path) to compare with, e.g. the 'file' of a previous analyze_audio")},
	                    {"timeline", oneOf ({"bars", "even", "none"}, "Loudness timeline per bar (default when the project range is known), in even pieces, or none")}}),
	              {false, false, false},
	              [] (const json& a) {
		              json out;
		              std::vector<Audio::Segment> segs;
		              std::string mode = a.value ("timeline", "");
		              std::optional<double> projectFrom; // project position of the file start, when known
		              Audio::Buffer buf;
		              if (a.contains ("file"))
		              {
			              std::string path = a["file"].get<std::string> ();
			              buf = Audio::read (path);
			              out["file"] = path;
			              if (a.contains ("from") && mode != "none")
			              { // 'from' = project position of the file start, for bar labels
				              auto tm = timeMap ();
				              double f = tm.parsePosition (a["from"]);
				              projectFrom = f;
				              if (mode != "even")
					              segs = barSegments (tm, f, f + buf.seconds ());
			              }
		              }
		              else
		              {
			              auto tm = timeMap ();
			              auto r = renderMix (a, tm, "wav");
			              buf = Audio::read (r.file);
			              out["file"] = r.file;
			              if (!r.tracks.is_null ())
				              out["tracks"] = r.tracks;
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
		              out.update (res);
		              if (res.value ("silent", false))
			              hintIfLoading (out);
		              return out;
	              }});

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
	              "Turn measurements into a short list of findings, each with a range to loop: clipping and stereo "
	              "cancellation risk per bar of the mix (one render), and with 'tracks' (2 to 12, one render each, like "
	              "compare_tracks) competition in a frequency band where two tracks sound at the same time. Each finding "
	              "keeps what was measured, how sure it is and why it may be wrong ('possible masking', not proof) apart "
	              "from the suggestion; listen.call sets the locators around it (pre_roll_bars, tail_bars: default 1); "
	              "where one track can be changed it offers try_mix_experiment arguments (a section-local dip; the "
	              "track turned down is the one that is not 'focus', else the louder one in the band) and names a "
	              "whole-track EQ alternative. 'checked' and 'not_checked' say what was looked at. Changes nothing.",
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
	              "An A/B experiment from a review_mix finding: lower one track by 'amount' dB (default -2, -0.5 to -12) "
	              "only in [from, to) with volume automation (one undo step; the lane is kept outside the range), "
	              "rendering the mix of that passage before and after: loudness change, difference_db and, with 'band', "
	              "that band's level before and after. The answer has a loop to listen to and how to decide: keep it "
	              "(nothing to do) or revert_changes with the answer's change_set (the lane goes back as it was; inside "
	              "begin_changes that is the whole named set). A "
	              "cancelled or failed after-render writes the lane back. The numbers say what changed, not whether it "
	              "is better.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"amount", number ("Dip in dB, -0.5 to -12 (default -2)")},
	                    {"band", oneOf ({"sub", "bass", "low_mid", "mid", "high_mid", "presence", "brilliance"}, "Band to report before and after")}},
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
	              "render counts against max_renders (default 6): the baseline, repeat_baseline (measures the "
	              "render-to-render spread) and compare_mix (the full mix before and after). The answer has the trace, "
	              "the best result, the final value read back and whether the target was verified. Not reached: the "
	              "control goes back (keep_best keeps the closest); cancelled or failed: it goes back if it still holds "
	              "what the trial wrote; a hand move is never overwritten. Not an undo step: the recovery puts the old "
	              "value back (revert_changes rejects the result).",
	              obj ({{"track", kTrack},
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
	                    {"repeat_baseline", boolean ("Render the baseline twice to measure the render spread (one more render)")},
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
	              "then selects in the Pool). in: 'project' first gives the focus to the project window, for commands on "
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
		              std::string window;
		              auto r = Introspect::command (a.value ("category", ""), a.value ("name", ""), a.value ("check_only", false), [&] () -> std::string {
			              window = MacUI::keyWindowTitle ();
			              if (target && MacUI::keyWindowNumber () != target)
				              return "the focus moved away from the project window of '" + project + "' (now: '" + window + "') before the command ran; nothing was run";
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
	              "Version of the extension, whether it is connected to Cubase, which Cubase build runs, how the Cubase "
	              "internals used so far were found in it (exact, moved to another vtable slot, similar code, or missing), and "
	              "per feature whether it is verified, untested or unavailable on this build (details: diagnostics).",
	              obj (json::object ()),
	              {true, false, true},
	              [] (const json&) {
		              json r = {{"version", CUBASE_MCP_VERSION_STR}, {"connected", HostBridge::instance ().hasHost ()}, {"debug_tools", debugEnabled ()}};
		              r.update (Compat::report ());
		              r["parameter_names"] = ProjectApi::parameterNameSources ();
		              json feats = json::object ();
		              for (auto& f : featureReport ())
			              feats[f["id"].get<std::string> ()] = f["status"];
		              r["features"] = feats;
		              r["access"] = accessJson ();
		              r["clients"] = clientActivity ();
		              if (r.value ("cubase", json::object ()).value ("running_in_cubase", false))
			              r["project"] = P::projectBrief ();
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

	t.push_back ({"get_events",
	              "What happened in Cubase",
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
	static const std::vector<Tool> t = makeTools ();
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
static void checkArgs (const Tool& t, const json& a)
{
	const json& props = t.input.value ("properties", json::object ());
	for (auto& [k, v] : a.items ())
		if (!props.contains (k))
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
}

static json withMarkers (const Tool& t, json a)
{
	if (a.contains ("section") && a["section"].is_string ())
	{
		std::string name = a["section"].get<std::string> ();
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
//   verified     this Cubase build passed the live suite with this extension version (Compat::verifiedBuild)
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
	    {"read_project", "Read the project", {"project_overview", "get_notes", "get_controllers", "get_markers", "get_automation", "get_chords_and_keys"},
	     {"IProjectInformation::activeProject", "IProjectObject2::name", "IProjectObject2::children", "IProjectIterator::next", "IMidiEvent::pitch"},
	     [] { P::overview (timeMap ()); }},
	    {"edit_midi", "Write and edit MIDI", {"create_part", "write_notes", "edit_notes", "quantize_notes", "humanize_notes", "write_controllers", "create_variations"},
	     {"MContext::editTarget", "ProjectEdit::addCommand", "IProjectEdit::commit", "IProjectEdit::insert", "IProjectEdit::remove", "IMidiEvent::setVelocity",
	      "IMidiPart::initContent"},
	     nullptr},
	    {"tracks", "Add, rename, move and delete tracks", {"add_track", "update_track"},
	     {"MMacroCommand::MMacroCommand", "MMacroCommand::size", "FolderGroup::Services::createTrack", "CommandManager::registerExecuted",
	      "projectOf(MTrackEvent)", "ResourceString::get", "AddTrack FX Channel drop", "AddTrack undo name", "GAction::GAction", "GAction::setInt",
	      "GAction::interpret", "GAction::size", "IProject4::createTrack"},
	     nullptr},
	    {"arrangement", "Arrangement, time, tempo, markers, automation, audio events",
	     {"edit_time", "edit_arrangement", "update_events", "set_tempo", "set_time_signature", "write_markers", "write_automation", "automation_gesture",
	      "import_audio", "quantize_audio"},
	     {"MAudioEvent::setVolume", "MAudioEvent::pitchFactor", "MAudioEvent::stretchFactor", "PAudioPitchCommand::PAudioPitchCommand",
	      "PAudioPitchCommand::size", "PAudioStretchCommand::PAudioStretchCommand", "PAudioStretchCommand::size", "IProjectEdit::insertTime",
	      "IProjectEdit::deleteTime", "ITempoObject::setBpm", "ISignatureObject::set", "IAudioEvent2::setVolume", "IAutomation::trackFor"},
	     [] { timeMap (); }},
	    {"mixer", "Mixer: volume, pan, mute, solo, routing, sends, side-chains", {"get_mixer", "set_mixer", "get_sends", "set_send", "set_sidechain", "list_automation_targets"},
	     {"Binding::Value::beginEdit", "Binding::Value::performEdit", "Binding::Value::endEdit", "VSTVolumeValue::setGain", "VSTVolumeValue::dbToPosition"},
	     [] { P::getMixer (json::object ()); }},
	    {"effects", "Insert effects, plug-in parameters, channel strip, instruments",
	     {"list_plugins", "get_inserts", "set_insert", "get_plugin_params", "set_plugin_params", "get_channel_strip", "set_channel_eq", "set_channel_strip", "set_instrument",
	      "capture_mix_setup", "apply_mix_setup"},
	     {"VstParamValue::plugin", "VstParamValue::index", "PlugIn::parameterHost", "ParameterHost::editController", "UMenuValue::populateMenu", "UMenuValue::updateRange", "UCommandMenuItem::tag"},
	     [] { P::listPlugins (json::object ()); }},
	    {"presets", "Sounds and effect presets (MediaBay)", {"list_presets", "load_preset"},
	     {"FNPath::FNPath", "FNPath::size", "PathToVstPresetMedium::convert", "VstPresetMedium::VstPresetMedium", "VstPresetMedium::size",
	      "VstPresetMedium::kind", "ObjectList::init", "ObjectList::append", "ObjectList::destroy", "MediaApplier::instance", "MediaApplier::apply",
	      "VSTChannel::ofTrack", "VSTChannel::inserts", "InsertSlots::firstFree", "InsertSlots::loadPreset"},
	     [] { P::listPresets ({{"limit", 1}}); }},
	    {"render", "Render and analyze audio", {"export_mix", "analyze_audio", "compare_tracks", "tune_to_target", "review_mix", "try_mix_experiment"}, {},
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

/** messages that may name the user's tracks or files are not passed on; the resolver's own are */
static std::string safeReason (const std::string& msg)
{
	if (msg.rfind ("Cubase internal '", 0) == 0 || msg.find ("not connected") != std::string::npos)
		return msg;
	return "the read-only check of this feature failed";
}

static json featureReport ()
{
	const Compat::Verified* verified = Compat::verifiedBuild ();
	const auto& b = Compat::build ();
	json out = json::array ();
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
		json states = Abi::probe (f.internals);
		std::vector<std::string> missing;
		for (auto& [id, st] : states.items ())
			if (st == "missing")
				missing.push_back (id);
		std::string probeError;
		if (f.probe)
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
		if (!missing.empty ())
		{
			std::string list;
			for (auto& m : missing)
				list += (list.empty () ? "" : ", ") + m;
			e["status"] = "unavailable";
			e["reason"] = "This Cubase build (" + b.version + ") changed what the feature needs (" + list + "). Its tools refuse to run "
			              "instead of guessing; all other features keep working. Report it with the 'Cubase version report' issue "
			              "form and this diagnostics output; an update of cubase-mcp brings it back.";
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
		else if (const Compat::Verified* other = Compat::verifiedOtherVersion ())
		{ // the same Cubase build, checked with another version of the extension: not this one (issue #43)
			e["status"] = "untested";
			e["reason"] = "Everything this feature needs was found. This Cubase build (" + b.version + ") passed the live suite with "
			              "cubase-mcp " + other->extension + " (" + other->date + "), not with this version (" CUBASE_MCP_VERSION_STR ").";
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

static std::string macosVersion ()
{
	char buf[64] = {0};
	size_t n = sizeof (buf);
	return sysctlbyname ("kern.osproductversion", buf, &n, nullptr, 0) == 0 ? buf : "";
}

static json diagnostics ()
{
	const auto& b = Compat::build ();
	const Compat::Verified* v = Compat::verifiedBuild ();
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
	return {{"cubase_mcp", CUBASE_MCP_VERSION_STR},
	        {"cubase", {{"version", b.inCubase ? json (b.version) : json (nullptr)}, {"build_uuid", b.uuid}, {"arch", b.arch}, {"verified_build", v != nullptr},
	                      {"verified_with", v ? json ({{"extension", v->extension}, {"commit", v->commit}, {"date", v->date}, {"suite", v->suite}}) : json (nullptr)}}},
	        {"macos", macosVersion ()},
	        {"connected", HostBridge::instance ().hasHost ()},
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
struct Recovery
{
	std::function<json (const json& args)> before; // the state the call is going to overwrite
	std::function<void (const json& args, const json& before, const json& out, json& rec)> after;
};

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

/** the lane a write_automation call addresses, as {track, param} (param from 'param' or target.kind) */
static json autoLane (const json& a)
{
	std::string param = a.value ("param", "");
	if (param.empty () && a.contains ("target") && a["target"].is_object ())
		param = a["target"].value ("kind", "");
	return {{"track", a.value ("track", json ())}, {"param", param.empty () ? "volume" : param}};
}

/** the lane an applied automation_gesture wrote: the target's volume or pan lane (a dip without target: volume) */
static json gestureLane (const json& a)
{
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
	return json {{"lane", r.contains ("lane")}, {"read", r.value ("read", false)}, {"points", pts}};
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
	if (out.value ("lane_created", false))
	{ // not in the undo history: removed after the whole revert (the removal is an undo step of its own,
	  // which must not land between the undo batches), and only while the lane is still empty
		json r = lane;
		r["remove_lane"] = true;
		r["_if_empty"] = true;
		rec["after_revert"] = json::array ({restoreCall ("write_automation", r)});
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
	// the mix, per bar: clipping and stereo
	auto r = renderMix (range, tm, "wav");
	Audio::Buffer buf = Audio::read (r.file);
	auto segs = barSegments (tm, r.from, r.from + buf.seconds ());
	if (segs.empty ())
		segs = Audio::evenSegments (buf.seconds ());
	auto stats = Audio::segmentStats (buf, segs);
	std::vector<MixReview::Bar> bars;
	for (size_t i = 0; i < segs.size (); ++i)
		bars.push_back ({tm.format (r.from + segs[i].from), tm.format (r.from + segs[i].to), stats[i]});
	json mixRes = Audio::analyze (buf);
	throwIfCancelled ();
	// the tracks against each other (one render each)
	json cmp;
	std::map<std::string, std::string> ids;
	if (withTracks)
	{
		json c = a;
		c["from"] = tm.format (r.from);
		c["to"] = tm.format (r.to);
		for (const char* k : {"focus", "max_findings", "pre_roll_bars", "tail_bars"})
			c.erase (k);
		cmp = compareTracks (c);
		const json& tracks = cmp["tracks"];
		for (size_t k = 0; k < tracks.size () && k < a["tracks"].size (); ++k)
			ids[tracks[k]["track"].get<std::string> ()] = a["tracks"][k].is_string () ? a["tracks"][k].get<std::string> () : a["tracks"][k].dump ();
	}
	MixReview::Options o;
	o.maxFindings = (size_t)std::clamp (a.value ("max_findings", 6), 1, 20);
	if (a.contains ("focus"))
		o.focus = a["focus"].is_string () ? a["focus"].get<std::string> () : a["focus"].dump ();
	json res = MixReview::findings (bars, cmp, ids, o);
	for (auto& f : res["findings"])
	{
		f["listen"] = listenLoop (tm, f["range"]["from"], f["range"]["to"], pre, tail);
		if (f.value ("experiment", json ()).is_object ())
		{
			json e = f["experiment"];
			f["experiment"] = {{"tool", "try_mix_experiment"},
			                   {"arguments", {{"track", e["track"]}, {"from", e["from"]}, {"to", e["to"]}, {"amount", e["amount"]}}},
			                   {"why", e["why"]}};
			if (f.contains ("band"))
				f["experiment"]["arguments"]["band"] = f["band"];
		}
	}
	json checked = json::array ({"clipping per bar of the mix", "stereo correlation per bar of the mix"});
	if (withTracks)
		checked.push_back ("competition in a frequency band where the given tracks sound at the same time");
	json out = {{"from", tm.format (r.from)}, {"to", tm.format (r.to)},
	            {"mix", {{"file", r.file}, {"integrated_lufs", mixRes["loudness"]["integrated_lufs"]}, {"peak_dbfs", mixRes["level"]["peak_dbfs"]}}},
	            {"findings", res["findings"]},
	            {"checked", checked},
	            {"not_checked", json::array ({"tonal balance against a reference (compare_reference)", "arrangement, timing, tuning",
	                                          "masking inside a single track"})}};
	if (!withTracks)
		out["hint"] = "tracks: [two or more tracks] also looks for band competition between them (one render each)";
	if (res["more"].get<int> () > 0)
		out["more"] = res["more"];
	out["note"] = res["findings"].empty () ? "Nothing to report in what was checked; that is not a verdict on the mix."
	                                       : "Findings are ordered by how much they stand out; each has a loop to listen to "
	                                         "(listen.call sets the locators) and, where one track can be changed, a reversible "
	                                         "experiment. Measured facts and suggestions are kept apart; the suggestions are judgment calls.";
	return out;
}

/** one reversible experiment: a section-local level dip on one track, measured on the mix before and after */
static json tryMixExperiment (const json& a)
{
	auto tm = timeMap ();
	if (!a.contains ("track") || !a.contains ("from") || !a.contains ("to"))
		throw std::runtime_error ("track, from and to (or section): the passage to try it in");
	double amount = a.value ("amount", -2.0);
	if (!(amount >= -12 && amount <= -0.5))
		throw std::runtime_error ("amount: a dip of -0.5 to -12 dB (a boost is not offered as an experiment)");
	json range = {{"from", a["from"]}, {"to", a["to"]}};
	std::string band = a.value ("band", std::string ());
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
	json lane = gestureLane ({{"track", a["track"]}, {"gesture", "dip"}});
	json laneBefore = autoLaneBefore (lane);
	json g = runDirect ("automation_gesture", {{"track", a["track"]}, {"gesture", "dip"}, {"from", a["from"]}, {"to", a["to"]}, {"amount", amount}, {"apply", true}});
	json after;
	Audio::Buffer afterBuf;
	try
	{
		throwIfCancelled ();
		afterBuf = measure (resA);
	}
	catch (...)
	{ // not measured: the dip is written back out, so a cancelled or failed experiment leaves nothing behind
		json rec = json::object ();
		autoLaneAfter (lane, laneBefore, g.value ("written", json::object ()), rec);
		for (auto& c : rec.value ("selective", json::array ()))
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
	json measured = {{"loudness_change_lu", cmp.value ("loudness_lu", json ())},
	                 {"mix_before", {{"file", resB["file"]}, {"integrated_lufs", resB["loudness"]["integrated_lufs"]}}},
	                 {"mix_after", {{"file", resA["file"]}, {"integrated_lufs", resA["loudness"]["integrated_lufs"]}}},
	                 {"difference_db", cmp.value ("difference_db", json ())}};
	if (!band.empty ())
		measured["band"] = {{"band", band}, {"before_db", bandLevel (resB)}, {"after_db", bandLevel (resA)}};
	json out = {{"experiment", {{"kind", "dip"}, {"track", a["track"]}, {"from", tm.format (tm.parsePosition (a["from"]))}, {"to", tm.format (tm.parsePosition (a["to"]))},
	                            {"amount_db", amount}}},
	            {"written", g.value ("written", json ())},
	            {"measured", measured},
	            {"listen", listenLoop (tm, a["from"], a["to"], 1, 1)},
	            {"decide", {{"keep", "nothing to do: the dip stays"},
	                        {"discard", "revert_changes with this answer's change_set: the volume lane goes back as it was (inside begin_changes that is the whole named set)"}}},
	            {"limits", json::array ({"a dip lowers the whole track in this passage, in every band, not only where it competed",
	                                     "the numbers say what changed in the mix, not whether it sounds better: listen to the loop"})}};
	for (const char* k : {"lane_created", "read", "verified"})
		if (g.contains (k))
			out[k] = g[k];
	return out;
}

static const std::map<std::string, Recovery>& recoveries ()
{
	static const std::map<std::string, Recovery> m = {
	    {"set_mixer",
	     {[] (const json& a) { return P::getMixer ({{"track", a["track"]}, {"_exact", true}})["channels"].at (0); },
	      [] (const json& a, const json& b, const json&, json& rec) {
		      json r = {{"track", b["id"]}};
		      for (const char* f : {"volume_db", "pan", "mute", "solo", "output"})
			      if (a.contains (f))
				      r[f] = b.value (f, json ());
		      addRestore (rec, restoreCall ("set_mixer", r));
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
				      addRestore (rec, restoreCall ("set_channel_strip", {{"track", a["track"]}, {"module", kind}, {"load", nullptr}, {"discard", true}}));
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
	     {[] (const json& a) { return P::getInserts ({{"track", a["track"]}}); },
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
		      json names = json::array ();
		      for (auto& src : b.value ("sources", json::array ()))
			      names.push_back (src["track"]);
		      if (b.value ("active", false))
			      r["sources"] = names;
		      addRestore (rec, restoreCall ("set_sidechain", r));
		      for (auto& src : b.value ("sources", json::array ())) // the exact send levels of the old sources
			      addRestore (rec, restoreCall ("set_send", {{"track", src["track"]}, {"slot", src["slot"]}, {"volume_db", src.value ("volume_db", json ())},
			                                                 {"on", src.value ("on", true)}, {"pre_fader", src.value ("pre_fader", false)}}));
	      }}},
	    {"locators",
	     {[] (const json& a) {
		      if (!a.contains ("left"))
			      return json ();
		      return cubase ({{"command", "Locators"}, {"action", "Get"}});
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
	    {"automation_gesture", // a gesture that was applied is a write_automation on a volume or pan lane
	     {[] (const json& a) {
		      json lane = gestureLane (a);
		      return a.value ("apply", false) && (lane["param"] == "volume" || lane["param"] == "pan") ? autoLaneBefore (lane) : json ();
	      },
	      [] (const json& a, const json& b, const json& out, json& rec) {
		      if (!out.contains ("written"))
		      {
			      rec = nullptr; // a preview
			      return;
		      }
		      autoLaneAfter (gestureLane (a), b, out["written"], rec);
	      }}},
	    {"try_mix_experiment", // a dip on the volume lane, like an applied automation_gesture
	     {[] (const json& a) { return autoLaneBefore (gestureLane ({{"track", a.value ("track", json ())}, {"gesture", "dip"}})); },
	      [] (const json& a, const json& b, const json& out, json& rec) {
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
		      for (auto c = chans.rbegin (); c != chans.rend (); ++c)
		      {
			      const json& steps = (*c).value ("steps", json::array ());
			      for (auto st = steps.rbegin (); st != steps.rend (); ++st)
			      {
				      if ((*st).value ("status", std::string ()) != "applied")
					      continue;
				      for (auto& r : (*st).value ("restore", json::array ()))
					      addRestore (rec, r);
				      for (auto& l : (*st).value ("lost", json::array ()))
					      addLost (rec, l.get<std::string> ());
			      }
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

/** Whether this call can change the project: what observe refuses and what takes the change lock. Reading the
    cursor, playing and stopping (listening), dry runs and a revert plan without confirm only read. */
static bool changesProject (const Tool& t, const json& a)
{
	static const std::set<std::string> no = {"export_mix", "analyze_audio", "compare_tracks", "compare_reference", "list_commands", "cubase_status", "capture_mix_setup", "review_mix",
	                                             "begin_changes", "end_changes", "debug_event"};
	if (t.hints.readOnly || t.debug || no.count (t.name))
		return false;
	if (t.name == "transport")
	{
		std::string act = stringArg (a, "action");
		return act != "position" && act != "play" && act != "stop";
	}
	if (flagArg (a, "dry_run") || flagArg (a, "check_only"))
		return false;
	if (t.name == "revert_changes" && !flagArg (a, "confirm"))
		return false;
	if (t.name == "create_variations" && !a.contains ("apply")) // a proposal only reads
		return false;
	if ((t.name == "automation_gesture" || t.name == "apply_mix_setup") && !flagArg (a, "apply")) // a preview or plan only reads
		return false;
	return true;
}

/** One change at a time: undo steps counted across a call belong to it. */
static std::mutex gChangeMutex;

//------------------------------------------------------------------------
bool debugEnabled ()
{
	if (const char* e = getenv ("CUBASE_MCP_DEBUG"))
		if (*e && strcmp (e, "0") != 0)
			return true;
	const char* home = getenv ("HOME");
	if (!home)
		return false;
	struct stat st {};
	return stat ((std::string (home) + "/Library/Application Support/cubase-mcp/debug").c_str (), &st) == 0;
}

json list ()
{
	json out = json::array ();
	bool dbg = debugEnabled ();
	for (auto& t : tools ())
	{
		if (t.debug && !dbg)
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
	json args, fullArgs;
	json recovery = json::object (), result = json::object (); // result: ids the call created (note_ids, part_id, id)
	json afterSnap;               // the values the call left (for restore-kind records), to spot later hand edits
	bool hasAfter = false, ok = true, reverted = false;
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
};

static std::mutex gHistMutex;
static std::deque<ChangeRecord> gHistory;
static std::deque<ChangeSet> gSets;
static std::map<std::string, std::string> gOpenSet; // client connection (clientKey) -> named set id
static int gSeq = 0, gSetSeq = 0;
thread_local std::string tClient = "unknown client";
thread_local std::string tConnection;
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
			json j = {{"seq", r->seq}, {"summary", recordSummary (*r)}, {"recovery", r->recovery.value ("kind", "")}, {"undo_steps", r->undo}};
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

/** Called for every call that can change the project, after it ran. */
static std::string recordChange (const Tool& t, const json& a, const Result& res, int undo, const json& afterSnap, bool hasAfter)
{
	ChangeRecord r;
	r.time = nowIso ();
	r.client = tClient;
	r.connection = clientKey ();
	r.tool = t.name;
	r.title = t.title;
	r.args = briefArgs (a);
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
		if (r.recovery.contains ("undo_steps") && r.recovery["undo_steps"].is_number_integer ())
			r.undo = std::max (r.undo, r.recovery["undo_steps"].get<int> ());
		if (!r.recovery.is_object ())
			r.recovery = json::object ();
		for (const char* k : {"note_ids", "part_id", "part_created", "id", "mode", "removed"})
			if (res.structured.contains (k))
				r.result[k] = res.structured[k];
	}
	try
	{
		r.project = P::projectId ();
		auto tm = timeMap ();
		r.fpAfter = P::fingerprint (tm);
		r.handEdits = Watch::handEdits (false);
		if (r.ok && t.name == "write_notes" && res.structured.contains ("note_ids"))
		{ // what was written, so a revert finds the notes after Cubase gave them new ids (undo/redo recreates them)
			std::set<std::string> ids;
			for (auto& i : res.structured["note_ids"])
				ids.insert (i.get<std::string> ());
			json content = json::array ();
			json got = P::getNotes ({{"track", a.value ("track", json ())}}, tm);
			for (auto& p : got.value ("parts", json::array ()))
				for (auto& n : p.value ("notes", json::array ()))
					if (ids.count (n.value ("id", "")))
						content.push_back ({{"id", n["id"]}, {"part", p.value ("id", "")}, {"pitch", n["pitch"]}, {"pos", n["pos"]},
						                    {"length", n["length"]}, {"velocity", n["velocity"]}, {"channel", n["channel"]}});
			r.result["notes"] = content;
			r.result["track"] = got.value ("track_id", "");
		}
	}
	catch (const std::exception&)
	{
	}
	std::lock_guard<std::mutex> lock (gHistMutex);
	r.seq = ++gSeq;
	ChangeSet* set = nullptr;
	if (auto o = gOpenSet.find (r.connection); o != gOpenSet.end ())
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
	std::lock_guard<std::mutex> lock (gHistMutex);
	auto o = gOpenSet.find (clientKey ());
	if (o == gOpenSet.end ())
		throw std::runtime_error ("no change set is open for this client (begin_changes starts one)");
	ChangeSet* c = findSet (o->second);
	gOpenSet.erase (o);
	if (!c)
		throw std::runtime_error ("the change set was dropped from the history (too old)");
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
	checkArgs (*it, args);
	return it->run (withMarkers (*it, args));
}

//------------------------------------------------------------------------
// Mix setups (issue #61): capture channels as a local recipe, plan and apply it on other channels
//------------------------------------------------------------------------
/** One channel as a mix setup holds it: level, pan, output, inserts with their writable parameters, EQ, strip modules,
 *  sends; exact values (for restores and comparisons). Read only. */
static json captureChannel (const json& track)
{
	json m = checked (P::getMixer ({{"track", track}, {"_exact", true}}))["channels"].at (0);
	json ch = {{"key", m.value ("track", std::string ())},
	           {"id", m.value ("id", std::string ())},
	           {"mixer", {{"volume_db", m.value ("volume_db", json ())}, {"pan", m.value ("pan", json ())}, {"output", m.value ("output", json ())}}}};
	json ins = checked (P::getInserts ({{"track", track}}));
	json inserts = json::array ();
	for (auto& i : ins.value ("inserts", json::array ()))
	{
		json e = {{"slot", i["slot"]}, {"plugin", i.value ("plugin", json ())}, {"bypass", i.value ("bypass", false)}};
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
	const char* home = getenv ("HOME");
	return std::filesystem::path (home ? home : "/tmp") / "Library/Application Support/cubase-mcp/recipes";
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
		brief.push_back ({{"key", ch["key"]}, {"track_id", ch["id"]}, {"inserts", ch["inserts"].size ()}, {"sends", ch["sends"].size ()},
		                  {"strip_modules", std::count_if (ch["strip"].begin (), ch["strip"].end (), [] (const json& m) { return m["module"].is_string (); })}});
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
		json steps = MixSetup::planChannel (*src, dst, id, o, env);
		plans.push_back ({{"from", from}, {"to", {{"track", dst["key"]}, {"id", id}}}, {"steps", steps}, {"summary", MixSetup::summary (steps)}});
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
	int applied = 0, failed = 0;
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
static bool stillAsLeft (const ChangeRecord& r)
{
	if (!r.hasAfter)
		return true;
	auto f = recoveries ().find (r.tool);
	if (f == recoveries ().end () || !f->second.before)
		return true;
	try
	{
		return comparable (f->second.before (r.fullArgs)) == comparable (r.afterSnap);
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
	std::string fpNow = P::fingerprint (tm);
	std::vector<ChangeRecord> recs;
	bool laterUndo = false;
	std::string laterSet;
	int firstUndo = std::numeric_limits<int>::max ();
	bool setOpen = false;
	size_t missing = 0, recorded = 0; // records of the set the history no longer holds (issue #25)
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
		if (c->status == "open" && confirm)
		{ // only a confirmed revert closes the set: a preview changes nothing, so the client can keep adding to it
		  // (issue #24); the plan is computed again from the history right here when it is confirmed
			c->status = "finished";
			c->finished = nowIso ();
			gOpenSet.erase (c->connection);
		}
		recorded = c->records.size ();
		for (int seq : c->records)
			if (auto r = findRecord (seq))
				recs.push_back (*r);
			else
				++missing;
		// Cubase undoes the newest steps of its history: undoing this set's steps is only right if every undo step
		// from its first undo-kind change on is this set's own. A step of another call in between (A1, B, A2)
		// would be undone instead of A1 (issue #22), so the whole segment is checked, not just what came after.
		for (auto& r : recs)
			if (!r.reverted && r.undo > 0)
				firstUndo = std::min (firstUndo, r.seq);
		for (auto& r : gHistory)
			if (r.seq > firstUndo && r.undo > 0 && !(r.reverted && r.revertedByUndo) && r.project == projectNow)
			{
				if (r.set != id)
					laterUndo = true, laterSet = r.set;
				else if (r.reverted)
					laterUndo = true, laterSet = id; // taken back by deletion: its steps and the deletion's are still there
			}
	}
	int undoSteps = 0;
	std::string fpEnd;
	unsigned long long handEditsStart = 0; // after the set's first undo-kind change
	for (auto& r : recs)
		if (!r.reverted)
		{
			undoSteps += r.undo;
			if (!r.fpAfter.empty ())
				fpEnd = r.fpAfter;
			if (r.seq == firstUndo)
				handEditsStart = r.handEdits;
		}
	// an edit by hand since the set's first undo step is in the undo history even when it left the content as it
	// was (moved and moved back, an undo and a redo in Cubase), also between two of the set's changes (issue #22):
	// undoing would take it back instead of one of this set's steps
	const bool handEdited = firstUndo != std::numeric_limits<int>::max () && Watch::handEdits (true) > handEditsStart;
	// restores newer than the last undo-kind change can explain a different fingerprint (a fixed tempo moves parts
	// in seconds); they run first, and every undo is checked again right before it runs
	bool restoreNewer = false;
	{
		bool seenUndo = false;
		for (auto it = recs.rbegin (); it != recs.rend (); ++it)
			if (!it->reverted)
			{
				if (it->undo > 0)
					seenUndo = true;
				else if (!seenUndo && it->recovery.contains ("restore"))
					restoreNewer = true;
			}
	}
	// a gap (records evicted from the history) hides what those changes did to the undo history: never undo across it
	const bool historyClean = !missing && !laterUndo && !handEdited && !fpEnd.empty () && (fpEnd == fpNow || restoreNewer);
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
	};
	std::vector<Item> plan;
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
		if (kind == "restore" || (kind == "lost" && r.recovery.contains ("restore")) || (r.recovery.contains ("restore") && r.undo == 0))
		{
			item.action = "restore the values before the change";
			std::string key = r.tool + "|" + r.fullArgs.value ("track", json ()).dump () + "|" + r.fullArgs.value ("slot", json ()).dump ();
			bool same = true;
			if (auto t = targetStatus.find (key); t != targetStatus.end ())
			{ // the newer change of this set brings the target back to what this one left: compared when it ran
				same = t->second == "will do";
				item.recheck = same;
			}
			else
				same = stillAsLeft (r);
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
			runDirect (tool, args);
		}
		return kept;
	};
	auto isUndo = [] (const Item& i) { return i.status == "will do" && i.calls.empty () && i.action.rfind ("undo", 0) == 0; };
	for (size_t k = 0; k < plan.size (); ++k)
	{
		auto& i = plan[k];
		if (i.status != "will do")
			continue;
		if (isUndo (i))
		{
			size_t e = k;
			int steps = 0;
			while (e < plan.size () && (isUndo (plan[e]) || plan[e].status != "will do"))
			{
				if (isUndo (plan[e]))
					steps += plan[e].rec->undo;
				++e;
			}
			std::string why;
			if (P::undoStepsRecorded () != stepsAtStart)
				why = "reverting put steps of its own into Cubase's undo history; undoing now would take those back";
			else if (!i.rec->fpAfter.empty () && P::fingerprint (tm) != i.rec->fpAfter)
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
			for (size_t m = k; m < e; ++m)
				if (isUndo (plan[m]))
				{
					if (why.empty ())
					{
						plan[m].status = "done";
						try
						{ // what the undo history does not hold (automation read)
							for (auto& c : plan[m].rec->recovery.value ("after_undo", json::array ()))
								runDirect (c["tool"], c["arguments"]);
							for (auto& c : plan[m].rec->recovery.value ("after_revert", json::array ()))
								afterRevert.push_back ({m, c});
						}
						catch (const std::exception& ex)
						{
							plan[m].status = "failed";
							plan[m].why = std::string ("undone, but: ") + ex.what ();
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
			auto it = std::find_if (tools ().begin (), tools ().end (), [&] (const Tool& t) { return t.name == c["tool"]; });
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
		for (int seq : revertedSeqs)
			if (auto r = findRecord (seq))
				r->reverted = true;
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
// writes that file, so a client cannot raise its own rights. Checked on every call, for HTTP and stdio alike.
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
	std::set<std::string> allow;                         // consent in assist: "run_command", "record", "discard"
	std::string source = "default (no access.json)", error;
};

static std::string accessPath ()
{
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/access.json";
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
	struct stat st {};
	std::string path = accessPath ();
	bool exists = stat (path.c_str (), &st) == 0;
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

static Access accessFor (const AccessConfig& c, const std::string& client)
{
	if (c.paused)
		return Access::Paused;
	std::string l = lower (client);
	for (auto& [k, a] : c.clients)
		if (l.rfind (k, 0) == 0)
			return a;
	return c.fallback;
}

static bool accessPaused () { return accessConfig ().paused; }
bool paused () { return accessPaused (); }
bool pausedFor (const std::string& client) { return accessFor (accessConfig (), client) == Access::Paused; }

static json accessJson ()
{
	auto c = accessConfig ();
	json j = {{"client", tClient}, {"mode", accessName (accessFor (c, tClient))}, {"paused", c.paused}, {"set_in", c.source},
	          {"modes", {{"paused", "nothing but cubase_status and diagnostics"},
	                     {"observe", "read and listen (renders, analysis); no changes"},
	                     {"assist", "changes that can be taken back (undo or restore); arbitrary Cubase commands, recording "
	                                "and throwing settings away (discard) only with the user's consent in 'allow'"},
	                     {"full", "everything"}}}};
	if (!c.allow.empty ())
		j["allow"] = c.allow;
	if (!c.error.empty ())
		j["error"] = c.error;
	return j;
}

/** empty: allowed; otherwise why not */
/** a boolean argument; anything that is not a boolean counts as false (read outside the handlers, so it must not throw) */
static bool flagArg (const json& a, const char* key) { return a.is_object () && a.contains (key) && a[key].is_boolean () && a[key].get<bool> (); }
static std::string stringArg (const json& a, const char* key)
{
	return a.is_object () && a.contains (key) && a[key].is_string () ? a[key].get<std::string> () : std::string ();
}

static std::string accessRefusal (const Tool& t, const json& a, bool changes)
{
	if (t.name == "cubase_status" || t.name == "diagnostics")
		return "";
	auto c = accessConfig ();
	Access mode = accessFor (c, tClient);
	std::string who = "the access mode '" + std::string (accessName (mode)) + "' the user set for this client (" + tClient + ")";
	std::string fix = " Nothing was changed. The user decides this in " + accessPath () + ".";
	if (mode == Access::Paused)
		return std::string ("cubase-mcp is paused") + (c.paused ? " by the user" : " for this client (" + tClient + ")") + "." + fix;
	bool reads = !changes;
	if (mode == Access::Observe && !reads)
		return "Refused by " + who + ": " + t.name + " changes the project; this client may only read and listen." + fix;
	if (mode == Access::Assist)
	{
		std::string need;
		if (t.name == "run_command")
			need = "run_command";
		else if (t.name == "transport" && stringArg (a, "action") == "record")
			need = "record";
		else if (flagArg (a, "discard"))
			need = "discard";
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
	for (const char* k : {"tracks", "channels", "may_conflict_with", "change_set", "project", "empty", "parts", "note_count", "file", "client"})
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

std::mutex& changeMutex () { return gChangeMutex; }

bool rendering (int graceMs) { return gRendering > 0 || steadyNowMs () - gRenderEndMs < graceMs; }

std::string transportClient (int withinMs, std::string* key)
{
	if (steadyNowMs () - gTransportCallMs > withinMs)
		return "";
	std::lock_guard<std::mutex> l (gTransportClientMutex);
	if (key)
		*key = gTransportKey;
	return gTransportClient;
}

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
		bool hit = false;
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
		Scope (CallContext* c) { tCall = c; tStage = 0; tStages = 1; tRendered.clear (); }
		~Scope () { tCall = nullptr; }
	} scope (ctx);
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
	bool changes = changesProject (*it, args);
	if (std::string why = accessRefusal (*it, args, changes); !why.empty ())
	{
		r.isError = true;
		r.text = why;
		log ("tool %s refused: access mode", name.c_str ());
		return r;
	}
	std::unique_lock<std::mutex> changeLock (gChangeMutex, std::defer_lock);
	if (changes)
	{
		changeLock.lock ();
		Events::beforeClientChange (); // an edit the user made just before is recorded as theirs
	}
	int stepsBefore = P::undoStepsRecorded ();
	const Recovery* rec = nullptr;
	if (changes)
		if (auto f = recoveries ().find (name); f != recoveries ().end ())
			rec = &f->second;
	json before, afterSnap, called = args;
	bool haveBefore = false, haveAfter = false;
	try
	{
		if (!it->debug)
			checkArgs (*it, args);
		json a = it->debug ? args : withMarkers (*it, args);
		called = a;
		if (rec && rec->before)
		{
			try
			{
				before = rec->before (a);
				haveBefore = true;
			}
			catch (const std::exception&) // the call itself reports what is wrong (no such track, slot ...)
			{
			}
		}
		json out = it->run (a);
		r.structured = out.is_object () ? out : json {{"result", out}};
		if (changes && rec && rec->before)
		{
			try
			{
				afterSnap = rec->before (a);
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
		r.text = r.structured.dump (1);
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
			else if (rec && haveBefore && !before.is_null ())
				r.text += "\nRecovery: no undo step was recorded. If anything changed, these were the values before the call: " + before.dump ();
		}
	}
	if (changes && name != "revert_changes")
	{
		int steps = P::undoStepsRecorded () - stepsBefore;
		bool dry = flagArg (called, "dry_run") || flagArg (called, "check_only");
		std::string kind = r.isError ? "" : r.structured.value ("recovery", json::object ()).value ("kind", "");
		// a refused call, a dry run, a call that only read or changed nothing are not changes
		if (!dry && ((!r.isError && !kind.empty () && kind != "unchanged") || (r.isError && steps > 0)))
		{
			std::string setId = recordChange (*it, called, r, steps, afterSnap, haveAfter);
			if (name == "try_mix_experiment" && !r.isError)
			{ // the experiment is decided by its change set: keep it, or revert_changes with this id
				r.structured["change_set"] = setId;
				r.text = r.structured.dump (1);
			}
		}
	}
	if (changes)
		Events::afterClientChange (); // what Cubase reports about this change is the client's, not the user's
	if (name == "transport" && !r.isError &&
	    (stringArg (called, "action") == "play" || stringArg (called, "action") == "stop" || stringArg (called, "action") == "record"))
	{ // play, stop, record: the transport event that follows is this client's (reading the cursor is no reason)
		std::lock_guard<std::mutex> l (gTransportClientMutex);
		gTransportClient = tClient;
		gTransportKey = clientKey ();
		gTransportCallMs = steadyNowMs ();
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
			gmtime_r (&tt, &g);
			char buf[40];
			snprintf (buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, ms);
			gClientActivity[tClient] = {buf, name};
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
	       "Cubase's undo history (undo with steps = undo_steps takes it back); 'restore' = not in the undo history (mixer, "
	       "effects, sends, EQ): run the calls in 'restore' to put the old values back; 'lost' = the settings listed in "
	       "'lost' cannot be reconstructed; 'unchanged'; 'unknown'. Tools refuse to throw settings away (replacing a "
	       "plug-in or instrument) unless the call passes discard: true. For a request with several edits, call "
	       "begin_changes with the user's words first and end_changes after; revert_changes takes a set back with Cubase's "
	       "undo only if nothing else happened in between, otherwise selectively, which can be partial and can delete "
	       "what the user edited inside the set's own notes or tracks: show the user the plan first. A refusal that "
	       "names the access mode is the user's decision: tell them, do not work around it. The user works in Cubase too: a result's since_your_last_call lists what happened "
	       "that you did not do (edits by hand, another project opened, a new selection, another client's change); "
	       "re-read what it names before you change it again. When the user wants to do something in Cubase first, "
	       "wait_for_event waits for it.";
}

} // namespace CubaseMcp::Tools
