// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// MCP server: Streamable HTTP transport on 127.0.0.1, JSON-RPC 2.0 dispatch. Answers are JSON; a tools/call
// with a progress token answers as an SSE stream once it has progress to report (long renders).
// Serves both protocol eras on one endpoint, as the 2026-07-28 revision allows: stateless requests that carry
// their version in _meta (2026-07-28: server/discover, Mcp-Method / Mcp-Name headers, resultType, cache hints),
// and the initialize handshake of 2025-11-25 and earlier.
#include "mcp_server.h"
#include "host_bridge.h"
#include "host_image.h"
#include "compat.h"
#include "tools.h"
#include "events.h"
#include "skills.h"
#include "version.h"

#include "nlohmann/json.hpp"

#include "socket_platform.h"
#include <set>
#include <list>
#ifdef _WIN32
#include "windows_ui.h"
#include <random>
#else
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

using json = nlohmann::json;

namespace CubaseMcp {

// stateless revisions (no initialize, version per request)
static const char* kModernVersions[] = {"2026-07-28"};
// handshake revisions, newest first; the first entry is offered when the client asks for a version we do not know
static const char* kProtocolVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
static constexpr const char* kMetaVersion = "io.modelcontextprotocol/protocolVersion";
static constexpr int kHeaderMismatch = -32020, kUnsupportedVersion = -32022;
// Events extension (SEP-3415)
static constexpr const char* kEventsExt = "io.modelcontextprotocol/events";
static constexpr int kNotFound = -32023, kForbidden = -32024;
static constexpr long long kListTtlMs = 300000; // recheck optional plug-in installations and the debug flag
static constexpr size_t kMaxBody = 16u << 20;
static constexpr size_t kMaxBodiesInFlight = 64u << 20; // all connections together: 64 of them cannot take gigabytes
static std::atomic<size_t> gBodiesInFlight {0};
static constexpr size_t kMaxClientNames = 512;          // names learned at initialize; the oldest go beyond that
static constexpr int kMaxConnections = 64;      // beyond that new connections get 503 (each one is a thread)
static constexpr int kReadSeconds = 30;         // the whole request (headers and body) must arrive within this
// The connections being served: counted, so that the server can stop them before the plug-in is unloaded.
static std::mutex gConnMutex;
static std::set<Socket> gConnFds;
static std::atomic<int> gConnections {0};
static thread_local std::chrono::steady_clock::time_point tReadDeadline;
struct BadRequest : std::runtime_error
{
	using std::runtime_error::runtime_error;
};

static int gPort = kDefaultPort;

//------------------------------------------------------------------------
// The tool call running on this connection thread: progress goes to its response stream, cancellation comes from
// the client closing that stream (2026-07-28) or from notifications/cancelled (earlier revisions).
//------------------------------------------------------------------------
static thread_local Tools::CallContext* tCallCtx = nullptr;

// Who is calling: the clientInfo name of the last initialize from the same User-Agent (the protocol before
// 2026-07-28 has no sessions), or clientInfo in _meta, or the User-Agent itself. Change sets are kept per client.
static std::mutex gClientsMutex;
static std::map<std::string, std::string> gClientNames; // user agent -> "name version"
static thread_local std::string tUserAgent;

static std::string clientLabel (const json& clientInfo)
{
	std::string n = clientInfo.value ("name", "");
	std::string v = clientInfo.value ("version", "");
	return v.empty () ? n : n + " " + v;
}
static std::mutex gCallsMutex;
static std::map<std::string, Tools::CallContext*> gLegacyCalls; // client + JSON-RPC id -> running call (handshake revisions)
/** ids are only unique per client: two clients both use id 3 */
static std::string legacyKey (const json& id) { return Tools::clientKey () + "\n" + id.dump (-1, ' ', false, json::error_handler_t::replace); }

static bool supportedVersion (const std::string& v)
{
	return std::any_of (std::begin (kProtocolVersions), std::end (kProtocolVersions), [&] (const char* s) { return v == s; });
}
static bool modernVersion (const std::string& v)
{
	return std::any_of (std::begin (kModernVersions), std::end (kModernVersions), [&] (const char* s) { return v == s; });
}
static json allVersions ()
{
	json v = json::array ();
	for (auto s : kModernVersions)
		v.push_back (s);
	for (auto s : kProtocolVersions)
		v.push_back (s);
	return v;
}
static json serverInfo () { return {{"name", "cubase-mcp"}, {"title", "MCP for Cubase"}, {"version", CUBASE_MCP_VERSION_STR}}; }

//------------------------------------------------------------------------
// JSON-RPC
//------------------------------------------------------------------------
static json rpcResult (const json& id, json result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move (result)}}; }
static json rpcError (const json& id, int code, const std::string& msg)
{
	return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg}}}};
}

static json rpcErrorData (const json& id, const json& error) { return {{"jsonrpc", "2.0"}, {"id", id}, {"error", error}}; }

/** events/poll and events/stream: name and arguments known and valid, the user has not paused MCP for Cubase */
static bool eventsRequest (const json& params, std::string& name, json& args, json& err)
{
	name = params.value ("name", "");
	args = params.contains ("arguments") && !params["arguments"].is_null () ? params["arguments"] : json::object ();
	if (name.empty () || !Events::known (name))
	{
		err = {{"code", kNotFound}, {"message", "NotFound"}, {"data", {{"kind", "event"}, {"name", name}}}};
		return false;
	}
	if (std::string why = Events::checkArguments (name, args); !why.empty ())
	{
		err = {{"code", -32602}, {"message", "InvalidParams"}, {"data", {{"reason", why}}}};
		return false;
	}
	if (Tools::clientPaused ())
	{
		err = {{"code", kForbidden}, {"message", "Forbidden"},
		       {"data", {{"reason", Tools::globallyPaused () ? "the user paused MCP for Cubase" : "the user paused this client’s access to MCP for Cubase"}}}};
		return false;
	}
	return true;
}

/** A tools/call result: the text first (every client reads it), then media blocks (image, audio) a tool attached
 *  because the client asked for them (preview_audio with media: true), then the structured content. */
static thread_local std::string tProtocol; // the protocol version of the request being answered (empty: not known)
static std::map<std::string, std::string> gClientProtocol; // user agent (+ session) -> version agreed at initialize

static json toolResult (const Tools::Result& r)
{
	json content = json::array ({{{"type", "text"}, {"text", r.text}}});
	// audio content blocks came with protocol 2025-03-26: an older client gets the text, and is told why no audio
	const bool audioKnown = tProtocol != "2024-11-05";
	if (!r.isError)
		for (auto& m : r.media)
			if (audioKnown || m.value ("type", "") != "audio")
				content.push_back (m);
			else
				content.push_back ({{"type", "text"},
				                    {"text", "(The audio clip is left out: protocol 2024-11-05 has no audio content. The excerpt is of the render " +
				                                 r.structured.value ("file", std::string ("named above")) +
				                                 (r.structured.value ("media", json::object ()).contains ("file")
				                                      ? ", saved as " + r.structured["media"]["file"].get<std::string> ()
				                                      : std::string ()) +
				                                 "; the text above gives its range, loudness, peaks and onsets. Ask for kind: waveform or "
				                                 "spectrogram to see it as an image.)"}});
	json result = {{"content", std::move (content)}, {"isError", r.isError}};
	if ((!r.isError || r.structured.contains ("recovery")) && !r.contentOnly) // content_only (issue #73): the text carries it all, no duplicate
		result["structuredContent"] = r.structured;
	return result;
}

/** tools, resources and the Skills extension; 'events' (Events extension) only in protocol 2026-07-28 */
static json capabilities (bool events)
{
	json c = {{"tools", {{"listChanged", false}}}};
	if (events)
		c["extensions"][kEventsExt] = json::object ();
	Skills::declare (c);
	return c;
}

/** A stateless (2026-07-28) request: its version is in params._meta. Answers with an HTTP status: 200, or 404
 *  for an unknown method. Returns null for notifications. */
static json handleModern (const json& msg, int& status)
{
	status = 200;
	const json id = msg.contains ("id") ? msg["id"] : json ();
	if (!msg.contains ("jsonrpc") || msg["jsonrpc"] != "2.0" || (msg.contains ("id") && !id.is_string () && !id.is_number_integer ()))
	{
		status = 400;
		return msg.contains ("id") ? rpcError (id.is_string () || id.is_number_integer () ? id : json (), -32600, "invalid request") : nullptr;
	}
	const std::string method = msg["method"];
	const json params = msg.contains ("params") && msg["params"].is_object () ? msg["params"] : json::object ();
	if (!msg.contains ("id"))
		return nullptr;
	auto complete = [&] (json result) {
		result["resultType"] = "complete";
		result["_meta"] = {{"io.modelcontextprotocol/serverInfo", serverInfo ()}};
		return rpcResult (id, std::move (result));
	};
	if (method == "server/discover")
		return complete ({{"supportedVersions", allVersions ()},
		                  {"capabilities", capabilities (true)},
		                  {"instructions", Tools::instructions ()},
		                  {"ttlMs", kListTtlMs},
		                  {"cacheScope", "public"}});
	if (method == "tools/list")
		return complete ({{"tools", Tools::list ()}, {"ttlMs", kListTtlMs}, {"cacheScope", "public"}});
	if (method == "tools/call")
	{
		if (!params.contains ("name") || !params["name"].is_string ())
			return rpcError (id, -32602, "missing tool name");
		std::string name = params["name"];
		auto r = Tools::call (name, params.value ("arguments", json::object ()), tCallCtx);
		if (!r.known)
			return rpcError (id, -32602, "unknown tool: " + name);
		return complete (toolResult (r));
	}
	if (method == "events/list")
		return complete ({{"events", Events::descriptors ()}});
	if (method == "events/poll")
	{
		json err;
		std::string name;
		json args;
		if (!eventsRequest (params, name, args, err))
			return rpcErrorData (id, err);
		Events::touch (); // the selection is watched while somebody polls
		std::string client = Tools::clientKey ();
		std::string cursor = params.contains ("cursor") && params["cursor"].is_string () ? params["cursor"].get<std::string> () : "";
		int maxEvents = std::clamp (params.value ("maxEvents", 50), 1, 200);
		long long maxAge = params.contains ("maxAgeMs") && params["maxAgeMs"].is_number () ? params["maxAgeMs"].get<long long> () : 0;
		Events::Batch b;
		if (cursor.empty ())
			b.cursor = Events::cursorNow (); // null: from now on
		else
			b = Events::read (cursor, [&] (const Events::Event& e) { return Events::matches (e, name, args, client); }, (size_t)maxEvents, maxAge);
		json evs = json::array ();
		for (auto& e : b.events)
			evs.push_back (Events::occurrence (e));
		return complete ({{"events", evs}, {"cursor", b.cursor}, {"truncated", b.truncated}, {"hasMore", b.hasMore}, {"nextPollMs", 2000}});
	}
	if (json result, error; Skills::answer (method, params, true, result, error))
		return error.is_null () ? complete (std::move (result)) : rpcErrorData (id, error);
	status = 404;
	return rpcError (id, -32601, "method not found: " + method);
}

/** returns null for notifications and responses (nothing to send back) */
static json handleMessage (const json& msg)
{
	if (!msg.is_object () || msg.value ("jsonrpc", "") != "2.0")
		return rpcError (nullptr, -32600, "invalid request");
	if (!msg.contains ("method"))
		return nullptr; // a response to a server request; we send none
	const json id = msg.contains ("id") ? msg["id"] : json ();
	if (!msg["method"].is_string ())
		return msg.contains ("id") ? rpcError (id, -32600, "invalid request") : nullptr; // notifications get no answer
	if (msg.contains ("id") && !id.is_string () && !id.is_number_integer ())
		return rpcError (nullptr, -32600, "invalid request: the id must be a string or an integer");
	const std::string method = msg["method"];
	const json params = msg.contains ("params") && msg["params"].is_object () ? msg["params"] : json::object ();
	if (!msg.contains ("id"))
	{ // notification (notifications/initialized, notifications/cancelled, ...)
		if (method == "notifications/cancelled" && params.contains ("requestId"))
		{
			std::lock_guard<std::mutex> l (gCallsMutex);
			auto it = gLegacyCalls.find (legacyKey (params["requestId"]));
			if (it == gLegacyCalls.end ())
			{ // sent under another name (another User-Agent than the request): only if no other client uses that id
				std::string suffix = "\n" + params["requestId"].dump (-1, ' ', false, json::error_handler_t::replace);
				int n = 0;
				for (auto c = gLegacyCalls.begin (); c != gLegacyCalls.end (); ++c)
					if (c->first.size () >= suffix.size () && c->first.compare (c->first.size () - suffix.size (), suffix.size (), suffix) == 0)
						it = c, ++n;
				if (n != 1)
					it = gLegacyCalls.end ();
			}
			if (it != gLegacyCalls.end ())
			{
				it->second->cancelled = true;
				log ("request %s cancelled by the client", params["requestId"].dump (-1, ' ', false, json::error_handler_t::replace).c_str ());
			}
		}
		return nullptr;
	}

	if (method == "initialize")
	{
		std::string asked = params.value ("protocolVersion", "");
		auto client = params.value ("clientInfo", json::object ());
		log ("initialize from %s %s, protocol %s", client.value ("name", "?").c_str (), client.value ("version", "").c_str (), asked.c_str ());
		if (client.is_object () && client.contains ("name"))
		{
			std::lock_guard<std::mutex> l (gClientsMutex);
			while (gClientNames.size () >= kMaxClientNames) // bounded: endless initializes cannot fill Cubase's memory
				gClientNames.erase (gClientNames.begin ());
			while (gClientProtocol.size () >= kMaxClientNames)
				gClientProtocol.erase (gClientProtocol.begin ());
			gClientNames[tUserAgent] = clientLabel (client);
			gClientProtocol[tUserAgent] = supportedVersion (asked) ? asked : kProtocolVersions[0];
			// also under the plain User-Agent: a client that does not send the session id back is still named
			if (auto hash = tUserAgent.find (" #"); hash != std::string::npos)
				gClientNames[tUserAgent.substr (0, hash)] = clientLabel (client),
				gClientProtocol[tUserAgent.substr (0, hash)] = gClientProtocol[tUserAgent];
			Tools::setClient (clientLabel (client), tUserAgent);
		}
		return rpcResult (id, {{"protocolVersion", supportedVersion (asked) ? asked : kProtocolVersions[0]},
		                       {"capabilities", capabilities (false)},
		                       {"serverInfo", serverInfo ()},
		                       {"instructions", Tools::instructions ()}});
	}
	if (method == "ping")
		return rpcResult (id, json::object ());
	if (method == "tools/list")
		return rpcResult (id, {{"tools", Tools::list ()}});
	if (method == "tools/call")
	{
		if (!params.contains ("name") || !params["name"].is_string ())
			return rpcError (id, -32602, "missing tool name");
		std::string name = params["name"];
		auto r = Tools::call (name, params.value ("arguments", json::object ()), tCallCtx);
		if (!r.known)
			return rpcError (id, -32602, "unknown tool: " + name);
		return rpcResult (id, toolResult (r));
	}
	if (json result, error; Skills::answer (method, params, false, result, error))
		return error.is_null () ? rpcResult (id, std::move (result)) : rpcErrorData (id, error);
	return rpcError (id, -32601, "method not found: " + method);
}

//------------------------------------------------------------------------
// HTTP
//------------------------------------------------------------------------
struct HttpRequest
{
	std::string method, path;
	std::map<std::string, std::string> headers; // lower-case names
	std::string body;
	size_t reserved = 0; // of gBodiesInFlight, given back when the request is done
	HttpRequest () = default;
	HttpRequest (const HttpRequest&) = delete;
	HttpRequest& operator= (const HttpRequest&) = delete;
	~HttpRequest () { gBodiesInFlight -= reserved; }
	/** room for n more body bytes among all connections */
	bool reserve (size_t n)
	{
		size_t was = gBodiesInFlight.load ();
		do
			if (was + n > kMaxBodiesInFlight)
				return false;
		while (!gBodiesInFlight.compare_exchange_weak (was, was + n));
		reserved += n;
		return true;
	}
	std::string header (const char* k) const
	{
		auto it = headers.find (k);
		return it == headers.end () ? std::string () : it->second;
	}
};

static bool recvMore (Socket fd, std::string& buf)
{
	if (std::chrono::steady_clock::now () > tReadDeadline)
		return false; // a client that trickles bytes must not keep a thread forever
	char tmp[16384];
	ssize_t n = recv (fd, tmp, sizeof (tmp), 0);
	if (n <= 0)
		return false;
	buf.append (tmp, (size_t)n);
	return true;
}

static std::string trim (std::string s)
{
	while (!s.empty () && isspace ((unsigned char)s.back ()))
		s.pop_back ();
	size_t i = 0;
	while (i < s.size () && isspace ((unsigned char)s[i]))
		++i;
	return s.substr (i);
}

/** 0 = ok, otherwise an HTTP status to answer with */
static int readRequest (Socket fd, HttpRequest& req)
{
	std::string buf;
	size_t headerEnd;
	while ((headerEnd = buf.find ("\r\n\r\n")) == std::string::npos)
	{
		if (buf.size () > 64 * 1024)
			return 431;
		if (!recvMore (fd, buf))
			return -1;
	}
	std::istringstream hs (buf.substr (0, headerEnd));
	std::string line;
	std::getline (hs, line);
	std::istringstream rl (line);
	rl >> req.method >> req.path;
	while (std::getline (hs, line))
	{
		auto colon = line.find (':');
		if (colon == std::string::npos)
			continue;
		std::string key = line.substr (0, colon);
		std::transform (key.begin (), key.end (), key.begin (), [] (unsigned char c) { return (char)tolower (c); });
		req.headers[key] = trim (line.substr (colon + 1));
	}
	std::string rest = buf.substr (headerEnd + 4);
	std::string te = req.header ("transfer-encoding");
	std::transform (te.begin (), te.end (), te.begin (), [] (unsigned char c) { return (char)tolower (c); });
	if (te.find ("chunked") != std::string::npos)
	{
		size_t pos = 0;
		for (;;)
		{
			size_t eol;
			while ((eol = rest.find ("\r\n", pos)) == std::string::npos)
			{
				if (rest.size () - pos > 1024)
					return 400; // a chunk-size line is a few hex digits
				if (!recvMore (fd, rest))
					return 400;
			}
			size_t len = 0, digits = 0;
			for (size_t i = pos; i < eol && isxdigit ((unsigned char)rest[i]); ++i, ++digits)
			{
				if (len > (kMaxBody >> 4))
					return 413;
				len = len * 16 + (size_t)(isdigit ((unsigned char)rest[i]) ? rest[i] - '0' : (tolower ((unsigned char)rest[i]) - 'a' + 10));
			}
			if (digits == 0)
				return 400;
			pos = eol + 2;
			if (len == 0)
				break;
			if (len > kMaxBody - req.body.size ())
				return 413;
			if (!req.reserve (len))
				return 503;
			while (rest.size () < pos + len + 2)
				if (!recvMore (fd, rest))
					return 400;
			req.body.append (rest, pos, len);
			pos += len + 2;
			rest.erase (0, pos); // what was read is in the body: the framing bytes are not kept
			pos = 0;
		}
		return 0;
	}
	size_t contentLength = strtoul (req.header ("content-length").c_str (), nullptr, 10);
	if (contentLength > kMaxBody)
		return 413;
	if (!req.reserve (contentLength))
		return 503;
	while (rest.size () < contentLength)
		if (!recvMore (fd, rest))
			return 400;
	req.body = rest.substr (0, contentLength);
	return 0;
}

static const char* reason (int status)
{
	switch (status)
	{
		case 200: return "OK";
		case 202: return "Accepted";
		case 400: return "Bad Request";
		case 403: return "Forbidden";
		case 404: return "Not Found";
		case 405: return "Method Not Allowed";
		case 413: return "Payload Too Large";
		case 415: return "Unsupported Media Type";
		case 431: return "Request Header Fields Too Large";
		case 500: return "Internal Server Error";
		case 503: return "Service Unavailable";
		default: return "Error";
	}
}

static void sendResponse (Socket fd, int status, const std::string& contentType = {}, const std::string& body = {},
                          const std::string& extraHeaders = {})
{
	std::ostringstream os;
	os << "HTTP/1.1 " << status << " " << reason (status) << "\r\n";
	if (!contentType.empty ())
		os << "Content-Type: " << contentType << "\r\n";
	os << extraHeaders << "Cache-Control: no-store\r\nContent-Length: " << body.size () << "\r\nConnection: close\r\n\r\n" << body;
	std::string s = os.str ();
	for (size_t off = 0; off < s.size ();)
	{
		ssize_t n = send (fd, s.data () + off, s.size () - off, 0);
		if (n <= 0)
			break;
		off += (size_t)n;
	}
}

static void sendJsonError (Socket fd, int status, int code, const std::string& msg)
{
	sendResponse (fd, status, "application/json", rpcError (nullptr, code, msg).dump (-1, ' ', false, json::error_handler_t::replace));
}

static bool sendAll (Socket fd, const std::string& s)
{
	for (size_t off = 0; off < s.size ();)
	{
		ssize_t n = send (fd, s.data () + off, s.size () - off, 0);
		if (n <= 0)
			return false;
		off += (size_t)n;
	}
	return true;
}

/** A tools/call in flight: switches the HTTP answer to an SSE stream on the first progress report (when the client
 *  asked for progress and accepts SSE), and watches the socket for the client going away. */
class CallStream
{
public:
	CallStream (Socket fd, const json& msg, bool sseOk, bool modern) : fd (fd), modern (modern)
	{
		const json params = msg.value ("params", json::object ());
		if (params.is_object () && params.contains ("_meta") && params["_meta"].is_object () &&
		    params["_meta"].contains ("progressToken") && sseOk)
		{
			token = params["_meta"]["progressToken"];
			ctx.progress = [this] (double p, double total, const std::string& m) { progress (p, total, m); };
		}
		if (!modern && msg.contains ("id"))
		{
			legacyId = legacyKey (msg["id"]);
			std::lock_guard<std::mutex> l (gCallsMutex);
			gLegacyCalls[legacyId] = &ctx;
		}
		try
		{
			watcher = std::thread ([this] { watch (); });
		}
		catch (...)
		{ // no thread left: the call must not stay registered with a context that is about to go
			if (!legacyId.empty ())
			{
				std::lock_guard<std::mutex> l (gCallsMutex);
				if (auto it = gLegacyCalls.find (legacyId); it != gLegacyCalls.end () && it->second == &ctx)
					gLegacyCalls.erase (it);
			}
			throw;
		}
		tCallCtx = &ctx;
	}
	~CallStream ()
	{
		tCallCtx = nullptr;
		done = true;
		if (watcher.joinable ())
			watcher.join ();
		if (!legacyId.empty ())
		{ // only our own entry: another call with the same id may have come since
			std::lock_guard<std::mutex> l (gCallsMutex);
			if (auto it = gLegacyCalls.find (legacyId); it != gLegacyCalls.end () && it->second == &ctx)
				gLegacyCalls.erase (it);
		}
	}
	/** the final answer: as the last SSE event, or as a plain JSON response */
	void finish (int status, const json& r)
	{
		std::lock_guard<std::mutex> l (m);
		if (gone || ctx.cancelled)
			return; // a cancelled request gets no response
		if (sse)
			sendAll (fd, "event: message\ndata: " + r.dump (-1, ' ', false, json::error_handler_t::replace) + "\n\n");
		else
			sendResponse (fd, status, "application/json", r.dump (-1, ' ', false, json::error_handler_t::replace));
	}

private:
	void progress (double p, double total, const std::string& message)
	{
		std::lock_guard<std::mutex> l (m);
		if (gone || ctx.cancelled || p <= last)
			return; // progress must increase
		last = p;
		if (!sse)
		{
			sse = true;
			sendAll (fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n"
			             "X-Accel-Buffering: no\r\nConnection: close\r\n\r\n");
		}
		json params = {{"progressToken", token}, {"progress", p}};
		if (total > 0)
			params["total"] = total;
		if (!message.empty ())
			params["message"] = message;
		if (!sendAll (fd, "event: message\ndata: " + json ({{"jsonrpc", "2.0"}, {"method", "notifications/progress"}, {"params", params}}).dump (-1, ' ', false, json::error_handler_t::replace) + "\n\n"))
			gone = true;
	}
	void watch ()
	{
		while (!done)
		{
			pollfd p {fd, POLLIN, 0};
			if (pollSockets (&p, 1, 200) > 0)
			{
				char c;
				ssize_t n = recv (fd, &c, 1, peekFlags);
				if (n == 0 || (n < 0 && !socketWouldBlock ()) || (p.revents & (POLLHUP | POLLERR)))
				{
					gone = true;
					// 2026-07-28: closing the response stream is the cancellation; earlier revisions say a disconnect
					// is not one (they send notifications/cancelled)
					if (modern && !ctx.cancelled)
					{
						ctx.cancelled = true;
						log ("client closed the stream: request cancelled");
					}
					return;
				}
				std::this_thread::sleep_for (std::chrono::milliseconds (200)); // unexpected extra bytes: keep watching
			}
		}
	}

	Socket fd;
	bool modern;
	json token;
	std::string legacyId;
	Tools::CallContext ctx;
	std::mutex m;
	bool sse = false;
	std::atomic<bool> gone {false}, done {false};
	double last = -1;
	std::thread watcher;
};

/** host part of "host:port", "[::1]:port" or an origin URL */
static std::string hostOf (std::string s)
{
	auto scheme = s.find ("://");
	if (scheme != std::string::npos)
		s = s.substr (scheme + 3);
	s = s.substr (0, s.find ('/'));
	if (!s.empty () && s[0] == '[')
		return s.substr (0, s.find (']') + 1);
	return s.substr (0, s.find (':'));
}

/** a header value as sent: plain, or "=?base64?...?=" for values that are not plain ASCII */
static std::string decodeHeaderValue (const std::string& v)
{
	const std::string pre = "=?base64?", post = "?=";
	if (v.size () < pre.size () + post.size () || v.compare (0, pre.size (), pre) != 0 ||
	    v.compare (v.size () - post.size (), post.size (), post) != 0)
		return v;
	std::string in = v.substr (pre.size (), v.size () - pre.size () - post.size ()), out;
	int val = 0, bits = -8;
	for (unsigned char c : in)
	{
		int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
		        : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
		if (d < 0)
			continue; // padding
		val = (val << 6) + d, bits += 6;
		if (bits >= 0)
			out += (char)((val >> bits) & 0xFF), bits -= 8;
	}
	return out;
}

static bool isLocalHost (const std::string& h) { return h == "127.0.0.1" || h == "localhost" || h == "[::1]"; }

static bool accepts (const HttpRequest& req, const char* type) { return req.header ("accept").find (type) != std::string::npos; }

static bool serverRunning ();

/** the client closed the connection (a closed stream ends an events/stream subscription) */
static bool peerGone (Socket fd)
{
	pollfd p {fd, POLLIN, 0};
	if (pollSockets (&p, 1, 0) <= 0)
		return false;
	char c;
	ssize_t n = recv (fd, &c, 1, peekFlags);
	return n == 0 || (n < 0 && !socketWouldBlock ()) || (p.revents & (POLLHUP | POLLERR));
}

/** events/stream (Events extension, push): one subscription per request, as an SSE response that stays open:
 *  active, then each event, heartbeats in between; terminated when the user pauses MCP for Cubase. */
static void streamEvents (Socket fd, const json& msg, bool sseOk)
{
	const json id = msg["id"];
	const json params = msg.contains ("params") && msg["params"].is_object () ? msg["params"] : json::object ();
	json err;
	std::string name;
	json args;
	if (!sseOk)
		err = {{"code", -32602}, {"message", "InvalidParams"}, {"data", {{"reason", "events/stream answers as text/event-stream: send Accept: text/event-stream"}}}};
	if (!err.is_null () || !eventsRequest (params, name, args, err))
	{
		sendResponse (fd, 200, "application/json", rpcErrorData (id, err).dump (-1, ' ', false, json::error_handler_t::replace));
		return;
	}
	const std::string client = Tools::clientKey ();
	auto filter = [&] (const Events::Event& e) { return Events::matches (e, name, args, client); };
	int heartbeatMs = std::clamp (params.value ("heartbeatMs", 15000), 5000, 60000);
	long long maxAge = params.contains ("maxAgeMs") && params["maxAgeMs"].is_number () ? params["maxAgeMs"].get<long long> () : 0;
	std::string cursor = params.contains ("cursor") && params["cursor"].is_string () ? params["cursor"].get<std::string> () : "";
	const json meta = {{"io.modelcontextprotocol/subscriptionId", id}};
	auto send = [&] (const json& m) { return sendAll (fd, "event: message\ndata: " + m.dump (-1, ' ', false, json::error_handler_t::replace) + "\n\n"); };
	auto note = [&] (const char* method, json p) {
		p["_meta"] = meta;
		return send ({{"jsonrpc", "2.0"}, {"method", method}, {"params", p}});
	};
	// replay from the client's cursor (as far as the journal reaches), or from now. 'active' announces where the
	// replay starts, not where it ends: a client that stores it and is cut off before the events arrive resumes
	// without losing them (issue #34); every event carries the cursor after it, the client stores that once handled
	Events::Batch first;
	if (cursor.empty ())
		first.cursor = first.start = Events::cursorNow ();
	else
		first = Events::read (cursor, filter, 200, maxAge);
	if (!sendAll (fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n"
	                  "X-Accel-Buffering: no\r\nConnection: close\r\n\r\n"))
		return;
	log ("events/stream %s for %s", name.c_str (), client.c_str ());
	Events::ListenScope listening;
	if (!note ("notifications/events/active", {{"cursor", first.start}, {"truncated", first.truncated}, {"heartbeatMs", heartbeatMs}}))
		return;
	for (auto& e : first.events)
	{
		json p = Events::occurrence (e);
		p["cursor"] = Events::cursorAfter (e);
		if (!note ("notifications/events/event", p))
			return;
	}
	cursor = first.cursor;
	auto lastSent = std::chrono::steady_clock::now ();
	bool gone = false;
	while (serverRunning ())
	{
		if (Tools::clientPaused ())
		{
			note ("notifications/events/terminated",
			      {{"error", {{"code", kForbidden}, {"message", "Forbidden"},
			                  {"data", {{"reason", Tools::globallyPaused () ? "the user paused MCP for Cubase" : "the user paused this client’s access to MCP for Cubase"}}}}}});
			break;
		}
		Events::wait (cursor, 1000, filter, [&] { return gone = gone || peerGone (fd); });
		if (gone || peerGone (fd))
		{
			log ("events/stream %s: the client closed it", name.c_str ());
			return; // a cancelled subscription gets no result
		}
		auto b = Events::read (cursor, filter, 50);
		if (b.truncated && !note ("notifications/events/active", {{"cursor", b.start}, {"truncated", true}, {"heartbeatMs", heartbeatMs}}))
			return;
		for (auto& e : b.events)
		{
			json p = Events::occurrence (e);
			p["cursor"] = Events::cursorAfter (e);
			if (!note ("notifications/events/event", p))
				return;
			lastSent = std::chrono::steady_clock::now ();
		}
		cursor = b.cursor;
		if (std::chrono::steady_clock::now () - lastSent >= std::chrono::milliseconds (heartbeatMs))
		{
			if (!note ("notifications/events/heartbeat", {{"cursor", cursor}}))
				return;
			lastSent = std::chrono::steady_clock::now ();
		}
	}
	send ({{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"resultType", "complete"}, {"_meta", meta}}}});
}

static void serveConnection (Socket fd)
{
	HttpRequest req;
	int st = readRequest (fd, req);
	if (st != 0)
	{
		if (st > 0)
			sendResponse (fd, st);
		return;
	}
	std::string path = req.path.substr (0, req.path.find ('?'));
	// DNS rebinding protection: only local hosts and local (or no) browser origins
	std::string origin = req.header ("origin"), fetchSite = req.header ("sec-fetch-site");
	std::string type = req.header ("content-type");
	type = type.substr (0, type.find (';'));
	std::transform (type.begin (), type.end (), type.begin (), [] (unsigned char c) { return (char)tolower (c); });
	type = trim (type);
	// a browser marks what a page sends: no page may drive Cubase, not even one served from this Mac (another local
	// web app with a flaw would otherwise reach it)
	if (!isLocalHost (hostOf (req.header ("host"))) || (!origin.empty () && origin != "null" && !isLocalHost (hostOf (origin))) ||
	    origin == "null" || fetchSite == "cross-site" || fetchSite == "same-site")
	{
		log ("rejected request: host '%s', origin '%s'", req.header ("host").c_str (), origin.c_str ());
		sendResponse (fd, 403, "text/plain", "forbidden");
	}
	else if (path != "/mcp")
		sendResponse (fd, 404, "text/plain", "not found; the MCP endpoint is /mcp");
	else if (req.method != "POST")
		sendResponse (fd, 405, "text/plain", "this server answers POST requests (no GET stream, no sessions)", "Allow: POST\r\n");
	else if (type != "application/json") // exactly: "text/plain; x=application/json" is a form a page may send freely
		sendJsonError (fd, 415, -32700, "Content-Type must be application/json");
	else
	{
		// deeply nested JSON would overflow a connection thread's stack in the recursive copies later
		auto msg = json::parse (req.body, [] (int depth, json::parse_event_t, json&) {
			if (depth > 64)
				throw BadRequest ("JSON nested more than 64 levels deep");
			return true;
		}, false);
        if (!HostImage::matchesMajor (req.header ("x-cubase-mcp-host-major"), Compat::build ().version))
        {
            auto id = msg.is_object () ? msg.value ("id", json (nullptr)) : json (nullptr);
            sendResponse (fd, 200, "application/json", rpcError (id, -32000,
                "The requested Cubase version is not the host serving this endpoint. Start that host or use the automatic connection.").dump ());
            return;
        }
		tUserAgent = req.header ("user-agent").substr (0, 256);
		Tools::setClientKey (req.header ("x-cubase-mcp-key"));
		// two instances of one HTTP client send the same User-Agent: the session id this server hands out with
		// initialize (Mcp-Session-Id, protocols before 2026-07-28) tells them apart, so each keeps its own name, open
		// change set, event cursor and cancellations (issue #33). A client that does not send it back is keyed as before.
		std::string sessionHeader;
		const bool legacyInitialize = msg.is_object () && msg.value ("method", json ()) == "initialize" && req.header ("mcp-protocol-version").empty () &&
		                              !(msg.contains ("params") && msg["params"].is_object () && msg["params"].contains ("_meta"));
		std::string sid = req.header ("mcp-session-id");
		if (legacyInitialize)
		{
			uint32_t r[4];
			for (auto& x : r)
#ifdef _WIN32
				x = std::random_device {} ();
#else
				x = arc4random ();
#endif
			char buf[40];
			snprintf (buf, sizeof buf, "%08x%08x%08x%08x", r[0], r[1], r[2], r[3]);
			sid = buf;
			sessionHeader = "Mcp-Session-Id: " + sid + "\r\n";
		}
		if (!sid.empty () && sid.size () <= 128)
			tUserAgent += " #" + sid.substr (0, 12);
		{
			std::string label;
			if (msg.is_object () && msg.contains ("params") && msg["params"].is_object () && msg["params"].contains ("_meta") &&
			    msg["params"]["_meta"].is_object () && msg["params"]["_meta"].contains ("io.modelcontextprotocol/clientInfo") &&
			    msg["params"]["_meta"]["io.modelcontextprotocol/clientInfo"].is_object ())
				label = clientLabel (msg["params"]["_meta"]["io.modelcontextprotocol/clientInfo"]);
			if (label.empty ())
			{
				std::lock_guard<std::mutex> l (gClientsMutex);
				auto it = gClientNames.find (tUserAgent);
				label = it != gClientNames.end () ? it->second : (tUserAgent.empty () ? "unknown client" : tUserAgent);
			}
			Tools::setClient (label, tUserAgent);
		}
		std::string headerVersion = req.header ("mcp-protocol-version");
		{ // what this request speaks: its header (2025-06-18 on), else what its client agreed at initialize
			std::lock_guard<std::mutex> l (gClientsMutex);
			auto it = gClientProtocol.find (tUserAgent);
			tProtocol = !headerVersion.empty () ? headerVersion : it != gClientProtocol.end () ? it->second : std::string ();
		}
		std::string metaVersion;
		if (msg.is_object () && msg.contains ("params") && msg["params"].is_object () && msg["params"].contains ("_meta") &&
		    msg["params"]["_meta"].is_object () && msg["params"]["_meta"].contains (kMetaVersion) &&
		    msg["params"]["_meta"][kMetaVersion].is_string ())
			metaVersion = msg["params"]["_meta"][kMetaVersion].get<std::string> ();
		std::string asked = !metaVersion.empty () ? metaVersion : headerVersion;
		bool modern = !metaVersion.empty () || modernVersion (headerVersion);
		if (msg.is_discarded ())
			sendJsonError (fd, 400, -32700, "parse error");
		else if (!asked.empty () && !modernVersion (asked) && !(supportedVersion (asked) && metaVersion.empty ()))
			sendResponse (fd, 400, "application/json",
			              json ({{"jsonrpc", "2.0"},
			                     {"id", msg.is_object () && msg.contains ("id") ? msg["id"] : json ()},
			                     {"error", {{"code", kUnsupportedVersion},
			                                {"message", "Unsupported protocol version"},
			                                {"data", {{"supported", allVersions ()}, {"requested", asked}}}}}})
			                  .dump (-1, ' ', false, json::error_handler_t::replace));
		else if (modern)
		{
			// the standard headers must name what the body says
			auto decoded = [] (std::string v) { return decodeHeaderValue (v); };
			std::string why;
			if (!msg.is_object () || !msg.contains ("method") || !msg["method"].is_string ())
				why = "a 2026-07-28 request is one JSON-RPC request object";
			else if (headerVersion != metaVersion)
				why = "MCP-Protocol-Version header '" + headerVersion + "' does not match _meta " + kMetaVersion + " '" + metaVersion + "'";
			else if (decoded (req.header ("mcp-method")) != msg["method"].get<std::string> ())
				why = "Mcp-Method header '" + req.header ("mcp-method") + "' does not match the method";
			else if ((msg["method"] == "tools/call" || msg["method"] == "events/poll" || msg["method"] == "events/stream") &&
			         msg["params"].is_object () && decoded (req.header ("mcp-name")) != msg["params"].value ("name", std::string ()))
				why = "Mcp-Name header '" + req.header ("mcp-name") + "' does not match params.name";
			else if (msg["method"] == "resources/read" && msg["params"].is_object () && msg["params"].contains ("uri") &&
			         msg["params"]["uri"].is_string () && decoded (req.header ("mcp-name")) != msg["params"]["uri"].get<std::string> ())
				why = "Mcp-Name header '" + req.header ("mcp-name") + "' does not match params.uri";
			if (!why.empty ())
				sendResponse (fd, 400, "application/json",
				              rpcError (msg.is_object () && msg.contains ("id") ? msg["id"] : json (), kHeaderMismatch, why).dump (-1, ' ', false, json::error_handler_t::replace));
			else if (msg["method"] == "events/stream" && msg.contains ("id"))
				streamEvents (fd, msg, accepts (req, "text/event-stream"));
			else if (msg["method"] == "tools/call" && msg.contains ("id"))
			{
				CallStream call (fd, msg, accepts (req, "text/event-stream"), true);
				int status = 200;
				auto r = handleModern (msg, status);
				call.finish (status, r);
			}
			else
			{
				int status = 200;
				auto r = handleModern (msg, status);
				if (r.is_null ())
					sendResponse (fd, 202);
				else
					sendResponse (fd, status, "application/json", r.dump (-1, ' ', false, json::error_handler_t::replace));
			}
		}
		else if (msg.is_array () && (msg.empty () || asked == "2025-06-18" || asked == "2025-11-25"))
			// an empty batch is one invalid request; 2025-06-18 removed batches
			sendResponse (fd, 400, "application/json",
			              rpcError (nullptr, -32600, msg.empty () ? "invalid request: empty batch" : "invalid request: protocol " + asked + " has no batches").dump ());
		else if (msg.is_array ()) // JSON-RPC batch (protocol versions before 2025-06-18)
		{
			json out = json::array ();
			for (auto& m : msg)
				if (auto r = handleMessage (m); !r.is_null ())
					out.push_back (r);
			if (out.empty ())
				sendResponse (fd, 202);
			else
				sendResponse (fd, 200, "application/json", out.dump (-1, ' ', false, json::error_handler_t::replace));
		}
		else if (msg.is_object () && msg.value ("method", json ()) == "tools/call" && msg.contains ("id"))
		{
			CallStream call (fd, msg, accepts (req, "text/event-stream"), false);
			call.finish (200, handleMessage (msg));
		}
		else if (auto r = handleMessage (msg); r.is_null ())
			sendResponse (fd, 202);
		else
			sendResponse (fd, 200, "application/json", r.dump (-1, ' ', false, json::error_handler_t::replace),
			              r.contains ("result") ? sessionHeader : std::string ());
	}
}

/** One connection, on its own thread. Nothing may escape from here: an exception leaving a thread ends Cubase. */
static void handleConnection (Socket fd)
{
#ifdef _WIN32
	socketTimeout (fd, SO_RCVTIMEO, kReadSeconds);
	socketTimeout (fd, SO_SNDTIMEO, 10);
#else
	// and in case a write still raises it: SIGPIPE blocked on this thread stays pending and goes with the thread
	sigset_t pipe;
	sigemptyset (&pipe);
	sigaddset (&pipe, SIGPIPE);
	pthread_sigmask (SIG_BLOCK, &pipe, nullptr);
	timeval rtv {kReadSeconds, 0}, stv {10, 0};
	setsockopt (fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof (rtv));
	setsockopt (fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof (stv)); // a client that stops reading must not block a thread for good
#endif
	tReadDeadline = std::chrono::steady_clock::now () + std::chrono::seconds (kReadSeconds);
	try
	{
		serveConnection (fd);
	}
	catch (const BadRequest& e)
	{
		log ("request refused: %s", e.what ());
		try { sendJsonError (fd, 400, -32600, e.what ()); } catch (...) {}
	}
	catch (const json::exception& e)
	{
		log ("request failed: %s", e.what ());
		try { sendJsonError (fd, 400, -32600, std::string ("invalid request: ") + e.what ()); } catch (...) {}
	}
	catch (const std::exception& e)
	{
		log ("request failed: %s", e.what ());
		try { sendJsonError (fd, 500, -32603, std::string ("internal error: ") + e.what ()); } catch (...) {}
	}
	catch (...)
	{
		log ("request failed with an unknown exception");
		try { sendJsonError (fd, 500, -32603, "internal error"); } catch (...) {}
	}
	{
		std::lock_guard<std::mutex> l (gConnMutex);
		gConnFds.erase (fd);
		closeSocket (fd);
	}
	--gConnections;
}

//------------------------------------------------------------------------
struct Server
{
	std::mutex m;
	int refs = 0;
	std::mutex listener;
	Socket listenFd = invalidSocket;
	struct Worker { std::thread thread; std::atomic<bool> done {false}; };
	std::list<Worker> workers; // only the accept thread, then release after join
	struct EditorWorker { std::thread thread; std::atomic<bool> done {false}; Tools::CallContext context; };
	std::mutex editorsMutex;
	std::list<EditorWorker> editors;
	std::thread thread;
	std::atomic<bool> running {false};
};

static Server& server ()
{
	static Server s;
	return s;
}

static bool serverRunning () { return server ().running; }
static std::atomic<bool> listening {false};
bool mcpServerListening () { return listening.load (); }

bool mcpEditorJob (std::function<void (Tools::CallContext&)> work)
{
    auto& s = server ();
    std::lock_guard<std::mutex> lock (s.editorsMutex);
    if (!s.running) return false;
    for (auto i = s.editors.begin (); i != s.editors.end ();) {
        if (i->done) { i->thread.join (); i = s.editors.erase (i); } else ++i;
    }
    if (s.editors.size () >= 8) return false;
    s.editors.emplace_back ();
    auto& worker = s.editors.back ();
    try { worker.thread = std::thread ([&worker, work = std::move (work)] {
        try { work (worker.context); } catch (...) { log ("editor task failed"); }
        worker.done = true;
    }); } catch (...) { s.editors.pop_back (); return false; }
    return true;
}

static void acceptLoop (Socket fd)
{
	while (server ().running)
	{
		Socket c = accept (fd, nullptr, nullptr);
		if (c == invalidSocket)
		{
			if (!server ().running)
				break;
			std::this_thread::sleep_for (std::chrono::milliseconds (50)); // e.g. out of file descriptors: no busy loop
			continue;
		}
#ifndef _WIN32
		int one = 1;
		if (setsockopt (c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof (one)) != 0)
		{ // a closed client must not raise SIGPIPE in Cubase; this fails when the client is already gone
			closeSocket (c);
			continue;
		}
#endif
		if (gConnections >= kMaxConnections)
		{
			log ("too many connections (%d): refusing one", kMaxConnections);
#ifdef _WIN32
			socketTimeout (c, SO_SNDTIMEO, 1);
#else
			timeval tv {1, 0};
			setsockopt (c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof (tv));
#endif
			sendResponse (c, 503, "text/plain", "too many connections", "Retry-After: 1\r\n");
			closeSocket (c);
			continue;
		}
		{
			std::lock_guard<std::mutex> l (gConnMutex);
			gConnFds.insert (c);
		}
		++gConnections;
#ifdef CUBASE_MCP_TESTHOST
		if (getenv ("CUBASE_MCP_LIFECYCLE")) { puts ("accepted"); fflush (stdout); }
#endif
		try
		{
			auto& workers = server ().workers;
			for (auto i = workers.begin (); i != workers.end ();)
			{
				if (!i->done) { ++i; continue; }
				i->thread.join ();
				i = workers.erase (i);
			}
			auto& worker = workers.emplace_back ();
			try { worker.thread = std::thread ([c, &worker] { handleConnection (c); worker.done = true; }); }
			catch (...) { workers.pop_back (); throw; }
		}
		catch (...)
		{
			log ("cannot start a thread for a connection");
			{
				std::lock_guard<std::mutex> l (gConnMutex);
				gConnFds.erase (c);
			}
			--gConnections;
			closeSocket (c);
		}
	}
}

static Socket openListener ()
{
#ifdef _WIN32
	Socket fd = socket (AF_INET, SOCK_STREAM, 0);
	if (fd == invalidSocket) return invalidSocket;
	int one = 1;
	setsockopt (fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);
#else
	Socket fd = socket (AF_INET, SOCK_STREAM, 0);
	int one = 1;
	setsockopt (fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof (one));
#endif
	sockaddr_in addr {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons ((uint16_t)gPort);
	addr.sin_addr.s_addr = htonl (INADDR_LOOPBACK); // localhost only
	if (bind (fd, (sockaddr*)&addr, sizeof (addr)) != 0 || listen (fd, 16) != 0)
	{
		log ("MCP server: cannot listen on 127.0.0.1:%d (%s)", gPort, socketError ().c_str ());
		closeSocket (fd);
		return invalidSocket;
	}
	return fd;
}

void mcpServerAcquire ()
{
	auto& s = server ();
	std::lock_guard<std::mutex> lock (s.m);
	if (s.refs++ > 0)
		return;
	gPort = kDefaultPort;
	if (const char* e = getenv ("CUBASE_MCP_PORT"))
		if (int p = atoi (e); p > 0 && p < 65536)
			gPort = p;
#ifdef _WIN32
	if (!startSockets ()) return;
#endif
	s.running = true;
	s.thread = std::thread ([&s] {
		while (s.running)
		{
			Socket fd;
			{
				std::lock_guard<std::mutex> guard (s.listener);
				if (!s.running) return;
				fd = s.listenFd = openListener ();
			}
			if (fd != invalidSocket)
			{
				log ("MCP server %s listening on http://127.0.0.1:%d/mcp", CUBASE_MCP_VERSION_STR, gPort);
				listening = true;
				acceptLoop (fd);
				listening = false;
				return;
			}
#ifdef CUBASE_MCP_TESTHOST
			if (getenv ("CUBASE_MCP_LIFECYCLE")) { puts ("blocked"); fflush (stdout); }
#endif
			// Schedule against a monotonic deadline. Repeated relative sleeps accumulate timer slack.
			using namespace std::chrono;
			const auto retry = steady_clock::now () + seconds (10);
			while (s.running && steady_clock::now () < retry)
				std::this_thread::sleep_until (std::min (retry, steady_clock::now () + milliseconds (100)));
		}
	});
}

void mcpServerRelease ()
{
	auto& s = server ();
	std::lock_guard<std::mutex> lock (s.m);
	if (s.refs == 0 || --s.refs > 0) return;
	s.running = false;
	{
		std::lock_guard<std::mutex> jobs (s.editorsMutex);
		for (auto& job : s.editors) job.context.cancelled = true;
	}
	{
		std::lock_guard<std::mutex> guard (s.listener);
		if (s.listenFd != invalidSocket)
		{
			shutdown (s.listenFd, SHUT_RDWR);
			closeSocket (s.listenFd);
			s.listenFd = invalidSocket;
		}
	}
	if (s.thread.joinable ())
		s.thread.join ();
	// the connection threads run code of this plug-in: end them before Cubase may unload it. A tool call may be
	// waiting for the main thread (this one, in terminate), so keep its queue running meanwhile.
	{
		std::lock_guard<std::mutex> l (gConnMutex);
		for (Socket c : gConnFds)
			shutdown (c, SHUT_RDWR);
	}
	{ // calls of the handshake revisions do not end when their connection closes: cancel them, or a render would
	  // keep running in code Cubase is about to unload
		std::lock_guard<std::mutex> l (gCallsMutex);
		for (auto& [k, c] : gLegacyCalls)
			c->cancelled = true;
	}
    auto editorBusy = [&] {
        std::lock_guard<std::mutex> jobs (s.editorsMutex);
        return std::any_of (s.editors.begin (), s.editors.end (), [] (const auto& job) { return !job.done.load (); });
    };
	while (gConnections > 0 || editorBusy ())
	{ // in time, not in passes: a pass that handles a job does not sleep
#ifdef _WIN32
		Windows::pump ();
#else
		if (pthread_main_np ())
			CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, true);
		else
			std::this_thread::sleep_for (std::chrono::milliseconds (10));
#endif
	}
	for (auto& worker : s.workers) worker.thread.join ();
	s.workers.clear ();
    for (auto& job : s.editors) job.thread.join ();
    s.editors.clear ();
	log ("MCP server stopped");
}

} // namespace CubaseMcp
