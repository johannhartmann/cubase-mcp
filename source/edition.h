// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Which Cubase edition runs (Pro, Artist, Elements, AI, LE). Since Cubase 14 every edition is the same program;
// the license decides which one starts, and Cubase names it in its UI: the application menu ("Cubase Pro beenden",
// "About Cubase Artist") and the project window ("Cubase Pro-Projekt - Song"). Only the product name is compared,
// never a translated word, so it works in every language. Header-only: the unit test uses it without AppKit.
#pragma once

#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace CubaseMcp::Edition {

/** "pro", "artist", "elements", "ai", "le", or "unknown" when no title names one edition. */
inline std::string fromTitles (const std::vector<std::string>& titles, std::string* why = nullptr)
{
	static const std::pair<const char*, const char*> kNames[] = {
	    {"Pro", "pro"}, {"Artist", "artist"}, {"Elements", "elements"}, {"AI", "ai"}, {"LE", "le"}};
	std::map<std::string, int> votes;
	for (auto& t : titles)
	{
		for (size_t at = t.find ("Cubase "); at != std::string::npos; at = t.find ("Cubase ", at + 1))
		{
			size_t w = at + 7;
			for (auto& [name, id] : kNames)
			{
				size_t n = std::char_traits<char>::length (name);
				if (t.compare (w, n, name) == 0 && (w + n == t.size () || !std::isalnum ((unsigned char)t[w + n])))
				{
					++votes[id];
					break;
				}
			}
		}
	}
	if (votes.size () == 1)
		return votes.begin ()->first;
	if (why)
		*why = votes.empty () ? "no menu item or window names a Cubase edition" : "the titles name more than one Cubase edition";
	return "unknown";
}

/** The application menu decides; the window titles only when the menu names no edition, and then only their part
 *  before " - " (the product, not a project or song name that may contain "Cubase LE"). */
inline std::string fromMenuAndWindows (const std::vector<std::string>& menu, const std::vector<std::string>& windows,
                                       std::string* why = nullptr)
{
	std::string e = fromTitles (menu, why);
	if (e != "unknown")
		return e;
	std::vector<std::string> products;
	for (auto& w : windows)
		if (size_t dash = w.find (" - "); dash != std::string::npos)
			products.push_back (w.substr (0, dash));
	return fromTitles (products, why);
}

/** The edition's name as Cubase writes it ("Pro", "Artist", "Elements", "AI", "LE"); "" for "unknown". */
inline std::string displayName (const std::string& edition)
{
	if (edition == "pro") return "Pro";
	if (edition == "artist") return "Artist";
	if (edition == "elements") return "Elements";
	if (edition == "ai") return "AI";
	if (edition == "le") return "LE";
	return {};
}

/** A feature (an id of the feature table in tools.cpp) that an edition does not have, and why. */
struct Lack
{
	std::string feature, reason;
};

/** What the edition lacks, as measured with the live suite (docs/compatibility.md, "Cubase editions"); only what
 *  was seen to fail, nothing for Pro or an unknown edition. AI and LE are below Elements in everything listed. */
inline std::vector<Lack> lacks (const std::string& edition)
{
	if (edition != "artist" && edition != "elements" && edition != "ai" && edition != "le")
		return {};
	return {{"articulations", "Expression Maps are a Cubase Pro feature: in Cubase " + displayName (edition) +
	                              " a track keeps no expression map (an assigned map stays empty), so its articulations "
	                              "cannot be read or set. The notes and their MIDI work as usual."}};
}

} // namespace CubaseMcp::Edition
