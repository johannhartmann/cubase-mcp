// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// MCP tools of cubase-mcp: definitions (name, schema, annotations) and handlers.
#pragma once

#include "nlohmann/json.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <vector>
#include <string>

namespace CubaseMcp::Tools {

/** Tool definitions for tools/list. Debug tools need debug mode; sing_melody needs an installed Omnivocal binary. */
nlohmann::json list ();

struct Result
{
	bool known = true;          // false: no such tool (JSON-RPC error -32602)
	bool isError = false;       // tool ran but failed (result with isError: true)
	nlohmann::json structured;  // structuredContent (object) on success
	std::string text;           // text content
	/** further content blocks: {"type": "image"|"audio", "data": base64, "mimeType"}; only on explicit request
	 *  (preview_audio media: true), never in events, history or diagnostics */
	std::vector<nlohmann::json> media;
	/** result_mode "content_only" (issue #73): the transport sends the text and the media blocks and no
	 *  structuredContent, for clients that read only one of the two; the text then carries everything (compact) */
	bool contentOnly = false;
};

/** What the transport offers a running tool call: progress reports and a cancel flag. */
struct CallContext
{
	/** progress (increasing), total (0 = unknown), message; may be called from another thread. Empty: not wanted. */
	std::function<void (double, double, const std::string&)> progress;
	std::atomic<bool> cancelled {false};
};

/** ctx may be null. A cancelled call returns isError with "cancelled" (renders stop as soon as Cubase allows). */
Result call (const std::string& name, const nlohmann::json& args, CallContext* ctx = nullptr);

/** Names the client of the calls on this thread (for change sets and the activity history). 'connection' tells two
 *  running instances of the same client apart (two stdio bridges both calling themselves "AppC 1": each has its
 *  own User-Agent with its process id); it owns open change sets, events and request ids (issue #33). */
void setClient (const std::string& name, const std::string& connection = "");
/** The key this thread's request carried (header X-Cubase-MCP-Key): proves a client's name in access.json. */
void setClientKey (const std::string& key);
/** The client named for this thread (its display name). */
std::string client ();
/** The connection of this thread's client: the key for open change sets, own events and request ids. */
std::string clientKey ();

/** Held by every call that changes the project (the Cubase watcher takes it to tell the user's edits from the
 *  clients'). */
std::timed_mutex& changeMutex ();
/** ProjectApi::digest of the open project with the project's time map. */
nlohmann::json digestNow ();
/** Change sets (ids) of the project whose calls named one of these tracks. */
nlohmann::json mayConflict (const std::vector<std::string>& trackIds, const std::vector<std::string>& trackNames, const std::string& project);
/** ProjectApi::getSelection with the project's time map. */
nlohmann::json selectionNow (int maxNotes);
/** A render runs, or ended less than graceMs ago (it may switch solo buttons and run the engine). */
bool rendering (int graceMs);
/** The client whose transport call ended less than withinMs ago, or "" (key: its connection). */
/** The client whose transport call came within withinMs, or after sinceMs (steadyMs: the watcher's previous read of
 *  the state, so a change it notices late is still that call's), or "" (the user's). */
/** How much later than the client's call the transport may start: the count-in of a recording it started, else 0. */
int transportLeadMs ();
/** the transport event that followed a client's call was reported as that client's: the call is used up */
void transportAttributed ();
std::string transportClient (int withinMs, std::string* key = nullptr, long long sinceMs = -1);
long long steadyMs ();
/** Whether the user paused Cubase MCP (access.json). */
bool paused ();
/** Whether this client may do nothing (the user paused Cubase MCP, or set this client to "paused"). */
bool pausedFor (const std::string& client);

/** Server instructions returned by initialize. */
const char* instructions ();

/** Debug tools (debug_inspect, raw_request) are enabled by env CUBASE_MCP_DEBUG=1 or the file
    ~/Library/Application Support/cubase-mcp/debug. */
bool debugEnabled ();

} // namespace CubaseMcp::Tools
