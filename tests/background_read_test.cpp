// SPDX-License-Identifier: Apache-2.0
#include "background_read.h"
#include "read_cursor.h"
#include "async_log.h"
#include <future>
#include <cstdio>
#include <thread>
using namespace CubaseMcp::BackgroundRead;
static int failed = 0;
static void check (const char* name, bool pass) { printf ("%s %s\n", pass ? "ok" : "FAIL", name); failed += !pass; }
static bool refused (const std::function<void ()>& job) { try { job (); return false; } catch (const std::exception&) { return true; } }
int main () {
    ReviewActivation review;
    check ("review waits during host restart", !review.ready (true, false, false, 0));
    check ("review resumes when processing returns", review.ready (true, false, true, 50));
    check ("a later restart has its own deadline", !review.ready (true, false, false, 1200));
    check ("inactive host times out", refused ([&] { review.ready (true, false, false, 2200); }));
    check ("paused review fails immediately", refused ([] { ReviewActivation {}.ready (true, true, false, 0); }));
    check ("stopped observer cannot arm", refused ([] { ReviewActivation {}.ready (false, false, true, 0); }));
    double now = 0;
    bool active = true;
    Budget b; b.clock = [&] { return now; }; b.allowed = [&] { return active; };
    int calls = 0;
    std::function<void ()> queued;
    { Scope s (&b); queued = guarded ([&] { ++calls; }); }
    active = false;
    check ("pause after enqueue rejects UI work", refused (queued) && calls == 0 && b.jobs == 0);
    active = true; b.interrupted = false;
    now = 10000; queued ();
    check ("queue wait does not consume UI budget", b.spentMs == 0 && calls == 1);
    { Scope s (&b); auto job = guarded ([&] { now += 10; checkpoint (); ++calls; }); job (); }
    check ("UI execution charged", b.spentMs == 10 && b.maxJobMs == 10);
    { Scope s (&b); auto job = guarded ([&] { now += 7; checkpoint (); ++calls; });
      check ("cumulative budget stops remaining host reads", refused (job) && calls == 2); }
    check ("foreign call overrun measured honestly", b.spentMs == 17);
    check ("foreground call remains available", !refused (guarded ([&] { ++calls; })));
    check ("default paused suspends background work", paused (false, true));
    check ("global pause overrides active default", paused (true, false));
    check ("observe does not imply paused", !paused (false, false));
    check ("schedule follows completion, not start", nextPoll (12000, 1000) == 13000);
    Budget other; other.allowed = [] { return true; };
    { Scope s (&other); check ("nested cleanup scope restores budget", [&] { { Scope cleanup (nullptr); if (current) return false; } return current == &other; } ()); }
    check ("scope does not leak to next request", current == nullptr && started == -1);
    // Real cross-thread dispatch: captured cancellation is checked by the UI worker.
    b.interrupted = false; b.spentMs = 0; active = false;
    std::thread ui ([&] { check ("deactivation cancels cross-thread queued job", refused (queued)); }); ui.join ();
    std::mutex resolver;
    std::unique_lock<std::mutex> busy (resolver);
    b.interrupted = false; active = true;
    std::thread blockedUI ([&] { Scope s (&b); check ("busy resolver never blocks a UI poll", refused ([&] { auto l = lock (resolver); })); });
    blockedUI.join (); busy.unlock ();
    bool prepared = false; b.interrupted = false;
    { Scope s (&b); check ("cold metadata is deferred", refused ([&] { deferPreparation ([&] { prepared = true; }); }) && !prepared); }
    b.prepare ();
    check ("metadata preparation runs without UI budget context", prepared && current == nullptr);
    // A tool call learns which dependency was missing on the UI thread, prepares it and reads again.
    {
        std::set<std::string> missed, ready;
        CollectUnprepared collect (&missed);
        int reads = 0;
        auto need = [&] (const char* id) { if (!ready.count (id)) deferPreparation ([] {}, id); };
        auto read = [&] {
            ++reads;
            std::exception_ptr error;
            auto job = guarded ([&] { need ("A"); need ("B"); });
            std::thread ui ([&] { try { job (); } catch (...) { error = std::current_exception (); } }); ui.join ();
            if (error) std::rethrow_exception (error);
            return 42;
        };
        auto prepare = [&] (const std::set<std::string>& ids) { ready.insert (ids.begin (), ids.end ()); };
        check ("a read runs again once its dependencies are prepared", withPreparation (missed, read, prepare) == 42 && reads == 3 && missed.empty ());
        reads = 0;
        check ("another failure is not repeated", refused ([&] { withPreparation (missed, [&] () -> int { ++reads; throw std::runtime_error ("x"); }, prepare); }) && reads == 1);
        reads = 0;
        check ("a dependency that stays missing ends the attempts", refused ([&] {
            withPreparation (missed, [&] () -> int { ++reads; UIScope ui; deferPreparation ([] {}, "C"); return 0; }, prepare); }) && reads == 9);
    }
    // A dense single collection must finish across many UI slices, reading each item once.
    CubaseMcp::ReadCursor<int> cursor;
    int fetched = 0, committed = 0, passes = 0;
    long long total = 0;
    auto fetch = [&] () -> std::optional<int> { if (fetched == 50000) return {}; return fetched++; };
    while (!cursor.done && passes++ < 10000) {
        Budget slice; slice.allowed = [] { return true; }; slice.clock = [&] { return now; }; slice.limitMs = 16;
        Scope scope (&slice);
        auto work = guarded ([&] {
            while (auto* item = cursor.peek (fetch)) {
                checkpoint ();
                // A short record completes even when the time boundary falls between its fields.
                { Unit unit; now += 0.6; checkpoint (); total += *item; ++committed; cursor.advance (); }
            }
        });
        refused (work);
    }
    check ("dense collection makes progress with no skipped/duplicated records", cursor.done && fetched == 50000 && committed == 50000 && total == 1249975000LL);
    check ("large collection remains split into bounded UI slices", passes > 1000 && passes < 2000);
    CubaseMcp::ReadCursor<int> retry;
    int reads = 0;
    auto next = [&] () -> std::optional<int> { return ++reads; };
    retry.peek (next); // consumer fails before commit
    check ("interrupted record is retried without advancing native iterator", *retry.peek (next) == 1 && reads == 1);
    retry.advance ();
    check ("committed record advances exactly once", *retry.peek (next) == 2 && reads == 2);
    std::unique_lock<std::mutex> hold (resolver);
    std::thread foreground ([&] { UIScope ui; check ("foreground UI also never waits for resolver worker", refused ([&] { auto l = lock (resolver); })); });
    foreground.join (); hold.unlock ();
    { UIScope ui; check ("foreground UI cannot scan cold binary metadata", refused ([&] { deferPreparation ([] {}); })); }
    // A dispatched mutation owns the worker gate across all its UI reads. A
    // competing metadata scan must wait before it takes the resolver mutex.
    std::promise<void> dispatched, releaseDispatch, metadataAttempted;
    auto resumeDispatch = releaseDispatch.get_future ().share ();
    std::thread dispatching ([&] {
        auto reservation = dispatchLock ();
        dispatched.set_value ();
        resumeDispatch.wait ();
    });
    dispatched.get_future ().wait ();
    auto metadata = std::async (std::launch::async, [&] {
        metadataAttempted.set_value ();
        auto l = lock (resolver);
        return true;
    });
    metadataAttempted.get_future ().wait ();
    check ("metadata waits outside UI dispatch", metadata.wait_for (std::chrono::milliseconds (25)) == std::future_status::timeout);
    { UIScope ui;
      check ("active UI mutation can resolve all its fields", !refused ([&] { auto l = lock (resolver); })); }
    { Budget poll; poll.allowed = [] { return true; }; Scope scope (&poll);
      check ("background dispatch yields before enqueue while reservation busy", refused ([] { auto l = dispatchLock (); }) && poll.interrupted); }
    check ("diagnostics remains nonblocking while UI job owns reservation", !tryPreparation ().owns_lock ());
    releaseDispatch.set_value (); dispatching.join ();
    check ("metadata resumes after completed UI job", metadata.get ());
    // Conversely, preparation must finish before the UI job can be enqueued.
    std::promise<void> preparing, releasePreparation;
    auto resumePreparation = releasePreparation.get_future ().share ();
    std::thread preparer ([&] { auto l = lock (resolver); preparing.set_value (); resumePreparation.wait (); });
    preparing.get_future ().wait ();
    auto nextDispatch = std::async (std::launch::async, [] { auto l = dispatchLock (); return true; });
    check ("foreground waits on worker before enqueue, never halfway through mutation",
           nextDispatch.wait_for (std::chrono::milliseconds (25)) == std::future_status::timeout);
    releasePreparation.set_value (); preparer.join ();
    check ("foreground dispatch proceeds after preparation", nextDispatch.get ());
    // A blocked filesystem writer must not block producers; overload is observable.
    std::promise<void> entered, release;
    auto resume = release.get_future ().share ();
    std::vector<std::string> lines;
    bool first = true;
    CubaseMcp::AsyncLog logger ([&] (const auto& batch) {
        if (first) { first = false; entered.set_value (); resume.wait (); }
        lines.insert (lines.end (), batch.begin (), batch.end ());
    }, 2);
    logger.start (); logger.push ("first"); entered.get_future ().wait ();
    for (int i = 0; i < 100; ++i) logger.push ("queued");
    release.set_value (); logger.stop ();
    check ("blocked log sink never holds producer lock", lines.size () <= 4 && !lines.empty ());
    bool reported = false;
    for (const auto& line : lines) reported |= line.find ("dropped") != std::string::npos;
    check ("log overload is bounded and reported", reported);
    logger.start (); logger.push ("restart"); logger.stop ();
    check ("log worker drains and restarts across plugin reload", lines.back () == "restart");
    return failed ? 1 : 0;
}
