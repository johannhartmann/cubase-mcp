// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "windows_files.h"
#include <chrono>
#include <functional>
#include <string>

namespace CubaseMcp::WindowsCodec {

// Only a configured absolute path or a known installation directory. Never
// search the working directory (which may be an untrusted project folder).
inline std::filesystem::path encoder ()
{
	namespace fs = std::filesystem;
	if (const auto* p = _wgetenv (L"CUBASE_MCP_FFMPEG"); p && *p)
		return fs::path (p).is_absolute () ? fs::path (p) : fs::path ();
	// The installer replaces runtime/ as a unit. Keep tools/ independent
	// across upgrades and support existing installations in runtime/.
	auto base = windowsData ();
	std::error_code ec;
	for (const auto& file : {base / "tools/ffmpeg.exe", base / "runtime/ffmpeg.exe",
	                         base.parent_path () / "Microsoft/WinGet/Links/ffmpeg.exe"})
		if (file.is_absolute () && fs::is_regular_file (file, ec)) return file;
	if (const auto* p = _wgetenv (L"ProgramFiles"))
	{
		auto file = fs::path (p) / "ffmpeg/bin/ffmpeg.exe";
		if (file.is_absolute () && fs::is_regular_file (file, ec)) return file;
	}
	return {};
}

struct Result
{
	int status = -1;
	std::string output;
	bool timedOut = false;
};

inline Result convert (const std::filesystem::path& input, const std::filesystem::path& output,
                       const std::string& codec, int bitrate, const std::function<bool ()>& cancelled)
{
	auto exe = encoder ();
	if (!exe.is_absolute () || !input.is_absolute () || !output.is_absolute ())
		return {-1, "Absolute paths required"};
	auto quoted = [] (const std::filesystem::path& p) {
		const auto& s = p.native ();
		if (s.find_first_of (L"\"\r\n") != s.npos || s.find (L'\0') != s.npos ||
		    s.empty () || s.back () == L'\\') throw std::runtime_error ("Invalid codec file name");
		return L"\"" + s + L"\"";
	};
	// No shell, inherited handles or prompts. Inputs are our own PCM or
	// encoded previews. Refuse network protocols, video and existing output.
	auto cmd = quoted (exe) + L" -nostdin -loglevel error -n -protocol_whitelist file -i " +
	           quoted (input) + L" -map 0:a:0 -vn -map_metadata -1 -c:a ";
	if (codec == "aac") cmd += L"aac";
	else if (codec == "mp3") cmd += L"libmp3lame";
	else if (codec == "opus") cmd += L"libopus -ar 48000";
	else if (codec == "wav") cmd += L"pcm_f32le";
	else return {-1, "Unknown audio codec"};
	if (bitrate > 0) cmd += L" -b:a " + std::to_wstring (bitrate);
	cmd += L" " + quoted (output);
	STARTUPINFOW si {};
	si.cb = sizeof si;
	PROCESS_INFORMATION pi {};
	if (!CreateProcessW (exe.c_str (), cmd.data (), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
	                     nullptr, nullptr, &si, &pi))
		return {-1, "Cannot start FFmpeg (Windows error " + std::to_string (GetLastError ()) + ")"};
	CloseHandle (pi.hThread);
	auto until = std::chrono::steady_clock::now () + std::chrono::minutes (10);
	Result result;
	for (;;)
	{
		auto wait = WaitForSingleObject (pi.hProcess, 40);
		if (wait == WAIT_OBJECT_0)
		{
			DWORD code;
			if (GetExitCodeProcess (pi.hProcess, &code)) result.status = int (code);
			if (result.status) result.output = "FFmpeg exit " + std::to_string (result.status);
			break;
		}
		result.timedOut = std::chrono::steady_clock::now () >= until;
		if (wait != WAIT_TIMEOUT || result.timedOut || cancelled ())
		{
			TerminateProcess (pi.hProcess, 1);
			WaitForSingleObject (pi.hProcess, 5000);
			break;
		}
	}
	CloseHandle (pi.hProcess);
	return result;
}
} // namespace CubaseMcp::WindowsCodec
