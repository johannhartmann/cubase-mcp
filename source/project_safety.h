// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <stdexcept>

namespace CubaseMcp::ProjectSafety {
using nlohmann::json;
// Select None can leave the old endpoint values in the native range object.
// Do not read them until its type and empty state have been checked.
template<class IsRange, class Empty, class Read>
json editorRange (void* selection, IsRange isRange, Empty empty, Read read)
{
    if (!selection || !isRange (selection) || empty (selection)) return nullptr;
    return read (selection);
}

// Only a unique project can substitute for an unresolved activeProject receiver.
template<class Count, class First>
auto uniqueProject (Count count, First first) -> decltype (first ())
{
    const auto n = count ();
    if (n == 0) return nullptr;
    if (n != 1) throw std::runtime_error ("cannot identify the active project from project count");
    auto project = first ();
    if (!project) throw std::runtime_error ("projectAt(0) returned null for the only open project");
    return project;
}

struct FollowFailure : std::runtime_error
{
    json pending;
    FollowFailure (const std::string& reason, const json& tracks)
    : std::runtime_error (reason + (tracks.empty () ? ". Follow modes and pitches verified after rollback."
        : ". Check follow settings and notes before any undo: " + tracks.dump ())), pending (tracks) {}
};

// Only a difference from the MCP-applied state is evidence of an intervening edit.
inline bool soloConflict (const json& applied, const std::string& id, bool live)
{
    return applied.contains (id) && applied.at (id) != live;
}

inline std::string previewOutcome (bool restored, int left, const std::string& revision)
{
    if (!restored) return "Recovery incomplete. Inspect the part and preview recovery details before editing.";
    if (left) return "The original notes were restored. Preview steps remain in Cubase history.";
    return "Nothing was changed: each candidate was written, rendered and undone. Listen to the files; apply: <id> with revision " +
           revision + " keeps one (one undo step). Note ids of the part may be new after the undo.";
}

inline json failedChange (int steps, bool unchanged, const json& before)
{
    if (steps > 0) return {{"kind", "undo"}, {"undo_steps", steps}};
    if (unchanged) return {{"kind", "unchanged"}};
    json r = {{"kind", "unknown"}};
    if (!before.is_null ()) r["before"] = before;
    return r;
}

// Include only requested controls that actually moved. Never guess a missing baseline.
inline json mixerFailure (const json& args, const json& before, const json& after)
{
    if (!before.contains ("id") || before.at ("id") != after.value ("id", json ()))
        return failedChange (0, false, before);
    json restore = {{"track", before.at ("id")}};
    for (auto k : {"volume_db", "pan", "mute", "solo", "output", "automation_read", "automation_write"})
    {
        if (!args.contains (k)) continue;
        if (!before.contains (k) && !after.contains (k)) continue;
        if (!before.contains (k) || !after.contains (k)) return failedChange (0, false, before);
        if (before.at (k) != after.at (k)) restore[k] = before.at (k);
    }
    if (restore.size () == 1) return failedChange (0, true, before);
    return {{"kind", "restore"}, {"undo_steps", 0},
            {"restore", json::array ({{{"tool", "set_mixer"}, {"arguments", restore}}})}};
}

inline std::string explanation (const json& recovery)
{
    if (recovery.contains ("check_tracks")) return "Check notes and follow settings. Undo alone cannot restore the follow mode.";
    if (recovery.at ("kind") == "restore")
        return "Some controls changed. Review the change set before reverting: " + recovery.at ("restore").dump ();
    if (recovery.at ("kind") == "undo")
    {
        const auto count = recovery.at ("undo_steps").dump ();
        return "this call recorded " + count + " undo step(s) before it failed; undo with steps: " + count + " takes them back.";
    }
    if (recovery.at ("kind") == "unchanged") return "nothing to take back.";
    if (recovery.contains ("before"))
        return "no undo step was recorded. If anything changed, these were the values before the call: " + recovery.at ("before").dump ();
    return "no undo step was recorded. Check the project before retrying.";
}

// Only the selective path deletes individual tracks. Native undo has its own ownership check.
inline std::string keepReason (const json& track)
{
    if (track.contains ("unrecognized")) return "it contains unrecognized material";
    if (track.contains ("inspection_incomplete")) return "its contents could not be fully checked";
    if (track.contains ("versions") && track.at ("versions").size () > 1) return "it has other Track Versions";
    if (track.value ("child_tracks", 0) > 0) return "it contains child tracks";
    if (track.value ("type", "") == "folder") return {};
    if (!track.contains ("parts") || !track.at ("parts").is_array ()) return "the part list is unavailable";
    if (!track.at ("parts").empty ()) return "it still contains parts";
    return {};
}
} // namespace CubaseMcp::ProjectSafety
