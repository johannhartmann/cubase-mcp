// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Which window is a project's project window: pure logic, no Cocoa (tested in tests/unit_test.cpp).
#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace CubaseMcp::WindowChoice {

struct Candidate
{
	long number = 0;
	std::string title;
	bool document = false;
	bool visible = false;
};

struct ModalWindow
{
	long number;
	bool enabled, active;
};

/** Cubase can show a question before activating it, and its custom dialogs have no
 *  native owner. Wait for one new enabled active window and disabled pre-call windows.
 *  Sending answers before activation can exhaust OwnQuestion's retries unheard. */
inline long newModalWindow (const std::vector<ModalWindow>& windows, const std::vector<long>& before)
{
	const ModalWindow* dialog = nullptr;
	bool disabled = false;
	for (const auto& w : windows)
	{
		if (std::find (before.begin (), before.end (), w.number) != before.end ())
		{
			if (w.enabled) return 0;
			disabled = true;
		}
		else
		{
			if (dialog) return 0;
			dialog = &w;
		}
	}
	return disabled && dialog && dialog->enabled && dialog->active ? dialog->number : 0;
}

/** Of the visible document windows whose title is the project name or "Cubase... - <name>" ("Song" does not match
 *  "Song Alt"; the Pool and the MixConsole are never taken), the one created first (the project window opens before the Pool, editors and the mixer; window
 *  numbers grow). Language independent: only the name and the " - " separator are compared. 0 if none, or if two
 *  windows look alike (same text before the name: two open projects of that name); 'why' then says so. */
inline long projectWindow (const std::vector<Candidate>& windows, const std::string& projectName, std::string* why = nullptr)
{
	auto say = [&] (const std::string& s) {
		if (why)
			*why = s;
		return 0L;
	};
	if (projectName.empty ())
		return say ("no project is open");
	const std::string suffix = " - " + projectName;
	struct Match { long number; std::string prefix; };
	std::vector<Match> m;
	bool others = false; // windows of the project that are not its project window
	for (auto& w : windows)
	{
		if (!w.visible || !w.document)
			continue;
		if (w.title == projectName)
			m.push_back ({w.number, ""});
		else if (w.title.size () > suffix.size () && w.title.compare (w.title.size () - suffix.size (), suffix.size (), suffix) == 0)
		{ // the project window's title starts with the product name in every language ("Cubase Pro-Projekt - ",
		  // "Cubase Pro Project - "); the Pool ("Pool - ") and the mixer ("MixConsole - ") end the same way
			std::string prefix = w.title.substr (0, w.title.size () - suffix.size ());
			if (prefix.rfind ("Cubase", 0) == 0)
				m.push_back ({w.number, prefix});
			else
				others = true;
		}
	}
	if (m.empty ())
		return say (others ? "the project window of '" + projectName + "' is not shown (only its Pool or MixConsole): open it, or "
		                     "bring the window to act in to the front and use in: 'focused'"
		                   : "the project window of '" + projectName + "' was not found");
	auto first = std::min_element (m.begin (), m.end (), [] (const Match& a, const Match& b) { return a.number < b.number; });
	for (auto& x : m)
		if (x.number != first->number && x.prefix == first->prefix)
			return say ("two open windows look like the project window of '" + projectName +
			            "' (two projects of that name are open?): bring the right one to the front and use in: 'focused'");
	return first->number;
}

} // namespace CubaseMcp::WindowChoice
