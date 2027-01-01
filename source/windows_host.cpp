// SPDX-License-Identifier: Apache-2.0
// Cubase Pro 16, x64 and Arm64EC. MSVC RTTI and interface layout are independent of Apple's arm64 ABI.
#include "abi_resolver.h"
#include "introspect.h"
#include "compat.h"
#include <windows.h>
#include <map>
#include <cmath>
#include <mutex>
#include <optional>
#include <string_view>
#include <cstddef>
#include <limits>

using json = nlohmann::json;

namespace Abi {
bool read (const void* p, void* out, size_t n)
{
	if (!p || !out) return false;
	__try { memcpy (out, p, n); return true; }
	__except (GetExceptionCode () == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
	{ return false; }
}

static const void* entry (const void* obj, int slot)
{
	const void* const* table = nullptr;
	const void* code = nullptr;
	MEMORY_BASIC_INFORMATION m {};
	if (!read (obj, &table, sizeof table) || !table || !read (table + slot, &code, sizeof code) ||
	    !VirtualQuery (code, &m, sizeof m) || m.State != MEM_COMMIT || m.Type != MEM_IMAGE ||
	    !(m.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_WRITECOPY | PAGE_EXECUTE_READWRITE))) return nullptr;
	return code;
}

bool plausibleObject (const void* obj, int slots)
{
	if (!obj || uintptr_t (obj) % sizeof (void*)) return false;
	for (int i = 0; i < slots; ++i) if (!entry (obj, i)) return false;
	return true;
}

TimeRange windowsRangeSeconds (void* selection)
{
	// EditorAccessor's Windows implementation uses two TTime outputs instead of
	// the arm64 pair-of-doubles return. Resolve everything before constructing either.
	using Construct = void* (*) (void*);
	using Destroy = void (*) (void*);
	using ReadTimes = void (*) (void*, void*, void*);
	auto construct = reinterpret_cast<Construct> (function ("Transport::TTime::constructSeconds"));
	auto destroy = reinterpret_cast<Destroy> (function ("Transport::TTime::destroy"));
	auto readTimes = reinterpret_cast<ReadTimes> (function ("PRangeSelection::readTimes"));
	const auto size = field ("Transport::TTime::size"), value = field ("Transport::TTime::value"),
	           format = field ("Transport::TTime::format"), scale = field ("Transport::TTime::scale");
	if (size < sizeof (void*) || size > 4096 || value < sizeof (void*) || format < value + sizeof (double) ||
	    scale < format + sizeof (uint32_t) || scale > size || size - scale < sizeof (double))
		throw std::runtime_error ("invalid native selection time layout");
	struct Time {
		std::vector<std::max_align_t> storage;
		Destroy destroy;
		Time (size_t size, Construct construct, Destroy destroy) : storage ((size + sizeof (std::max_align_t) - 1) / sizeof (std::max_align_t)), destroy (destroy)
		{ construct (storage.data ()); }
		~Time () { destroy (storage.data ()); }
		void* data () { return storage.data (); }
	} start (size, construct, destroy), end (size, construct, destroy);
	const auto seconds = [&] (Time& time) {
		uint32_t unit = 0;
		double factor = 0, result = 0;
		const auto* p = reinterpret_cast<const char*> (time.data ());
		if (!read (p + format, &unit, sizeof unit) || !read (p + scale, &factor, sizeof factor) ||
		    !read (p + value, &result, sizeof result) || unit != 1 || factor != 1)
			throw std::runtime_error ("native selection time is not in seconds");
		return result;
	};
	seconds (start); seconds (end); // verify the constructor's seconds format
	const double unset = std::numeric_limits<double>::quiet_NaN ();
	memcpy (reinterpret_cast<char*> (start.data ()) + value, &unset, sizeof unset);
	memcpy (reinterpret_cast<char*> (end.data ()) + value, &unset, sizeof unset);
	readTimes (selection, start.data (), end.data ());
	const TimeRange result {seconds (start), seconds (end)};
	if (!std::isfinite (result.start) || !std::isfinite (result.end))
		throw std::runtime_error ("native selection time conversion unavailable");
	return result;
}

// The MSVC build inlines the constructor at its call site. Use Cubase's
// factory for the base and reproduce the two assignments and retained chain.
void* activeChainCommand (void* track, void* chain)
{
	auto create = (void* (*) ())function ("MPlayOrderChangeActiveListCommand::create");
	auto trackOffset = field ("MPlayOrderChangeActiveListCommand::track");
	auto chainOffset = field ("MPlayOrderChangeActiveListCommand::chain");
	if (!plausibleObject (chain, 3) || CubaseMcp::Introspect::className (chain) != "Steinberg::MPlayOrderList")
		throw std::runtime_error ("Unexpected arranger chain");
	auto cmd = (char*)create ();
	if (!cmd) throw std::bad_alloc ();
	((uint32_t (*) (void*))entry (chain, 1)) (chain);
	memcpy (cmd + trackOffset, &track, sizeof track);
	memcpy (cmd + chainOffset, &chain, sizeof chain);
	return cmd;
}
// IOptionMenu::populateMenu forwards to the primary table, whereas updateRange
// is implemented directly on IOptionMenu and reads each IMenuItem's tag.
struct Secondary { const char* base; Method method; };
static const std::map<std::string_view, Secondary> secondary {
	{"Binding::Value::getNormalized", {"Steinberg::IValue2", {"IValue2::getNormalized", 28}}},
	{"UMenuValue::populateMenu", {"Steinberg::IOptionMenu", {"IOptionMenu::populateMenu", 7}}},
	{"UMenuValue::updateRange", {"Steinberg::IOptionMenu", {"IOptionMenu::updateRange", 6}}},
	{"UCommandMenuItem::tag", {"Steinberg::IMenuItem", {"IMenuItem::tag", 9}}}
};
int windowsDispatch (const void*& obj, const Method& m)
{
	if (auto it = secondary.find (m.id); it != secondary.end ())
	{
		obj = CubaseMcp::Introspect::subobject (obj, it->second.base);
		if (!obj) throw std::runtime_error (std::string ("Missing Windows interface: ") + m.id);
		return slotOf (obj, it->second.method);
	}
	return slotOf (obj, m);
}

float windowsVolume (const void* obj, const Method& m, float value)
{
	// Invert Cubase's own monotonic fader curve without touching the live fader.
	int slot = slotOf (obj, {"VSTVolumeValue::positionToGain", 76});
	auto gain = (float (*) (const void*, float))entry (obj, slot);
	if (!gain || gain (obj, 0) > 0.0001f || !(gain (obj, 1) >= 1)) throw std::runtime_error (std::string ("Missing Windows interface: ") + m.id);
	if (std::string_view (m.id) == "VSTVolumeValue::positionToDb")
	{
		float g = gain (obj, value);
		return g > 0 ? 20 * std::log10 (g) : -INFINITY;
	}
	float target = std::pow (10.0f, value / 20), lo = 0, hi = 1;
	for (int i = 0; i < 24; ++i)
	{
		float mid = (lo + hi) / 2;
		if (gain (obj, mid) < target) lo = mid;
		else hi = mid;
	}
	return hi;
}

} // namespace Abi

namespace CubaseMcp::Introspect {
bool readSafe (const void* p, void* out, size_t size) { return Abi::read (p, out, size); }

namespace {
// Image-relative (x64 and Arm64EC) CompleteObjectLocator and ClassHierarchyDescriptor.
struct Locator { uint32_t signature, offset, construction, type, hierarchy, self; };
struct Hierarchy { uint32_t signature, flags, count, array; };
struct Base { uint32_t type, count; int32_t offset, vbptr, vbase; };
struct Object
{
	const char* image = nullptr;
	const char* top = nullptr;
	Locator locator {};

	explicit Object (const void* ptr)
	{
		const void* const* vt = nullptr;
		const Locator* loc = nullptr;
		if (!readSafe (ptr, &vt, sizeof vt) || !vt || !readSafe (vt - 1, &loc, sizeof loc) ||
		    !readSafe (loc, &locator, sizeof locator) || locator.signature != 1 || locator.construction ||
		    locator.offset > 0x100000 || !locator.self) return;
		image = (const char*)loc - locator.self;
		top = (const char*)ptr - locator.offset;
	}
	std::string name (uint32_t rva) const
	{
		if (!image || !rva) return {};
		char raw[256] {};
		if (!readSafe (image + rva + 16, raw, sizeof raw - 1) || (strncmp (raw, ".?AV", 4) && strncmp (raw, ".?AU", 4))) return {};
		std::string out;
		for (char* p = raw + 4; *p && *p != '@';)
		{
			auto end = strchr (p, '@');
			if (!end) return {};
			out = std::string (p, end) + (out.empty () ? "" : "::" + out);
			p = end + 1;
		}
		return out;
	}
};
}

std::string className (const void* obj)
{
	Object o (obj);
	return o.name (o.locator.type);
}

void* subobject (const void* obj, const std::string& base)
{
	Object o (obj);
	if (!o.image || base.empty ()) return nullptr;
	if (o.name (o.locator.type) == base) return const_cast<char*> (o.top);
	Hierarchy h {};
	if (!readSafe (o.image + o.locator.hierarchy, &h, sizeof h) || h.count > 512) return nullptr;
	for (uint32_t i = 0; i < h.count; ++i)
	{
		uint32_t rva;
		Base b {};
		if (!readSafe (o.image + h.array + 4 * i, &rva, sizeof rva) ||
		    !readSafe (o.image + rva, &b, sizeof b)) return nullptr;
		if (b.vbptr == -1 && b.offset >= 0 && b.offset < 0x100000 && o.name (b.type) == base)
			return const_cast<char*> (o.top + b.offset);
	}
	return nullptr;
}

void forgetWatches () {} // Windows has no debug object watches. Project events use Watch.
}
