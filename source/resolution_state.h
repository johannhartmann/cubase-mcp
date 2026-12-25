// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <map>
#include <string>
namespace Abi {
// Cache keys and diagnostics describe the same dependency/receiver variant.
struct ResolutionState {
    struct Outcome { std::string state, reason; };
    std::map<std::string, std::map<uintptr_t, Outcome>> entries;
    void set(const std::string& id, uintptr_t receiver, std::string state, std::string reason = {}) {
        entries[id][receiver] = {std::move(state), std::move(reason)};
    }
    nlohmann::json record(const std::string& id) const {
        auto it = entries.find(id);
        if (it == entries.end()) return {{"state", "not_used_yet"}};
        nlohmann::json variants = nlohmann::json::array();
        std::string state, reason;
        size_t resolved = 0, missing = 0;
        for (const auto& pair : it->second) {
            const auto& outcome = pair.second;
            variants.push_back({{"state", outcome.state}, {"reason", outcome.reason}});
            if (outcome.state == "missing") { ++missing; reason = outcome.reason; }
            else { ++resolved; state = outcome.state; }
        }
        // Missing on one receiver is not erased by success on another.
        return {{"state", missing ? "missing" : state}, {"partial", missing && resolved},
                {"reason", reason}, {"variants", variants}};
    }
};
}
