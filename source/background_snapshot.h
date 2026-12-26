// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "time_map.h"
namespace CubaseMcp::Tools {
ProjectApi::TimeMap watchTimeMap ();
}
namespace CubaseMcp::ProjectApi {
void clearWatchReads ();
nlohmann::json watchSnapshot (const nlohmann::json& track, const TimeMap& tm, bool selection);
}
