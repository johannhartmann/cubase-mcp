// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "nlohmann/json.hpp"
#include <functional>
#include <string>
#include <vector>

namespace FeatureDiagnostics {
using json = nlohmann::json;

// A read can be the first call of a virtual method. Collect its state afterwards,
// even if the call failed. Only registered dependency names may leave the process.
inline json inspect (const std::function<void ()>& read, const std::function<json ()>& states)
{
	bool failed = false;
	if (read)
		try { read (); }
		catch (const std::exception&) { failed = true; }
	json result = {{"internals", json::object ()}};
	std::vector<std::string> missing;
	std::string list;
	const json current = states ();
	for (auto& [id, state] : current.items ())
	{
		if (state != "not_used_yet")
			result["internals"][id] = state;
		if (state == "missing")
		{
			missing.push_back (id);
			list += (list.empty () ? "" : ", ") + id;
		}
	}
	if (read)
		result["read_check"] = failed ? "failed" : "passed";
	if (!missing.empty () || failed)
	{
		result["status"] = "partial";
		std::string why = failed ? "The read-only check failed. " : "";
		if (!missing.empty ())
		{
			result["missing"] = missing;
			why += "Missing dependencies: " + list + ". ";
		}
		result["reason"] = why + "Other operations in this group may still work. Check the individual tool result.";
	}
	return result;
}
} // namespace FeatureDiagnostics
