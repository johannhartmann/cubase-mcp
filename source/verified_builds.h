// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The Cubase builds on which a version of the extension passed the live suite: the one source for the runtime
// report (Compat::verifiedBuild) and the table in docs/compatibility.md (scripts/check_compat_table.py compares
// them in CI). Pure data and matching, no Cubase (tested in tests/unit_test.cpp).
#pragma once
#include <string>

namespace Compat {

/** A Cubase build on which a version of the extension passed the live suite. Informational: it turns "untested"
 *  into "verified" in the feature report and enables or disables nothing. */
struct Verified
{
	const char* version;   // Cubase CFBundleVersion
	const char* uuid;      // LC_UUID of its executable (arm64)
	const char* extension; // the cubase-mcp version that was checked: verified only for exactly this one
	const char* commit;    // the commit the checked build was made from
	const char* date;
	const char* suite;     // what was run, with the result
	const char* source;    // scripts/source_hash.py of that commit: the build's sources (verified_builds.h aside)
};

inline const Verified kVerified[] = {
    {"16.0.5.174", "650CCC20-0E17-32CD-904B-E153A0F9B983", "1.0.0", "5b3656b", "2026-12-15",
     "tests/live_test.py: 229 checks, 0 failures; protocol and stdio tests against the extension; companion-live-test: 17 checks, 0 failures",
     "aae3fdc73e39"},
};

/** The entry for this Cubase build, this extension version and these sources, or null (issue #43: a newer extension
 *  on the same Cubase build is not verified by the older one's run, not even under the same version number). */
inline const Verified* verifiedFor (bool inCubase, const std::string& uuid, const std::string& extension, const std::string& source)
{
	if (!inCubase)
		return nullptr;
	for (auto& v : kVerified)
		if (uuid == v.uuid && extension == v.extension && source == v.source)
			return &v;
	return nullptr;
}

/** An entry for this Cubase build with another extension (another version, or the same version from other sources:
 *  to say what was verified instead), or null. */
inline const Verified* verifiedWithOtherVersion (bool inCubase, const std::string& uuid, const std::string& extension, const std::string& source)
{
	if (!inCubase || verifiedFor (inCubase, uuid, extension, source))
		return nullptr;
	const Verified* found = nullptr;
	for (auto& v : kVerified)
		if (uuid == v.uuid)
			found = &v; // the latest row
	return found;
}

} // namespace Compat
