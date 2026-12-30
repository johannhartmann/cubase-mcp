// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Live introspection of host objects (RE aid): object handles, queryInterface probing,
// RTTI class/base names, vtable addresses, guarded calls. All object access runs on the main thread.
#pragma once

#include "pluginterfaces/base/funknown.h"
#include "nlohmann/json.hpp"
#include <functional>
#include <string>

namespace CubaseMcp::Introspect {

/** Register a root object (e.g. "context", "host"). addRef'd while registered. */
void registerRoot (const std::string& name, Steinberg::FUnknown* obj);
void unregisterRoot (const std::string& name);

/** Look up a handle ("context", "host", "#12"); returns nullptr if unknown. Not addRef'd. */
Steinberg::FUnknown* lookup (const std::string& handle);
/** How a handle holds its object: Borrow (no reference: forgotten when the project changes), Adopt (takes over the
 *  caller's reference), AddRef (takes a new one). Held references are released when the handle is forgotten. */
enum class Ref { Borrow, Adopt, AddRef };
/** Store an object pointer and return its handle "#N"; at most 1000 handles, the oldest go first. */
std::string store (Steinberg::FUnknown* obj, Ref how);
/** Forget every "#N" handle (the project changed, or the extension stops); roots stay. */
void forgetHandles ();
/** Remove every dependent installed by watch() and release the objects it held (the extension stops). */
void forgetWatches ();

nlohmann::json describe (const std::string& handle);                         // class, bases, vtable info
nlohmann::json queryInterfaces (const std::string& handle, const nlohmann::json& iids);
nlohmann::json vtable (const std::string& handle, int first, int count);
nlohmann::json call (const std::string& handle, int slot, const nlohmann::json& args, const std::string& ret,
                     const std::string& function = {}, bool force = false); // function: static address in the host executable instead of a vtable slot
nlohmann::json adopt (const std::string& address);                           // raw pointer -> handle
nlohmann::json readMemory (const std::string& address, int size);
nlohmann::json writeMemory (const std::string& address, const std::string& hexBytes);
nlohmann::json create (const std::string& cid);                 // IHostClasses::createInstance -> handle
nlohmann::json project ();                                       // handles of the active project
nlohmann::json children (const std::string& handle, int limit); // IProjectObject children -> handles
/** Install (or remove) an IDependent on the object through the host's IUpdateHandler; updates are recorded. */
nlohmann::json watch (const std::string& handle, bool on);
/** Updates received since the last call (oldest first): object, class, message, time. */
nlohmann::json events (int limit);

/** Execute (or only check) a Cubase key command, e.g. ("Edit", "Split At Cursor"). */
/** 'precondition' runs on the main thread right before the dispatch, in the same main-thread turn; a non-empty
 *  answer stops the command (result {"error": answer}) so nothing can change the target in between. */
nlohmann::json command (const std::string& category, const std::string& name, bool checkOnly,
                        const std::function<std::string ()>& precondition = {});
/** Key command names from the user's Key Commands.xml (filter: substring, case-insensitive). */
nlohmann::json listCommands (const std::string& filter, int limit);

/** Most-derived C++ class name of an object given any of its interface pointers ("" if unknown). */
std::string className (const void* iface);
/** Pointer to the base-class subobject named baseName (e.g. "Steinberg::IController") of the object behind iface, or nullptr. */
void* subobject (const void* iface, const std::string& baseName);
/** copy n bytes from addr; false if unreadable */
bool readSafe (const void* addr, void* out, size_t n);
/** Run fn on the main thread with a SIGSEGV/SIGBUS guard; false + error if it threw or crashed. */
bool runGuarded (const std::function<void ()>& fn, std::string& error);

/** Run fn on the main thread and wait (fn must not throw). False without running it when the main thread has not
 *  answered for kMainStalledMs: a new call is refused at once instead of waiting with no end. */
bool onMain (void (*fn) (void*), void* ctx);

/** How long Cubase's main thread has been silent (ms; 0 = it answered within the last half second, or not watched
 *  yet), and for how long one of MCP for Cubase's own operations has been running on it (0 = none). Never block. */
struct MainThreadState
{
	int64_t silentMs = 0;
	int64_t ownOperationMs = 0;
};
MainThreadState mainThreadState ();
constexpr int64_t kMainStalledMs = 10000;
/** a refusal that explains a stalled main thread ("" while it answers) */
std::string mainThreadRefusal ();
/** The heartbeat timer on the main queue: off with the last plug-in instance (no timer may point into code Cubase
 *  can unload), on again with the next. */
void heartbeat (bool on);
/** Main thread: one of MCP for Cubase's own operations begins or ends (a refusal then says so instead of blaming Cubase). */
void ownOperation (bool begin);

} // namespace CubaseMcp::Introspect
