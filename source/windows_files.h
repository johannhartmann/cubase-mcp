// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <filesystem>
#include <ctime>
struct WinFileStat
{
	uintmax_t st_size;
	timespec st_mtimespec;
};

inline bool winFileStat (const std::string& path, WinFileStat& st)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	auto time = fs::last_write_time (path, ec);
	if (ec) return false;
	st.st_size = fs::file_size (path, ec);
	if (ec) return false;
	// MSVC's file clock counts 100 ns ticks since 1601.
	auto ticks = time.time_since_epoch ().count () - 116444736000000000LL;
	st.st_mtimespec = {ticks / 10000000, long (ticks % 10000000 * 100)};
	return true;
}

#include <windows.h>
#undef far
#undef near
#undef interface
#undef small
#include <vector>
inline std::vector<std::filesystem::path> windowsPluginRoots ()
{
	using std::filesystem::path;
	std::vector<path> dirs;
	if (auto p = getenv ("CommonProgramFiles")) dirs.push_back (path (p) / "VST3");
	if (auto p = getenv ("LOCALAPPDATA")) dirs.push_back (path (p) / "Programs/Common/VST3");
	wchar_t exe[32768] {};
	if (GetModuleFileNameW (nullptr, exe, 32768)) dirs.push_back (path (exe).parent_path () / "Components");
	return dirs;
}

inline std::filesystem::path windowsData ()
{
	auto home = getenv ("LOCALAPPDATA");
	if (!home || !*home) throw std::runtime_error ("LOCALAPPDATA unavailable");
	return std::filesystem::path (home) / "cubase-mcp";
}
