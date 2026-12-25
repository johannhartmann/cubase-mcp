// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// cubase-mcp-stdio: the MCP stdio transport for cubase-mcp. Some clients (Claude Desktop, .mcpb bundles) start
// local servers as processes and talk to them over stdin/stdout; the server itself lives inside Cubase and speaks
// Streamable HTTP on 127.0.0.1:7720. This bridge forwards every message as one POST and writes what comes back
// (a JSON answer or the events of an SSE stream: progress, then the result) to stdout, one message per line.
//
// - Requests run concurrently, so a long render does not hold up other calls.
// - Cancellation: notifications/cancelled for a 2026-07-28 request closes its HTTP stream (the HTTP form of
//   cancelling); for handshake-era requests it is forwarded.
// - When Cubase is not running the bridge answers initialize itself with an empty tool list, and announces
//   notifications/tools/list_changed as soon as the extension is reachable.
#include "skills.h"
#include "host_image.h"

#include "nlohmann/json.hpp"

#include "socket_platform.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using json = nlohmann::json;

static int gPort = 7720;
static int gHostMajor = 0;
static std::mutex gOutMutex;
static std::mutex gPendingMutex;
struct Pending
{
	Socket fd = -1;
	bool modern = false;
	bool cancelled = false;
};
static std::map<std::string, Pending> gPending; // JSON-RPC id (dumped) -> request in flight
static std::set<std::string> gEarlyCancel;      // cancelled before its request was sent (each line has its own thread)
static std::mutex gVersionMutex;
static std::string gNegotiated; // protocol version from the initialize answer (handshake era)
static json gClientInfo;        // clientInfo of the client's initialize (under gVersionMutex)
static std::atomic<bool> gWatching {false};

static constexpr const char* kMetaVersion = "io.modelcontextprotocol/protocolVersion";
static const char* kHandshakeVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

static void emit (const json& m)
{
	std::string s = m.dump (-1, ' ', false, json::error_handler_t::replace) + "\n";
	std::lock_guard<std::mutex> lock (gOutMutex);
	fwrite (s.data (), 1, s.size (), stdout);
	fflush (stdout);
}

static void logLine (const std::string& s)
{
	std::lock_guard<std::mutex> lock (gOutMutex);
	fprintf (stderr, "cubase-mcp-stdio: %s\n", s.c_str ());
}

static std::string offlineText ()
{
	return "Cubase is not reachable on 127.0.0.1:" + std::to_string (gPort) +
	       ". Start Cubase and activate Cubase MCP under Project Plug-ins (right zone); the tools appear then.";
}

static json rpcError (const json& id, int code, const std::string& msg)
{
	return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg}}}};
}

static Socket connectServer ()
{
	Socket fd = socket (AF_INET, SOCK_STREAM, 0);
	if (fd == invalidSocket)
		return -1;
	sockaddr_in a {};
	a.sin_family = AF_INET;
	a.sin_port = htons ((uint16_t)gPort);
	a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
	fastRefusal (fd);
	if (connect (fd, (sockaddr*)&a, sizeof (a)) != 0)
	{
		closeSocket (fd);
		return -1;
	}
#ifndef _WIN32
	int one = 1;
	setsockopt (fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof (one));
#endif
	return fd;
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

static std::string lower (std::string s)
{
	for (auto& c : s)
		c = (char)tolower ((unsigned char)c);
	return s;
}

static bool isCancelled (const std::string& key)
{
	std::lock_guard<std::mutex> lock (gPendingMutex);
	auto it = gPending.find (key);
	return it != gPending.end () && it->second.cancelled;
}

/** Waits until Cubase answers, then tells the client that the tool list changed. */
static void watchForServer ()
{
	if (gWatching.exchange (true))
		return;
	std::thread ([] {
		for (;;)
		{
			std::this_thread::sleep_for (std::chrono::seconds (3));
			Socket fd = connectServer ();
			if (fd != invalidSocket)
			{
				closeSocket (fd);
				logLine ("Cubase is reachable now");
				emit ({{"jsonrpc", "2.0"}, {"method", "notifications/tools/list_changed"}});
				gWatching = false;
				return;
			}
		}
	}).detach ();
}

/** The answer when Cubase is not reachable: enough of a server that the client starts and waits for the tools. */
static void answerOffline (const json& msg, bool modern)
{
	if (!msg.contains ("id"))
		return;
	const json& id = msg["id"];
	std::string method = msg.value ("method", "");
	json params = msg.value ("params", json::object ());
	if (!modern && method == "initialize")
	{
		std::string asked = params.value ("protocolVersion", "");
		std::string v = kHandshakeVersions[0];
		for (auto s : kHandshakeVersions)
			if (asked == s)
				v = s;
		{
			std::lock_guard<std::mutex> lock (gVersionMutex);
			gNegotiated = v;
		}
		json capabilities = {{"tools", {{"listChanged", true}}}};
		CubaseMcp::Skills::declare (capabilities);
		emit ({{"jsonrpc", "2.0"},
		       {"id", id},
		       {"result",
		        {{"protocolVersion", v},
		         {"capabilities", capabilities},
		         {"serverInfo", {{"name", "cubase-mcp"}, {"title", "Cubase MCP"}, {"version", CUBASE_MCP_VERSION_STR}}},
		         {"instructions", offlineText ()}}}});
		watchForServer ();
	}
	else if (!modern && method == "ping")
		emit ({{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object ()}});
	else if (!modern && method == "tools/list")
	{
		emit ({{"jsonrpc", "2.0"}, {"id", id}, {"result", {{"tools", json::array ()}}}});
		watchForServer ();
	}
	else if (method == "tools/call")
		emit ({{"jsonrpc", "2.0"},
		       {"id", id},
		       {"result", {{"content", {{{"type", "text"}, {"text", offlineText ()}}}}, {"isError", true}}}});
	else if (json result, error; !modern && CubaseMcp::Skills::answer (method, params, false, result, error))
		// the skills are in the bridge too: a client started before Cubase has them
		emit (error.is_null () ? json ({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}})
		                       : json ({{"jsonrpc", "2.0"}, {"id", id}, {"error", error}}));
	else
		emit (rpcError (id, -32603, offlineText ()));
}

/** One message from the client: POST it and pass on what comes back. */
/** an HTTP header value: printable ASCII as it is, anything else (non-ASCII names, CR/LF) as =?base64?...?= */
static std::string headerValue (const std::string& v)
{
	if (std::all_of (v.begin (), v.end (), [] (unsigned char c) { return c >= 0x20 && c < 0x7F; }))
		return v;
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out = "=?base64?";
	size_t i = 0;
	for (; i + 2 < v.size (); i += 3)
	{
		uint32_t n = ((unsigned char)v[i] << 16) | ((unsigned char)v[i + 1] << 8) | (unsigned char)v[i + 2];
		out += {t[n >> 18], t[(n >> 12) & 63], t[(n >> 6) & 63], t[n & 63]};
	}
	if (i + 1 == v.size ())
	{
		uint32_t n = (unsigned char)v[i] << 16;
		out += {t[n >> 18], t[(n >> 12) & 63], '=', '='};
	}
	else if (i + 2 == v.size ())
	{
		uint32_t n = ((unsigned char)v[i] << 16) | ((unsigned char)v[i + 1] << 8);
		out += {t[n >> 18], t[(n >> 12) & 63], t[(n >> 6) & 63], '='};
	}
	return out + "?=";
}

static void forwardMessage (json msg);

/** one message, on its own thread: an exception must not end the bridge */
static void forward (json msg)
{
	try
	{
		forwardMessage (msg);
	}
	catch (const std::exception& e)
	{
		if (msg.is_object () && msg.contains ("id"))
			emit (rpcError (msg["id"], -32603, std::string ("cubase-mcp-stdio: ") + e.what ()));
	}
	catch (...)
	{
	}
}

static void forwardMessage (json msg)
{
	if (!msg.is_object () || !msg.contains ("method") || !msg["method"].is_string ())
		return; // answers to server requests: this server sends none
	std::string method = msg["method"].get<std::string> ();
	json params = msg.contains ("params") && msg["params"].is_object () ? msg["params"] : json::object ();
	bool isRequest = msg.contains ("id");
	std::string key = isRequest ? msg["id"].dump () : "";
	std::string metaVersion;
	if (params.contains ("_meta") && params["_meta"].is_object () && params["_meta"].contains (kMetaVersion) &&
	    params["_meta"][kMetaVersion].is_string ())
		metaVersion = params["_meta"][kMetaVersion].get<std::string> ();
	bool modern = !metaVersion.empty ();

	// Every bridge is its own client: the server keys clients by User-Agent and clientInfo, and all bridges would
	// otherwise look alike (one client's change set, access mode and own events mixed with another's). The client
	// named itself in initialize, which the server may never have seen (answered here while Cubase was not running).
	{
		std::lock_guard<std::mutex> lock (gVersionMutex);
		if (method == "initialize" && params.contains ("clientInfo") && params["clientInfo"].is_object ())
			gClientInfo = params["clientInfo"];
		else if (!gClientInfo.is_null () && method != "initialize" &&
		         (!params.contains ("_meta") || (params["_meta"].is_object () && !params["_meta"].contains ("io.modelcontextprotocol/clientInfo"))))
		{
			params["_meta"]["io.modelcontextprotocol/clientInfo"] = gClientInfo;
			msg["params"] = params;
		}
	}

	if (method == "notifications/cancelled" && params.contains ("requestId"))
	{
		std::lock_guard<std::mutex> lock (gPendingMutex);
		auto it = gPending.find (params["requestId"].dump ());
		if (it == gPending.end ())
		{ // its request may not have been sent yet: it is not sent at all then
			if (gEarlyCancel.size () >= 256)
				gEarlyCancel.erase (gEarlyCancel.begin ());
			gEarlyCancel.insert (params["requestId"].dump ());
		}
		if (it != gPending.end ())
		{
			it->second.cancelled = true; // no answer goes out for a cancelled request
			if (it->second.modern)
			{
				shutdown (it->second.fd, SHUT_RDWR); // closing the stream cancels a 2026-07-28 request
				return;
			}
		}
	}

	std::string body = msg.dump (-1, ' ', false, json::error_handler_t::replace);
	std::string headers = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string (gPort) +
	                      "\r\nContent-Type: application/json\r\nAccept: application/json, text/event-stream\r\n" +
	                      "User-Agent: cubase-mcp-stdio/" CUBASE_MCP_VERSION_STR " (pid " + std::to_string (getpid ()) + ")\r\n";
	if (gHostMajor) headers += "X-Cubase-MCP-Host-Major: " + std::to_string (gHostMajor) + "\r\n";
	if (const char* key = getenv ("CUBASE_MCP_KEY"); key && *key) // proves the client's name in access.json
		headers += "X-Cubase-MCP-Key: " + headerValue (key) + "\r\n";
	if (modern)
	{
		headers += "MCP-Protocol-Version: " + headerValue (metaVersion) + "\r\nMcp-Method: " + headerValue (method) + "\r\n";
		if ((method == "tools/call" || method == "events/poll" || method == "events/stream") && params.contains ("name") && params["name"].is_string ())
			headers += "Mcp-Name: " + headerValue (params["name"].get<std::string> ()) + "\r\n";
		else if (method == "resources/read" && params.contains ("uri") && params["uri"].is_string ())
			headers += "Mcp-Name: " + headerValue (params["uri"].get<std::string> ()) + "\r\n";
	}
	else if (method != "initialize")
	{
		std::lock_guard<std::mutex> lock (gVersionMutex);
		if (!gNegotiated.empty ())
			headers += "MCP-Protocol-Version: " + gNegotiated + "\r\n";
	}
	headers += "Content-Length: " + std::to_string (body.size ()) + "\r\nConnection: close\r\n\r\n";

	if (isRequest)
	{
		std::lock_guard<std::mutex> lock (gPendingMutex);
		if (gEarlyCancel.erase (key))
			return; // cancelled before it went out: no request, no answer
	}
	Socket fd = connectServer ();
	if (fd == invalidSocket)
	{
		answerOffline (msg, modern);
		return;
	}
	if (isRequest)
	{
		std::lock_guard<std::mutex> lock (gPendingMutex);
		gPending[key] = {fd, modern, false};
	}
	auto finish = [&] {
		if (isRequest)
		{
			std::lock_guard<std::mutex> lock (gPendingMutex);
			gPending.erase (key);
		}
		closeSocket (fd);
	};
	auto failed = [&] (const std::string& why) {
		if (isRequest && !isCancelled (key))
			emit (rpcError (msg["id"], -32603, why));
	};
	auto pass = [&] (const json& answer) {
		if (isRequest && isCancelled (key))
			return;
		if (method == "initialize" && answer.is_object () && answer.contains ("result") && answer["result"].is_object ())
		{
			std::lock_guard<std::mutex> lock (gVersionMutex);
			gNegotiated = answer["result"].value ("protocolVersion", "");
		}
		emit (answer);
	};

	if (!sendAll (fd, headers + body))
	{
		failed ("could not send the request to Cubase");
		finish ();
		return;
	}

	// status line and headers
	std::string buf;
	char chunk[16384];
	size_t headerEnd;
	while ((headerEnd = buf.find ("\r\n\r\n")) == std::string::npos)
	{
		ssize_t n = recv (fd, chunk, sizeof (chunk), 0);
		if (n <= 0)
		{
			failed ("Cubase closed the connection without an answer");
			finish ();
			return;
		}
		buf.append (chunk, (size_t)n);
	}
	std::string head = buf.substr (0, headerEnd);
	buf.erase (0, headerEnd + 4);
	int status = 0;
	sscanf (head.c_str (), "HTTP/%*s %d", &status);
	std::string contentType;
	long long contentLength = -1;
	for (size_t pos = head.find ("\r\n"); pos != std::string::npos;)
	{
		size_t next = head.find ("\r\n", pos + 2);
		std::string line = head.substr (pos + 2, next == std::string::npos ? std::string::npos : next - pos - 2);
		size_t colon = line.find (':');
		if (colon != std::string::npos)
		{
			std::string name = lower (line.substr (0, colon)), value = line.substr (colon + 1);
			value.erase (0, value.find_first_not_of (' '));
			if (name == "content-type")
				contentType = lower (value);
			else if (name == "content-length")
				contentLength = atoll (value.c_str ());
		}
		pos = next;
	}

	if (contentType.find ("text/event-stream") != std::string::npos)
	{
		// SSE: one JSON-RPC message per event, in its data lines
		bool gotAnswer = false;
		for (;;)
		{
			size_t end;
			while ((end = buf.find ("\n\n")) != std::string::npos || (end = buf.find ("\r\n\r\n")) != std::string::npos)
			{
				std::string event = buf.substr (0, end);
				buf.erase (0, end + (buf.compare (end, 4, "\r\n\r\n") == 0 ? 4 : 2));
				std::string data;
				size_t p = 0;
				while (p < event.size ())
				{
					size_t nl = event.find ('\n', p);
					std::string line = event.substr (p, nl == std::string::npos ? std::string::npos : nl - p);
					if (!line.empty () && line.back () == '\r')
						line.pop_back ();
					if (line.rfind ("data:", 0) == 0)
					{
						std::string d = line.substr (5);
						if (!d.empty () && d[0] == ' ')
							d.erase (0, 1);
						data += (data.empty () ? "" : "\n") + d;
					}
					if (nl == std::string::npos)
						break;
					p = nl + 1;
				}
				if (data.empty ())
					continue;
				auto m = json::parse (data, nullptr, false);
				if (m.is_discarded ())
					continue;
				if (m.contains ("id") && !m.contains ("method"))
					gotAnswer = true;
				pass (m);
			}
			ssize_t n = recv (fd, chunk, sizeof (chunk), 0);
			if (n <= 0)
				break;
			buf.append (chunk, (size_t)n);
		}
		if (!gotAnswer)
			failed ("the connection to Cubase ended before the answer");
		finish ();
		return;
	}

	while (contentLength < 0 || (long long)buf.size () < contentLength)
	{
		ssize_t n = recv (fd, chunk, sizeof (chunk), 0);
		if (n <= 0)
			break;
		buf.append (chunk, (size_t)n);
	}
	if (status == 202 || (buf.empty () && status < 300))
	{
		finish ();
		return;
	}
	auto answer = json::parse (buf, nullptr, false);
	if (!answer.is_discarded () && (answer.is_object () || answer.is_array ()))
	{
		if (answer.is_object () && isRequest && answer.contains ("error") && answer.value ("id", json ()).is_null ())
			answer["id"] = msg["id"]; // transport-level errors carry no id
		if (!(answer.is_object () && answer.value ("id", json ()).is_null () && !answer.contains ("method")))
			pass (answer);
	}
	else
		failed ("HTTP " + std::to_string (status) + " from Cubase: " + buf.substr (0, 200));
	finish ();
}

static void usage ()
{
	printf ("cubase-mcp-stdio %s: connects an MCP client that speaks stdio to Cubase MCP inside Cubase.\n\n"
	        "usage: cubase-mcp-stdio [--port N]\n\n"
	        "  --port N    port of the extension (default: CUBASE_MCP_PORT or 7720)\n"
	        "  CUBASE_MCP_KEY  the client's key from access.json, for a mode above the default\n"
	        "  --version   print the version\n",
	        CUBASE_MCP_VERSION_STR);
}

/** the deepest nesting of arrays and objects in a JSON text (strings skipped) */
static int nesting (const std::string& s)
{
	int depth = 0, most = 0;
	bool inString = false;
	for (size_t i = 0; i < s.size (); ++i)
	{
		char c = s[i];
		if (inString)
		{
			if (c == '\\')
				++i;
			else if (c == '"')
				inString = false;
		}
		else if (c == '"')
			inString = true;
		else if (c == '[' || c == '{')
			most = std::max (most, ++depth);
		else if (c == ']' || c == '}')
			--depth;
	}
	return most;
}

#ifdef _WIN32
int bridgeMain (int argc, char** argv)
#else
int main (int argc, char** argv)
#endif
{
#ifdef _WIN32
	if (!startSockets ()) return 1;
#else
	signal (SIGPIPE, SIG_IGN);
#endif
	if (const char* e = getenv ("CUBASE_MCP_PORT"))
		if (int p = atoi (e); p > 0 && p < 65536)
			gPort = p;
	for (int i = 1; i < argc; ++i)
	{
		std::string a = argv[i];
		if (a == "--version")
		{
			printf ("%s\n", CUBASE_MCP_VERSION_STR);
			return 0;
		}
		if (a == "--help" || a == "-h")
		{
			usage ();
			return 0;
		}
        if (a == "--cubase" && i + 1 < argc)
        {
            gHostMajor = CubaseMcp::HostImage::majorSelector (argv[++i]);
            if (!gHostMajor) { fprintf (stderr, "Invalid Cubase major version\n"); return 2; }
            continue;
        }
		if (a == "--port" && i + 1 < argc)
		{
			int p = atoi (argv[++i]);
			if (p <= 0 || p >= 65536)
			{
				fprintf (stderr, "cubase-mcp-stdio: invalid port %s\n", argv[i]);
				return 2;
			}
			gPort = p;
			continue;
		}
		fprintf (stderr, "cubase-mcp-stdio: unknown argument %s\n", a.c_str ());
		usage ();
		return 2;
	}

	std::string line;
	while (std::getline (std::cin, line))
	{
		if (line.find_first_not_of (" \t\r") == std::string::npos)
			continue;
		if (nesting (line) > 64) // the copies and dumps below recurse: a deep message would end the bridge
		{
			emit (rpcError (nullptr, -32700, "parse error: JSON nested more than 64 levels deep"));
			continue;
		}
		auto msg = json::parse (line, nullptr, false);
		if (msg.is_discarded ())
		{
			emit (rpcError (nullptr, -32700, "parse error"));
			continue;
		}
		if (msg.is_object () && msg.value ("method", json ()) == "initialize")
		{ // before the next line: the requests after it carry the client's name (and with it its access mode)
			forward (std::move (msg));
			continue;
		}
		if (msg.is_array ()) // batch (protocol versions before 2025-06-18): one message after the other
		{
			std::thread ([msg] {
				for (auto& m : msg)
					forward (m);
			}).detach ();
			continue;
		}
		std::thread (forward, std::move (msg)).detach ();
	}

	// stdin closed: the client is gone, cancel what still runs
	std::vector<std::pair<std::string, Pending>> running;
	bool any = false;
	{
		std::lock_guard<std::mutex> lock (gPendingMutex);
		for (auto& [id, p] : gPending)
		{
			p.cancelled = true, any = true;
			if (p.modern) // under the lock: a request that ends erases itself before it closes its socket
				shutdown (p.fd, SHUT_RDWR);
			else
				running.emplace_back (id, p);
		}
	}
	for (auto& [id, p] : running)
		forward ({{"jsonrpc", "2.0"},
		          {"method", "notifications/cancelled"},
		          {"params", {{"requestId", json::parse (id)}, {"reason", "client closed stdin"}}}});
	if (any)
		std::this_thread::sleep_for (std::chrono::milliseconds (300));
	fflush (stdout);
	_exit (0);
}
