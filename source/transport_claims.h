// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Whose start or stop of the playback it was. The watcher sees the transport change on its own thread, possibly while
// the client's call that caused it still runs: a call claims the change before it acts, not after. Pure logic, no
// Cubase (tested in tests/unit_test.cpp).
#pragma once
#include <mutex>
#include <string>

namespace CubaseMcp {

class TransportClaims
{
public:
	/** What a change is matched with: a call that ended within withinMs (plus its own lead), or after sinceMs. */
	struct Window
	{
		int withinMs = 0;
		long long sinceMs = -1;
	};
	struct Owner
	{
		std::string client, connection; // client is empty: nobody's call, so the user's
	};

	/** A client's call is about to start (running) or stop the playback. Returns the claim's id for the end. */
	unsigned long long begin (bool running, const Owner& owner)
	{
		std::lock_guard<std::mutex> lock (mutex);
		Claim& c = claims[running];
		c = {++lastId, owner, State::Calling, 0, 0};
		return c.id;
	}

	/** The call has ended. leadMs: how much later the change may still come (the count-in of a recording).
	 *  A claim the watcher has already used stays used: the next change is not this call's. */
	void end (unsigned long long id, bool succeeded, long long nowMs, int leadMs)
	{
		std::lock_guard<std::mutex> lock (mutex);
		for (Claim& c : claims)
			if (c.id == id && c.state == State::Calling)
			{
				c.state = succeeded ? State::Ended : State::None;
				c.endedMs = nowMs;
				c.leadMs = leadMs;
			}
	}

	/** Whose change to this state it was. One call, one change: the claim is used up. */
	Owner take (bool running, long long nowMs, const Window& window)
	{
		std::lock_guard<std::mutex> lock (mutex);
		Claim& c = claims[running];
		const bool recent = c.state == State::Ended &&
		                    (nowMs - c.endedMs <= window.withinMs + c.leadMs || (window.sinceMs >= 0 && c.endedMs >= window.sinceMs));
		if (c.state != State::Calling && !recent)
			return {};
		c.state = State::None;
		return c.owner;
	}

private:
	enum class State { None, Calling, Ended };
	struct Claim
	{
		unsigned long long id = 0;
		Owner owner;
		State state = State::None;
		long long endedMs = 0;
		int leadMs = 0;
	};
	std::mutex mutex;
	Claim claims[2]; // [stopped, running]: a stop never answers for a start
	unsigned long long lastId = 0;
};

} // namespace CubaseMcp
