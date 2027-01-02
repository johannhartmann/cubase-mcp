// SPDX-License-Identifier: Apache-2.0
#include <string>
#include "windows_codec.h"
#include <fstream>
#include <iostream>

int main ()
{
	namespace fs = std::filesystem;
	using namespace CubaseMcp::WindowsCodec;
	const auto root = fs::temp_directory_path () / ("mcp-codecs-" + std::to_string (GetCurrentProcessId ()));
	if (!fs::create_directory (root)) return 1;
	auto check = [] (bool ok, const char* message) {
		if (!ok) throw std::runtime_error (message);
	};
	int result = 0;
	try
	{
		check (!_wputenv_s (L"LOCALAPPDATA", root.c_str ()) && !_wputenv_s (L"ProgramFiles", root.c_str ()) &&
			!_wputenv_s (L"CUBASE_MCP_FFMPEG", L""), "isolating FFmpeg discovery");
		check (encoder ().empty (), "missing encoder must be reported");
		auto missing = root / "not-installed.exe";
		check (!_wputenv_s (L"CUBASE_MCP_FFMPEG", missing.c_str ()), "set missing absolute path");
		auto out = root / "preview.mp3";
		auto error = convert (root / "source.wav", out, "mp3", 128000, [] { return false; });
		check (error.status != 0 && !error.output.empty () && !fs::exists (out), "unavailable encoder produced a preview");
		check (!_wputenv_s (L"CUBASE_MCP_FFMPEG", L"ffmpeg.exe") && encoder ().empty (), "relative override accepted");
		check (!_wputenv_s (L"CUBASE_MCP_FFMPEG", L""), "reset override");
		for (auto path : {root / "ffmpeg/bin/ffmpeg.exe", root / "Microsoft/WinGet/Links/ffmpeg.exe",
		                  windowsData () / "runtime/ffmpeg.exe", windowsData () / "tools/ffmpeg.exe"})
		{
			fs::create_directories (path.parent_path ());
			std::ofstream (path) << "discovery only";
			check (encoder () == path, "encoder discovery order changed");
		}
	}
	catch (const std::exception& e)
	{
		std::cerr << e.what () << '\n';
		result = 1;
	}
	fs::remove_all (root);
	return result;
}
