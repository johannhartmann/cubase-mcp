// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Whether a change set may be taken back by undoing its steps in Cubase (revert_changes). Pure data, no Cubase: the
// records come from MCP for Cubase's change history (tests/unit_test.cpp calls it directly, issue #46).
#pragma once
#include "nlohmann/json.hpp"
#include <climits>
#include <stdexcept>
#include <string>
#include <vector>

namespace RevertPlan {

/** Restore-only changes validate their target snapshots, not the entire project. */
inline bool needsFingerprint (int undoSteps) { return undoSteps > 0; }

// get_sends omits empty slots. Keep channel identity and all properties of
// the send we would overwrite, irrespective of how other slots changed.
inline nlohmann::json sendSnapshot (const nlohmann::json& channel, int slot)
{
	const auto& sends = channel.at ("sends");
	if (!sends.is_array () || channel.contains ("error"))
		throw std::runtime_error ("cannot verify send state");
	nlohmann::json result = {{"track", channel.at ("track")}, {"send", nullptr}};
	if (channel.contains ("track_id"))
		result["track_id"] = channel.at ("track_id");
	for (const auto& send : sends)
		if (send.at ("slot") == slot)
		{
			if (!result["send"].is_null ())
				throw std::runtime_error ("ambiguous send slot");
			result["send"] = send;
		}
	return result;
}

/** What the check needs of one recorded change. */
struct Rec
{
	int seq = 0;
	std::string set, project, tool;
	std::string recoveryKind;     // "undo", "restore", "unknown", ...
	int undo = 0;                 // undo steps the call recorded
	bool reverted = false;        // taken back already
	bool revertedByUndo = false;  // ... by undoing its steps (else they are still in Cubase's history)
	bool hasRestore = false;      // its recovery can write the old values back
	std::string fpAfter;          // project content fingerprint after the call
	unsigned long long handEdits = 0; // hand edits counted when it finished
};

struct UndoCheck
{
	int firstUndo = INT_MAX;          // the set's oldest change that recorded undo steps
	bool laterUndo = false;           // something else moved Cubase's undo history since then
	std::string laterSet;             // ... in this set (its own change taken back by deleting) or another one
	int undoSteps = 0;                // the steps to undo
	std::string fpEnd;                // the content the set left
	unsigned long long handEditsStart = 0;
	bool restoreNewer = false;        // a restore after the last undo-kind change explains a different fingerprint
};

/** A call that moves Cubase's undo history: one that recorded steps, an undo or redo (0 steps of its own), a Cubase
 *  command whose steps cannot be known (issue #22). */
inline bool movesHistory (const Rec& r)
{
	return r.undo > 0 || r.tool == "undo" || r.tool == "run_command" || r.recoveryKind == "unknown";
}

/** set: the set's records still held (oldest first); history: every record held. Cubase undoes the newest steps of
 *  its history, so undoing this set's steps is right only if every step from its first undo-kind change on is its own:
 *  a step of another call in between (A1, B, A2) would be undone instead of A1. */
inline UndoCheck undoCheck (const std::string& id, const std::vector<Rec>& set, const std::vector<Rec>& history, const std::string& projectNow)
{
	UndoCheck c;
	for (auto& r : set)
		if (!r.reverted && r.undo > 0 && r.seq < c.firstUndo)
			c.firstUndo = r.seq;
	for (auto& r : history)
		if (r.seq > c.firstUndo && movesHistory (r) && !(r.reverted && r.revertedByUndo) && r.project == projectNow)
		{
			if (r.set != id)
				c.laterUndo = true, c.laterSet = r.set;
			else if (r.reverted)
				c.laterUndo = true, c.laterSet = id; // taken back by deletion: its steps and the deletion's are still there
		}
	for (auto& r : set)
		if (!r.reverted)
		{
			c.undoSteps += r.undo;
			if (!r.fpAfter.empty ())
				c.fpEnd = r.fpAfter;
			if (r.seq == c.firstUndo)
				c.handEditsStart = r.handEdits;
		}
	bool seenUndo = false;
	for (auto it = set.rbegin (); it != set.rend (); ++it)
		if (!it->reverted)
		{
			if (it->undo > 0)
				seenUndo = true;
			else if (!seenUndo && it->hasRestore)
				c.restoreNewer = true;
		}
	return c;
}

/** Undo is safe: no record of the set is missing, nothing else moved the undo history, no hand edit since the first
 *  undo-kind change, and the content is what the set left (or a newer restore explains the difference). */
inline bool historyClean (const UndoCheck& c, size_t missing, bool handEdited, const std::string& fpNow)
{
	return !missing && !c.laterUndo && !handEdited && !c.fpEnd.empty () && (c.fpEnd == fpNow || c.restoreNewer);
}

/** An older change of the set that may take a newer one back with it. keys: the tracks it brings back (follow_chord_track:
 *  the tracks its undo switches off first) or the track it added (add_track: its name and id). */
struct Older
{
	int seq = 0;
	std::string tool;
	int undo = 0;
	bool reverted = false;
	std::vector<std::string> keys;
};

/** A restore-only change (no undo steps) that must not run on its own, because an older change's undo takes it back and
 *  restoring first would change the project, so that undo would be refused:
 *  - follow_chord_track switching tracks to another mode after an older call of the set started them following (the old
 *    mode set back makes Cubase recompute the notes): every one of its tracks is switched by the older one's revert;
 *  - any other restore on a track an older change of the set added (a sound loaded on it): the track goes with its undo. */
inline bool coveredByOlder (const std::string& tool, int seq, const std::vector<std::string>& targets, const std::vector<Older>& older, bool createsMap = false)
{
	// Removing the track cannot remove a project-wide map created by the same call.
	if (createsMap || targets.empty ())
		return false;
	const std::string by = tool == "follow_chord_track" ? "follow_chord_track" : "add_track";
	for (auto& t : targets)
	{
		bool found = false;
		for (auto& o : older)
			if (o.seq < seq && !o.reverted && o.undo > 0 && (o.tool == by || (by == "add_track" && o.tool == "import_audio")))
				for (auto& k : o.keys)
					found |= !k.empty () && k == t;
		if (!found)
			return false;
	}
	return true;
}

} // namespace RevertPlan
