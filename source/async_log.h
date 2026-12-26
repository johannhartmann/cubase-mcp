// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace CubaseMcp {
// Producers never wait for disk I/O or a busy queue. The bounded queue reports loss.
// start/stop belong to the plugin lifecycle, never to its audio callback.
class AsyncLog {
public:
    using Sink = std::function<void (const std::vector<std::string>&)>;
    explicit AsyncLog (Sink sink, size_t capacity = 1024) : sink (std::move (sink)), capacity (capacity) {}
    ~AsyncLog () { stop (); }
    void start () {
        std::lock_guard<std::mutex> lifecycle (lifecycleMutex);
        if (worker.joinable ()) return;
        { std::lock_guard<std::mutex> lock (mutex); stopping = false; }
        accepting = true;
        worker = std::thread ([this] { drain (); });
    }
    void push (std::string line) {
        if (!accepting.load ()) return;
        std::unique_lock<std::mutex> lock (mutex, std::try_to_lock);
        if (!lock.owns_lock () || stopping || queue.size () >= capacity) { ++dropped; return; }
        queue.push_back (std::move (line));
        wake.notify_one ();
    }
    void stop () {
        std::lock_guard<std::mutex> lifecycle (lifecycleMutex);
        accepting = false;
        { std::lock_guard<std::mutex> lock (mutex); stopping = true; }
        wake.notify_one ();
        if (worker.joinable ()) worker.join ();
    }
private:
    void drain () {
        for (;;) {
            std::vector<std::string> batch;
            bool finish;
            {
                std::unique_lock<std::mutex> lock (mutex);
                wake.wait (lock, [&] { return stopping || !queue.empty (); });
                // Coalesce bursts without holding the queue mutex during the wait.
                if (!stopping) wake.wait_for (lock, std::chrono::milliseconds (25), [&] { return stopping || queue.size () >= capacity; });
                while (!queue.empty ()) { batch.push_back (std::move (queue.front ())); queue.pop_front (); }
                finish = stopping;
            }
            if (auto n = dropped.exchange (0)) batch.push_back ("log: dropped " + std::to_string (n) + " messages (queue busy/full)");
            if (!batch.empty ()) { try { sink (batch); } catch (...) {} }
            if (finish) return;
        }
    }
    Sink sink;
    const size_t capacity;
    std::mutex mutex, lifecycleMutex;
    std::condition_variable wake;
    std::deque<std::string> queue;
    std::thread worker;
    std::atomic<bool> accepting {false};
    std::atomic<unsigned long long> dropped {0};
    bool stopping = true;
};
}
