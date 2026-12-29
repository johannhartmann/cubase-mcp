// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Event journal: what happened in Cubase that a client did not do itself (the user edited the project, opened
// another one, changed the selection; another client changed something; a render finished). Fed by the Cubase
// watcher (watch.cpp) and by the tools; read by tool results ("since your last call"), get_events /
// wait_for_event and the MCP Events extension (events/list, events/poll, events/stream).
#pragma once

#include "nlohmann/json.hpp"
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace CubaseMcp::Events {

struct Event
{
	uint64_t seq = 0;
	std::string name;     // project.edited, project.opened, project.closed, selection.changed, render.finished
	std::string time;     // ISO 8601 UTC
	long long ms = 0;     // milliseconds since the epoch
	std::string origin;   // "user", "unknown" (observation gap), or the client label that caused it
	std::string instance; // which connection of that client caused it ("" for the user): a client is not told its own
	nlohmann::json data;  // payload; always has "summary"
};

// Unknown source is neither a proven user edit nor a named client's edit.
inline bool originMatches (const std::string& origin, const std::string& filter) {
    if (filter == "any") return true;
    if (filter == "client") return origin != "user" && origin != "unknown";
    return origin == filter;
}

/** Record an event (thread-safe, never blocks for long). 'instance' tells two connections of the same client apart
 *  (issue #33); it defaults to the origin. */
void emit (const std::string& name, nlohmann::json data, const std::string& origin, const std::string& instance = "");

/** The event as the Events extension sends it: eventId, name, timestamp, data. */
nlohmann::json occurrence (const Event& e);

/** Event types (events/list descriptors). */
nlohmann::json descriptors ();
bool known (const std::string& name);
/** Validates subscription arguments; empty = fine, else the reason. */
std::string checkArguments (const std::string& name, const nlohmann::json& args);
/** Whether an event belongs to a subscription (name + arguments) of the given client. */
bool matches (const Event& e, const std::string& name, const nlohmann::json& args, const std::string& client);

struct Batch
{
	std::vector<Event> events;
	std::string cursor;     // position after the last event returned (or now)
	std::string start;      // position before the first event returned: resuming there replays this batch (issue #34)
	bool truncated = false; // events may have been missed (cursor from before a restart or older than the journal)
	bool hasMore = false;
};
/** Events after cursor ("" or null = from now: none) that pass the filter. maxAgeMs > 0 skips older ones. */
Batch read (const std::string& cursor, const std::function<bool (const Event&)>& filter, size_t max, long long maxAgeMs = 0);
/** The newest events (for get_events without a cursor). */
Batch latest (const std::function<bool (const Event&)>& filter, size_t max);
std::string cursorNow ();
/** The position right after this event. */
std::string cursorAfter (const Event& e);
/** Waits up to timeoutMs for an event after cursor that passes the filter (or until stop() is true). */
bool wait (const std::string& cursor, int timeoutMs, const std::function<bool (const Event&)>& filter, const std::function<bool ()>& stop);

/** Events the client has not seen since its last tool call (not caused by itself); moves its position to now.
 *  The first call of a client starts at now. */
std::vector<Event> unseenBy (const std::string& client, size_t max, size_t* total);

/** Somebody listens (an open stream, a wait, a poll in the last minute): the watcher reads the selection then. */
void touch ();
bool interested ();
struct ListenScope
{
	ListenScope ();
	~ListenScope ();
	ListenScope (const ListenScope&) = delete;
	ListenScope& operator= (const ListenScope&) = delete;
};

/** Hooks of the Cubase watcher around changes made by tools (set by watch.cpp; empty in the test host).
 *  before: runs while the tool holds the change lock, before it changes anything (a pending user edit is
 *  recorded first). after: the change is the client's, not the user's. */
void setHooks (std::function<void ()> before, std::function<void ()> after);
void beforeClientChange ();
void afterClientChange ();
struct ClientChange {
    ClientChange () { beforeClientChange (); }
    ~ClientChange () { afterClientChange (); }
    ClientChange (const ClientChange&) = delete;
    ClientChange& operator= (const ClientChange&) = delete;
};

} // namespace CubaseMcp::Events
