// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>

namespace VcaCreation
{
using json = nlohmann::json;
inline void require (bool ok, const char* msg)
{
	if (!ok)
		throw std::runtime_error (msg);
}
inline std::string fold (std::string name)
{
	for (auto& c : name)
		if (c >= 'A' && c <= 'Z')
			c += 32;
	return name;
}
inline json index (const json& rows)
{
	require (rows.is_array () && !rows.empty (), "Missing inventory");
	json map = json::object ();
	for (auto& r : rows)
	{
		auto id = r.at ("id").get<std::string> ();
		require (!id.empty () && !map.contains (id), "Duplicate or missing id");
		map[id] = r;
	}
	return map;
}
inline void nameOk (const std::string& s)
{
	require (!s.empty () && s.size () <= 64 && s.front () != ' ' && s.back () != ' ',
	         "Specify a VCA name of 1 to 64 bytes");
	for (unsigned char c : s)
		require (c >= 32 && c != 127, "Invalid VCA name");
}
inline json prepare (const json& args, const json& tracks, const json& mix, const json& selection,
                     const json& rec)
{
	const auto& ids = args.at ("group_ids");
	const auto name = args.at ("vca_name").get<std::string> ();
	nameOk (name);
	require (ids.is_array () && !ids.empty () && ids.size () <= 64, "Select 1 to 64 groups");
	auto rows = index (tracks), channels = index (mix), picked = index (selection.at ("tracks"));
	require (selection.at ("parts") == json::array () && selection.at ("notes") == json::array () &&
	             selection.at ("selection_range").is_null () && selection.at ("note_count") == 0 &&
	             picked.size () == ids.size (),
	         "Select only the requested groups");
	std::set<std::string> unique;
	for (auto& id : ids)
	{
		auto key = id.get<std::string> ();
		require (key.rfind ("trk_", 0) == 0 && unique.insert (key).second, "Use distinct track ids");
		auto& t = rows.at (key);
		require (t.at ("type") == "group" && picked.at (key).at ("type") == "group" &&
		             picked.at (key).at ("name") == t.at ("name") &&
		             channels.at (key).at ("track") == t.at ("name"),
		         "Expected selected group channels");
	}
	for (auto& t : tracks)
		require (fold (t.at ("name").get<std::string> ()) != fold (name), "VCA name already used");
	for (auto& c : mix)
		require (c.at ("automation_write") == false, "Automation write active");
	require (rec.is_array (), "Missing recording state");
	for (auto& r : rec)
		require (r.at ("armed") == false && r.at ("monitor") == false, "Recording path active");
	return selection.at ("tracks");
}
// Existing tracks can shift one position and the parent folder can gain one child.
inline std::string addedVca (const json& old, const json& now)
{
	auto prior = index (old), current = index (now);
	require (now.size () == old.size () + 1, "Expected one added track");
	std::string id;
	for (auto& t : now)
		if (!prior.contains (t.at ("id").get<std::string> ()))
		{
			require (id.empty () && t.at ("type") == "vca" && t.at ("parts") == json::array () &&
			             !t.contains ("unrecognized") && !t.value ("inspection_incomplete", false),
			         "Unexpected new track");
			id = t.at ("id").get<std::string> ();
		}
	require (!id.empty (), "Missing new channel");
	auto folder = current.at (id).value ("folder", "");
	std::size_t i = 0;
	int increments = 0;
	std::size_t position = 0;
	for (auto t : now)
	{
		require (t.at ("index") == ++position, "Unexpected track position");
		if (t.at ("id") == id)
			continue;
		const auto& orig = old.at (i++);
		t["index"] = i;
		if (t != orig && !folder.empty () && t.at ("type") == "folder" && t.at ("name") == folder &&
		    t.contains ("child_tracks") && t.at ("child_tracks") == orig.value ("child_tracks", 0) + 1)
		{
			require (++increments == 1, "Ambiguous parent");
			if (orig.contains ("child_tracks"))
				t["child_tracks"] = orig.at ("child_tracks");
			else
				t.erase ("child_tracks");
		}
		require (t == orig, "Existing track changed");
	}
	return id;
}
inline void verifyMixer (const json& old, const json& now, const std::string& id, const std::string& name)
{
	auto before = index (old), after = index (now);
	require (!before.contains (id) && after.size () == before.size () + 1 &&
	             after.at (id).at ("track") == name,
	         "VCA mixer readback failed");
	for (auto& r : old)
		require (after.at (r.at ("id").get<std::string> ()) == r, "Existing mixer state changed");
}
// The host supplies project-bound readers and a native command with a dispatch-time selection check.
template <class Host> json create (const json& a, Host& h)
{
	const auto project = a.at ("project_id").get<std::string> ();
	const auto name = a.at ("vca_name").get<std::string> ();
	const bool preview = a.at ("check_only").get<bool> ();
	require (project.rfind ("prj_", 0) == 0, "Exact project id required");
	h.guard (project);
	const auto before = h.tracks (), mixer = h.mixer ();
	auto selected = prepare (a, before, mixer, h.selection (), h.recording ());
	auto status = h.command (true, selected);
	require (status.at ("enabled") == true, "VCA command unavailable");
	json result = {{"project_id", project},
	               {"group_ids", a.at ("group_ids")},
	               {"vca_name", name},
	               {"check_only", preview},
	               {"enabled", true},
	               {"executed", false},
	               {"membership_verified", false},
	               {"fader_only_verified", false}};
	h.guard (project);
	if (preview)
		return result;
	require (h.tracks () == before && h.mixer () == mixer &&
	             prepare (a, before, mixer, h.selection (), h.recording ()) == selected,
	         "State changed after preflight");
	h.guard (project);
	std::string id;
	try
	{
		auto reply = h.command (false, selected);
		require (reply.at ("executed") == true && reply.at ("code") == 0, "VCA command failed");
		h.guard (project);
		auto after = h.tracks ();
		id = addedVca (before, after);
		auto map = index (after);
		auto assigned = map.at (id).at ("name").get<std::string> ();
		verifyMixer (mixer, h.mixer (), id, assigned);
		if (assigned != name)
		{
			h.guard (project);
			require (h.tracks () == after, "Project changed before rename");
			h.rename (id, name);
			for (auto& t : after)
				if (t.at ("id") == id)
					t["name"] = name;
		}
		h.guard (project);
		require (h.tracks () == after, "VCA rename readback failed");
		verifyMixer (mixer, h.mixer (), id, name);
		h.guard (project);
		result["executed"] = true;
		result["new_vca_id"] = id;
		return result;
	}
	catch (const std::exception& e)
	{
		throw std::runtime_error (
		    "VCA command attempted. Inspect project before retry. New id if known: " + id + ". " + e.what ());
	}
}
} // namespace VcaCreation
