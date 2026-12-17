// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Whether a change set may be taken back by undoing its steps in Cubase (revert_changes). Pure data, no Cubase: the
// records come from cubase-mcp's change history (tests/unit_test.cpp calls it directly, issue #46).
#pragma once
#include <climits>
#include <string>
#include <vector>

namespace RevertPlan {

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

} // namespace RevertPlan
