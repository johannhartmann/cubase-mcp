// SPDX-License-Identifier: Apache-2.0
// Resolve each Windows dependency from code and RTTI in the running image.
// No build identity, timestamp, image size or reference RVA selects a target.
#include "background_read.h"
#include "abi_resolver.h"
#include "arm64_operands.h"
#include "code_evidence.h"
#include "resolution_state.h"
#include "compat.h"
#include "introspect.h"
#include <windows.h>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

using json = nlohmann::json;
namespace Abi {
namespace {
namespace E = CubaseMcp::CodeEvidence;
std::recursive_mutex resolverMutex;
struct ResolverContext {
    ResolutionState diagnostics;
    std::map<std::string, uintptr_t> values;
    std::map<std::string, std::string> misses;
    std::map<std::pair<const void*, std::string>, int> slots;
    struct InterfaceTarget { const void* code; std::string id; };
    std::map<std::pair<const void*, int>, InterfaceTarget> interfaceTargets;
    std::map<std::pair<const void*, std::string>, std::string> slotMisses;
    std::optional<std::vector<uintptr_t>> tables;
#ifdef CUBASE_MCP_ABI_TEST
    std::map<std::string, uintptr_t> witnesses;
#endif
} context;

json parseCatalog (std::initializer_list<std::string_view> chunks)
{
	std::string text;
	for (auto chunk : chunks) text.append (chunk.data (), chunk.size ());
	return json::parse (text);
}

const json& catalog ()
{
	static const json data = [] {
		if (Compat::build ().arch == "x86_64") return parseCatalog (
#include "windows_x64_fingerprints.inc"
		);
		if (Compat::build ().arch == "arm64ec") return parseCatalog (
#include "windows_arm64ec_fingerprints.inc"
		);
		return json {{"patterns", json::object ()}, {"methods", json::object ()}, {"fingerprints", json::array ()}};
	} ();
	return data;
}

std::vector<uint8_t> unhex (const std::string& str)
{
	std::vector<uint8_t> out;
	if (str.size () % 2) throw std::runtime_error ("Invalid ABI evidence");
	for (size_t i = 0; i < str.size (); i += 2) out.push_back (uint8_t (std::stoul (str.substr (i, 2), nullptr, 16)));
	return out;
}
E::Pattern pattern (const json& j) { return {unhex (j.at ("bytes")), unhex (j.at ("mask"))}; }

struct Image
{
	std::vector<E::Range> code, data;
	uintptr_t base;
	size_t size = 0;
	explicit Image (uintptr_t module = reinterpret_cast<uintptr_t> (GetModuleHandleW (nullptr))) : base (module)
	{
		IMAGE_DOS_HEADER dos {}; IMAGE_NT_HEADERS64 nt {};
		if (!read ((void*)base, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
		    !read ((void*)(base + dos.e_lfanew), &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE) return;
		size = nt.OptionalHeader.SizeOfImage; // bounds only, never identity
		uintptr_t at = base + dos.e_lfanew + sizeof (DWORD) + sizeof (IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
		for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i)
		{
			IMAGE_SECTION_HEADER s {};
			if (!read ((void*)(at + i * sizeof s), &s, sizeof s)) break;
			if (s.VirtualAddress > size || s.Misc.VirtualSize > size - s.VirtualAddress) continue;
			uintptr_t p = base + s.VirtualAddress, end = p + s.Misc.VirtualSize;
			while (p < end)
			{
				MEMORY_BASIC_INFORMATION m {};
				if (!VirtualQuery ((void*)p, &m, sizeof m)) break;
				uintptr_t next = std::min (end, reinterpret_cast<uintptr_t> (m.BaseAddress) + m.RegionSize);
				if (next <= p) break;
				if (m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
				{
					auto& ranges = s.Characteristics & IMAGE_SCN_MEM_EXECUTE ? code : data;
					ranges.push_back ({reinterpret_cast<const uint8_t*> (p), size_t (next - p), p});
				}
				p = next;
			}
		}
	}
	bool contains (uintptr_t p) const { return p >= base && p - base < size; }
};
#ifdef CUBASE_MCP_ABI_TEST
std::optional<Image> testImage;
#endif
const Image& image ()
{
#ifdef CUBASE_MCP_ABI_TEST
	if (testImage) return *testImage;
#endif
	static const Image i; return i;
}

bool matches (uintptr_t address, const E::Pattern& p)
{
	std::vector<uint8_t> bytes (p.bytes.size ());
	return read ((void*)address, bytes.data (), bytes.size ()) && p.matches (bytes.data (), bytes.size ());
}
const void* entry (const void* const* table, int n)
{
	const void* fn = nullptr; MEMORY_BASIC_INFORMATION m {};
	if (!table || n < 0 || n > 1024 || !read (table + n, &fn, sizeof fn) ||
	    !VirtualQuery (fn, &m, sizeof m) || m.State != MEM_COMMIT || m.Type != MEM_IMAGE ||
	    !(m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return nullptr;
	return fn;
}

bool tableMatches (uintptr_t table, const std::string& type, const std::string& base)
{
	const void* mock = reinterpret_cast<const void*> (table);
	return CubaseMcp::Introspect::className (&mock) == type &&
	       CubaseMcp::Introspect::subobject (&mock, base) == &mock;
}

const std::vector<uintptr_t>& tables ()
{
	if (!context.tables) context.tables = [] {
		std::vector<uintptr_t> out;
		for (const auto& range : image ().data)
			for (size_t i = 0; i + 2 * sizeof (void*) <= range.size; i += sizeof (void*))
			{
				uintptr_t col = 0; uint32_t words[6] {};
				memcpy (&col, range.data + i, sizeof col);
				if (!image ().contains (col) || !read ((void*)col, words, sizeof words) ||
				    words[0] != 1 || words[2] || col - image ().base != words[5]) continue;
				uintptr_t vt = range.address + i + sizeof (void*);
				if (entry ((const void* const*)vt, 0)) out.push_back (vt);
			}
		return out;
	} ();
	return *context.tables;
}

std::optional<int> method (const void* const* table, const json& row, bool pooled)
{
	// An adjacent RTTI locator/non-code entry ends this vtable. Never let a
	// matching method in the next object's table satisfy a missing dependency.
	int count = 0;
	while (count < 1024 && entry (table, count)) ++count;
	const auto& pool = catalog ().at ("fingerprints");
	E::Pattern body = pattern (pooled ? pool.at (row.at ("pattern").get<size_t> ()) : row.at ("pattern"));
	std::vector<E::Anchor> anchors;
	if (row.contains ("anchors"))
		for (const auto& a : row.at ("anchors")) anchors.push_back ({a.at (0), pattern (pool.at (a.at (1).get<size_t> ()))});
	return E::method (row.at ("slot"), body, anchors, [&] (int n, const E::Pattern& fp) {
		if (n < 0 || n >= count) return false;
		auto fn = entry (table, n);
		return fn && matches (reinterpret_cast<uintptr_t> (fn), fp);
	});
}

[[noreturn]] void missing (const std::string& id, const char* reason = "missing", uintptr_t receiver = 0)
{
	context.diagnostics.set (id, receiver, "missing", reason);
	if (!receiver) context.misses[id] = reason;
	throw MissingDependency ("Windows runtime dependency " + id + ": " + reason);
}

/** The operand that a catalog row or reference describes, read from the running code at 'at': an address for a
 *  relative row or a page, a number otherwise. Nothing if the code there does not have the described form. */
std::optional<int64_t> operand (const json& row, uintptr_t at)
{
	if (row.contains ("decode"))
	{
		const std::string form = row.at ("decode");
		uint32_t first = 0, second = 0;
		const uintptr_t word = at + row.at ("at").get<size_t> ();
		if (!read ((void*)word, &first, sizeof first)) return {};
		if (form != "a64.page") return CubaseMcp::Arm64::operand (form, first, word, row.value ("second", false));
		if (!read ((void*)(at + row.at ("low").get<size_t> ()), &second, sizeof second)) return {};
		if (auto address = CubaseMcp::Arm64::page (first, second, word)) return int64_t (*address);
		return {};
	}
	const bool relative = row.at ("kind") == "relative";
	uint8_t bytes[8] {};
	const size_t width = row.at ("width");
	if (width > sizeof bytes || !read ((void*)(at + row.at ("capture").get<size_t> ()), bytes, width)) return {};
	auto value = E::integer (bytes, sizeof bytes, 0, width, relative || row.value ("signed", true));
	if (value && relative) *value += int64_t (at + row.at ("relative").get<size_t> ());
	return value;
}

/** Whether the code at 'at' names the vtable that a reference describes */
bool refersTo (const json& ref, uintptr_t at)
{
	std::optional<int64_t> table;
	if (ref.contains ("decode")) table = operand (ref, at);
	else
	{
		int32_t disp = 0;
		if (read ((void*)(at + ref.at ("at").get<size_t> ()), &disp, sizeof disp))
			table = int64_t (at + ref.at ("relative").get<size_t> () + disp);
	}
	return table && tableMatches (uintptr_t (*table), ref.at ("type"), ref.at ("base"));
}

uintptr_t resolve (const std::string& id)
{
	if (auto it = context.values.find (id); it != context.values.end ()) return it->second;
	if (auto it = context.misses.find (id); it != context.misses.end ()) missing (id, it->second.c_str ());
	CubaseMcp::BackgroundRead::deferPreparation ([id] { Abi::function (id.c_str ()); }, id);
	const auto& patterns = catalog ().at ("patterns");
	if (!patterns.contains (id)) missing (id, "no code evidence for this architecture");
	const auto& row = patterns.at (id);
	uintptr_t result = 0;
	if (row.at ("kind") == "sum")
	{
		for (const auto& part : row.at ("sum")) result += resolve (part);
		if (result > 0x100000) missing (id, "invalid composed field");
	}
	else if (row.at ("kind") == "vtable")
	{
		std::set<uintptr_t> targets;
		for (auto vt : tables ())
			if (tableMatches (vt, row.at ("type"), row.at ("base")))
				if (auto slot = method ((const void* const*)vt, row, false))
					targets.insert (reinterpret_cast<uintptr_t> (entry ((const void* const*)vt, *slot)));
		if (targets.size () != 1) missing (id, targets.empty () ? "method not found" : "ambiguous method");
		result = *targets.begin ();
	}
	else
	{
		auto fp = pattern (row);
		std::set<int64_t> operands;
		uintptr_t firstMatch = 0;
		auto found = E::locate (image ().code, fp, [&] (uintptr_t at) {
			if (row.contains ("refs"))
				for (const auto& ref : row.at ("refs")) if (!refersTo (ref, at)) return false;
			if (row.value ("consensus", false) && row.at ("result") == "field")
			{
				if (auto value = operand (row, at)) { operands.insert (*value); firstMatch = at; }
				return false; // inspect every occurrence, even after a disagreement
			}
			return true;
		}, Compat::build ().arch == "arm64ec" ? 4 : 1);
		if (firstMatch) found = operands.size () == 1 ? E::Match {E::Match::Unique, firstMatch} : E::Match {E::Match::Ambiguous, 0};
		if (found.state != E::Match::Unique) missing (id, found.state == E::Match::Ambiguous ? "ambiguous code" : "code not found");
#ifdef CUBASE_MCP_ABI_TEST
		context.witnesses[id] = found.address;
#endif
		if (row.at ("kind") == "address") result = found.address + row.value ("add", 0);
		else
		{
			auto n = operand (row, found.address);
			if (!n) missing (id, "operand not found");
			int64_t value = *n + row.value ("add", 0);
			if (row.at ("kind") == "relative") result = uintptr_t (value);
			else
			{
				if (row.contains ("subtract")) value -= resolve (row.at ("subtract"));
				if (value < 0 || value > 0x100000) missing (id, "invalid layout operand");
				result = uintptr_t (value);
			}
		}
		// A jump stub looks like any other: the code it leads to has to agree.
		uintptr_t callee = result;
		for (int jumps = row.value ("jumps", 0); jumps > 0; --jumps)
		{
			uint32_t word = 0;
			if (!read ((void*)callee, &word, sizeof word) || (word & 0xFC000000) != 0x14000000) missing (id, "jump stub changed");
			callee += uintptr_t (*CubaseMcp::Arm64::branch (word));
		}
		if (row.contains ("target") && !matches (callee, pattern (row.at ("target")))) missing (id, "callee code changed");
		if (row.contains ("target_id") && result != resolve (row.at ("target_id"))) missing (id, "callee identity changed");
	}
	if (row.at ("result") != "field")
	{
		if (!image ().contains (result)) missing (id, "target outside host image");
		if (row.at ("result") == "code")
		{
			bool executable = false;
			for (auto& range : image ().code) if (result >= range.address && result - range.address < range.size) executable = true;
			if (!executable) missing (id, "target is not code");
		}
	}
	context.diagnostics.set (id, 0, "code_resolved");
	context.values[id] = result;
	return result;
}
bool isInterface (std::string_view id) { return !id.empty () && id.front () == 'I' && id.find ("::") != id.npos; }
}

void* function (const char* id)
{
	auto lock = CubaseMcp::BackgroundRead::lock (resolverMutex);
	return reinterpret_cast<void*> (resolve (id));
}
void* dataRef (const char* id) { return function (id); }
size_t field (const char* id)
{
	auto lock = CubaseMcp::BackgroundRead::lock (resolverMutex);
	return resolve (id);
}
int slotOf (const void* obj, const Method& m)
{
	auto lock = CubaseMcp::BackgroundRead::lock (resolverMutex);
	const void* const* table = nullptr;
	if (!read (obj, &table, sizeof table) || !table)
		throw std::runtime_error (std::string ("Windows runtime dependency ") + m.id + ": invalid object");
	auto receiver = reinterpret_cast<uintptr_t> (table);
	if (isInterface (m.id))
	{
        // Avoid allocating an identifier for every getter of every MIDI note.
        const auto key = std::make_pair (static_cast<const void*> (table), m.slot);
        const void* target = nullptr;
        if (m.slot < 0 || m.slot > 1024 || !read (table + m.slot, &target, sizeof target)) {
            context.interfaceTargets.erase (key);
            missing (m.id, "invalid interface target", receiver);
        }
        auto cached = context.interfaceTargets.find (key);
        if (cached != context.interfaceTargets.end () && target == cached->second.code && cached->second.id == m.id)
            return m.slot;
        // Validate an interface target once per vtable/code pointer, not once per iterator step.
        // A replaced table entry is revalidated; invalid targets never become cache hits.
        context.interfaceTargets.erase (key);
		if (!entry (table, m.slot)) missing (m.id, "invalid interface target", receiver);
        context.interfaceTargets.emplace (key, ResolverContext::InterfaceTarget {target, m.id});
		context.diagnostics.set (m.id, receiver, "interface");
		return m.slot;
	}
	auto key = std::make_pair (static_cast<const void*> (table), std::string (m.id));
	if (context.slots.count (key)) return context.slots.at (key);
	if (auto it = context.slotMisses.find (key); it != context.slotMisses.end ()) missing (m.id, it->second.c_str (), receiver);
	const auto& defs = catalog ().at ("methods");
	std::set<int> found;
	if (defs.contains (m.id))
	{
		std::string type = CubaseMcp::Introspect::className (obj);
		for (const auto& row : defs.at (m.id))
			if (row.at ("type") == type)
				if (auto slot = method (table, row, true)) found.insert (*slot);
	}
	if (found.size () != 1) {
        auto& reason = context.slotMisses[key];
        reason = found.empty () ? "method not found" : "ambiguous method";
        missing (m.id, reason.c_str (), receiver);
    }
	int slot = *found.begin ();
	if (std::string_view (m.id) == "GApplication::saveDocument") resolve ("GApplication::writer");
	context.diagnostics.set (m.id, receiver, "code_resolved");
	return context.slots[key] = slot;
}
void prepareMetadata (const std::vector<std::string>& ids, const std::function<void ()>& cancelled)
{
    // Per-dependency resolver caches already serialize discovery and remember misses.
    // Do not turn the first tool into a scan of unrelated features.
    for (const auto& id : ids) {
        if (cancelled) cancelled ();
        probe ({id});
    }
}

json report ()
{
    auto preparation = CubaseMcp::BackgroundRead::tryPreparation ();
    if (!CubaseMcp::BackgroundRead::onHostUI && !preparation.owns_lock ())
        return {{"resolved", json::object ()}, {"preparing", true}};
	std::unique_lock<std::recursive_mutex> lock (resolverMutex, std::try_to_lock);
	if (!lock.owns_lock ()) return {{"resolved", json::object ()}, {"preparing", true}};
	json records = json::object ();
	for (const auto& [id, variants] : context.diagnostics.entries) records[id] = context.diagnostics.record (id);
	return {{"resolved", records}, {"platform", Compat::build ().platform}, {"resolver", "runtime_code"}};
}
json probe (const std::vector<std::string>& ids)
{
	auto lock = CubaseMcp::BackgroundRead::lock (resolverMutex);
	json result = json::object ();
	for (const auto& id : ids)
	{
        // saveDocument dispatch validates its writer field as well; prepare that
        // dependency here, before the UI thread reaches the virtual method.
        if (id == "GApplication::saveDocument")
            try { resolve ("GApplication::writer"); } catch (const std::exception&) {}
		if (catalog ().at ("patterns").contains (id))
			try { resolve (id); } catch (const std::exception&) {}
		bool method = isInterface (id) || catalog ().at ("methods").contains (id) ||
		              id == "Binding::Value::getNormalized" || id == "UMenuValue::populateMenu" ||
		              id == "UMenuValue::updateRange" || id == "UCommandMenuItem::tag" ||
		              id == "VSTVolumeValue::dbToPosition" || id == "VSTVolumeValue::positionToDb" ||
		              id == "MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand" ||
		              id == "PTrackController::chordTrackSettings";
		result[id] = context.diagnostics.entries.count (id) ? context.diagnostics.record (id).at ("state").get<std::string> () : method ? "not_used_yet" : "missing";
	}
	return result;
}
#ifdef CUBASE_MCP_ABI_TEST
void resetForTests ()
{
	std::lock_guard<std::recursive_mutex> lock (resolverMutex);
	// Same image: its vtables and witnesses stay where they are, only the results are read again.
	ResolverContext fresh;
	fresh.tables = std::move (context.tables);
	fresh.witnesses = std::move (context.witnesses);
	context = std::move (fresh);
}
/** another image than the host's, mapped as an image but not loaded */
void setImageForTests (const void* base)
{
	std::lock_guard<std::recursive_mutex> lock (resolverMutex);
	context = ResolverContext {};
	testImage.emplace (reinterpret_cast<uintptr_t> (base));
}
const json& catalogForTests () { return catalog (); }
uintptr_t witnessForTests (const char* id) { return context.witnesses.at (id); }
std::vector<uintptr_t> tablesForTests (const std::string& type)
{
	std::vector<uintptr_t> out;
	for (auto vt : tables ()) if (tableMatches (vt, type, type)) out.push_back (vt);
	return out;
}
void setCodeRangeForTests (const void* base, size_t size)
{
	auto lock = CubaseMcp::BackgroundRead::lock (resolverMutex);
	context = ResolverContext {};
	if (!base) { testImage.reset (); return; }
	testImage.emplace ();
	testImage->base = reinterpret_cast<uintptr_t> (base);
	testImage->size = size;
	testImage->code = {{static_cast<const uint8_t*> (base), size, reinterpret_cast<uintptr_t> (base)}};
	testImage->data.clear ();
}
json evidenceForTests (const char* id) { return catalog ().at ("patterns").at (id); }
void setValueForTests (const char* id, uintptr_t value) { context.values[id] = value; }
int methodForTests (const void* const* table, const json& row) { return method (table, row, false).value_or (-1); }
#endif
} // namespace Abi
