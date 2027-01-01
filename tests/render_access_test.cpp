// SPDX-License-Identifier: Apache-2.0
// Exercise the real access file, request key and render poll without a Cubase host.
#include "tool_access.h"
#include "tools.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace CubaseMcp::Tools {
// Like tools.cpp, only the request thread knows the client label.
static thread_local std::string label;
std::string client () { return label; }
}

void testRenderAccess (void (*check) (const char*, bool))
{
	using namespace CubaseMcp::Tools;
	namespace fs = std::filesystem;
	using json = nlohmann::json;
	const auto home = fs::temp_directory_path () / ("cubase-mcp-access-" +
	    std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ()));
	if (!fs::create_directory (home)) throw std::runtime_error ("cannot isolate test policy");
#ifdef _WIN32
	if (_wputenv_s (L"LOCALAPPDATA", home.c_str ()) || _putenv_s ("CUBASE_MCP_ACCESS", ""))
		throw std::runtime_error ("cannot set test profile");
	const auto file = home / "cubase-mcp/access.json";
#else
	if (setenv ("HOME", home.c_str (), 1) || unsetenv ("CUBASE_MCP_ACCESS"))
		throw std::runtime_error ("cannot set test profile");
	const auto file = home / "Library/Application Support/cubase-mcp/access.json";
#endif
	fs::create_directories (file.parent_path ());
	auto modified = fs::file_time_type::clock::now ();
	auto write = [&] (const json& policy) {
		std::ofstream out (file);
		out.exceptions (std::ios::badbit | std::ios::failbit);
		out << policy;
		out.close ();
		fs::last_write_time (file, modified += std::chrono::seconds (2));
	};
	const std::string key = "test-key-0123456789";
	json policy = {{"default", "paused"}, {"clients", {{"codex", "full"}}}, {"keys", {{"codex", key}}}};
	write (policy);
	label = "Codex 1.0";
	setClientKey (key);
	CallContext call;
	const RenderPauseCheck render;
	auto poll = [&] {
		std::thread worker ([&] { render.poll (call); });
		worker.join ();
		return call.cancelled.load ();
	};
	std::string save;
	check ("#140: keyed export admitted", accessRefusal ("export_mix", false, {}, save).empty () && !clientPaused ());
	check ("paused default suspends only background polling", backgroundPaused () && !globallyPaused ());
	check ("#140: render worker retains the request grant", !poll ());
	setClientKey ("wrong");
	check ("wrong key denied at admission", !accessRefusal ("export_mix", false, {}, save).empty () && clientPaused ());
	check ("another request cannot change an active render's identity", !poll ());
	setClientKey (key);
	policy["keys"]["codex"] = "replacement-key-012345";
	write (policy);
	check ("key rotation revokes a running export", poll ());
	check ("access revocation still returns an error to the caller", call.accessStopped && !call.withdrawn);
	policy["keys"]["codex"] = key;
	policy["default"] = "observe";
	write (policy);
	check ("observe permits polling and cannot undo cancellation", !backgroundPaused () && poll ());
	call.cancelled = false;
	call.accessStopped = false;
	policy["clients"]["codex"] = "paused";
	write (policy);
	check ("per-client pause stops the render with polling enabled", !backgroundPaused () && poll ());
	call.cancelled = false;
	policy["clients"]["codex"] = "full";
	policy["paused"] = true;
	write (policy);
	check ("global pause stops a granted export and polling", globallyPaused () && backgroundPaused () && poll ());
	check ("pause still returns an error to the caller", call.accessStopped && !call.withdrawn);
	call.withdraw ();
	check ("client cancellation wins even after a policy stop", call.withdrawn && call.cancelled);
	fs::remove_all (home);
}
