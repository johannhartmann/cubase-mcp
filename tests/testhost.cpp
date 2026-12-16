// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// cubase-mcp-testhost: runs the MCP server outside Cubase. Cubase itself is stubbed: project tools answer
// "not connected", so the transport, JSON-RPC handling, tool list and argument checks can be tested.
// Usage: cubase-mcp-testhost [port]   (default 7799)
#include "host_bridge.h"
#include "introspect.h"
#include "mcp_server.h"

#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

using namespace CubaseMcp;

namespace CubaseMcp {

void log (const char* fmt, ...)
{
	va_list ap;
	va_start (ap, fmt);
	fprintf (stderr, "[testhost] ");
	vfprintf (stderr, fmt, ap);
	fprintf (stderr, "\n");
	va_end (ap);
}

struct HostBridge::Impl {};
HostBridge& HostBridge::instance ()
{
	static HostBridge b;
	return b;
}
bool HostBridge::hasHost () const { return false; }
RequestResult HostBridge::request (const std::string&, double)
{
	RequestResult r;
	r.error = "not connected to Cubase (test host)";
	return r;
}

namespace Introspect {
Steinberg::FUnknown* lookup (const std::string&) { return nullptr; }
std::string className (const void*) { return {}; }
void* subobject (const void*, const std::string&) { return nullptr; }
bool readSafe (const void*, void*, size_t) { return false; }
bool runGuarded (const std::function<void ()>& fn, std::string& error)
{
	try
	{
		fn ();
		return true;
	}
	catch (const std::exception& e)
	{
		error = e.what ();
		return false;
	}
}
static nlohmann::json notConnected () { return {{"error", "not connected to Cubase (test host)"}}; }
nlohmann::json command (const std::string&, const std::string&, bool, const std::function<std::string ()>&) { return notConnected (); }
nlohmann::json listCommands (const std::string&, int) { return notConnected (); }
nlohmann::json describe (const std::string&) { return notConnected (); }
nlohmann::json queryInterfaces (const std::string&, const nlohmann::json&) { return notConnected (); }
nlohmann::json vtable (const std::string&, int, int) { return notConnected (); }
nlohmann::json call (const std::string&, int, const nlohmann::json&, const std::string&, const std::string&, bool) { return notConnected (); }
nlohmann::json adopt (const std::string&) { return notConnected (); }
nlohmann::json readMemory (const std::string&, int) { return notConnected (); }
nlohmann::json writeMemory (const std::string&, const std::string&) { return notConnected (); }
nlohmann::json create (const std::string&) { return notConnected (); }
nlohmann::json project () { return notConnected (); }
nlohmann::json children (const std::string&, int) { return notConnected (); }
nlohmann::json watch (const std::string&, bool) { return notConnected (); }
nlohmann::json events (int) { return notConnected (); }
} // namespace Introspect
namespace Watch {
unsigned long long handEdits (bool) { return 0; }
void settleClientChange () {} // no watcher outside Cubase
} // namespace Watch
} // namespace CubaseMcp

int main (int argc, char** argv)
{
	setenv ("CUBASE_MCP_PORT", argc > 1 ? argv[1] : "7799", 1);
	mcpServerAcquire ();
	pause ();
	return 0;
}
