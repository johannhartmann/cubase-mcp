// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <filesystem>
#include <stdexcept>
#include <string>
#include <limits>
#include <cstdlib>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

namespace CubaseMcp {
inline void writeAtomic (const std::filesystem::path& path, const std::string& text)
{
	auto fail = [&] { throw std::runtime_error ("cannot write " + path.u8string ()); };
	if (text.size () > static_cast<size_t> ((std::numeric_limits<int>::max) ())) fail ();
	// a temporary file of its own (mkstemp: never an existing file or a link someone placed), then renamed over
#ifdef _WIN32
	std::wstring tmp = path.wstring () + L".XXXXXX";
	int fd = _wmktemp_s (tmp.data (), tmp.size () + 1) ? -1 : _wopen (tmp.c_str (), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
	std::string tmp = path.string () + ".XXXXXX";
	int fd = mkstemp (tmp.data ());
#endif
	if (fd < 0) fail ();
#ifdef _WIN32
	bool ok = _write (fd, text.data (), (unsigned)text.size ()) == (int)text.size ();
#else
	bool ok = write (fd, text.data (), text.size ()) == (ssize_t)text.size ();
#endif
#ifdef _WIN32
	ok = _close (fd) == 0 && ok;
#else
	ok = close (fd) == 0 && ok;
#endif
	std::error_code ec;
	if (ok)
		std::filesystem::rename (tmp, path, ec);
	if (!ok || ec)
	{
		std::filesystem::remove (tmp, ec);
		fail ();
	}
}
}
