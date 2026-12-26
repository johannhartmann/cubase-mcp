// SPDX-License-Identifier: Apache-2.0
#include "background_read.h"
#include <cstdio>
#include <thread>
using namespace CubaseMcp::BackgroundRead;
static int failed = 0;
static void check (const char* name, bool pass) { printf ("%s %s\n", pass ? "ok" : "FAIL", name); failed += !pass; }
static bool refused (const std::function<void ()>& job) { try { job (); return false; } catch (const std::exception&) { return true; } }
int main () {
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
    return failed ? 1 : 0;
}
