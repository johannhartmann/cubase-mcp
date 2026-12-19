// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A sung demo line without Cubase (tested in tests/unit_test.cpp): notes and lyrics become the state of
// Synthesizer V Studio (Dreamtonics), written as a .vstpreset that Cubase loads like any instrument preset.
//
// The plug-in's state (read from a project that used it) is a JSON object {"projectPath", "projectContent":
// the plug-in's own project as a JSON string, "sessionConfiguration"} followed by the JUCE wrapper's private
// data (bypass off). Time is in blicks, 705600000 per quarter note, from the host's project start. The plug-in
// turns them into time with one tempo, the host's tempo where it plays (measured: a line at bar 73 after 72 bars
// at 104 BPM, in a 118 BPM passage, sang 20 s early), not with the host's tempo map: positions are given in that
// tempo's quarter notes from the project start (seconds * bpm / 60).
#pragma once
#include "nlohmann/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp::Vocal {

constexpr int64_t kBlicksPerBeat = 705600000;
constexpr const char* kClassId = "ABCDEF019182FAEB44746E6353565232"; // Synthesizer V Studio Plugin (processor)
constexpr const char* kPluginName = "Synthesizer V Studio Plugin";

struct Note
{
	double start = 0, length = 0; // beats from the project start
	int pitch = 60;
	std::string lyric;
};

/** Expression over [from, to) beats (to <= from: the whole line). NAN = not set. */
struct Direction
{
	double from = 0, to = 0;
	double tension = NAN, breathiness = NAN, gender = NAN; // -1..1
	double loudnessDb = NAN;                              // -12..12
	double vibrato = NAN;                                 // 0..2, 1 = the voice's own
};

/** Syllables of a lyric: words split at spaces, a word split at hyphens ("ne-ver"); a lone "-" holds the
    previous syllable over the next note (a melisma). Empty parts are dropped. */
inline std::vector<std::string> syllables (const std::string& lyrics)
{
	std::vector<std::string> out;
	std::string word;
	auto flushWord = [&] {
		if (word.empty ())
			return;
		if (word == "-")
		{
			out.push_back ("-");
			word.clear ();
			return;
		}
		std::string part;
		for (char c : word)
			if (c == '-')
			{
				if (!part.empty ())
					out.push_back (part);
				part.clear ();
			}
			else
				part += c;
		if (!part.empty ())
			out.push_back (part);
		word.clear ();
	};
	for (char c : lyrics)
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || c == '.' || c == ';' || c == '!' || c == '?')
			flushWord ();
		else
			word += c;
	flushWord ();
	return out;
}

inline const std::vector<std::string>& languages ()
{
	static const std::vector<std::string> l = {"english", "japanese", "mandarin", "cantonese", "spanish", "korean"};
	return l;
}

/** The phoneme set the plug-in expects for a language (without one it stays silent) */
inline std::string phoneset (const std::string& language)
{
	if (language == "english")
		return "arpabet";
	if (language == "japanese")
		return "romaji";
	if (std::find (languages ().begin (), languages ().end (), language) != languages ().end ())
		return "xsampa";
	throw std::runtime_error ("language: one of english, japanese, mandarin, cantonese, spanish, korean");
}

/** Synthesizer V sings a held syllable ("-") only if its note touches the one before: after any gap, however small, it
    stays silent. So the note before is held up to it. Notes sorted by start; returns how many were made longer. */
inline int holdSyllables (std::vector<Note>& notes)
{
	int held = 0;
	for (size_t i = 1; i < notes.size (); ++i)
		if (notes[i].lyric == "-" && notes[i].start > notes[i - 1].start + notes[i - 1].length)
		{
			notes[i - 1].length = notes[i].start - notes[i - 1].start;
			++held;
		}
	return held;
}

/** One voice: no two notes at the same time. Returns the index of the first note that overlaps its
    predecessor (notes sorted by start), or -1. */
inline int firstOverlap (const std::vector<Note>& notes, double tolerance = 1.0 / 64)
{
	for (size_t i = 1; i < notes.size (); ++i)
		if (notes[i].start < notes[i - 1].start + notes[i - 1].length - tolerance)
			return (int)i;
	return -1;
}

/** A stable group id from the content (the plug-in wants a UUID) */
inline std::string uuidFor (const std::string& seed)
{
	uint64_t a = 1469598103934665603ull, b = 1099511628211ull ^ 0x9e3779b97f4a7c15ull;
	for (unsigned char c : seed)
	{
		a = (a ^ c) * 1099511628211ull;
		b = (b ^ c) * 0x100000001b3ull + 0x7f4a7c15;
	}
	char s[40];
	snprintf (s, sizeof s, "%08x-%04x-4%03x-%04x-%012llx", (unsigned)(a >> 32), (unsigned)(a >> 16) & 0xffff, (unsigned)a & 0xfff,
	          0x8000 | ((unsigned)(b >> 48) & 0x3fff), (unsigned long long)(b & 0xffffffffffffull));
	return s;
}

/** Plateau curves for the parameters a direction sets: neutral outside, the value inside, short ramps between. */
inline nlohmann::json curves (const std::vector<Direction>& dirs, double lineFrom, double lineTo)
{
	using nlohmann::json;
	const double ramp = 0.125; // beats
	struct P { const char* name; double Direction::*field; double neutral; double lo, hi; const char* arg; };
	static const P params[] = {{"tension", &Direction::tension, 0, -1, 1, "tension"},
	                           {"breathiness", &Direction::breathiness, 0, -1, 1, "breathiness"},
	                           {"gender", &Direction::gender, 0, -1, 1, "gender"},
	                           {"loudness", &Direction::loudnessDb, 0, -12, 12, "loudness_db"},
	                           {"vibratoEnv", &Direction::vibrato, 1, 0, 2, "vibrato"}};
	json out = json::object ();
	for (const char* k : {"pitchDelta", "vibratoEnv", "loudness", "tension", "breathiness", "voicing", "gender", "toneShift"})
		out[k] = {{"mode", "cubic"}, {"points", json::array ()}};
	for (auto& p : params)
	{
		std::vector<std::pair<double, double>> spans; // [from, to) with a value, sorted
		std::vector<double> values;
		for (auto& d : dirs)
		{
			double v = d.*(p.field);
			if (std::isnan (v))
				continue;
			if (v < p.lo || v > p.hi)
				throw std::runtime_error (std::string ("direction ") + p.arg + ": " + std::to_string (v) + " is outside " +
				                          std::to_string ((int)p.lo) + ".." + std::to_string ((int)p.hi));
			double f = d.to > d.from ? d.from : lineFrom - 1, t = d.to > d.from ? d.to : lineTo + 1;
			spans.push_back ({f, t});
			values.push_back (v);
		}
		if (spans.empty ())
			continue;
		std::vector<size_t> order (spans.size ());
		for (size_t i = 0; i < order.size (); ++i)
			order[i] = i;
		std::sort (order.begin (), order.end (), [&] (size_t x, size_t y) { return spans[x].first < spans[y].first; });
		json pts = json::array ();
		double lastEnd = -1e18;
		for (size_t i : order)
		{
			auto [f, t] = spans[i];
			if (f < lastEnd - 1e-9)
				throw std::runtime_error (std::string ("direction: two ranges set ") + p.arg + " at the same time");
			double in = std::max (f - ramp, lastEnd);
			if (in > lastEnd + 1e-9)
			{
				pts.push_back ((int64_t)std::llround (in * kBlicksPerBeat));
				pts.push_back (p.neutral);
			}
			pts.push_back ((int64_t)std::llround (f * kBlicksPerBeat));
			pts.push_back (values[i]);
			pts.push_back ((int64_t)std::llround (t * kBlicksPerBeat));
			pts.push_back (values[i]);
			pts.push_back ((int64_t)std::llround ((t + ramp) * kBlicksPerBeat));
			pts.push_back (p.neutral);
			lastEnd = t + ramp;
		}
		out[p.name]["points"] = pts;
	}
	return out;
}

/** The plug-in's project for one sung line */
inline nlohmann::json project (const std::vector<Note>& notes, const std::string& voice, const std::string& language,
                               const std::string& dictionary, const std::vector<Direction>& dirs, double bpm = 120.0)
{
	using nlohmann::json;
	if (notes.empty ())
		throw std::runtime_error ("no notes to sing");
	const std::string ph = phoneset (language);
	json ns = json::array ();
	std::string seed = voice + language;
	for (size_t i = 0; i < notes.size (); ++i)
	{
		const Note& n = notes[i];
		// The voice drops a note that overlaps the one before, even by a blick: the end is rounded on its own (not the
		// length) and cut at the next onset (notes that touch, or overlap within firstOverlap's tolerance)
		const int64_t onset = std::llround (n.start * kBlicksPerBeat);
		int64_t end = std::llround ((n.start + n.length) * kBlicksPerBeat);
		if (i + 1 < notes.size ())
			end = std::min<int64_t> (end, std::llround (notes[i + 1].start * kBlicksPerBeat));
		ns.push_back ({{"onset", onset},
		               {"duration", std::max<int64_t> (1, end - onset)},
		               {"lyrics", n.lyric},
		               {"phonemes", ""},
		               {"pitch", n.pitch},
		               {"detune", 0},
		               {"attributes", json::object ()}});
		seed += std::to_string (n.start) + n.lyric;
	}
	const std::string id = uuidFor (seed);
	json db = {{"name", voice}, {"language", language}, {"phoneset", ph}, {"languageOverride", language}, {"phonesetOverride", ph}, {"backendType", "SVR2AI"}};
	json track = {{"name", "Lead"},
	              {"dispColor", "ff7db235"},
	              {"dispOrder", -1},
	              {"renderEnabled", false},
	              {"mixer", {{"gainDecibel", 0.0}, {"pan", 0.0}, {"mute", false}, {"solo", false}, {"display", true}}},
	              {"mainGroup", {{"name", "main"}, {"uuid", id}, {"parameters", curves (dirs, notes.front ().start, notes.back ().start + notes.back ().length)}, {"vocalModes", json::object ()}, {"notes", ns}}},
	              {"mainRef",
	               {{"groupID", id},
	                {"blickOffset", 0},
	                {"pitchOffset", 0},
	                {"isInstrumental", false},
	                {"database", db},
	                {"dictionary", dictionary},
	                {"voice", {{"vocalModeInherited", true}, {"vocalModePreset", ""}, {"vocalModeParams", json::object ()}}}}},
	              {"groups", json::array ()}};
	return {{"version", 130},
	        {"time", {{"meter", json::array ({{{"index", 0}, {"numerator", 4}, {"denominator", 4}}})}, {"tempo", json::array ({{{"position", 0}, {"bpm", bpm}}})}}},
	        {"library", json::array ()},
	        {"tracks", json::array ({track})},
	        {"renderConfig", {{"destination", "./"}, {"filename", "untitled"}, {"numChannels", 1}, {"aspirationFormat", "noAspiration"}, {"bitDepth", 16}, {"sampleRate", 44100}, {"exportMixDown", true}}},
	        {"instantModeEnabled", true}};
}

/** The plug-in's component state for a project */
inline std::string state (const nlohmann::json& proj)
{
	std::string s = nlohmann::json ({{"projectPath", ""}, {"projectContent", proj.dump ()}, {"sessionConfiguration", {{"channelLayout", 536870929}}}}).dump ();
	// the JUCE wrapper's private data: a ValueTree "JUCEPrivateData" with Bypass = false, its size, its id
	static const unsigned char tail[] = {0, 0, 0, 0, 0, 0, 0, 0, 'J', 'U', 'C', 'E', 'P', 'r', 'i', 'v', 'a', 't', 'e', 'D', 'a', 't', 'a',
	                                     0, 1, 1, 'B', 'y', 'p', 'a', 's', 's', 0, 1, 1, 3, 0, 0x1d, 0, 0, 0, 0, 0, 0, 0,
	                                     'J', 'U', 'C', 'E', 'P', 'r', 'i', 'v', 'a', 't', 'e', 'D', 'a', 't', 'a'};
	s.append ((const char*)tail, sizeof tail);
	return s;
}

/** A .vstpreset file (VST3 preset format: header, component state, meta info, chunk list) */
inline std::string vstPreset (const std::string& componentState)
{
	const std::string info = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<MetaInfo>\n"
	                         "\t<Attr id=\"MediaType\" value=\"VstPreset\" type=\"string\" flags=\"writeProtected\"></Attr>\n"
	                         "\t<Attr id=\"PlugInCategory\" value=\"Instrument|Synth\" type=\"string\" flags=\"writeProtected\"></Attr>\n"
	                         "\t<Attr id=\"PlugInName\" value=\"Synthesizer V Studio Plugin\" type=\"string\" flags=\"writeProtected\"></Attr>\n"
	                         "</MetaInfo>\n";
	auto le32 = [] (std::string& o, int32_t v) { o.append ((const char*)&v, 4); }; // arm64: little-endian
	auto le64 = [] (std::string& o, int64_t v) { o.append ((const char*)&v, 8); };
	const int64_t compAt = 48, infoAt = compAt + (int64_t)componentState.size (), listAt = infoAt + (int64_t)info.size ();
	std::string o = "VST3";
	le32 (o, 1);
	o += kClassId;
	le64 (o, listAt);
	o += componentState;
	o += info;
	o += "List";
	le32 (o, 2);
	o += "Comp";
	le64 (o, compAt);
	le64 (o, (int64_t)componentState.size ());
	o += "Info";
	le64 (o, infoAt);
	le64 (o, (int64_t)info.size ());
	return o;
}

} // namespace CubaseMcp::Vocal
