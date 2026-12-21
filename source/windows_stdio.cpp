// SPDX-License-Identifier: Apache-2.0
// Route Cubase 16 to the shared stdio bridge. Cubase 15 and --status use
// the read-only compatibility endpoint, independent of the HTTP listener.
#include "windows_status.h"
#include "version.h"
#include "nlohmann/json.hpp"
#include <iostream>
#include <string>

using json = nlohmann::json;
using namespace CubaseMcp::Windows;

namespace {

int majorVersion (DWORD pid)
{
	HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process) return 0;
	wchar_t path[32768];
	DWORD n = 32768;
	BOOL ok = QueryFullProcessImageNameW (process, 0, path, &n);
	CloseHandle (process);
	if (!ok) return 0;
	const auto* name = wcsrchr (path, L'\\');
	if (!name) return 0;
	if (!_wcsicmp (name + 1, L"Cubase15.exe") || !_wcsicmp (name + 1, L"Cubase 15.exe")) return 15;
	if (!_wcsicmp (name + 1, L"Cubase 16.exe") || !_wcsicmp (name + 1, L"Cubase16.exe")) return 16;
	return 0;
}

json status (int target)
{
	json result = {{"version", CUBASE_MCP_VERSION_STR}, {"connected", false},
	               {"cubase", {{"running_in_cubase", false}}}};
	DWORD selected = 0;
	int version = 0;
	DWORD_PTR best = 0;
	bool ambiguous = false;
	for (HWND h = nullptr; (h = FindWindowExW (HWND_MESSAGE, h, L"Static", endpoint));)
	{
		DWORD pid = 0;
		GetWindowThreadProcessId (h, &pid);
		int major = majorVersion (pid);
		if (!major || (target && major != target)) continue;
		if (selected && pid != selected) { ambiguous = true; break; }
		selected = pid;
		version = major;
		DWORD_PTR flags = 0;
		if (!SendMessageTimeoutW (h, getStatus, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
		                          1500, &flags))
			break;
		if (!(flags & Ready)) continue;
		auto rank = [] (DWORD_PTR f) {
			return 8 * !!(f & Root) + 4 * !!(f & HostClasses) + 2 * !!(f & ProjectHost) + !!(f & ProjectPlugin);
		};
		if (!best || rank (flags) > rank (best)) best = flags;
	}
	if (ambiguous)
		result["note"] = "Multiple hosts detected. Select a single running instance with --cubase 15 or --cubase 16.";
	else if (!selected)
		result["note"] = "Start Cubase and activate Cubase MCP under Project Plug-ins in the right zone.";
	else if (!best)
		result["note"] = "Cubase did not answer the status request. Retry when its UI is responsive.";
	else
	{
		result["connected"] = !!(best & (HostClasses | ProjectHost));
		result["cubase"] = {{"running_in_cubase", true}, {"major", version}, {"pid", selected},
		                    {"entry", best & ProjectPlugin ? "project" : "insert"}};
		result["host_interfaces"] = {{"IProjectPluginHost", !!(best & ProjectHost)}, {"IHostClasses", !!(best & HostClasses)},
		                             {"IProjectInformation", !!(best & ProjectInfo)}, {"IProjectObject2", !!(best & Root)}};
		result["project"] = {{"count", best & CountKnown ? json (best >> countShift) : json (nullptr)},
		                     {"open", best & CountKnown ? json (!!(best & Active)) : json (nullptr)}};
	}
	return result;
}

json dispatch (const json& request, int target)
{
	json id = request.is_object () && request.contains ("id") ? request["id"] : json (nullptr);
	auto error = [&] (int code, const char* message) {
		return json {{"jsonrpc","2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
	};
	if (request.is_discarded ()) return error (-32700, "Parse error");
	if (!request.is_object () || !request.contains ("jsonrpc") || request["jsonrpc"] != "2.0" ||
	    !request.contains ("method") || !request["method"].is_string () ||
	    (request.contains ("id") && !id.is_string () && !id.is_number_integer ()))
		return error (-32600, "Invalid Request");
	if (!request.contains ("id")) return nullptr;
	auto method = request["method"].get<std::string> ();
	auto params = request.value ("params", json::object ());
	if (!params.is_object ()) return error (-32602, "Invalid params");
	json result = json::object ();
	if (method == "initialize")
	{
		auto version = params.value ("protocolVersion", json (nullptr));
		if (!version.is_string ()) return error (-32602, "Missing protocolVersion");
		if (version != "2024-11-05" && version != "2025-03-26" && version != "2025-06-18")
			version = "2025-11-25";
		result = {{"protocolVersion", version}, {"capabilities", {{"tools", json::object ()}}},
		          {"serverInfo", {{"name","cubase-mcp"}, {"version", CUBASE_MCP_VERSION_STR}}}};
	}
	else if (method == "tools/list")
	{
		json tool = {{"name","cubase_status"}, {"description","Check Cubase host interfaces and the active project."},
		             {"inputSchema", {{"type","object"}, {"properties",json::object ()}, {"additionalProperties",false}}},
		             {"annotations", {{"readOnlyHint",true}}}};
		result["tools"] = json::array ({tool});
	}
	else if (method == "tools/call")
	{
		if (!params.contains ("name") || params["name"] != "cubase_status" ||
		    (params.contains ("arguments") && params["arguments"] != json::object ()))
			return error (-32602, "Expected cubase_status with no arguments");
		auto data = status (target);
		result["content"] = json::array ({{{"type","text"}, {"text", data.dump ()}}});
		result["structuredContent"] = data;
	}
	else if (method != "ping")
		return error (-32601, "Method not found");
	return {{"jsonrpc","2.0"}, {"id",id}, {"result",std::move (result)}};
}

} // namespace

int bridgeMain (int, char**);

int main (int argc, char** argv)
{
	if (argc > 1 && std::string (argv[1]) != "--cubase" && std::string (argv[1]) != "--status")
		return bridgeMain (argc, argv);
	bool statusOnly = argc > 1 && std::string (argv[1]) == "--status";
	if (statusOnly) { --argc; ++argv; }
	int target = 0;
	if (argc == 3 && std::string (argv[1]) == "--cubase")
	{
		if (std::string (argv[2]) == "15") target = 15;
		if (std::string (argv[2]) == "16") target = 16;
	}
	if (argc != 1 && !target)
	{
		std::cerr << "Usage: cubase-mcp-stdio [--status] [--cubase 15|16]\n";
		return 2;
	}
	// The shared bridge handles reconnects even when the client starts before Cubase.
	if (!statusOnly && target == 16) return bridgeMain (1, argv);
	if (!statusOnly && !target)
	{ // only a running Cubase 15 needs the read-only endpoint; otherwise the shared bridge, which also answers while
	  // Cubase 16 is not started yet or still loading, and connects once it is
		auto host = status (0);
		if (host["cubase"].value ("major", 0) != 15)
			return bridgeMain (1, argv);
	}
	std::string line;
	while (std::getline (std::cin, line))
	{
		auto response = dispatch (json::parse (line, nullptr, false), target);
		if (!response.is_null ()) std::cout << response.dump () << std::endl;
	}
}
