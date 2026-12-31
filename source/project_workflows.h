// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace CubaseMcp::Workflows {
using json = nlohmann::json;

inline const std::set<std::string> batchTools = {"update_track", "set_mixer", "set_send", "set_channel_eq", "set_insert"};

inline bool batch (const std::string& tool, const json& a)
{
	return batchTools.count (tool) && (a.contains ("tracks") ||
	                                  a.contains ("prefix") || a.contains ("suffix"));
}

inline const json* channel (const json& channels, const json& id)
{
	for (auto& ch : channels)
		if (ch.at ("id") == id) return &ch;
	return nullptr;
}

inline json plan (const std::string& tool, const json& a, const json& targets, const json& channels)
{
	if (a.contains ("volume_delta_db") && a.contains ("volume_db"))
		throw std::runtime_error ("give either volume_db or volume_delta_db");
	if (tool == "update_track" && (a.value ("delete", false) || a.contains ("version") ||
	                              (a.contains ("name") && (targets.size () > 1 || a.contains ("prefix") || a.contains ("suffix")))))
		throw std::runtime_error ("use one track for delete, version or name; use prefix/suffix for batch renaming");
	json steps = json::array ();
	std::set<std::string> ids;
	for (auto& row : targets)
	{
		auto id = row.at ("id").get<std::string> ();
		if (!ids.insert (id).second) throw std::runtime_error ("duplicate track " + id);
		json step = a;
		step.erase ("tracks");
		step["track"] = id;
		if (step.contains ("prefix") || step.contains ("suffix"))
		{
			step["name"] = a.value ("prefix", "") + row.at ("name").get<std::string> () + a.value ("suffix", "");
			step.erase ("prefix");
			step.erase ("suffix");
		}
		if (tool != "update_track")
		{
			auto ch = channel (channels, id);
			if (!ch) throw std::runtime_error ("no audio channel for " + id);
			if (a.contains ("volume_delta_db"))
			{
				if (!ch->at ("volume_db").is_number ()) throw std::runtime_error ("cannot offset a silent fader: " + id);
				for (auto& lane : ch->value ("follows_automation", json::array ()))
					if (lane == "volume") throw std::runtime_error ("volume follows automation: " + id);
				double db = ch->at ("volume_db").get<double> () + a.at ("volume_delta_db").get<double> ();
				if (!std::isfinite (db) || db <= -120 || db > 6) throw std::runtime_error ("relative volume outside (-120, 6] dB: " + id);
				step.erase ("volume_delta_db");
				step["volume_db"] = db;
			}
		}
		steps.push_back (std::move (step));
	}
	return steps;
}

// Only follow unique output names. A bus with no output field is a terminal,
// whereas a null output is a disconnected channel.
inline json trace (const json& channels, const json& id)
{
	json path = json::array (), issues = json::array (), solos = json::array ();
	for (auto& ch : channels) if (ch.value ("solo", false)) solos.push_back (ch.at ("id"));
	auto current = channel (channels, id);
	if (!current) throw std::runtime_error ("track has no audio channel");
	std::set<std::string> visited;
	std::string end;
	while (current)
	{
		auto key = current->at ("id").get<std::string> ();
		if (!visited.insert (key).second) { end = "cycle"; break; }
		path.push_back (*current);
		auto flag = [&] (const char* reason) { issues.push_back ({{"id", key}, {"reason", reason}}); };
		if (current->value ("mute", false)) flag ("mute");
		if (current->value ("volume_db", json ()) == "-inf") flag ("silent fader");
		if (current->value ("automation_write", false)) flag ("automation write enabled");
		if (current->contains ("follows_automation") && !current->at ("follows_automation").empty ()) flag ("automation controls channel");
		if (!current->contains ("output")) { end = "no further output reported"; break; }
		auto output = current->at ("output");
		if (output.is_null ()) { flag ("disconnected"); end = "disconnected"; break; }
		current = nullptr;
		for (auto& ch : channels)
			if (ch.at ("track") == output)
			{
				if (current) { current = nullptr; end = "ambiguous output"; break; }
				current = &ch;
			}
		if (!current && end.empty ()) end = "unresolved output";
	}
	return {{"path", path}, {"issues", issues}, {"solo_channels", solos}, {"end", end},
	        {"note", "Channel settings at the playhead. Solo and sends may affect audibility. No audio was measured."}};
}

inline std::string trackToggleRefusal (const json& tracks)
{
	if (!tracks.is_array () || tracks.empty ()) return "select at least one audio, MIDI or instrument track";
	for (const auto& track : tracks)
	{
		const auto type = track.value ("type", "");
		if (type != "audio" && type != "midi" && type != "instrument")
			return "cannot toggle this selection: expected only audio, MIDI or instrument tracks";
	}
	return {};
}

struct Command { const char* category; const char* name; bool trackToggle = false; };
inline const std::map<std::string, Command> actions = {
	{"zoom_selection", {"Zoom", "Zoom to Selection"}}, {"zoom_full", {"Zoom", "Zoom Full"}},
	{"zoom_locators", {"Zoom", "Zoom to Locators"}}, {"undo_zoom", {"Zoom", "Undo Zoom"}},
	{"zoom_in", {"Zoom", "Zoom In"}}, {"zoom_out", {"Zoom", "Zoom Out"}},
	{"hide", {"Mixer", "HideSelected"}}, {"show_only", {"Mixer", "ShowSelected"}}, {"show_all", {"Mixer", "ShowAll"}},
	{"toggle_disabled", {"Audio", "Disable/Enable Track", true}}, {"toggle_folder", {"Project", "Folding: Toggle Selected Track"}},
	{"fold", {"Project", "Folding: Fold Tracks"}}, {"unfold", {"Project", "Folding: Unfold Tracks"}},
	{"up", {"Project", "Move Selected Tracks/Channels to Previous Available Position"}},
	{"down", {"Project", "Move Selected Tracks/Channels to Next Available Position"}},
	{"first", {"Project", "Move Selected Tracks/Channels to First Available Position"}},
	{"last", {"Project", "Move Selected Tracks/Channels to Last Available Position"}},
	{"key_editor", {"Editors", "Open Key Editor in Lower Zone"}},
	{"next_event_color", {"Process Project Logical Editor", "Increment Color for Selected Events and Parts"}}
};

inline std::string xmlAttribute (const std::string& value)
{
	std::string out;
	for (unsigned char c : value)
		switch (c)
		{
			case '&': out += "&amp;"; break;
			case '"': out += "&quot;"; break;
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			default:
				if (c < 32) throw std::runtime_error ("control character in selection name");
				out += static_cast<char> (c);
		}
	return out;
}

inline constexpr char selector[] = "MCP for Cubase - Select tracks";
inline constexpr char owner[] = "<!-- Managed by MCP for Cubase -->";

enum class SelectionKind { Tracks, Parts, UniqueNames };

// Project Logical Editor XML. Object IDs are unique only within this document.
// Select by name or assign a project palette color. Never embed a macro.
inline std::string selectionXml (const std::vector<std::string>& names, SelectionKind kind = SelectionKind::Tracks, const std::string& color = {})
{
	if (names.empty ()) throw std::runtime_error ("empty selection");
	int id = 0;
	auto object = [&] (std::string type) { return "<obj ID=\"" + std::to_string (++id) + "\" class=\"" + type + "\">"; };
	auto token = [&] (int digit) { return object ("leToken") + "<int name=\"Digit\" value=\"" + std::to_string (digit) + "\"/></obj>"; };
	const std::string equals = "<int name=\"Digit\" value=\"100\"/><int name=\"Type\" value=\"200\"/>";
	std::string xml = std::string ("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n") + owner +
	    "<Project_Logical_EditorPreset><member name=\"Attributes\"><int name=\"VersionMagic\" value=\"16384\"/>"
	    "<list name=\"Filter\" type=\"obj\">";
	auto container = [&] (int type) {
		xml += object ("leContainerTypeTarget") + equals;
		xml += "<obj class=\"LeContainerTypeValue\" name=\"Value1\" ID=\"" + std::to_string (++id) +
		       "\"><int name=\"Val\" value=\"" + std::to_string (type) + "\"/></obj></obj>";
	};
	if (kind == SelectionKind::Parts)
	{
		xml += token (101);
		container (2); // parts
		xml += token (104);
		container (3); // events
		xml += token (102);
	}
	else if (kind == SelectionKind::Tracks) container (1);
	if (kind != SelectionKind::UniqueNames) xml += token (103); // AND
	xml += token (101); // (
	bool first = true;
	for (auto& name : names)
	{
		if (name.empty ()) throw std::runtime_error ("cannot select an unnamed object");
		if (!first) xml += token (104); // OR
		first = false;
		xml += object ("leNameTypeTarget") + equals;
		xml += "<obj class=\"UStringValue\" name=\"Value1\" ID=\"" + std::to_string (++id) +
		       "\"><string name=\"String\" wide=\"true\" value=\"" + xmlAttribute (name) + "\"/></obj></obj>";
	}
	xml += token (102);
	xml += "</list>";
	if (!color.empty ())
	{
		xml += "<list name=\"Actions\" type=\"obj\">";
		xml += object ("leActionTargetColor");
		xml += "<int name=\"Function\" value=\"312\"/><int name=\"Type\" value=\"4014\"/>";
		xml += "<obj class=\"UStringValue\" name=\"Value1\" ID=\"" + std::to_string (++id) +
		       "\"><string name=\"String\" wide=\"true\" value=\"" + xmlAttribute (color) + "\"/></obj>";
		xml += "<obj class=\"LeUIntValue\" name=\"Value2\" ID=\"" + std::to_string (++id) +
		       "\"><int name=\"Min\" value=\"0\"/><int name=\"Max\" value=\"127\"/><int name=\"Value\" value=\"0\"/></obj></obj></list>";
	}
	xml += "<member name=\"processType\"><int name=\"Value\" value=\"";
	xml += color.empty () ? "6" : "1";
	return xml + "\"/></member><member name=\"Context\"><int name=\"Value\" value=\"1\"/></member>"
	             "<int name=\"VersionMagic12\" value=\"4608\"/></member></Project_Logical_EditorPreset>";
}
} // namespace CubaseMcp::Workflows
