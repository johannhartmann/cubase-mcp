// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Opt-in review of a new recording or an edited passage (issue #63): which events say that the armed passage may
// have changed, when it has settled, what changed by content, and where it came from. Pure logic, no Cubase (tested
// in tests/unit_test.cpp); tools.cpp reads the journal, takes the snapshots and runs the analyses.
#pragma once
#include "nlohmann/json.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace CubaseMcp::Review {

/** A part or audio event of the armed track inside the armed range, by content. */
struct Part
{
	std::string id, type;  // type: midi or audio
	double start = 0, end = 0; // project seconds
	std::string content;   // a hash of what plays: notes (pitch, start, length, velocity) or the audio event's clip, range, gain, fades
	int notes = 0;
	bool muted = false;
};
using Snapshot = std::map<std::string, Part>;

/** An event from the journal, reduced to what the review needs. */
struct Event
{
	uint64_t seq = 0;
	std::string name;        // project.edited, transport.started, transport.stopped, project.opened, project.closed, render.finished ...
	bool byUser = false;     // origin "user" (in Cubase)
	long long ms = 0;        // when it happened
	bool touchesTrack = false; // project.edited: the armed track changed
	bool trackRemoved = false; // project.edited: the armed track was deleted
    bool unknownSource = false;
};

/** Follows the journal from the moment the review was armed (or last delivered). */
struct Tracker
{
	long long settleMs = 1500;     // quiet time before a change counts as finished
	long long withStopMs = 2500;   // an edit this soon after the user stopped belongs to that stop (Cubase writes the take then)

	std::set<uint64_t> seen;       // events already taken (a replay after a reconnection repeats them)
	bool running = false;          // the user's transport runs
	long long runStartMs = 0, lastStopMs = 0, lastChangeMs = 0;
	int userRuns = 0;              // start .. stop by the user
	int playbackOnly = 0;          // stops without an edit of the track: ordinary playback ended
	int editsDuringRun = 0, editsWithStop = 0, editsWhileStopped = 0;
	int clientEdits = 0;           // an assistant changed the track (its own edits are not reviewed)
	int ignored = 0;               // renders, other tracks, mixer, selection, a client's transport
	bool truncated = false;        // events were missed (the journal moved on, Cubase restarted)
    bool unknownSource = false;    // content changed without reliable author information
	std::string stop;              // why watching ends ("" = still watching)
	bool editInRun = false;        // the current run has edited the track

	void feed (const Event& e)
	{
		if (!seen.insert (e.seq).second)
			return; // duplicate after a reconnection
		if (e.name == "project.opened" || e.name == "project.closed")
		{
			stop = "the project changed (" + e.name + ")";
			return;
		}
		if (e.name == "transport.started")
		{
			if (!e.byUser)
			{
				++ignored; // a client's playback or a render
				return;
			}
			running = true, runStartMs = e.ms, editInRun = false;
			return;
		}
		if (e.name == "transport.stopped")
		{
			if (!e.byUser || !running)
			{
				++ignored;
				return;
			}
			running = false, lastStopMs = e.ms, ++userRuns;
			if (!editInRun)
				++playbackOnly; // may still turn into a recording when Cubase writes the take right after the stop
			return;
		}
		if (e.name == "project.edited")
		{
			if (e.trackRemoved)
			{
				stop = "the armed track was deleted";
				return;
			}
			if (!e.touchesTrack)
			{
				++ignored;
				return;
			}
            if (e.unknownSource) {
                unknownSource = true;
                lastChangeMs = e.ms;
                return;
            }
			if (!e.byUser)
			{
				++clientEdits;
				return;
			}
			lastChangeMs = e.ms;
			if (running)
				++editsDuringRun, editInRun = true;
			else if (lastStopMs && e.ms - lastStopMs <= withStopMs)
			{
				++editsWithStop;
				if (playbackOnly > 0 && !editInRun)
					--playbackOnly, editInRun = true; // the take arrived with the stop: that run was no plain playback
			}
			else
				++editsWhileStopped;
			return;
		}
		++ignored;
	}

	bool userChanged () const { return editsDuringRun + editsWithStop + editsWhileStopped > 0; }

	/** idle (nothing of the user's on the track yet), recording (the transport still runs), settling, ready, stopped. */
	std::string state (long long nowMs) const
	{
		if (!stop.empty ())
			return "stopped";
		if (running && (editsDuringRun || editInRun))
			return "recording";
		if (!userChanged () && !truncated && !unknownSource)
			return "idle";
		if (running)
			return "settling";
		long long last = std::max (lastChangeMs, lastStopMs);
		return nowMs - last < settleMs ? "settling" : "ready";
	}
};

struct Diff
{
	std::vector<Part> fresh, changed;
	std::vector<Part> removed;
};

inline Diff diff (const Snapshot& before, const Snapshot& now)
{
	Diff d;
	for (auto& [id, p] : now)
	{
		auto b = before.find (id);
		if (b == before.end ())
			d.fresh.push_back (p);
		else if (b->second.content != p.content || b->second.start != p.start || b->second.end != p.end || b->second.muted != p.muted)
			d.changed.push_back (p);
	}
	for (auto& [id, p] : before)
		if (!now.count (id))
			d.removed.push_back (p);
	return d;
}

/** Where the change came from, as far as the events and the content tell: recording, edit or uncertain, with why. */
inline nlohmann::json provenance (const Diff& d, const Tracker& t)
{
	std::string kind = "uncertain", why;
	bool onlyFresh = !d.fresh.empty () && d.changed.empty ();
	bool recordedish = t.editsDuringRun > 0 || t.editsWithStop > 0;
	if (t.truncated)
		why = "events were missed (the journal moved on or Cubase restarted): judged by content only";
	else if (t.unknownSource)
        why = "a project notification has an unknown source: judged by content only";
	else if (t.clientEdits > 0 && t.userChanged ())
		why = "an assistant also changed this track since the review was armed: its edits and the user's cannot be told apart";
	else if (onlyFresh && recordedish && t.editsWhileStopped == 0)
	{
		kind = "recording";
		why = std::to_string (d.fresh.size ()) + " new part(s) appeared while the transport ran or as it stopped";
		if (d.fresh.size () > 1)
			why += " (several takes, e.g. loop recording; the last is usually on top)";
	}
	else if (!recordedish && t.editsWhileStopped > 0)
	{
		kind = "edit";
		why = "changed while the transport was stopped";
	}
	else if (recordedish && t.editsWhileStopped > 0)
		why = "a stop with new material and an edit afterwards: recording and edit mixed";
	else if (!d.changed.empty () && t.editsWithStop > 0 && t.editsDuringRun == 0)
		why = "existing parts changed right after a stop: a recording into an existing part or a quick edit";
	else
		why = "the events do not say how it changed";
	return {{"kind", kind}, {"why", why}};
}

} // namespace CubaseMcp::Review
