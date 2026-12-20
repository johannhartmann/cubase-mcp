// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// What a save_project call writes, or why it is refused. No Cubase, no file access of its own.
#pragma once

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <string>

namespace CubaseMcp {
namespace SavePlan {

enum class Kind { InPlace, First, Copy };

struct State
{
	std::string path;   // the project's file; empty: never saved
	std::string folder; // the project folder; may be empty
	bool otherVersion = false; // the file was written by another program version: Cubase's own save would ask
};

struct Plan
{
	Kind kind = Kind::InPlace;
	std::string path;
};

#ifdef _WIN32
constexpr char separator = '\\';
#else
constexpr char separator = '/';
#endif

inline std::string nativePath (std::string p)
{
	std::replace (p.begin (), p.end (), '/', separator);
	return p;
}

inline bool absolute (const std::string& p)
{
#ifdef _WIN32
	return p.size () >= 3 && ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) &&
	       p[1] == ':' && (p[2] == '\\' || p[2] == '/');
#else
	return !p.empty () && p[0] == '/';
#endif
}

#ifdef _WIN32
// Only ordinary drive paths. Device names also refer to devices with an extension.
inline void validateWindowsPath (const std::string& p)
{
	if (!absolute (p))
		throw std::runtime_error ("'path' must be an absolute path with a drive letter");
	for (size_t pos = 3; pos < p.size ();)
	{
		auto end = p.find_first_of ("\\/", pos);
		auto part = p.substr (pos, end - pos);
		if (part == "." || part == "..")
			throw std::runtime_error ("'path' must not contain . or .. as a folder");
		if (part.empty () || part.back () == '.' || part.back () == ' ' || part.find_first_of ("<>:\"|?*") != std::string::npos ||
		    std::any_of (part.begin (), part.end (), [] (unsigned char c) { return c < 32 || c == 127; }))
			throw std::runtime_error ("invalid Windows path character or component");
		auto name = part.substr (0, part.find ('.'));
		while (!name.empty () && name.back () == ' ') name.pop_back ();
		for (char& c : name) if (c >= 'a' && c <= 'z') c -= 32;
		if (name == "CON" || name == "PRN" || name == "AUX" || name == "NUL" || name == "CONIN$" || name == "CONOUT$" ||
		    ((name.substr (0, 3) == "COM" || name.substr (0, 3) == "LPT") &&
		     ((name.size () == 4 && name[3] >= '0' && name[3] <= '9') || name.substr (3) == "²" || name.substr (3) == "³" || name.substr (3) == "¹")))
			throw std::runtime_error ("reserved Windows device name");
		if (end == std::string::npos) break;
		pos = end + 1;
	}
}
#endif

inline std::string folderOf (const std::string& p)
{
	auto k = p.rfind (separator);
#ifdef _WIN32
	if (k == 2 && absolute (p)) return p.substr (0, 3);
#endif
	return k == std::string::npos ? "" : k == 0 ? "/" : p.substr (0, k);
}
inline std::string fileOf (const std::string& p)
{
	auto k = p.rfind (separator);
	return k == std::string::npos ? p : p.substr (k + 1);
}
inline std::string join (const std::string& folder, const std::string& file)
{
	return folder.empty () || folder.back () == separator ? folder + file : folder + separator + file;
}
inline bool hasExtension (const std::string& p, const std::string& ext)
{
	if (p.size () < ext.size ())
		return false;
	std::string e = p.substr (p.size () - ext.size ());
	std::transform (e.begin (), e.end (), e.begin (), [] (char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; });
	return e == ext;
}
inline bool isCpr (const std::string& p) { return hasExtension (p, ".cpr"); }

/** A path, or a bare file name in 'folder', as the absolute path of a file with this extension (added when missing). */
inline std::string target (const std::string& given, const std::string& folder, const std::string& ext = ".cpr")
{
	if (given.empty ())
		throw std::runtime_error ("'path' is empty: a file name or an absolute path");
	auto path = nativePath (given);
	if (path.find (separator) != std::string::npos && !absolute (path))
		throw std::runtime_error ("'path' must be an absolute path, or only a file name (it goes into the project folder)");
	if (given.size () > 900) // Cubase cuts longer ones
		throw std::runtime_error ("'path' is too long");
	std::string file = fileOf (path), dir = absolute (path) ? folderOf (path) : nativePath (folder);
#ifndef _WIN32
	for (unsigned char c : given)
		if (c < 32 || c == 127 || c == ':')
			throw std::runtime_error ("'path' holds a character that cannot be in a file name (':' or a control character)");
	if (("/" + dir + "/").find ("/../") != std::string::npos || ("/" + dir + "/").find ("/./") != std::string::npos)
		throw std::runtime_error ("'path' must not contain . or .. as a folder");
#endif
	if (dir.empty ())
		throw std::runtime_error ("this project has no folder yet: give an absolute path");
	if (!hasExtension (file, ext))
		file += ext;
	if (file[0] == '.')
		throw std::runtime_error ("'path' needs a file name that does not start with a dot");
	if (file.size () > 250)
		throw std::runtime_error ("the file name is too long");
	auto result = join (dir, file);
#ifdef _WIN32
	validateWindowsPath (result);
#endif
	return result;
}

/** exists: whether something is at a path already. Nothing that exists is ever replaced, except the project's own file
 *  by a plain save. Throws with the reason when the call cannot be done. */
inline Plan plan (const State& s, const std::string* path, bool copy, const std::function<bool (const std::string&)>& exists)
{
	if (copy)
	{
		if (s.path.empty ())
			throw std::runtime_error ("this project was never saved, so there is nothing to keep a copy next to: save it first (path, without copy)");
		// the file's references to its audio are written relative to the project's folder, as in Cubase's own backups
		const std::string dir = folderOf (s.path);
		std::string to;
		if (path)
		{
			to = target (*path, dir);
			if (folderOf (to) != dir)
				throw std::runtime_error ("a copy goes next to the project, so that it finds its audio files: give only a file name, or a path in " + dir);
			if (exists (to))
				throw std::runtime_error ("there is already a file " + to + ": choose another name (nothing is replaced)");
		}
		else
		{
			std::string stem = fileOf (s.path);
			if (auto dot = stem.rfind ('.'); dot != std::string::npos && dot > 0)
				stem.resize (dot);
			for (int n = 1; n <= 999 && to.empty (); ++n)
				if (std::string p = join (dir, stem + " copy" + (n > 1 ? " " + std::to_string (n) : "") + ".cpr"); !exists (p))
					to = p;
			if (to.empty ())
				throw std::runtime_error ("there are too many copies already: give a path");
		}
		return {Kind::Copy, to};
	}
	if (s.path.empty ())
	{
		if (!path)
			throw std::runtime_error ("this project was never saved: give 'path' (a file name is enough" + (s.folder.empty () ? std::string () : "; it goes into " + s.folder) + ")");
		std::string to = target (*path, s.folder);
		if (exists (to))
			throw std::runtime_error ("there is already a file " + to + ": choose another name (nothing is replaced)");
		return {Kind::First, to};
	}
	if (path && target (*path, folderOf (s.path)) != s.path)
		throw std::runtime_error ("this project is already saved as " + s.path + ": leave 'path' out to save it there, or use copy: true to write a copy");
	if (!isCpr (s.path))
		throw std::runtime_error ("the open file is not a .cpr project (" + s.path + "): use Save As in Cubase");
	if (s.otherVersion)
		throw std::runtime_error ("this project was last saved by another version of Cubase, and saving would replace it in this version's format; Cubase asks "
		                          "the user about that: they save it once in Cubase, or use copy: true");
	return {Kind::InPlace, s.path};
}

} // namespace SavePlan
} // namespace CubaseMcp
