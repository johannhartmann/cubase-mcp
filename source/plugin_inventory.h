// SPDX-License-Identifier: Apache-2.0
// Local installation checks: no plug-in is loaded and no Cubase project is needed.
#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <vector>

namespace CubaseMcp::PluginInventory {

inline std::string lower (std::string s)
{
	std::transform (s.begin (), s.end (), s.begin (), [] (unsigned char c) { return char (std::tolower (c)); });
	return s;
}

/** requireBinary excludes empty/incomplete bundles and binaries for another platform. This checks installation,
 *  not Cubase's blocklist, licensing or the plug-in's terms of use. */
inline bool installed (const std::vector<std::filesystem::path>& roots, const std::string& plugin, bool requireBinary = false)
{
	namespace fs = std::filesystem;
	const std::string want = lower (plugin);
	for (const auto& root : roots)
	{
		std::error_code ec;
		for (auto it = fs::recursive_directory_iterator (root, fs::directory_options::skip_permission_denied, ec);
		     !ec && it != fs::recursive_directory_iterator (); it.increment (ec))
		{
			const auto path = it->path ();
			const std::string ext = lower (path.extension ().u8string ());
			if (ext != ".vst3" && ext != ".bundle")
				continue;
			it.disable_recursion_pending ();
			const std::string stem = lower (path.stem ().u8string ());
			if (stem != want && stem.rfind (want + " ", 0) != 0 && want.rfind (stem + " ", 0) != 0)
				continue;
			if (!requireBinary)
				return true;
			std::error_code fileError;
			auto binary = [&] (const fs::path& p) {
				return fs::is_regular_file (p, fileError) && fs::file_size (p, fileError) > 0 && !fileError;
			};
#ifdef _WIN32
			if (binary (path)) // VST3 also permits a single DLL with the .vst3 extension
				return true;
#if defined(_M_ARM64EC) || defined(_M_ARM64)
			// Cubase on Windows on Arm is an Arm64EC process: it loads these, but no plain Arm64 module
			const std::vector<std::string> folders {"arm64ec-win", "arm64x-win", "x86_64-win"};
#else
			const std::vector<std::string> folders {"x86_64-win"};
#endif
#else
			const std::vector<std::string> folders {"MacOS"};
#endif
			for (auto& folder : folders)
			{
				std::error_code moduleError;
				for (auto module = fs::directory_iterator (path / "Contents" / folder, fs::directory_options::skip_permission_denied, moduleError);
				     !moduleError && module != fs::directory_iterator (); module.increment (moduleError))
				{
#ifdef _WIN32
					if (lower (module->path ().extension ().u8string ()) != ".vst3")
						continue;
#endif
					if (binary (module->path ()))
						return true;
				}
			}
		}
	}
	return false;
}

} // namespace CubaseMcp::PluginInventory
