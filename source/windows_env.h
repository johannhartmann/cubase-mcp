// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifdef _WIN32
#include <cstdlib>
#include <filesystem>
#include <string>

namespace CubaseMcp {
std::filesystem::path userDocuments ();
/** An environment variable as UTF-8 (a user folder with characters outside the ANSI code page stays intact); empty if
 *  it is not set. The name is ASCII. */
inline std::string envUtf8 (const char* name)
{
	std::wstring wide (name, name + strlen (name));
	const wchar_t* v = _wgetenv (wide.c_str ());
	return v && *v ? std::filesystem::path (v).u8string () : std::string ();
}
} // namespace CubaseMcp
#endif
