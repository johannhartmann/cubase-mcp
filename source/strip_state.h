// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
namespace CubaseMcp {
/** A get_channel_strip state with the strip-wide bypass its modules lead to. While modules are loaded, Cubase sets
 *  modules_bypass itself (on when every loaded module is bypassed), but only a moment after a module was loaded,
 *  unloaded or bypassed. A snapshot taken right after such a call can still hold the old value. */
inline nlohmann::json settledStrip (nlohmann::json strip)
{
	bool loaded = false, all = true;
	for (const auto& m : strip.value ("modules", nlohmann::json::array ()))
	{
		if (!m.value ("module", nlohmann::json ()).is_string ())
			continue;
		if (!m.value ("bypass", nlohmann::json ()).is_boolean ())
			return strip; // no switch to read: keep what Cubase shows
		loaded = true;
		all = all && m["bypass"].get<bool> ();
	}
	if (loaded && strip.contains ("modules_bypass"))
		strip["modules_bypass"] = all;
	return strip;
}
}
