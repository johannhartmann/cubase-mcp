// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A question Cubase asks inside a host call of ours, answered so that the call comes back.
#pragma once

#include "macui.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace CubaseMcp {

/** What to do about a question that stays open: confirm it a few times, then refuse it, then leave it to the user. */
class AnswerPlan
{
public:
	enum class Step { Confirm, Refuse, Leave };
	Step next () const { return sent < 3 ? Step::Confirm : sent < 6 ? Step::Refuse : Step::Leave; }
	void answered () { ++sent; }

private:
	int sent = 0;
};

/** Confirms the question that Cubase asks while one host call runs. Only for an object
 *  this extension just created, or an exact replacement explicitly authorized with discard:true.
 *  Unrelated questions and existing windows are never answered.
 *
 *  The call holds the main thread, and Cubase shows the question in a message loop of its own. So the windows are
 *  noted right before the call, and what opens until it returns was opened by it. Create it before the main-thread
 *  work, outside of it. */
class OwnQuestion
{
public:
	OwnQuestion () : thread ([this] { watch (); }) {}
	~OwnQuestion ()
	{
		{ std::lock_guard<std::mutex> lock (sleepMutex); stop = true; }
		wake.notify_all ();
		thread.join ();
	}
	OwnQuestion (const OwnQuestion&) = delete;
	OwnQuestion& operator= (const OwnQuestion&) = delete;

	/** Whether it had to be refused: then Cubase did not do what the call asked for. After during (). */
	bool refused () const { return refusal; }

	/** main thread */
	template <class Call>
	void during (Call&& call)
	{
		before = MacUI::visibleWindows ();
		struct Open
		{
			std::atomic<bool>& flag;
			explicit Open (std::atomic<bool>& f) : flag (f) { flag = true; }
			~Open () { flag = false; }
		} scope (open);
		std::forward<Call> (call) ();
	}

private:
	void watch ()
	{
		while (!stop)
		{
            {
                std::unique_lock<std::mutex> lock (sleepMutex);
                if (wake.wait_for (lock, std::chrono::milliseconds (150), [this] { return stop.load (); })) break;
            }
			if (!open || plan.next () == AnswerPlan::Step::Leave)
				continue;
			try
			{
				MacUI::runOnMainAnyMode ([this] {
					const bool confirm = plan.next () == AnswerPlan::Step::Confirm;
					if (!open || !MacUI::answerNewWindow (before, confirm))
						return;
					refusal = !confirm;
					plan.answered ();
				}, 1000);
			}
			catch (...)
			{ // an exception must not leave this thread (that ends Cubase)
			}
		}
	}

	std::vector<long> before; // main thread only
	AnswerPlan plan;          // written by the main thread while watch () waits for it
	std::atomic<bool> open {false}, stop {false}, refusal {false};
	std::mutex sleepMutex;
	std::condition_variable wake;
	std::thread thread; // last: it uses the others
};

} // namespace CubaseMcp
