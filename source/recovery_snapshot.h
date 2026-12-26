// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstddef>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace CubaseMcp::RecoverySnapshot {

// Only for computing EXPECTED undo states. Never cache the live side of a comparison.
// Store the original quantized fields, never Cubase objects or edit contexts.
struct Notes
{
    using Key = std::tuple<std::string, std::string, double, double>; // track, part, start, end
    using Fields = std::vector<long long>;
    std::map<Key, Fields> parts;
    std::string project, changeSet, timing;
    unsigned long long edits = 0;

    static bool supported (const std::string& tool)
    {
        return tool == "add_track" || tool == "write_notes" || tool == "set_mixer" ||
               tool == "set_plugin_params" || tool == "set_instrument";
    }

    void prepare (const std::string& id, const std::string& set, const std::string& map,
                  unsigned long long hand, const std::string& written)
    {
        if (id.empty () || set.empty () || id != project || set != changeSet || map != timing || edits != hand)
            parts.clear ();
        project = id;
        changeSet = set;
        timing = map;
        edits = hand;
        if (written.empty ()) return;
        for (auto it = parts.begin (); it != parts.end (); )
        {
            if (std::get<0> (it->first) == written)
                it = parts.erase (it);
            else
                ++it;
        }
    }
};

inline constexpr std::size_t channelBatch = 4;
} // namespace CubaseMcp::RecoverySnapshot
