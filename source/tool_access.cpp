// SPDX-License-Identifier: Apache-2.0
#include "text_case.h"
#include "background_read.h"
#include "tool_access.h"
#include "tools.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sys/stat.h>
#ifdef _WIN32
#include "windows_files.h"
#endif
namespace CubaseMcp::Tools {
using json = nlohmann::json;
static thread_local std::string tClientKey;
void setClientKey (const std::string& key) { tClientKey = key; }
enum class Access { Paused, Observe, Assist, Full };

static const char* accessName (Access a)
{
	switch (a)
	{
		case Access::Paused: return "paused";
		case Access::Observe: return "observe";
		case Access::Assist: return "assist";
		default: return "full";
	}
}

struct AccessConfig
{
	bool paused = false;
	Access fallback = Access::Full;
	std::vector<std::pair<std::string, Access>> clients; // lower-case name prefix -> mode
	std::map<std::string, std::string> keys;             // lower-case name prefix -> key proving it
	std::set<std::string> allow;                         // consent in assist: "run_command", "record", "discard", "save"
	std::string source = "default (no access.json)", error;
};

static std::string accessPath ()
{
#ifdef _WIN32
	return (windowsData () / "access.json").u8string ();
#else
	const char* home = getenv ("HOME");
	return std::string (home ? home : "") + "/Library/Application Support/cubase-mcp/access.json";
#endif
}

static std::optional<Access> parseAccess (const std::string& v)
{
	if (v == "paused") return Access::Paused;
	if (v == "observe") return Access::Observe;
	if (v == "assist") return Access::Assist;
	if (v == "full") return Access::Full;
	return std::nullopt;
}

using CubaseMcp::Text::lower;

/** read again when the file changes (mtime), at most every call */
static AccessConfig accessConfig ()
{
	static std::mutex m;
	static AccessConfig cached;
	static struct timespec seen {-1, 0};
	static bool existed = false;
	std::lock_guard<std::mutex> lock (m);
#ifdef _WIN32
	WinFileStat st {};
	std::string path = accessPath ();
	bool exists = winFileStat (path, st);
#else
	struct stat st {};
	std::string path = accessPath ();
	bool exists = stat (path.c_str (), &st) == 0;
#endif
#ifdef __linux__
	const auto& modified = st.st_mtim;
#else
	const auto& modified = st.st_mtimespec;
#endif
	if (exists == existed && (!exists || (modified.tv_sec == seen.tv_sec && modified.tv_nsec == seen.tv_nsec)) && seen.tv_sec != -1)
		return cached;
	existed = exists;
	seen = exists ? modified : timespec {0, 0};
	AccessConfig c;
	if (exists)
	{
		std::ifstream f (std::filesystem::u8path (path));
		json j = json::parse (f, nullptr, false);
		c.source = path;
		if (j.is_discarded () || !j.is_object ())
		{ // a broken file must not open everything: observe until it is fixed
			c.fallback = Access::Observe;
			c.error = "access.json is not valid JSON: every client may only read until it is fixed";
			// The file can be briefly unreadable right after it was replaced. Read again on the next call, not only after a new edit.
			seen = {-1, 0};
		}
		else
		{
			// a value of the wrong type is a mistake in the file like an unknown mode: observe until it is fixed
			c.paused = j.contains ("paused") && j["paused"].is_boolean () && j["paused"].get<bool> ();
			if (j.contains ("paused") && !j["paused"].is_boolean ())
				c.fallback = Access::Observe, c.error = "\"paused\" must be true or false: observe";
			else if (j.contains ("default") && !j["default"].is_string ())
				c.fallback = Access::Observe, c.error = "\"default\" must be a mode name (paused, observe, assist, full): observe";
			else if (auto d = parseAccess (j.contains ("default") ? j["default"].get<std::string> () : std::string ("full")))
				c.fallback = *d;
			else
				c.fallback = Access::Observe, c.error = "unknown default mode '" + j["default"].get<std::string> () + "' (paused, observe, assist, full): observe";
			if (j.contains ("clients") && !j["clients"].is_object ())
				c.fallback = Access::Observe, c.error = "clients must be an object: observe";
			else if (j.contains ("clients"))
				for (auto& [k, v] : j["clients"].items ())
				{
					auto a = parseAccess (v.is_string () ? v.get<std::string> () : std::string ());
					if (!a || k.empty ()) c.error = "invalid client mode or empty prefix: observe";
					c.clients.push_back ({lower (k), a && !k.empty () ? *a : Access::Observe});
				}
			// longest prefix first
			std::sort (c.clients.begin (), c.clients.end (), [] (auto& x, auto& y) { return x.first.size () > y.first.size (); });
			if (j.contains ("keys") && j["keys"].is_object ())
				for (auto& [k, v] : j["keys"].items ())
					if (v.is_string () && v.get<std::string> ().size () >= 16) // a short key could be guessed
						c.keys[lower (k)] = v.get<std::string> ();
			if (j.contains ("allow") && !j["allow"].is_array ())
				c.fallback = Access::Observe, c.error = "allow must be an array: observe";
			else
				for (auto& a : j.value ("allow", json::array ()))
					if (a.is_string ())
						c.allow.insert (a.get<std::string> ());
					else
					{
						c.error = "invalid allow entry: observe";
						c.allow.clear ();
						c.fallback = Access::Observe;
						break;
					}
		}
	}
	if (const char* e = getenv ("CUBASE_MCP_ACCESS")) // headless setups and tests: overrides the default mode
		if (auto a = parseAccess (e))
			c.fallback = *a, c.source += " + CUBASE_MCP_ACCESS";
	cached = c;
	return cached;
}

/** compares in constant time: how long a wrong key took tells nothing about the right one */
static bool sameKey (const std::string& a, const std::string& b)
{
	unsigned char diff = a.size () != b.size ();
	for (size_t i = 0; i < a.size (); ++i)
		diff |= (unsigned char)(a[i] ^ (i < b.size () ? b[i] : 0));
	return diff == 0;
}

/** 'unproven' (if given): the name has a mode above the default in the file, but the request lacks its key */
static Access accessFor (const AccessConfig& c, const std::string& client, const std::string& key, std::string* unproven = nullptr)
{
	if (c.paused)
		return Access::Paused;
	std::string l = lower (client);
	for (auto& [k, a] : c.clients)
		if (l.rfind (k, 0) == 0)
		{
			if (a <= c.fallback) // lowering needs no proof: a client that renames itself only gets the default
				return a;
			auto it = c.keys.find (k);
			if (it != c.keys.end () && !key.empty () && sameKey (key, it->second))
				return a;
			if (unproven)
				*unproven = "access.json gives '" + k + "' the mode " + accessName (a) + ", but a mode above the default (" +
				            accessName (c.fallback) + ") counts only with that client's key (header X-Cubase-MCP-Key, " +
				            "or CUBASE_MCP_KEY for the stdio bridge; docs/permissions.md)" +
				            (it == c.keys.end () ? ": the file has no key for it yet" : "");
			return c.fallback;
		}
	return c.fallback;
}

bool globallyPaused () { return accessConfig ().paused; }
bool backgroundPaused ()
{
	const auto c = accessConfig ();
	return BackgroundRead::paused (c.paused, c.fallback == Access::Paused);
}
bool clientPaused () { return accessFor (accessConfig (), client (), tClientKey) == Access::Paused; }

RenderPauseCheck::RenderPauseCheck () : name (client ()), key (tClientKey) {}
void RenderPauseCheck::poll (CallContext& call) const
{
	if (!call.cancelled && accessFor (accessConfig (), name, key) == Access::Paused)
	{
		call.accessStopped = true;
		call.cancelled = true;
	}
}

json accessJson ()
{
	auto c = accessConfig ();
	std::string unproven;
	Access mode = accessFor (c, Tools::client (), tClientKey, &unproven);
	json j = {{"client", Tools::client ()}, {"mode", accessName (mode)}, {"paused", c.paused}, {"set_in", c.source},
	          {"modes", {{"paused", "nothing but cubase_status and diagnostics"},
	                     {"observe", "read and listen (renders, analysis); no changes"},
	                     {"assist", "editing with undo or restore support; arbitrary Cubase commands, recording, "
	                                "throwing settings away (discard) and saving over the project's file (save) only with the user's consent in 'allow'"},
	                     {"full", "everything"}}}};
	if (!c.allow.empty ())
		j["allow"] = c.allow;
	if (!c.error.empty ())
		j["error"] = c.error;
	if (!unproven.empty ())
		j["unproven"] = unproven;
	return j;
}

/** empty: allowed; otherwise why not */
std::string accessRefusal (const std::string& name, bool debug, const CallEffects& effects, std::string& saveRefusal)
{
	saveRefusal.clear ();
	if (effects.diagnostic)
		return "";
	auto c = accessConfig ();
	std::string unproven;
	Access mode = accessFor (c, Tools::client (), tClientKey, &unproven);
	std::string who = "the access mode '" + std::string (accessName (mode)) + "' the user set for this client (" + Tools::client () + ")";
	std::string fix = " Nothing was changed. The user decides this in MCP for Cubase editor > Permissions." + (unproven.empty () ? "" : " Note: " + unproven + ".");
	if (mode == Access::Paused)
		return std::string ("MCP for Cubase is paused") + (c.paused ? " by the user" : " for this client (" + Tools::client () + ")") + "." + fix;
	bool reads = !effects.changesProject;
	if (debug && mode != Access::Full) // arbitrary calls into Cubase: as much as any change, and more
		return "Refused by " + who + ": the debug tools need the mode full." + fix;
	if (mode == Access::Observe && !reads)
		return "Refused by " + who + ": " + name + " changes the project; this client may only read and listen." + fix;
	// files written where the client says (not MCP for Cubase's own caches): the user's files, so not for observe

	if (mode == Access::Observe && effects.writesFiles)
		return "Refused by " + who + ": " + name + " writes files into a folder of yours; this client may only read and listen." + fix;
	if (mode == Access::Assist)
	{
        if (effects.saveOver && !c.allow.count ("save"))
			saveRefusal = "Refused by " + who + ": 'path' names the project's own file, and saving over it needs the user's consent (add \"save\" "
			                   "to \"allow\", or mode full). The user decides this in MCP for Cubase editor > Permissions.";
		for (const auto& need : effects.consent)
			if (!c.allow.count (need))
				return "Refused by " + who + ": '" + need + "' needs the user's consent (add \"" + need + "\" to \"allow\", or mode full)." + fix;
	}
	return "";
}

}
