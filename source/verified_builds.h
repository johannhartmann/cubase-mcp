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
	const char* edition;   // the Cubase edition the suite ran in (edition.h: "pro", "artist", "elements" ...): every
	                       // edition is the same executable, so a run in one verifies no other
	const char* extension; // the MCP for Cubase version that was checked: verified only for exactly this one
	const char* commit;    // the commit the checked build was made from
	const char* date;
	const char* suite;     // what was run, with the result
	const char* source;    // scripts/source_hash.py of that commit: the build's sources (verified_builds.h aside)
};

inline const Verified kVerified[] = {
    {"16.0.5.174", "650CCC20-0E17-32CD-904B-E153A0F9B983", "pro", "1.0.0", "5b3656b", "2026-12-15",
     "tests/live_test.py: 229 checks, 0 failures; protocol and stdio tests against the extension; companion-live-test: 17 checks, 0 failures",
     "aae3fdc73e39"},
    {"16.0.5.174", "650CCC20-0E17-32CD-904B-E153A0F9B983", "pro", "0.9.0", "2499a7a", "2026-12-20",
     "tests/live_test.py: 586 checks, 0 failures, 0 warnings; protocol test against the extension", "46f16ef86094"},
    {"16.0.5.174", "650CCC20-0E17-32CD-904B-E153A0F9B983", "pro", "0.9.2", "25f8263", "2026-12-20",
     "tests/live_test.py: 662 checks, 0 failures, 0 warnings; protocol test against the extension", "5d5f1a738bd6"},
};

/** The entry for this Cubase build in this edition, this extension version and these sources, or null (issue #43: a
 *  newer extension on the same Cubase build is not verified by the older one's run, not even under the same version
 *  number; a run in Cubase Pro does not verify Artist, and an unknown edition is verified by no run). */
inline const Verified* verifiedFor (bool inCubase, const std::string& uuid, const std::string& edition, const std::string& extension,
                                    const std::string& source)
{
	if (!inCubase)
		return nullptr;
	for (auto& v : kVerified)
		if (uuid == v.uuid && edition == v.edition && extension == v.extension && source == v.source)
			return &v;
	return nullptr;
}

/** An entry for this Cubase build with another extension (another version, or the same version from other sources)
 *  or in another edition, to say what was verified instead; or null. A row of this edition comes before one of
 *  another edition, the latest row first. */
inline const Verified* verifiedWithOtherVersion (bool inCubase, const std::string& uuid, const std::string& edition,
                                                 const std::string& extension, const std::string& source)
{
	if (!inCubase || verifiedFor (inCubase, uuid, edition, extension, source))
		return nullptr;
	const Verified* found = nullptr;
	for (auto& v : kVerified)
		if (uuid == v.uuid && (!found || edition == v.edition || std::string (found->edition) != edition))
			found = &v; // the latest row, of this edition if there is one
	return found;
}

} // namespace Compat
