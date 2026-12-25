// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A delivery set (issue #66): which tracks each named version plays and what its file is called. Pure logic, no
// Cubase (tested in tests/unit_test.cpp); tools.cpp renders, writes and measures.
#pragma once
#include "nlohmann/json.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace CubaseMcp::Delivery {

inline bool nativeRate (int project, int host)
{
	return project >= 8000 && project <= 384000 && host == project;
}

struct Track
{
	std::string id, name, type; // type as project_overview names it: audio, instrument, midi, group, fx, folder ...
	long index = 0;             // 1-based
	bool muted = false;
};

struct Version
{
	std::string name, file;                 // version name, output file name
	bool fullMix = true;                    // the whole mix as it is: nothing soloed
	std::vector<std::string> ids, names;    // the tracks soloed for it
	std::vector<std::string> leftOut;       // names of the tracks a 'without' version leaves out
	double gainDb = 0;                      // applied to the written file, not in Cubase
	std::vector<std::string> errors, warnings;
};

/** Text from another program (an encoder's error message) as valid UTF-8: every byte that does not start a complete,
 *  well-formed sequence becomes '?', so the message can go into a JSON answer. */
inline std::string validUtf8 (const std::string& s)
{
	std::string out;
	out.reserve (s.size ());
	for (size_t i = 0; i < s.size ();)
	{
		unsigned char c = (unsigned char)s[i];
		size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
		bool ok = n > 0 && i + n <= s.size ();
		for (size_t k = 1; ok && k < n; ++k)
			ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
		if (ok && n > 1)
		{ // no overlong forms, surrogates or code points past U+10FFFF
			unsigned char d = (unsigned char)s[i + 1];
			ok = !(n == 2 && c < 0xC2) && !(n == 3 && c == 0xE0 && d < 0xA0) && !(n == 3 && c == 0xED && d >= 0xA0) &&
			     !(n == 4 && c == 0xF0 && d < 0x90) && !(n == 4 && (c > 0xF4 || (c == 0xF4 && d >= 0x90)));
		}
		if (ok && n == 1 && c < 0x20 && c != '\n' && c != '\t')
			ok = false; // control characters: shown as '?' too
		if (ok)
			out.append (s, i, n), i += n;
		else
			out += '?', ++i;
	}
	return out;
}

/** A file name without characters that macOS, Windows or a delivery service would refuse. */
inline std::string safeFileName (const std::string& s)
{
	std::string out;
	for (unsigned char c : s)
		out += (c < 32 || std::string ("/\\:*?\"<>|").find ((char)c) != std::string::npos) ? '_' : (char)c;
	while (!out.empty () && (out.back () == ' ' || out.back () == '.'))
		out.pop_back ();
	while (!out.empty () && (out.front () == ' ' || out.front () == '.'))
		out.erase (out.begin ());
	return out.empty () ? "untitled" : out;
}

inline std::string lowerCase (std::string s)
{
	for (auto& c : s)
		c = (char)std::tolower ((unsigned char)c);
	return s;
}

/** The track a reference means: its id, its 1-based index, or its name (exactly, else ignoring case). Empty error =
 *  found; a name shared by several tracks is ambiguous and names their ids. */
inline size_t findTrack (const std::vector<Track>& tracks, const nlohmann::json& ref, std::string& error)
{
	error.clear ();
	if (ref.is_number_integer ())
	{
		long i = ref.get<long> ();
		for (size_t k = 0; k < tracks.size (); ++k)
			if (tracks[k].index == i)
				return k;
		error = "no track with index " + std::to_string (i);
		return tracks.size ();
	}
	if (!ref.is_string () || ref.get<std::string> ().empty ())
	{
		error = "a track is an id, an index or a name, got " + ref.dump ();
		return tracks.size ();
	}
	std::string s = ref.get<std::string> ();
	for (size_t k = 0; k < tracks.size (); ++k)
		if (tracks[k].id == s)
			return k;
	for (int pass = 0; pass < 2; ++pass)
	{
		std::vector<size_t> hits;
		for (size_t k = 0; k < tracks.size (); ++k)
			if (pass == 0 ? tracks[k].name == s : lowerCase (tracks[k].name) == lowerCase (s))
				hits.push_back (k);
		if (hits.size () == 1)
			return hits[0];
		if (hits.size () > 1)
		{
			error = "'" + s + "' is ambiguous: " + std::to_string (hits.size ()) + " tracks have that name (";
			for (size_t h = 0; h < hits.size (); ++h)
				error += (h ? ", " : "") + tracks[hits[h]].id;
			error += "); use an id";
			return tracks.size ();
		}
	}
	error = "no track named '" + s + "'";
	return tracks.size ();
}

inline bool soloable (const std::string& type) { return type == "audio" || type == "instrument" || type == "group" || type == "fx"; }
inline bool source (const std::string& type) { return type == "audio" || type == "instrument"; }

/** Resolves the versions of a set: [{name, tracks | without, gain_db}]. Every problem is reported per version (errors
 *  stop the export, warnings do not); setErrors gets what concerns the whole set. */
inline std::vector<Version> plan (const std::vector<Track>& tracks, const nlohmann::json& versions, const std::string& project,
                                  std::vector<std::string>& setErrors)
{
	std::vector<Version> out;
	if (!versions.is_array () || versions.empty () || versions.size () > 8)
	{
		setErrors.push_back ("'versions': 1 to 8 versions, each {name, tracks or without, gain_db}");
		return out;
	}
	std::set<std::string> files;
	for (auto& v : versions)
	{
		Version r;
		if (!v.is_object ())
		{
			r.errors.push_back ("a version is an object {name, tracks or without, gain_db}, got " + v.dump ());
			out.push_back (r);
			continue;
		}
		r.name = v.value ("name", "");
		if (r.name.empty ())
			r.errors.push_back ("every version needs a name (it becomes the file name)");
		r.file = safeFileName ((project.empty () ? "" : project + " - ") + r.name) + ".wav";
		if (!files.insert (lowerCase (r.file)).second)
			r.errors.push_back ("two versions would write the same file '" + r.file + "': give them different names");
		if (v.contains ("gain_db"))
		{
			if (!v["gain_db"].is_number () || v["gain_db"].get<double> () < -24 || v["gain_db"].get<double> () > 12)
				r.errors.push_back ("gain_db: -24 to +12 dB");
			else
				r.gainDb = v["gain_db"].get<double> ();
		}
		bool hasTracks = v.contains ("tracks"), hasWithout = v.contains ("without");
		if (hasTracks && hasWithout)
			r.errors.push_back ("give 'tracks' (only these) or 'without' (all but these), not both");
		auto list = [&] (const char* key) {
			std::vector<size_t> idx;
			if (!v[key].is_array () || v[key].empty ())
			{
				r.errors.push_back (std::string ("'") + key + "': a non-empty list of tracks (ids, indexes or names)");
				return idx;
			}
			for (auto& ref : v[key])
			{
				std::string err;
				size_t k = findTrack (tracks, ref, err);
				if (!err.empty ())
					r.errors.push_back (key + std::string (": ") + err);
				else if (std::find (idx.begin (), idx.end (), k) == idx.end ())
					idx.push_back (k);
			}
			return idx;
		};
		if (hasTracks && !hasWithout)
		{
			r.fullMix = false;
			for (size_t k : list ("tracks"))
			{
				const Track& t = tracks[k];
				if (!soloable (t.type))
					r.errors.push_back ("'" + t.name + "' is a " + t.type + " track and has no channel of its own to solo" +
					                    (t.type == "midi" ? ": name the instrument track it plays" : t.type == "folder" ? ": name the tracks in it" : ""));
				else
					r.ids.push_back (t.id), r.names.push_back (t.name);
				if (t.muted)
					r.warnings.push_back ("'" + t.name + "' is muted: it stays silent in this version (mute is left as it is)");
			}
		}
		else if (hasWithout && !hasTracks)
		{
			r.fullMix = false;
			std::set<size_t> drop;
			for (size_t k : list ("without"))
			{
				if (!source (tracks[k].type))
					r.errors.push_back ("without: '" + tracks[k].name + "' is a " + tracks[k].type +
					                    " track; leave out the audio or instrument tracks that feed it instead");
				drop.insert (k);
				r.leftOut.push_back (tracks[k].name);
			}
			std::vector<std::string> midi;
			for (size_t k = 0; k < tracks.size (); ++k)
			{
				if (drop.count (k))
					continue;
				if (source (tracks[k].type))
					r.ids.push_back (tracks[k].id), r.names.push_back (tracks[k].name);
				else if (tracks[k].type == "midi")
					midi.push_back (tracks[k].name);
			}
			if (r.ids.empty () && r.errors.empty ())
				r.errors.push_back ("without leaves no audio or instrument track to play");
			if (!midi.empty ())
			{
				std::string m;
				for (auto& n : midi)
					m += (m.empty () ? "" : ", ") + n;
				r.warnings.push_back ("MIDI tracks are not soloed (" + m + "): an instrument they play in a rack is silent in this version");
			}
		}
		out.push_back (r);
	}
	return out;
}

// Only independent paths can be printed separately. Keep the band together
// and cache each shared singer by track ID, regardless of version order.
using Parts = std::vector<std::vector<std::string>>;
inline Parts partition (const Version& version, const std::vector<Track>& tracks, const std::set<std::string>& singers)
{
	std::vector<std::string> band;
	Parts parts;
	for (const auto& t : tracks)
	{
		if (!source (t.type) || t.muted)
			continue;
		if (!version.fullMix && std::find (version.ids.begin (), version.ids.end (), t.id) == version.ids.end ())
			continue;
		if (singers.count (t.id))
			parts.push_back ({t.id});
		else
			band.push_back (t.id);
	}
	if (!band.empty ())
		parts.insert (parts.begin (), band);
	return parts;
}

/** The views of render_contexts (issue #75): the same {name, tracks | without} as a delivery version, at most six,
 *  for listening only (no gain, no file name). Every problem comes back in errors, before anything renders. */
inline std::vector<Version> contextViews (const std::vector<Track>& tracks, const nlohmann::json& views, std::vector<std::string>& errors)
{
	if (!views.is_array () || views.empty () || views.size () > 6)
	{
		errors.push_back ("'views': 1 to 6 views, each {name, tracks or without}");
		return {};
	}
	for (auto& v : views)
		if (v.is_object ())
			for (auto& [k, _] : v.items ())
				if (k != "name" && k != "tracks" && k != "without")
					errors.push_back ("view '" + v.value ("name", std::string ("?")) + "': '" + k + "' is not a view option (name, tracks, without)" +
					                  (k == "gain_db" ? "; for a level-matched comparison use audition_takes with level_match" : ""));
	auto out = plan (tracks, views, "", errors);
	for (auto& v : out)
		for (auto& e : v.errors)
			errors.push_back ("view '" + v.name + "': " + e);
	return out; // warnings (muted sources, MIDI tracks) stay with each view
}

} // namespace CubaseMcp::Delivery
