// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Main-thread access while Cubase runs a modal loop (an audio export), and the export's progress dialog.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace CubaseMcp::MacUI {

/** Runs fn on the main thread from a run loop timer in the common modes, which also fire while Cubase's export
 *  pumps its progress dialog (the main dispatch queue does not run then). Waits up to timeoutMs; false if fn did
 *  not run in time (it is then never run). */
bool runOnMainAnyMode (const std::function<void ()>& fn, int timeoutMs);

/** Numbers of the visible windows of the application (main thread only). Empty without AppKit. */
std::vector<long> visibleWindows ();

/** Presses the button of the dialog that opened since 'before' was taken, if exactly one new visible window has
 *  exactly one button in its accessibility tree: Cubase's export progress dialog and its cancel button. The
 *  button's title is not looked at, so it works in every language. Main thread only. Returns true if pressed. */
bool pressSoleButtonOfNewWindow (const std::vector<long>& before);

/** Answers the question that opened since 'before' was taken, if it is exactly one new visible window: confirm is its
 *  default button, otherwise its cancel. Only for a question that a host call of our own asks (see OwnQuestion).
 *  Main thread only. Returns true if an answer was sent. Windows only so far: false on macOS. */
bool answerNewWindow (const std::vector<long>& before, bool confirm);

/** A window of the application, front to back (main thread only). */
struct Window
{
	long number = 0;
	std::string title, cls;
	bool key = false, main = false, visible = false;
	double width = 0, height = 0;
};
std::vector<Window> windows ();

/** Makes a window of the application key and brings it to the front of the application's windows, also while
 *  Cubase is not the active application (it stays in the background). Main thread. */
bool makeKey (long number);

/** The project window of the project with this name: of Cubase's visible document windows whose title ends with
 *  " - <name>" (so "Song" does not match "Song Alt"), the one created first (the project window opens before the
 *  Pool, editors and the mixer of the project; window numbers grow). No language-dependent words are compared.
 *  0 if none, or if it is ambiguous (two open projects of that name): then 'why' says so. Main thread. */
long projectWindow (const std::string& projectName, std::string* why = nullptr);

/** The window Cubase's commands act in: the key window, or, while Cubase is not the active application (no window
 *  is key then), the window makeKey last made key in the background; 0 if not known (main thread). */
long focusWindowNumber ();

/** While Cubase is not the active application, gives Cubase's focus to its front window (that would be key if Cubase
 *  were active: an editor it just opened) and returns its number; while active, the key window's. Main thread. */
long focusFrontWindow ();
std::string focusWindowTitle ();

/** Title of the key window, or "" (main thread). */
std::string keyWindowTitle ();

/** Number of the key window, or 0 (main thread). */
long keyWindowNumber ();

/** Titles of the application menu (among the first two menus of the menu bar) and of its items, e.g. "Cubase Pro beenden".
 *  Main thread. Empty without AppKit or before Cubase has built its menu bar. */
std::vector<std::string> appMenuTitles ();

} // namespace CubaseMcp::MacUI
