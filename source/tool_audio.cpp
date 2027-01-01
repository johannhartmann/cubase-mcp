// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann

#include "atomic_file.h"
#include "tool_definition.h"
#include "tool_access.h"
#include "tool_audio.h"
#include "project_api.h"
#include "delivery.h"
#include "compat.h"
#include "watch.h"
#include "macui.h"
#include "host_bridge.h"
#include <random>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "windows_files.h"
#include "windows_codec.h"
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <libproc.h>
#include <CoreFoundation/CoreFoundation.h>
#include <AudioToolbox/AudioConverter.h>
#include <AudioToolbox/ExtendedAudioFile.h>
#endif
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
namespace P = CubaseMcp::ProjectApi;
// Progress and cancellation of the running tool call (one per server thread)
//------------------------------------------------------------------------
/** a stopped call: by the client (cancelled), or by the user pausing MCP for Cubase, which the client did not ask for */


/** at most n bytes, not cutting a UTF-8 character in two (JSON output refuses half characters) */
std::string utf8Prefix (const std::string& s, size_t n)
{
	if (s.size () <= n)
		return s;
	while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
		--n;
	return s.substr (0, n);
}

void throwIfCancelled ()
{
	if (executionContext ().call && executionContext ().call->cancelled)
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
		if (path.filename ().u8string ().rfind ("audiopreview", 0) == 0)
			return path.parent_path ().u8string ();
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
		auto n = e.path ().filename ().u8string ();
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
std::timed_mutex& exportMutex () { static std::timed_mutex value; return value; }
static std::atomic<long long> gRenderEndMs {0};
TransportClaims& transportClaims () { static TransportClaims value; return value; }

long long steadyNowMs ()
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
	RenderWatch (double seconds, std::filesystem::path target) : ctx (executionContext ().call), stage (executionContext ().stage), stages (executionContext ().stages), seconds (seconds), dir (std::move (target))
	{
		if (!ctx)
			return;
		if (dir.empty ())
		{ // Cubase writes to its own MixDown folder
			std::lock_guard<std::mutex> l (gMixdownMutex);
			dir = std::filesystem::u8path (gMixdownDir);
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
			pauseCheck.poll (*ctx);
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
	RenderPauseCheck pauseCheck;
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


/** Cubase always renders into the project's MixDown folder (a path in the request is ignored). Renders are
 *  working files, not mixdowns: they go to ~/Library/Caches/cubase-mcp/renders, which keeps the newest kKeepRenders,
 *  so the user's project folder stays as it was. */
static constexpr size_t kKeepRenders = 50;
static std::optional<std::set<std::string>> auditionFiles (); // the audio the kept auditions play: never pruned (below)

std::filesystem::path renderCache ()
{
#ifdef _WIN32
	return windowsData () / "cache/renders";
#else
	const char* home = getenv ("HOME");
	return std::filesystem::path (home ? home : "/tmp") / "Library/Caches/cubase-mcp/renders";
#endif
}

/** An output folder a client names: absolute, and never MCP for Cubase's own settings folder (access.json, the debug
 *  switch, auditions): a tool that writes there could change what clients may do. Empty: allowed. */
std::string outputFolderRefusal (const std::filesystem::path& folder, const char* arg)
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
	auto canon = [&] (const fs::path& p) { auto c = fs::weakly_canonical (p, ec); return (ec ? p.lexically_normal () : c).u8string (); };
	std::string f = canon (folder) + "/", own = canon (fs::path (home ? home : "/tmp") / "Library/Application Support/cubase-mcp") + "/";
#endif
	if (f.rfind (own, 0) == 0)
		return std::string (arg) + ": not MCP for Cubase's own settings folder (" + own + ")";
	return "";
}

/** a render deleted on purpose (a probe, a cancelled export): its sidecar goes with it (cache eviction lists audio only) */
void removeRender (const std::string& file)
{
	std::error_code ec;
	std::filesystem::remove (std::filesystem::u8path (file), ec);
	std::filesystem::remove (std::filesystem::u8path (file + ".json"), ec);
}

std::string moveToRenderCache (const std::string& rendered)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path dir = renderCache ();
	fs::create_directories (dir, ec);
	static std::atomic<unsigned> counter {0};
	auto stamp = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ();
	auto src = fs::u8path (rendered);
	fs::path dst = dir / fs::u8path ("render-" + std::to_string (stamp) + "-" + std::to_string (counter++) + src.extension ().u8string ());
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
		if (e.is_regular_file () && e.path ().filename ().u8string ().rfind ("render-", 0) == 0)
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
		files.erase (std::remove_if (files.begin (), files.end (), [&] (auto& f) { return heard.count (f.second.u8string ()) > 0; }), files.end ());
		std::sort (files.begin (), files.end ());
		for (size_t i = 0; i + kKeepRenders < files.size (); ++i)
		{
			fs::remove (files[i].second, ec);
			fs::remove (fs::u8path (files[i].second.u8string () + ".json"), ec);
		}
	}
	for (auto& sc : sidecars) // a sidecar whose render is gone
	{
		std::string audio = sc.u8string ().substr (0, sc.u8string ().size () - 5);
		if (!fs::exists (std::filesystem::u8path (audio), ec))
			fs::remove (sc, ec);
	}
	return dst.u8string ();
}


/** Renders [from, to) of the mix, or the locator range when neither is given. */
Render renderMix (const json& a, const P::TimeMap& tm, const std::string& format)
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
	std::unique_lock<std::timed_mutex> exportLock (exportMutex (), std::defer_lock);
	while (!exportLock.try_lock_for (std::chrono::milliseconds (100))) throwIfCancelled ();
	throwIfCancelled ();
	RenderingScope rendering; // the event watcher leaves the mixer and the transport alone meanwhile
	json solo;     // with 'tracks': only those are audible during the render, the solo state is restored after
	json excluded; // with 'exclude_tracks': only those are muted during the render, the mute state is restored after
	json recovery, muteRecovery, resp;
	bool cancelled = false;
	try
	{
		if (a.contains ("tracks") && a.contains ("exclude_tracks"))
			throw std::runtime_error ("give either 'tracks' or 'exclude_tracks', not both");
		if (a.contains ("tracks"))
		{
			solo = P::soloOnly (a["tracks"], recovery);
			if (solo.contains ("error")) throw std::runtime_error (solo.at ("error").get<std::string> ());
		}
		else if (a.contains ("exclude_tracks"))
		{
			excluded = P::muteExcluded (a["exclude_tracks"], muteRecovery);
			if (excluded.contains ("error")) throw std::runtime_error (excluded.at ("error").get<std::string> ());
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
		cancelled = executionContext ().call && executionContext ().call->cancelled;
	}
	catch (...)
	{
		P::restoreSolo (recovery);
		P::restoreMute (muteRecovery);
		throw;
	}
	if (!solo.is_null ())
	{
		r.warnings = P::restoreSolo (recovery);
		r.tracks = solo["tracks"];
	}
	if (!excluded.is_null ())
	{
		r.warnings = P::restoreMute (muteRecovery);
		r.excluded = excluded["excluded_tracks"];
	}
	r.file = resp.value ("file_path", "");
	r.format = resp.value ("file_type", fmt);
	if (!r.file.empty ())
	{
		std::lock_guard<std::mutex> l (gMixdownMutex);
		gMixdownDir = std::filesystem::u8path (r.file).parent_path ().u8string ();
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
	if (!std::filesystem::exists (std::filesystem::u8path (r.file), ec))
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
		auto dst = std::filesystem::u8path (r.file).replace_extension (".aiff");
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
		r.file = dst.u8string ();
		r.format = "AIFF";
	}
	executionContext ().rendered.push_back (r.file);
	try
	{
		writeRenderMeta (r, tm);
	}
	catch (const std::exception& e)
	{
		r.warnings.push_back (std::string ("Render metadata not written: ") + e.what ());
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
std::vector<Audio::Segment> barSegments (const P::TimeMap& tm, double from, double to)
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


/** compare_tracks: each track rendered on its own, bands, leaders, conflicts with when they overlap (issue #47).
 *  With 'segs' and 'perTrackSegs', each render is also measured per segment (seconds from the render start). */

json compareTracks (const json& a, const std::vector<Audio::Segment>* segs, std::vector<TrackSegments>* perTrackSegs)
{
	auto tm = timeMap ();
	json perTrack = json::array ();
	json hz = json::object ();
	std::vector<std::string> bandOrder;
	std::string from, to;
	if (!a["tracks"].is_array () || a["tracks"].empty () || a["tracks"].size () > 12)
			              throw std::runtime_error ("'tracks' is a list of 1 to 12 tracks (each one is a render)");
	executionContext ().stages = (int)a["tracks"].size ();
	executionContext ().stage = 0;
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
			              ++executionContext ().stage;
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
	std::ifstream f (std::filesystem::u8path (path), std::ios::binary);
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
 *  and change time); a fresh file is read each time. "" if the file is missing. The editor uses the same revision check. */
std::string fileRevision (const std::string& path)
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

double round3 (double v) { return std::round (v * 1000.0) / 1000.0; }

void writeRenderMeta (Render& r, const P::TimeMap& tm)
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
	writeAtomic (std::filesystem::u8path (r.file + ".json"), meta.dump ());
}

/** The sidecar of a render, or null (none, unreadable) */
static json renderMeta (const std::string& file)
{
	std::ifstream in (std::filesystem::u8path (file + ".json"));
	if (!in)
		return nullptr;
	json m = json::parse (in, nullptr, false);
	return m.is_object () ? m : json ();
}

/** A render this server made: canonical path inside the render cache, or an error that says what to do. */
std::string cachedRender (const json& v, const char* what)
{
	namespace fs = std::filesystem;
	if (!v.is_string () || v.get<std::string> ().empty ())
		throw std::runtime_error (std::string (what) + " is the path of a render (the 'file' of export_mix, analyze_audio or compare_tracks)");
	std::error_code ec;
	fs::path cache = fs::weakly_canonical (renderCache (), ec);
	fs::path p = fs::weakly_canonical (fs::u8path (v.get<std::string> ()), ec);
	if (ec || p.parent_path () != cache || p.filename ().u8string ().rfind ("render-", 0) != 0 || p.extension () == ".json")
		throw std::runtime_error (std::string (what) + " '" + v.get<std::string> () + "' is not a render of MCP for Cubase (" + cache.u8string () +
		                          "): only those can be previewed or auditioned. analyze_audio measures other files.");
	if (!fs::exists (p, ec))
		throw std::runtime_error (std::string (what) + " '" + p.u8string () + "' is no longer in the render cache (the newest " +
		                          std::to_string (kKeepRenders) + " renders are kept): render again with export_mix.");
	return p.u8string ();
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
	return WindowsCodec::convert (from, to, "aac", 128000, [] { return executionContext ().call && executionContext ().call->cancelled; }).status == 0;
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
	} src (from.u8string ()), dst (to.u8string ());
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
			log ("preview_audio: the excerpt cannot be written to %s", file.u8string ().c_str ());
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
		log ("preview_audio: %s stays a WAV, it cannot be encoded as AAC", file.u8string ().c_str ());
		fs::remove (small, ec);
	}
	std::vector<std::pair<fs::file_time_type, fs::path>> all;
	fs::directory_iterator it (dir, ec), end;
	for (; !ec && it != end; it.increment (ec))
	{
		std::error_code e2;
		if (it->path () != file && it->path ().filename ().u8string ().rfind ("excerpt-", 0) == 0 &&
		    (it->path ().extension () == ".m4a" || it->path ().extension () == ".wav"))
			all.push_back ({it->last_write_time (e2), it->path ()});
	}
	std::sort (all.rbegin (), all.rend ());
	for (size_t i = kKeepExcerpts - 1; i < all.size (); ++i)
		fs::remove (all[i].second, ec);
	return file.u8string ();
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
	// external: a reference the musician selected in the MCP for Cubase editor (issue #77), checked by referencePreview; no render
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
	auto cancelled = [] { return executionContext ().call && executionContext ().call->cancelled.load (); };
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
	executionContext ().media.push_back ({{"type", type}, {"data", Audio::base64 (bytes)}, {"mimeType", mime}});
	if (mode == "content_only")
	{
		executionContext ().contentOnly = true;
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
std::mutex& baselineMutex () { static std::mutex value; return value; }

std::string canonicalTracks (const json& t) { return t.is_null () ? std::string () : t.dump (); }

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

Listening::BaselineKey stateKey (const P::TimeMap& tm, double from, double to, const json& tracks)
{
	Listening::BaselineKey k = projectStateKey (tm);
	k.from = from, k.to = to;
	k.tracks = canonicalTracks (tracks);
	return k;
}

static std::string storeProblem; // guarded by baselineMutex (): the last unreadable store, reported once

json loadBaselines ()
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
void storeBaseline (const json& record)
{
	std::lock_guard<std::mutex> l (baselineMutex ());
	json list = loadBaselines ();
	list.push_back (record);
	Listening::saveStore (Listening::storePath (), list);
}

static std::optional<json> findBaseline (const std::string& id)
{
	std::lock_guard<std::mutex> l (baselineMutex ());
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
json baselineRecord (const std::string& source, bool bound, const Listening::BaselineKey& key, const json& rangeLabel, const json& variation, const json& files)
{
	json rec = {{"id", newBaselineId (files.dump ())},
	            {"created", nowIso ()},
	            {"client", client ()},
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
			std::lock_guard<std::mutex> l (baselineMutex ());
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
		executionContext ().stages = n;
		for (executionContext ().stage = 0; executionContext ().stage < n; ++executionContext ().stage)
		{
			auto r = renderMix (ra, tm, "wav");
			if (executionContext ().stage == 0)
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
			if (executionContext ().call && executionContext ().call->progress)
				executionContext ().call->progress ((executionContext ().stage + 1) * 100.0 / n, 100, "pass " + std::to_string (executionContext ().stage + 1) + " of " + std::to_string (n) + " measured");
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
		p.created = nowIso (), p.client = client ();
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
	return (windowsData () / "auditions.json").u8string ();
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
	if (!std::filesystem::exists (std::filesystem::u8path (auditionsPath ()), ec))
		return json::array ();
	std::ifstream in (std::filesystem::u8path (auditionsPath ()));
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
	std::filesystem::create_directories (std::filesystem::u8path (auditionsPath ()).parent_path (), ec);
	writeAtomic (std::filesystem::u8path (auditionsPath ()), list.dump (1));
}

/** the editor's player writes a choice to audition-choices/<id>.json (it never writes auditions.json, so the two
 *  processes never overwrite each other); the next audition_takes call merges it into the record once */
static std::string auditionChoicesDir ()
{
#ifdef _WIN32
	return (windowsData () / "audition-choices").u8string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/audition-choices";
#endif
}

/** the neutral name of a take heard: 1 = A, 2 = B ... (the editor's player shows these) */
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
		for (auto& e : std::filesystem::directory_iterator (std::filesystem::u8path (auditionChoicesDir ()), ec))
			if (e.path ().extension () == ".json" && !kept.count (e.path ().filename ().u8string ()))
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
			std::ifstream in (std::filesystem::u8path (path));
			if (!in)
				continue;
			c = json::parse (in, nullptr, false);
		}
		std::error_code ec;
		std::filesystem::remove (std::filesystem::u8path (path), ec);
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
					fs::copy_file (std::filesystem::u8path (srcFile), tmp, fs::copy_options::overwrite_existing, ec);
					if (ec)
						throw std::runtime_error ("could not copy take " + std::to_string (of) + " for a control: " + ec.message ());
				}
				else
					Audio::writeFloatWav (tmp.u8string (), Audio::withGain (Audio::read (srcFile), g));
				const std::string file = moveToRenderCache (tmp.u8string ());
				if (file == tmp.u8string ())
				{
					fs::remove (tmp, ec);
					throw std::runtime_error ("could not put a control into the render cache");
				}
				const std::string rev = fileRevision (file);
				json m = renderMeta (srcFile);
				if (m.is_object ())
				{
					m["revision"] = rev;
					writeAtomic (fs::u8path (file + ".json"), m.dump ());
				}
				const std::string srcLabel = src.is_object () && src.contains ("label") && src["label"].is_string ()           ? src["label"].get<std::string> ()
				                             : src.is_object () && src.contains ("candidate") && src["candidate"].is_string () ? src["candidate"].get<std::string> ()
				                                                                                                               : fs::u8path (srcFile).filename ().u8string ();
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
			                                                                                                : std::filesystem::u8path (file).filename ().u8string ();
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
			{ // issue #76: only the letter and a handle; file, revision, gain and metrics stay in the record (the editor reads them)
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
		            {"client", client ()},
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
		{ // the passage every take renders (issue #51): project, tracks and range, shown in the MCP for Cubase editor too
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
			out["level_match"] = match ? "level matched: each take plays at the gain the MCP for Cubase editor uses (not shown, it would tell the takes apart)"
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
		             "The MCP for Cubase editor's blind comparison page plays it (takes 1, 2, 3 ... as A, B, C ...) and saves the musician's pick; "
		             "status then shows the choice. vote records a choice against the exact audio heard; " +
		             (blind ? std::string ("reveal shows what each take was, after the musician's pick in the MCP for Cubase editor. ") : std::string ()) + "Nothing in the project changes.";
		if (anonymous)
			out["how"] = "The MCP for Cubase editor's blind comparison page plays the takes looped on one clock at their matched levels and saves the musician's "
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
		rec["votes"].push_back ({{"take", k}, {"file", t["file"]}, {"revision", t["revision"]}, {"feedback", fb}, {"client", client ()}, {"at", nowIso ()}});
		saveAuditions (all);
		json out = {{"audition", rec["id"]}, {"recorded", {{"take", k}, {"revision", t["revision"]}}}};
		if (rec.value ("anonymous", false) && !rec.value ("revealed", false))
			out["recorded"].erase ("revision"); // issue #76: pinned in the record, not shown
		if (!rec.value ("revealed", false))
			out["note"] = "Recorded against the audio of take " + std::to_string (k) + "; what it is stays hidden until the musician picks in "
			              "the MCP for Cubase editor (a vote does not reveal).";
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
			                          " is blind and the musician has not picked yet: the reveal comes after the choice in the MCP for Cubase editor "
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
			                   (c["by"] == "companion" || c["by"].get<std::string> ().find ("ompanion") != std::string::npos ? "the companion's player" : c["by"] == "editor" ? "the MCP for Cubase editor" : c["by"].get<std::string> ()) +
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
			                   : "Waiting for a choice: the musician picks in the MCP for Cubase editor (blind comparison window); only that pick reveals what "
			                     "each take is. A take the musician names to you can be recorded with vote (it does not reveal).";
		return out;
	}
	throw std::runtime_error ("action is prepare, vote, reveal, status or list");
}

/** A reference the musician selected in the MCP for Cubase editor for one project (issue #77): references.json, written only by
 *  the editor; an entry removed there is revoked. Its path never leaves the extension. */
static std::string referencesPath ()
{
#ifdef _WIN32
	return (windowsData () / "references.json").u8string ();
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
		std::ifstream in (std::filesystem::u8path (referencesPath ()));
		json all = in ? json::parse (in, nullptr, false) : json ();
		if (all.is_object () && all["references"].is_array ())
			for (auto& r : all["references"])
				if (r.is_object () && r.value ("id", "") == id && !r.value ("revoked", false))
					entry = r;
	}
	if (!entry.is_object () || !entry["path"].is_string ())
		throw std::runtime_error ("unknown reference '" + id + "': it was never selected or the musician revoked it (MCP for Cubase editor > References). "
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
		                          ": the musician selects it again for this project in the MCP for Cubase editor. Nothing was sent.");
	const std::string path = entry["path"];
	if (fileRevision (path) != entry.value ("revision", ""))
		throw std::runtime_error ("reference '" + id + "' was replaced or removed since the musician selected it: it is not the recording they "
		                          "approved. They select it again in the MCP for Cubase editor. Nothing was sent.");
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
	res["level"] = gain != 0.0 ? "played at its matched level, as in the MCP for Cubase editor" : "played as rendered";
	if (!hide)
		res["gain_db"] = gain;
	return res;
}

//------------------------------------------------------------------------

json Handlers::export_mix(const json& a) {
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
		              if (!r.excluded.is_null ())
			              out["excluded_tracks"] = r.excluded;
		              if (!r.warnings.empty ()) out["warnings"] = r.warnings;
		              if (r.waitedForVoiceMs > 0)
			              out["waited_for_voice_s"] = std::round (r.waitedForVoiceMs / 100.0) / 10.0;
		              if (hasSungLine () && a.contains ("tracks") && Audio::analyze (Audio::read (r.file)).value ("silent", false))
		              {
			              out["silent"] = true;
			              hintIfLoading (out);
		              }
		              return out;
	              }

json Handlers::analyze_audio(const json& a) {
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
		                  for (const auto& w : list)
		                  {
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
	              }

json Handlers::preview_audio(const json& a) { return previewAudio (a); }

json Handlers::measure_render_variation(const json& a) { return measureVariation (a); }

json Handlers::watch_sound(const json& a) { return watchSound (a); }

json Handlers::audition_takes(const json& a) { return auditionTakes (a); }

json Handlers::compare_tracks(const json& a) { return compareTracks (a); }

bool rendering (int graceMs) { return gRendering > 0 || steadyNowMs () - gRenderEndMs < graceMs; }

}
