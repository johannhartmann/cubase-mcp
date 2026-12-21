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
	const auto p = fs::u8path (path); // a std::string would be read in the ANSI code page
	auto time = fs::last_write_time (p, ec);
	if (ec) return false;
	st.st_size = fs::file_size (p, ec);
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

namespace WinFiles {
struct Handle
{
	HANDLE value;
	explicit Handle (HANDLE h) : value (h) {}
	Handle (const Handle&) = delete;
	Handle& operator= (const Handle&) = delete;
	~Handle () { if (value != INVALID_HANDLE_VALUE) CloseHandle (value); }
	explicit operator bool () const { return value != INVALID_HANDLE_VALUE; }
};

inline bool missing (DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }

inline bool writable (const std::string& path, bool directory)
{
	auto p = std::filesystem::u8path (path);
	Handle h (CreateFileW (p.c_str (), directory ? FILE_ADD_FILE : FILE_WRITE_DATA,
	                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
	                       directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	if (!h) return !directory && missing (GetLastError ());
	BY_HANDLE_FILE_INFORMATION info {};
	return directory || (GetFileInformationByHandle (h.value, &info) &&
	                     !(info.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)));
}

inline HANDLE openRead (const std::filesystem::path& path)
{
	// Open directories too, so the caller can distinguish "not a file" from a missing path. A link is followed, as
	// on macOS; a file another program has open (Cubase writing it) is read all the same.
	return CreateFileW (path.c_str (), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
	                    FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

inline bool regular (HANDLE h, BY_HANDLE_FILE_INFORMATION& info)
{
	return GetFileType (h) == FILE_TYPE_DISK && GetFileInformationByHandle (h, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline uint64_t combine (DWORD high, DWORD low) { return (uint64_t (high) << 32) | low; }

inline void writeNew (const std::string& path, const std::string& data)
{
	Handle h (CreateFileW (std::filesystem::u8path (path).c_str (), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!h) throw std::runtime_error ("cannot create " + path + " (Windows error " + std::to_string (GetLastError ()) + ")");
	DWORD n = 0;
	if (data.size () > MAXDWORD || !WriteFile (h.value, data.data (), DWORD (data.size ()), &n, nullptr) ||
	    n != data.size () || !FlushFileBuffers (h.value))
	{
		// Delete only the file created by this handle, even if a parent folder was renamed.
		FILE_DISPOSITION_INFO remove {TRUE};
		SetFileInformationByHandle (h.value, FileDispositionInfo, &remove, sizeof remove);
		throw std::runtime_error ("cannot write " + path);
	}
}

/** What tells one file at a path from another put there later: volume, file index and change time. A replaced file
 *  differs even when its size and modification time were set back. "" if the file cannot be opened. */
inline std::string identity (const std::string& path)
{
	Handle h (CreateFileW (std::filesystem::u8path (path).c_str (), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
	BY_HANDLE_FILE_INFORMATION info {};
	FILE_BASIC_INFO basic {};
	if (!h || !GetFileInformationByHandle (h.value, &info) || !GetFileInformationByHandleEx (h.value, FileBasicInfo, &basic, sizeof basic))
		return "";
	return std::to_string (info.dwVolumeSerialNumber) + ":" + std::to_string (combine (info.nFileIndexHigh, info.nFileIndexLow)) + ":" +
	       std::to_string ((long long)basic.ChangeTime.QuadPart);
}
} // namespace WinFiles

inline std::vector<std::filesystem::path> windowsPluginRoots ()
{
	using std::filesystem::path;
	std::vector<path> dirs;
	if (auto p = _wgetenv (L"CommonProgramFiles")) dirs.push_back (path (p) / "VST3");
	if (auto p = _wgetenv (L"LOCALAPPDATA")) dirs.push_back (path (p) / "Programs/Common/VST3");
	wchar_t exe[32768] {};
	if (GetModuleFileNameW (nullptr, exe, 32768)) dirs.push_back (path (exe).parent_path () / "Components");
	return dirs;
}

inline std::filesystem::path windowsData ()
{
	auto home = _wgetenv (L"LOCALAPPDATA"); // wide: a user folder outside the ANSI code page stays intact
	if (!home || !*home) throw std::runtime_error ("LOCALAPPDATA unavailable");
	return std::filesystem::path (home) / "cubase-mcp";
}
