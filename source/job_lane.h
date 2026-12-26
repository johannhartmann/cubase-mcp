// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// One lane of work for a user interface thread that is woken by messages. Platform-free, so it is tested everywhere.
#pragma once

#include <deque>
#include <functional>
#include <mutex>
#include <utility>

namespace CubaseMcp {

/** Runs its jobs one at a time and in order, as the macOS main queue does: a job that enters a message loop of
 *  Cubase's (an export, a dialog) sees the wakeups of later jobs, which wait until it is done instead of running
 *  inside it. Two lanes know nothing of each other: a job of one may run inside a job of the other. That is how a
 *  running export can be cancelled. */
class JobLane
{
public:
	using Job = std::function<void ()>;

	explicit JobLane (std::mutex& mutex) : mutex (mutex) {}

	// any thread, with the mutex held
	void push (Job job) { jobs.push_back (std::move (job)); }
	void dropLast () { jobs.pop_back (); }

	// the user interface thread only, without the mutex
	bool running () const { return active; }
	bool empty () const
	{
		std::lock_guard<std::mutex> lock (mutex);
		return jobs.empty ();
	}

	/** Answers one wakeup. Returns how many wakeups came too early and must be sent again. */
	int runNext ()
	{
		if (active)
		{
			++deferred;
			return 0;
		}
		Job job;
		{
			std::lock_guard<std::mutex> lock (mutex);
			if (jobs.empty ())
				return 0;
			job = std::move (jobs.front ());
			jobs.pop_front ();
		}
		active = true;
		try
		{
			job ();
		}
		catch (...)
		{ // the jobs report their own errors; this one must not stop the lane
		}
		active = false;
		return std::exchange (deferred, 0);
	}

	/** No wakeup is coming any more: what is still queued runs now (a caller is waiting for it). */
	void drain ()
	{
		deferred = 0;
		while (!active && !empty ())
			runNext ();
	}

private:
	std::mutex& mutex;
	std::deque<Job> jobs;
	bool active = false;
	int deferred = 0;
};

} // namespace CubaseMcp
