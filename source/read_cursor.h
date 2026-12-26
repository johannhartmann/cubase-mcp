// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <optional>
#include <utility>
namespace CubaseMcp {
// Retain the current record until its consumer commits. An interrupted read retries
// this record, never calls Next again or restarts the entire collection.
template<class T> struct ReadCursor {
    std::optional<T> pending;
    bool done = false;
    template<class Fetch> T* peek (Fetch fetch) {
        if (!pending && !done) { pending = fetch (); done = !pending; }
        return pending ? &*pending : nullptr;
    }
    void advance () { pending.reset (); }
};
}
