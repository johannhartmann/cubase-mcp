// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "events.h"
#include "host_bridge.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>

using json = nlohmann::json;

namespace CubaseMcp::Events {

static constexpr size_t kKeep = 2000;

static std::mutex gMutex;
static std::condition_variable gCv;
static std::deque<Event> gEvents;
static uint64_t gSeq = 0;
static std::map<std::string, uint64_t> gSeen; // client -> last seq it was told about
static std::atomic<long long> gLastInterest {0};
static std::atomic<int> gListeners {0};
static std::function<void ()> gBefore, gAfter;

static long long nowMs ()
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ();
}

/** process start: cursors from an earlier run of Cubase are recognized as such */
static const std::string& epoch ()
{
	static const std::string e = [] {
		char b[24];
		snprintf (b, sizeof (b), "%llx", (unsigned long long)nowMs ());
		return std::string (b);
	}();
	return e;
}

static std::string isoTime (long long ms)
{
	time_t t = (time_t)(ms / 1000);
	tm g {};
#ifdef _WIN32
	gmtime_s (&g, &t);
#else
	gmtime_r (&t, &g);
#endif
	char b[40];
	snprintf (b, sizeof (b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec,
	          (int)(ms % 1000));
	return b;
}

static std::string cursorFor (uint64_t seq) { return epoch () + "-" + std::to_string (seq); }

/** seq the cursor points after; false: not from this run (or unreadable) */
static bool parseCursor (const std::string& c, uint64_t& seq)
{
	auto dash = c.rfind ('-');
	if (dash == std::string::npos || c.substr (0, dash) != epoch ())
		return false;
	try
	{
		seq = std::stoull (c.substr (dash + 1));
	}
	catch (...)
	{
		return false;
	}
	return seq <= gSeq;
}

void emit (const std::string& name, json data, const std::string& origin, const std::string& instance)
{
	{
		std::lock_guard<std::mutex> l (gMutex);
		Event e;
		e.seq = ++gSeq;
		e.name = name;
		e.ms = nowMs ();
		e.time = isoTime (e.ms);
		e.origin = origin;
		e.instance = instance.empty () ? origin : instance;
		e.data = std::move (data);
		gEvents.push_back (std::move (e));
		while (gEvents.size () > kKeep)
			gEvents.pop_front ();
	}
	gCv.notify_all ();
}

json occurrence (const Event& e)
{
	return {{"eventId", "evt_" + epoch () + "_" + std::to_string (e.seq)}, {"name", e.name}, {"timestamp", e.time}, {"data", e.data}};
}

//------------------------------------------------------------------------
// Event types
//------------------------------------------------------------------------
static json withOwn (json props)
{
	props["include_own"] = {{"type", "boolean"},
	                        {"default", false},
	                        {"description", "Also events caused by your own calls (you already have their results)"}};
	return {{"type", "object"}, {"properties", props}, {"additionalProperties", false}};
}

static const json& types ()
{
	static const json t = [] {
		json projectRef = {{"type", "object"},
		                   {"properties", {{"id", {{"type", "string"}}}, {"name", {{"type", "string"}}}, {"tracks", {{"type", "integer"}}}}}};
		json summary = {{"type", "string"}, {"description", "One line for people and models"}};
		json trackChange = {{"type", "object"},
		                    {"properties",
		                     {{"id", {{"type", "string"}}},
		                      {"name", {{"type", "string"}}},
		                      {"change", {{"enum", {"changed", "added", "removed", "renamed"}}}},
		                      {"was", {{"type", "string"}, {"description", "Old name (renamed)"}}}}}};
		json channelChange = {{"type", "object"},
		                      {"properties",
		                       {{"id", {{"type", "string"}}},
		                        {"track", {{"type", "string"}}},
		                        {"changes", {{"type", "object"}, {"description", "volume_db, pan, mute, solo: {from, to}; inserts, sends: [{slot, what, from, to}] (what: added, removed or the field); eq: [{band, what, from, to}]; strip: [{slot, module, what, name, from, to}] (what: added, removed, module, bypass or param)"}}}}}};
		return json::array ({
		    {{"name", "project.edited"},
		     {"title", "Project edited"},
		     {"description", "The open project changed: by the user in Cubase (by: user; an edit in Cubase's undo history: "
		                     "tracks, parts, notes, markers, tempo) or by another MCP client (by: client, with its tool and change set). "
		                     "When a baseline is incomplete, a root notification has by: unknown rather than a guessed author. "
		                     "may_conflict_with lists change sets that touched the same tracks (revert_changes keeps the user's edits)."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn ({{"by", {{"enum", {"user", "client", "unknown", "any"}}, {"default", "any"}, {"description", "Filter proven user edits, MCP client edits, unknown-source notifications, or all"}}}})},
		     {"payloadSchema",
		      {{"type", "object"},
		       {"properties",
		        {{"by", {{"enum", {"user", "client", "unknown"}}}},
                 {"observation_gap", {{"type", "boolean"}}},
                 {"attribution", {{"enum", {"unknown"}}}},
		         {"client", {{"type", "string"}}},
		         {"tool", {{"type", "string"}}},
		         {"change_set", {{"type", "string"}}},
		         {"project", projectRef},
		         {"tracks", {{"type", "array"}, {"items", trackChange}}},
		         {"markers_changed", {{"type", "boolean"}}},
		         {"tempo_changed", {{"type", "boolean"}}},
		         {"may_conflict_with", {{"type", "array"}, {"items", {{"type", "string"}}}}},
		         {"summary", summary}}},
		       {"required", {"by", "summary"}}}}},
		    {{"name", "project.opened"},
		     {"title", "Project opened"},
		     {"description", "Another project became the active one in Cubase (opened, created or switched to). Ids from before do not apply to it."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema", {{"type", "object"}, {"properties", {{"project", projectRef}, {"summary", summary}}}, {"required", {"project", "summary"}}}}},
		    {{"name", "project.closed"},
		     {"title", "Project closed"},
		     {"description", "The active project was closed or another one became active."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema", {{"type", "object"}, {"properties", {{"project", projectRef}, {"summary", summary}}}, {"required", {"project", "summary"}}}}},
		    {{"name", "selection.changed"},
		     {"title", "Selection changed"},
		     {"description", "The user selected other parts or notes in Cubase (\"this\", \"these notes\"). Reported once the selection "
		                     "has stayed the same for about a second, while somebody listens (a stream, a wait or a recent poll)."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema",
		      {{"type", "object"},
		       {"properties",
		        {{"empty", {{"type", "boolean"}}},
		         {"parts", {{"type", "array"}, {"items", {{"type", "object"}}}}},
		         {"note_count", {{"type", "integer"}}},
		         {"summary", summary}}},
		       {"required", {"empty", "summary"}}}}},
		    {{"name", "mixer.changed"},
		     {"title", "Mixer changed by the user"},
		     {"description", "The user changed a channel in Cubase by hand: fader, pan, mute or solo; an insert effect loaded, "
		                     "removed, replaced or bypassed; a send added, removed, rerouted, its level, on/off or pre/post; the channel EQ "
		                     "(band on/off, type, frequency, gain, Q, bypass); a channel strip module (gate, compressor, tools, saturation, limiter) "
		                     "loaded, removed, replaced, bypassed or one of its parameters changed. None of this is in Cubase's undo history, so project.edited "
		                     "does not report it. Parameters inside an insert effect's own window are not compared. Checked every second while somebody listens, every five "
		                     "seconds otherwise; reported once the value stopped moving. may_conflict_with lists change sets that set the "
		                     "same channels."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema",
		      {{"type", "object"},
		       {"properties",
		        {{"by", {{"enum", {"user"}}}},
		         {"project", projectRef},
		         {"channels", {{"type", "array"}, {"items", channelChange}}},
		         {"may_conflict_with", {{"type", "array"}, {"items", {{"type", "string"}}}}},
		         {"summary", summary}}},
		       {"required", {"by", "channels", "summary"}}}}},
		    {{"name", "transport.started"},
		     {"title", "Playback started"},
		     {"description", "Cubase's transport started (play or record), by the user or by a client's transport call."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema", {{"type", "object"}, {"properties", {{"by", {{"enum", {"user", "client"}}}}, {"client", {{"type", "string"}}}, {"summary", summary}}}, {"required", {"by", "summary"}}}}},
		    {{"name", "transport.stopped"},
		     {"title", "Playback stopped"},
		     {"description", "Cubase's transport stopped, by the user or by a client's transport call. After a take, get_notes or "
		                     "project_overview shows what was recorded (project.edited reports the new part)."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema", {{"type", "object"}, {"properties", {{"by", {{"enum", {"user", "client"}}}}, {"client", {{"type", "string"}}}, {"summary", summary}}}, {"required", {"by", "summary"}}}}},
		    {{"name", "render.finished"},
		     {"title", "Render finished"},
		     {"description", "A render by an MCP client is done (export_mix and the tools that render): the file and the range."},
		     {"delivery", {"poll", "push"}},
		     {"inputSchema", withOwn (json::object ())},
		     {"payloadSchema",
		      {{"type", "object"},
		       {"properties",
		        {{"client", {{"type", "string"}}},
		         {"tool", {{"type", "string"}}},
		         {"file", {{"type", "string"}}},
		         {"files", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Every file, when the call rendered several (compare_tracks)"}}},
		         {"from", {{"type", "string"}}},
		         {"to", {{"type", "string"}}},
		         {"summary", summary}}},
		       {"required", {"tool", "summary"}}}}},
		});
	}();
	return t;
}

json descriptors () { return types (); }

bool known (const std::string& name)
{
	for (auto& t : types ())
		if (t["name"] == name)
			return true;
	return false;
}

std::string checkArguments (const std::string& name, const json& args)
{
	if (!args.is_null () && !args.is_object ())
		return "arguments must be an object";
	if (args.is_null ())
		return "";
	for (auto& [k, v] : args.items ())
	{
		if (k == "include_own")
		{
			if (!v.is_boolean ())
				return "include_own must be a boolean";
		}
		else if (k == "by" && name == "project.edited")
		{
			if (!v.is_string () || (v != "user" && v != "client" && v != "unknown" && v != "any"))
				return "by must be user, client, unknown or any";
		}
		else
			return "unknown argument '" + k + "' for " + name;
	}
	return "";
}

bool matches (const Event& e, const std::string& name, const json& args, const std::string& client)
{
	if (!name.empty () && e.name != name)
		return false;
	bool own = args.is_object () ? args.value ("include_own", false) : false;
	if (!own && !client.empty () && e.instance == client)
		return false;
	if (e.name == "project.edited" && args.is_object ())
	{
		std::string by = args.value ("by", "any");
        if (!originMatches (e.origin, by)) return false;
	}
	return true;
}

//------------------------------------------------------------------------
// Reading
//------------------------------------------------------------------------
std::string cursorAfter (const Event& e) { return cursorFor (e.seq); }

std::string cursorNow ()
{
	std::lock_guard<std::mutex> l (gMutex);
	return cursorFor (gSeq);
}

static Batch readLocked (const std::string& cursor, const std::function<bool (const Event&)>& filter, size_t max, long long maxAgeMs)
{
	Batch b;
	uint64_t after = gSeq;
	if (!cursor.empty ())
	{
		if (!parseCursor (cursor, after))
		{ // from an earlier run of Cubase (that journal is gone): from the oldest event kept, as documented
			b.truncated = true;
			after = 0;
		}
		else if (!gEvents.empty () && after + 1 < gEvents.front ().seq)
			b.truncated = true; // older than what the journal keeps
	}
	long long minMs = maxAgeMs > 0 && !cursor.empty () ? nowMs () - maxAgeMs : 0;
	// where this batch starts: the client's position, or after a gap the oldest event still kept (so resuming there
	// is not reported as truncated a second time)
	b.start = cursorFor (b.truncated ? (gEvents.empty () ? gSeq : gEvents.front ().seq - 1) : after);
	uint64_t last = after;
	for (auto& e : gEvents)
	{
		if (e.seq <= after)
			continue;
		if (b.events.size () >= max)
		{
			b.hasMore = true;
			break;
		}
		last = e.seq;
		if (e.ms < minMs || (filter && !filter (e)))
			continue;
		b.events.push_back (e);
	}
	if (!b.hasMore)
		last = std::max (last, gSeq);
	b.cursor = cursorFor (last);
	return b;
}

Batch read (const std::string& cursor, const std::function<bool (const Event&)>& filter, size_t max, long long maxAgeMs)
{
	std::lock_guard<std::mutex> l (gMutex);
	return readLocked (cursor, filter, max, maxAgeMs);
}

Batch latest (const std::function<bool (const Event&)>& filter, size_t max)
{
	std::lock_guard<std::mutex> l (gMutex);
	Batch b;
	for (auto it = gEvents.rbegin (); it != gEvents.rend () && b.events.size () < max; ++it)
		if (!filter || filter (*it))
			b.events.insert (b.events.begin (), *it);
	b.cursor = cursorFor (gSeq);
	return b;
}

bool wait (const std::string& cursor, int timeoutMs, const std::function<bool (const Event&)>& filter, const std::function<bool ()>& stop)
{
	auto until = std::chrono::steady_clock::now () + std::chrono::milliseconds (timeoutMs);
	std::unique_lock<std::mutex> l (gMutex);
	const std::string from = cursor.empty () ? cursorFor (gSeq) : cursor;
	while (true)
	{
		if (!readLocked (from, filter, 1, 0).events.empty ())
			return true;
		if (std::chrono::steady_clock::now () >= until)
			return false;
		if (stop)
		{ // stop() may write to a socket (progress): never with the journal locked, emit() would wait for it
			l.unlock ();
			bool s = stop ();
			l.lock ();
			if (s)
				return false;
		}
		gCv.wait_for (l, std::chrono::milliseconds (200)); // short slices: stop() is checked without a notification
	}
}

std::vector<Event> unseenBy (const std::string& client, size_t max, size_t* total)
{
	std::lock_guard<std::mutex> l (gMutex);
	std::vector<Event> out;
	size_t n = 0;
	auto it = gSeen.find (client);
	if (it != gSeen.end ())
	{ // the newest ones (the user's latest edits matter most), and of the selections only the current one
		bool selection = false;
		for (auto e = gEvents.rbegin (); e != gEvents.rend () && e->seq > it->second; ++e)
		{
			if (e->instance == client)
				continue;
			if (e->name == "selection.changed")
			{
				if (selection)
					continue; // superseded
				selection = true;
			}
			++n;
			if (out.size () < max)
				out.push_back (*e);
		}
		std::reverse (out.begin (), out.end ());
	}
	gSeen[client] = gSeq;
	if (gSeen.size () > 256) // client names come from the clients: keep the map bounded (forget the longest silent)
	{
		auto oldest = gSeen.begin ();
		for (auto i = gSeen.begin (); i != gSeen.end (); ++i)
			if (i->second < oldest->second)
				oldest = i;
		gSeen.erase (oldest);
	}
	if (total)
		*total = n;
	return out;
}

//------------------------------------------------------------------------
void touch () { gLastInterest = nowMs (); }
bool interested () { return gListeners > 0 || nowMs () - gLastInterest < 60000; }
ListenScope::ListenScope () { ++gListeners; }
ListenScope::~ListenScope ()
{
	--gListeners;
	touch ();
}

// set and cleared on the main thread while connection threads call them: copied under a lock, called outside it
static std::mutex gHookMutex;
void setHooks (std::function<void ()> before, std::function<void ()> after)
{
	std::lock_guard<std::mutex> l (gHookMutex);
	gBefore = std::move (before);
	gAfter = std::move (after);
}
static void callHook (std::function<void ()> fn, const char* which)
{
	if (!fn)
		return;
	try
	{
		fn ();
	}
	catch (const std::exception& e)
	{
		log ("events: %s hook failed: %s", which, e.what ());
	}
	catch (...)
	{
		log ("events: %s hook failed", which);
	}
}
void beforeClientChange ()
{
	std::function<void ()> f;
	{
		std::lock_guard<std::mutex> l (gHookMutex);
		f = gBefore;
	}
	callHook (std::move (f), "before-change");
}
void afterClientChange ()
{
	std::function<void ()> f;
	{
		std::lock_guard<std::mutex> l (gHookMutex);
		f = gAfter;
	}
	callHook (std::move (f), "after-change");
}

} // namespace CubaseMcp::Events
