// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <mutex>

namespace CubaseMcp::BackgroundRead {
// Only automatic read jobs opt in. Queue waiting is not charged to Cubase's UI.
// A foreign host call cannot be preempted; checkpoints bound work between calls.
inline double clockMs () {
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}
struct Budget {
    std::function<bool ()> allowed;
    std::function<void ()> prepare;
    std::function<double ()> clock = clockMs;
    double limitMs = 16, spentMs = 0, maxJobMs = 0, policyCheckedMs = -1;
    unsigned jobs = 0;
    bool interrupted = false;
};
inline thread_local Budget* current = nullptr;
inline thread_local double started = -1;
inline thread_local unsigned unitDepth = 0;
inline thread_local bool onHostUI = false;
struct UIScope {
    bool previous = onHostUI;
    UIScope () { onHostUI = true; }
    ~UIScope () { onHostUI = previous; }
};
// One small native record is transactional: save its cursor only after every field was read.
// Time/cancellation is checked between records, never halfway through a committed record.
struct Unit { Unit () { ++unitDepth; } ~Unit () { --unitDepth; } };
class Scope {
    Budget* previous;
public:
    explicit Scope (Budget* budget) : previous (current) { current = budget; }
    ~Scope () { current = previous; }
    Scope (const Scope&) = delete;
};
inline void checkpoint (bool forcePolicy = false) {
    auto* b = current;
    if (!b || (unitDepth && !forcePolicy)) return;
    const double now = b->clock ();
    const double elapsed = started < 0 ? 0 : now - started;
    bool allowed = true;
    if (forcePolicy || b->policyCheckedMs < 0 || now - b->policyCheckedMs >= 10) {
        allowed = b->allowed (); b->policyCheckedMs = b->clock ();
    }
    if (b->interrupted || !allowed || b->spentMs + elapsed >= b->limitMs) {
        b->interrupted = true;
        throw std::runtime_error ("background read deferred: paused, inactive, or UI budget exhausted");
    }
}
// Captured before dispatch, checked again on the UI thread, including queued jobs.
inline std::function<void ()> guarded (const std::function<void ()>& fn) {
    auto* budget = current;
    return [fn, budget] {
        UIScope ui;
        Scope scope (budget);
        const double previous = started;
        struct Finish {
            Budget* b; double old;
            ~Finish () {
                if (b && old < 0) {
                    const double ms = b->clock () - started;
                    b->spentMs += ms;
                    if (ms > b->maxJobMs) b->maxJobMs = ms;
                }
                started = old;
            }
        } finish {budget, previous};
        if (budget && previous < 0) started = budget->clock ();
        checkpoint (true);
        if (budget) ++budget->jobs;
        fn ();
    };
}
// Cold binary/layout discovery is pure metadata work. Run it on the caller's
// worker after releasing host/state locks, never in the UI read that requested it.
inline void deferPreparation (std::function<void ()> prepare, const std::string& dependency = "") {
    if (!current) {
        if (onHostUI) throw std::runtime_error ("native dependency " + (dependency.empty () ? std::string () : "'" + dependency + "' ") + "is not prepared; retry after metadata discovery (no UI scan was run)");
        return;
    }
    current->prepare = std::move (prepare);
    current->interrupted = true;
    throw std::runtime_error ("background dependency discovery deferred to worker");
}
template<class Mutex> std::unique_lock<Mutex> lock (Mutex& mutex) {
    std::unique_lock<Mutex> result (mutex, std::defer_lock);
    if (current || onHostUI) {
        if (!result.try_lock ()) {
            if (current) current->interrupted = true;
            throw std::runtime_error ("background read deferred: resolver busy");
        }
        checkpoint ();
    } else result.lock ();
    return result;
}
inline bool interrupted () { return current && current->interrupted; }
inline bool paused (bool flag, bool defaultPaused) { return flag || defaultPaused; }
// Schedule from completion; expensive polls never immediately catch up.
inline long long nextPoll (long long completed, int delay) { return completed + delay; }
} // namespace CubaseMcp::BackgroundRead
