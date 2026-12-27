// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann

#include "tool_definition.h"
#include "tool_audio.h"
#include "project_api.h"
#include "tool_delivery.h"
#include "delivery.h"
#include "time_batch.h"
#include "windows_env.h"
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include "windows_codec.h"
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <crt_externs.h>
#include <sys/wait.h>
#include <unistd.h>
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
		if (late || (executionContext ().call && executionContext ().call->cancelled))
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
	auto cancelled = [] { return executionContext ().call && executionContext ().call->cancelled; };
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
			executionContext ().rendered.push_back (result.file);
		}
		catch (...) { fs::remove (stage, ec); throw; }
		return result;
	};
	const auto manifestPath = folder / fs::u8path (Delivery::safeFileName ((project.empty () ? "" : project + " - ") + "delivery.json"));
	executionContext ().stages = (int)plan.size ();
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
		executionContext ().stage = (int)i;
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
			if (executionContext ().call && executionContext ().call->cancelled)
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
	executionContext ().stage = 0;
	executionContext ().stages = 1;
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
json mapProjectTime (const json& a)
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
	executionContext ().stages = (int)views.size ();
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
		executionContext ().stage = (int)i;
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
	executionContext ().stage = 0;
	executionContext ().stages = 1;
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

json Handlers::export_delivery(const json& a) { return exportDelivery (a); }

json Handlers::check_delivery(const json& a) { return checkDelivery (a); }

json Handlers::render_contexts(const json& a) { return renderContexts (a); }

}
