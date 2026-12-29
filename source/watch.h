// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Cubase watcher: turns what happens in Cubase into events (see watch.cpp, events.h).
#pragma once
#include "nlohmann/json.hpp"
#include <functional>
#include <mutex>
#include <string>

namespace CubaseMcp::Watch {

// Classify at receipt. A sleeping watcher may consume several windows together.
inline bool externalEdit (long long received, long long clientUntil, bool rendering, bool clientActive = false)
{
    return !clientActive && received >= clientUntil && !rendering;
}

// Host processing toggles during native export and instrument loading.
// A generation change invalidates cursors, but a registered root observer
// continues to receive edit notifications even with processing stopped.
inline bool lostObservation (bool changedGeneration, bool observed)
{
    return changedGeneration && !observed;
}

// Keep idle polling cheap. Resume an incomplete snapshot on the next short interval.
inline int pollDelayMs (bool scanning) { return scanning ? 12 : 50; }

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
/** Before a tool changes the project: makes sure its change notifications are received, also when nobody listens to
 *  events. Without them an edit by hand after that change would go unseen, and an undo would take it back. */
void observeProject ();
/** With an event listener already held: wait for the bounded background scan to finish
 *  and the last client notification grace period to end. Returns the change lock so
 *  another tool cannot invalidate that baseline while the caller arms its review.
 *  Worker thread only; cancellation, inactive hosts and timeout throw. */
std::unique_lock<std::timed_mutex> lockObservedProject (const std::string& project, const std::function<void ()>& checkCancelled);
/** How many times the project's undo history changed without a tool changing it (a hand edit, an undo in Cubase),
    counted from Cubase's change notifications, also when the content ends up as it was (an edit and its undo).
    withPending: also a notification not yet taken by the watcher (read right before deciding on an undo). */
unsigned long long handEdits (bool withPending);
/** Waits (at most a second, never on the main thread) until Cubase's late notifications for the last tool change
 *  have come, so a count taken now does not later grow by them and read as a hand edit. */
void settleClientChange ();

} // namespace CubaseMcp::Watch
