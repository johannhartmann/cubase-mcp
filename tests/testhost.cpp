// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// cubase-mcp-testhost: runs the MCP server outside Cubase. Cubase itself is stubbed: project tools answer
// "not connected", so the transport, JSON-RPC handling, tool list and argument checks can be tested.
// Usage: cubase-mcp-testhost [port]   (default 7799)
#include "host_bridge.h"
#include "host_safety.h"
#include "introspect.h"
#include "mcp_server.h"
#include "watch.h"

#include <csignal>
#include <exception>
#include <execinfo.h>
#include <typeinfo>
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
// A blocked main thread is simulated with CUBASE_MCP_TEST_MAIN_SILENT_MS (how long it has been silent)
MainThreadState mainThreadState ()
{
	MainThreadState s;
	if (const char* e = getenv ("CUBASE_MCP_TEST_MAIN_SILENT_MS"))
		s.silentMs = atoll (e);
	return s;
}
std::string mainThreadRefusal ()
{
	auto s = mainThreadState ();
	return s.silentMs < kMainStalledMs ? "" : "Cubase's main thread has not answered for " + std::to_string (s.silentMs / 1000) +
	                                              " s (test host): nothing was sent to it and nothing was changed.";
}
bool runGuarded (const std::function<void ()>& fn, std::string& error)
{
	if (std::string why = mainThreadRefusal (); !why.empty ())
	{
		error = why;
		return false;
	}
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
unsigned long long revision () { return 0; }
nlohmann::json status () { return {{"enabled", false}, {"running", false}}; }
unsigned long long handEdits (bool) { return 0; }
void settleClientChange () {} // no watcher outside Cubase
void observeProject () {}
std::unique_lock<std::timed_mutex> lockObservedProject (const std::string&, const std::function<void ()>&) {
    throw std::runtime_error ("project observation unavailable outside Cubase");
}
} // namespace Watch
} // namespace CubaseMcp

/** A crash of the test host says where: the exception if there is one, and the call stack (CI has no debugger). */
static void onTerminate ()
{
	fprintf (stderr, "[testhost] terminate called");
	if (auto e = std::current_exception ())
		try
		{
			std::rethrow_exception (e);
		}
		catch (const std::exception& x)
		{
			fprintf (stderr, ": %s: %s", typeid (x).name (), x.what ());
		}
		catch (...)
		{
			fprintf (stderr, ": a non-standard exception");
		}
	else
		fprintf (stderr, " without an exception (a joinable std::thread destroyed or assigned?)");
	fprintf (stderr, "\n");
	void* frames[64];
	backtrace_symbols_fd (frames, backtrace (frames, 64), 2);
	abort ();
}

static void onFault (int sig)
{
	fprintf (stderr, "[testhost] signal %d\n", sig);
	void* frames[64];
	backtrace_symbols_fd (frames, backtrace (frames, 64), 2);
	signal (sig, SIG_DFL);
	raise (sig);
}

int main (int argc, char** argv)
{
	std::set_terminate (onTerminate);
	signal (SIGABRT, onFault); // abort () from the C++ runtime or an assertion
	signal (SIGILL, onFault);
	signal (SIGTRAP, onFault);
	setenv ("CUBASE_MCP_PORT", argc > 1 ? argv[1] : "7799", 1);
	mcpServerAcquire ();
	// The fixture only sets the latch. Triggering a real memory fault is unsafe.
	if (argc == 3 && std::string (argv[2]) == "--lifecycle")
	{
		while (int command = getchar ())
		{
			if (command == EOF || command == 'q') break;
			if (command == 'f') HostSafety::restartRequired = true;
			puts ("ready");
			fflush (stdout);
		}
		mcpServerRelease ();
		return 0;
	}
	// pause () returns after every caught signal (on the macOS 15 CI runner one arrives when afconvert's child process
	// ends); returning from main would destroy the running server in exit (). The host ends when it is killed.
	for (;;)
		pause ();
}
