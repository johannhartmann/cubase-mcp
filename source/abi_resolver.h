// Finds Cubase internals by their code at run time (docs/robustness.md, section 4).
// Nothing here depends on the Cubase version number: a method is used where its code is found,
// a vtable that shifted (a base class gained a virtual method) is followed, and what cannot be
// found unambiguously is reported as missing instead of guessed.
#pragma once

#include "nlohmann/json.hpp"
#include <cstdint>
#include <stdexcept>
#include <functional>
#include <string>
#include <vector>

namespace Abi {

/** A virtual method of an internal Cubase class: id in the fingerprint table, slot in the analysed build. */
struct Method
{
	const char* id;
	int slot;
};

struct TimeRange { double start, end; };

/** Slot of method m in obj's primary vtable. Throws std::runtime_error when it cannot be confirmed. */
int slotOf (const void* obj, const Method& m);
#ifdef _WIN32
struct MissingDependency : std::runtime_error { using std::runtime_error::runtime_error; };
/** MSVC moves some virtual methods to a secondary interface. */
int windowsDispatch (const void*& obj, const Method& m);
void* activeChainCommand (void* track, void* chain);
float windowsVolume (const void* obj, const Method& m, float value);
/** Read the editor's range through native TTime conversion into seconds. */
TimeRange windowsRangeSeconds (void* selection);
#endif

/** Address of a non-virtual Cubase function (CodePattern id). Throws when not found exactly once. */
void* function (const char* id);
/** Resolve immutable metadata on the calling worker before foreground host operations. Never calls Cubase. */
void prepareMetadata (const std::vector<std::string>& ids, const std::function<void ()>& cancelled = {});

/** Address loaded by the adrp/add pair of a data-reference pattern. Throws when not found exactly once. */
void* dataRef (const char* id);

/** Offset of a field in an internal object, read from the instruction that uses it. Throws when not found. */
size_t field (const char* id);

/** obj looks like a live C++/COM object: readable, aligned, its first `slots` vtable entries point into code. */
bool plausibleObject (const void* obj, int slots);

/** Read memory without faulting (false when unreadable). */
bool read (const void* p, void* out, size_t n);

/** How every dependency resolved so far was found (for cubase_status). */
nlohmann::json report ();

/** Locates the given code patterns, functions, data and fields now (without calling anything) and returns
 *  {id: state} with state exact, moved, similar or missing; ids that are not code patterns (virtual methods) report
 *  their state from earlier calls, or "not_used_yet". Never throws. */
nlohmann::json probe (const std::vector<std::string>& ids);

/** Tests: treat [base, base + size) as the code to search and accept these pointers as code. */
void setCodeRangeForTests (const void* base, size_t size);

} // namespace Abi
