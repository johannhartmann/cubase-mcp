// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
namespace CubaseMcp {
// Structured data for both companions. Human-readable summaries are display text only.
inline nlohmann::json changeScope(const nlohmann::json& args) {
    using nlohmann::json;
    json scope = {{"tracks", json::array()}};
    auto add = [&](const json& track) {
        if (!track.is_string() && !track.is_number_integer()) return;
        for (const auto& prior : scope["tracks"]) if (prior == track) return;
        scope["tracks"].push_back(track);
    };
    if (args.contains("track")) add(args["track"]);
    if (args.contains("tracks") && args["tracks"].is_array())
        for (const auto& track : args["tracks"]) add(track);
    for (const char* key : {"from", "to", "start"})
        if (args.contains(key)) scope[key] = args[key];
    return scope;
}
}
