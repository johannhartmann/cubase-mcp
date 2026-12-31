// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <string_view>
#include <cstdint>

namespace CubaseMcp::Layout {
using json = nlohmann::json;

// A saved CPR can supply palette names that the live track interface does
// not expose. Only accept one complete, self-consistent Event Colors record.
inline json savedPalette (std::string_view tail)
{
	constexpr std::string_view label ("Event Colors\0\xef\xbb\xbf", 16);
	constexpr std::string_view suffix ("\0\xef\xbb\xbf", 4);
	auto start = tail.find (label);
	if (start == tail.npos || start < 12 || tail.find (label, start + 1) != tail.npos) return nullptr;
	size_t pos = start - 12;
	auto word = [&] () {
		uint32_t n = 0;
		for (int i = 0; i < 4; ++i) n = (n << 8) | static_cast<unsigned char> (tail[pos++]);
		return n;
	};
	if (word () != 0) return nullptr;
	auto length = word ();
	if (length > tail.size () - pos || length < 30 || word () != label.size ()) return nullptr;
	pos += label.size ();
	auto end = start - 4 + length;
	json entries;
	for (int copy = 0; copy < 2; ++copy)
	{
		if (end - pos < 4) return nullptr;
		auto count = word ();
		if (!count || count > 256) return nullptr;
		json list = json::array ();
		for (uint32_t i = 1; i <= count; ++i)
		{
			if (end - pos < 8) return nullptr;
			auto size = word ();
			if (size < 4 || size > 1024 || size > end - pos - 4) return nullptr;
			auto name = tail.substr (pos, size - 4);
			if (name.find ('\0') != name.npos || tail.substr (pos + size - 4, 4) != suffix) return nullptr;
			pos += size;
			list.push_back ({{"index", i}, {"name", std::string (name)}, {"color", word ()}});
		}
		if (copy && entries != list) return nullptr;
		entries = std::move (list);
	}
	if (end - pos != 2 || tail[pos] || tail[pos + 1]) return nullptr;
	try { (void)entries.dump (); } // Reject invalid UTF-8 before serializing a tool response.
	catch (const json::exception&) { return nullptr; }
	return entries;
}

inline std::string parent (const json& row)
{
	const auto& p = row.at ("parent_id");
	return p.is_null () ? "" : p.get<std::string> ();
}

// A preview is scoped to the live project, all sibling lists and the requested
// changes. A different request or a manual change requires another preview.
inline std::string revision (const std::string& project, const json& rows, const json& edits)
{
	uint64_t hash = 14695981039346656037ull;
	for (unsigned char c : json::array ({project, rows, edits}).dump ())
		hash = (hash ^ c) * 1099511628211ull;
	return std::to_string (hash);
}

inline json activation (const json& rows, const json& args)
{
	json targets = json::array ();
	std::set<std::string> ids;
	for (auto& id : args.at ("tracks"))
	{
		if (!id.is_string () || !ids.insert (id.get<std::string> ()).second)
			throw std::runtime_error ("activation requires distinct track IDs");
		auto it = std::find_if (rows.begin (), rows.end (), [&] (const json& row) { return row.at ("id") == id; });
		if (it == rows.end () || !it->at ("active").is_boolean ())
			throw std::runtime_error ("track activation unavailable");
		if (it->at ("active") != args.at ("active")) targets.push_back (id);
	}
	return targets;
}

inline json plan (const std::string& project, const json& rows, const json& args)
{
	if (args.at ("project_id") != project) throw std::runtime_error ("active project changed");
	const auto& edits = args.at ("layout");
	if (!edits.is_array () || edits.empty () || edits.size () > 64)
		throw std::runtime_error ("give 1 to 64 layout targets");
	const auto token = revision (project, rows, edits);
	if (args.contains ("revision") && token != args.at ("revision"))
		throw std::runtime_error ("stale layout or changed request: preview again");
	std::map<std::string, const json*> byId;
	std::map<std::string, std::string> parents;
	std::map<std::string, std::vector<std::string>> children;
	for (auto& row : rows)
	{
		auto id = row.at ("id").get<std::string> ();
		if (!byId.emplace (id, &row).second) throw std::runtime_error ("duplicate inventory ID");
		parents[id] = parent (row);
		children[parents[id]].push_back (id);
	}
	auto lookup = [&] (const std::string& id) -> const json& {
		if (!byId.count (id)) throw std::runtime_error ("missing track " + id);
		return *byId.at (id);
	};
	auto folder = [&] (const std::string& id) {
		if (id.empty ()) return;
		auto& row = lookup (id);
		if (row.at ("type") != "folder" || !row.contains ("group_channel") || row.at ("group_channel") != false)
			throw std::runtime_error ("requires an ordinary folder with verified routing " + id);
	};
	std::set<std::string> seen, reordered;
	std::map<std::string, std::map<int, std::string>> positions;
	std::map<std::string, std::vector<std::string>> append;
	for (auto& edit : edits)
	{
		auto id = edit.at ("id").get<std::string> ();
		const auto& row = lookup (id);
		if (!seen.insert (id).second) throw std::runtime_error ("duplicate layout target " + id);
		if (row.at ("type") == "input" || row.at ("type") == "output")
			throw std::runtime_error ("bus layout is protected");
		if (edit.contains ("name"))
		{
			auto name = edit.at ("name").get<std::string> ();
			if (name.empty () || name.size () > 255 || name.find ('\0') != std::string::npos)
				throw std::runtime_error ("invalid track name");
		}
		if (edit.contains ("color"))
		{
			const auto& c = edit.at ("color");
			if (!row.at ("color").is_number_integer () || !c.is_number_integer () || c < 0 || c > UINT32_MAX)
				throw std::runtime_error ("unavailable or invalid track color " + id);
		}
		auto from = parents.at (id), to = edit.contains ("parent_id") ? parent (edit) : from;
		if (edit.contains ("parent_id") && edit.at ("parent_id") == "")
			throw std::runtime_error ("use null for the project root");
		if (from == to && !edit.contains ("position")) continue;
		if (from != to || edit.at ("position") != row.at ("position"))
		{
			reordered.insert (from);
			reordered.insert (to);
		}
		folder (from);
		folder (to);
		auto& siblings = children[from];
		siblings.erase (std::find (siblings.begin (), siblings.end (), id));
		parents[id] = to;
		if (!edit.contains ("position")) append[to].push_back (id);
		else
		{
			auto& pos = edit.at ("position");
			if (!pos.is_number_integer () || pos < 1 || pos > rows.size () ||
			    !positions[to].emplace (pos.get<int> (), id).second)
				throw std::runtime_error ("invalid or duplicate sibling position");
		}
	}
	for (auto& id : seen)
	{
		std::set<std::string> path;
		for (auto p = id; !p.empty (); p = parents.at (p))
			if (!path.insert (p).second) throw std::runtime_error ("folder cycle in planned layout");
	}
	for (auto& [id, list] : append)
		children[id].insert (children[id].end (), list.begin (), list.end ());
	for (auto& [id, list] : positions)
		for (auto& [pos, child] : list)
		{
			auto& v = children[id];
			if (size_t (pos) > v.size () + 1) throw std::runtime_error ("position beyond end of folder");
			v.insert (v.begin () + (pos - 1), child);
		}
	json steps = json::array ();
	for (auto& edit : edits)
	{
		auto id = edit.at ("id").get<std::string> ();
		auto& row = lookup (id);
		json before = {{"id", id}}, after = before;
		for (auto key : {"name", "color"})
			if (edit.contains (key) && edit.at (key) != row.at (key))
			{
				before[key] = row.at (key);
				after[key] = edit.at (key);
			}
		auto& dest = parents.at (id);
		auto& v = children.at (dest);
		auto pos = std::find (v.begin (), v.end (), id) - v.begin () + 1;
		// Keep explicit anchors in the remove/insert set even if their own
		// position is unchanged (A to 3, B pinned at 2 must produce C B A).
		if (parent (row) != dest || (edit.contains ("position") && reordered.count (dest)))
		{
			before["parent_id"] = row.at ("parent_id");
			before["position"] = row.at ("position");
			after["parent_id"] = dest.empty () ? json (nullptr) : json (dest);
			after["position"] = pos;
		}
		if (before != after || after.contains ("position")) steps.push_back ({{"before", before}, {"after", after}});
	}
	return {{"project_id", project}, {"revision", token}, {"steps", steps}};
}
} // namespace CubaseMcp::Layout
