// SPDX-License-Identifier: Apache-2.0
#include "windows_env.h"
#include <shlobj.h>
#include <stdexcept>

namespace CubaseMcp {
std::filesystem::path userDocuments ()
{
	PWSTR docs = nullptr;
	if (FAILED (SHGetKnownFolderPath (FOLDERID_Documents, 0, nullptr, &docs)))
		throw std::runtime_error ("Documents folder unavailable");
	std::filesystem::path root (docs);
	CoTaskMemFree (docs);
	return root;
}
}
