// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Cubase watcher: turns what happens in Cubase into events (see watch.cpp, events.h).
#pragma once
#include "nlohmann/json.hpp"

namespace CubaseMcp::Watch {

/** Starts the watcher thread (once the host context is registered). */
void start ();
/** Main-thread host activation; queued reads recheck this before touching Cubase. */
void setEnabled (bool enabled);
/** Invalidates UI-owned read cursors on notifications, edits and activation changes. */
unsigned long long revision ();
/** Lock-free counters: does not wake the host UI. */
nlohmann::json status ();
/** Stops it and removes the change notification of the open project. */
void stop ();
/** How many times the project's undo history changed without a tool changing it (a hand edit, an undo in Cubase),
    counted from Cubase's change notifications, also when the content ends up as it was (an edit and its undo).
    withPending: also a notification not yet taken by the watcher (read right before deciding on an undo). */
unsigned long long handEdits (bool withPending);
/** Waits (at most a second, never on the main thread) until Cubase's late notifications for the last tool change
 *  have come, so a count taken now does not later grow by them and read as a hand edit. */
void settleClientChange ();

} // namespace CubaseMcp::Watch
