// Which Cubase build we run in and how its internals were found (docs/robustness.md).
// There is no list of allowed builds: every internal is located by its code (abi_resolver.h) on whatever
// build runs, and a feature fails only when something it needs cannot be found unambiguously.
#pragma once

#include "verified_builds.h"
#include "nlohmann/json.hpp"
#include <string>

namespace Compat {

struct Build
{
	bool inCubase = false; // false in the test host
	std::string version;   // CFBundleVersion, e.g. 16.0.5.174
	std::string uuid;      // LC_UUID of the Cubase executable (per architecture)
	std::string arch;      // arm64 / x86_64
};

const Build& build ();

/** The entry for the running Cubase build and this extension version (verified_builds.h), or null when that pair
 *  has not been checked. */
const Verified* verifiedBuild ();
/** An entry for the running Cubase build with another extension version, or null. */
const Verified* verifiedOtherVersion ();
/** this build's source identity (scripts/source_hash.py) */
const char* sourceHash ();

/** Build and the resolution state of every internal used so far (for cubase_status). */
nlohmann::json report ();

} // namespace Compat
