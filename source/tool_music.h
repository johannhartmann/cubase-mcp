// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "tool_audio.h"
#include "music_analysis.h"
#include "variations.h"
#include "revoice.h"
namespace CubaseMcp::Tools {
json musicalTrack (const char* type, double from = 0, double duration = 360000.0);
json analyzeHarmony (const json& a);
std::vector<Music::Hit> trackHits (const json& trackRef, const json& a, const char* fromKey, const char* toKey,
                                          const P::TimeMap& tm, std::string* kind, std::vector<std::string>* noteIds = nullptr,
                                          int* mutedLeftOut = nullptr);
double offsetMs (double pos, double off, const P::TimeMap& tm);
json arrangerReading ();
json followJson (const json& r);
json createVariations (const json& a);
}
