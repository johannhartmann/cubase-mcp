// Locating Cubase internals by normalized code fingerprints (see abi_resolver.h, tools/abi/macos/gen_abi_fingerprints.py).
#include "background_read.h"
#include "abi_resolver.h"

#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <initializer_list>
#include <map>
#include <set>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <mutex>
#include <stdexcept>
#include <vector>

using json = nlohmann::json;

namespace Abi {
namespace {

struct SlotFingerprints
{
	const char* base; // mangled RTTI name of the class that declares the slot
	int slot;         // in the analysed build
	bool anchor;      // fingerprints unique within +-kFpWindow slots in every derived class
	uint32_t first;   // index into kFpData
	uint32_t count;   // number of fingerprints ([len, words...] each)
};
struct MethodDef
{
	const char* id;
	const char* base;
	int slot;
};
struct CodePattern
{
	const char* id;
	uint64_t addr; // static address in the analysed build: only to report whether it moved
	int kind;      // 0 function start, 1 data reference (adrp/add after `before` words),
	               // 2 field offset (immediate of the load/store/add at word `before`, masked in the fingerprint)
	int before;
	uint32_t first;
};

/** A pattern whose code is found by following a call (bl) in another pattern, not by searching. */
struct PatternVia
{
	const char* pattern;
	const char* parent;
	int word; // word index of the bl in the parent pattern
};

/** The bl at `word` of a pattern must call code that matches the function pattern `callee`.
 *  consensus: the pattern may occur many times; every occurrence must decode the same field offset. */
struct PatternCall
{
	const char* pattern;
	int word;
	const char* callee;
	bool consensus;
};

struct PatternRef
{
	const char* pattern;
	int at;            // word index of the adrp in the pattern
	int kind;          // 0: loads the vtable (address point) of this class, 1: loads this C string
	const char* value; // mangled RTTI class name / string content
};

#include "abi_fingerprints.inc"

constexpr int kSlotFpLen = 48;    // words the generator fingerprints of a vtable slot
constexpr int kFunctionFpLen = 64; // ... of a function pattern
constexpr double kSimilar = 0.85;  // accepted similarity at a position the anchors agree on

std::mutex gMutex;
std::map<std::pair<const void*, std::string>, int> gSlotCache; // (vtable, method id) -> slot
std::map<std::string, void*> gAddrCache;
std::map<std::pair<const void*, std::string>, std::string> gSlotMiss; // (vtable, method) -> why it was not located
std::map<std::string, std::string> gMissCache; // id -> why it is not in this build: a code segment is scanned once, not on every call
std::map<std::string, size_t> gFieldCache;
json gLog = json::object ();
const uint8_t* gTestBase = nullptr;
size_t gTestSize = 0;

//------------------------------------------------------------------------
// memory and code ranges
//------------------------------------------------------------------------
bool readMem (const void* p, void* out, size_t n)
{
	vm_size_t got = 0;
	return vm_read_overwrite (mach_task_self (), (vm_address_t)p, n, (vm_address_t)out, &got) == KERN_SUCCESS && got == n;
}

/** __text of the main executable (Cubase) */
std::pair<const uint8_t*, size_t> mainText ()
{
	if (gTestBase)
		return {gTestBase, gTestSize};
	unsigned long size = 0;
	auto* h = (const struct mach_header_64*)_dyld_get_image_header (0);
	const uint8_t* p = h ? getsectiondata (h, "__TEXT", "__text", &size) : nullptr;
	return {p, (size_t)size};
}

bool isCode (const void* p)
{
	if (!p)
		return false;
	if (gTestBase)
		return p >= gTestBase && p < gTestBase + gTestSize;
	Dl_info info {};
	if (!dladdr (p, &info) || !info.dli_fbase)
		return false;
	unsigned long size = 0;
	const uint8_t* seg = getsegmentdata ((const struct mach_header_64*)info.dli_fbase, "__TEXT", &size);
	return seg && p >= seg && p < seg + size;
}

//------------------------------------------------------------------------
// fingerprints: same normalization as tools/abi/macos/abi_scan.py (fingerprint_words)
//------------------------------------------------------------------------
uint32_t normWord (uint32_t w, bool* page)
{
	uint32_t m = 0xffffffff;
	uint32_t rn = (w >> 5) & 0x1f;
	if ((w & 0x9f000000) == 0x90000000) // adrp
	{
		m = 0x9f00001f;
		page[w & 0x1f] = true;
	}
	else if ((w & 0x9f000000) == 0x10000000) m = 0x9f00001f; // adr
	else if ((w & 0x7c000000) == 0x14000000) m = 0xfc000000; // b / bl
	else if ((w & 0xff000010) == 0x54000000) m = 0xff00001f; // b.cond
	else if ((w & 0x7e000000) == 0x34000000) m = 0xff00001f; // cbz / cbnz
	else if ((w & 0x7e000000) == 0x36000000) m = 0xfff8001f; // tbz / tbnz
	else if ((w & 0x3b000000) == 0x18000000) m = 0xff00001f; // ldr literal
	else if ((w & 0x7f800000) == 0x11000000 && page[rn]) m = 0xffc003ff; // add xd, xpage, #lo12
	else if ((w & 0x3b000000) == 0x39000000 && page[rn]) m = 0xffc003ff; // ldr/str [xpage, #lo12]
	return w & m;
}

std::vector<uint32_t> normalize (const uint32_t* ws, int n)
{
	std::vector<uint32_t> out;
	bool page[32] = {false};
	for (int i = 0; i < n; ++i)
	{
		out.push_back (normWord (ws[i], page));
		if (ws[i] == 0xd65f03c0) // ret
			break;
	}
	return out;
}

/** Target of an adjustor thunk (this-pointer adjustment, then a tail branch), else nullptr.
 *  Same rule as thunk_target in tools/abi/macos/abi_scan.py. */
const void* thunkTarget (const void* fn)
{
	uint32_t ws[5];
	if (!readMem (fn, ws, sizeof (ws)))
		return nullptr;
	for (int k = 0; k < 5; ++k)
	{
		uint32_t w = ws[k];
		if ((w & 0xfc000000) == 0x14000000) // b
		{
			if (k == 0)
				return nullptr;
			int64_t imm = w & 0x3ffffff;
			if (imm & (1 << 25))
				imm -= 1 << 26;
			return (const uint8_t*)fn + 4 * k + 4 * imm;
		}
		bool adjust = ((w & 0x7f8003ff) == 0x51000000 || (w & 0x7f8003ff) == 0x11000000) && (w >> 31);
		bool load = (w & 0xffc003ff) == 0xf9400010 || (w & 0xffe00c1f) == 0xf8400210 || w == 0x8b100000;
		if (!adjust && !load)
			return nullptr;
	}
	return nullptr;
}

std::vector<uint32_t> fingerprintAt (const void* fn, int maxLen)
{
	if (const void* t = thunkTarget (fn))
		fn = t;
	std::vector<uint32_t> ws (maxLen);
	int n = maxLen;
	while (n > 0 && !readMem (fn, ws.data (), n * 4))
		n /= 2; // near the end of a mapping
	return n > 0 ? normalize (ws.data (), n) : std::vector<uint32_t> ();
}

struct FpRef
{
	const uint32_t* words;
	uint32_t len;
};

// Only complete, normalized instruction sequences. A second sequence never
// outranks the first: both participate in the same ambiguity check.
struct Variant
{
	const char* id;
	std::initializer_list<uint32_t> words;
};
#include "abi_variants.inc"

FpRef alternative (const char* id)
{
	for (const auto& v : kVariants)
		if (!strcmp (v.id, id))
			return {v.words.begin (), (uint32_t)v.words.size ()};
	return {nullptr, 0};
}

std::vector<FpRef> fpsOf (const SlotFingerprints& s)
{
	std::vector<FpRef> v;
	uint32_t i = s.first;
	for (uint32_t c = 0; c < s.count; ++c)
	{
		v.push_back ({kFpData + i + 1, kFpData[i]});
		i += 1 + kFpData[i];
	}
	return v;
}

bool equal (const std::vector<uint32_t>& a, const FpRef& b)
{
	return a.size () == b.len && std::equal (a.begin (), a.end (), b.words);
}

double similarity (const std::vector<uint32_t>& a, const FpRef& b)
{
	size_t n = std::max<size_t> (a.size (), b.len), same = 0;
	for (size_t i = 0; i < std::min<size_t> (a.size (), b.len); ++i)
		same += a[i] == b.words[i];
	return n ? (double)same / n : 0;
}

//------------------------------------------------------------------------
// vtable slots
//------------------------------------------------------------------------
struct VtableView
{
	const void* const* vt;
	int count;
	std::map<int, std::vector<uint32_t>> fps;

	explicit VtableView (const void* obj)
	{
		vt = nullptr;
		count = 0;
		if (!readMem (obj, &vt, sizeof (vt)) || !vt)
			throw std::runtime_error ("object has no readable vtable");
		for (; count < 1024; ++count)
		{
			const void* p = nullptr;
			if (!readMem (vt + count, &p, sizeof (p)) || !isCode (p))
				break;
		}
	}
	const std::vector<uint32_t>* at (int k)
	{
		if (k < 0 || k >= count)
			return nullptr;
		auto it = fps.find (k);
		if (it == fps.end ())
		{
			const void* p = nullptr;
			readMem (vt + k, &p, sizeof (p));
			it = fps.emplace (k, fingerprintAt (p, kSlotFpLen)).first;
		}
		return &it->second;
	}
	bool matches (int k, const std::vector<FpRef>& set)
	{
		auto* f = at (k);
		if (!f || f->empty ())
			return false;
		for (auto& r : set)
			if (equal (*f, r))
				return true;
		return false;
	}
};

/** Mangled RTTI name of the class a vtable belongs to (Itanium ABI: typeinfo pointer before slot 0). */
std::string rttiName (const void* vt)
{
	const void* ti = nullptr;
	const char* name = nullptr;
	if (!readMem ((const void* const*)vt - 1, &ti, sizeof (ti)) || !ti ||
	    !readMem ((const char*)ti + 8, &name, sizeof (name)) || !name)
		return "?";
	char buf[160] = {0};
	for (size_t i = 0; i + 1 < sizeof (buf); ++i)
		if (!readMem (name + i, buf + i, 1) || !buf[i])
			break;
	return buf;
}

const MethodDef* methodDef (const char* id)
{
	for (auto& m : kMethodDefs)
		if (!strcmp (m.id, id))
			return &m;
	return nullptr;
}

struct Located
{
	int slot = -1;
	std::string how; // exact, moved, similar
	int anchors = 0;
};

// IProject4: marker, tempo and signature are adjacent nullable getters.
// The old signature getter is byte-for-byte the new tempo getter. Looking
// for either in isolation can silently dispatch to a different track.
Located locateTrackGetter (VtableView& v, int slot)
{
	Located result;
	for (int k = 13 - kFpWindow; k <= 13 + kFpWindow; ++k)
	{
		auto* tempo = v.at (k);
		if (!tempo || tempo->size () != 5)
			continue;
		// ldr x8,[x0,#offset] at +0x60 or +0x68, then return x8 ? x8+352 : null.
		const uint32_t load = tempo->front ();
		if (load != 0xf9403008 && load != 0xf9403408)
			continue;
		auto getter = [&] (int index, uint32_t first) {
			const uint32_t words[] = {first, 0x91058109, 0xf100011f, 0x9a8903e0, 0xd65f03c0};
			auto* f = v.at (index);
			return f && equal (*f, {words, 5});
		};
		if (!getter (k - 1, load + 0x800) || !getter (k, load) || !getter (k + 1, load + 0x400))
			continue;
		if (result.slot >= 0)
			return {};
		result = {k + slot - 13, k == 13 ? "exact" : "moved", 2};
	}
	return result;
}

Located locate (const void* obj, const MethodDef& m)
{
	VtableView v (obj);
	if (!strcmp (m.id, "IProject4::tempoTrack") || !strcmp (m.id, "IProject4::signatureTrack"))
		return locateTrackGetter (v, m.slot);
	std::vector<const SlotFingerprints*> entries;
	const SlotFingerprints* target = nullptr;
	for (auto& s : kSlotFps)
		if (!strcmp (s.base, m.base))
		{
			entries.push_back (&s);
			if (s.slot == m.slot)
				target = &s;
		}
	if (!target)
		throw std::runtime_error (std::string ("internal: no fingerprints for ") + m.id);
	auto targetFps = fpsOf (*target);
	const size_t originalCount = targetFps.size ();
	if (auto alt = alternative (m.id); alt.len)
		targetFps.push_back (alt);

	// shift of the vtable around the slot, from the nearest anchors that are found
	auto deltaOf = [&] (const SlotFingerprints& a) -> std::pair<bool, int> {
		auto set = fpsOf (a);
		for (int d = 0; d <= kFpWindow; ++d)
		{
			if (v.matches (a.slot + d, set))
				return {true, d};
			if (d && v.matches (a.slot - d, set))
				return {true, -d};
		}
		return {false, 0};
	};
	std::vector<int> below, above; // deltas, nearest first
	for (auto it = entries.rbegin (); it != entries.rend () && below.size () < 2; ++it)
		if ((*it)->anchor && (*it)->slot < m.slot)
			if (auto d = deltaOf (**it); d.first)
				below.push_back (d.second);
	for (auto* e : entries)
		if (above.size () < 2 && e->anchor && e->slot > m.slot)
			if (auto d = deltaOf (*e); d.first)
				above.push_back (d.second);

	Located r;
	r.anchors = (int)(below.size () + above.size ());
	int lo = 0, hi = 0;
	bool agreed = false;
	if (!below.empty () && !above.empty ())
	{
		lo = std::min (below[0], above[0]);
		hi = std::max (below[0], above[0]);
		agreed = lo == hi;
	}
	else if (!below.empty () || !above.empty ())
	{
		auto& side = below.empty () ? above : below;
		lo = hi = side[0];
		agreed = side.size () >= 2 && side[0] == side[1];
	}

	// The priority setter shares its normalized signature with other setters.
	// Only accept it between the two matching, equally shifted accessors.
	if (!strcmp (m.id, "IProjectObject2::setPriority"))
	{
		auto matchesNeighbor = [&] (int slot) {
			for (auto* entry : entries)
				if (entry->slot == slot && entry->anchor)
					return v.matches (slot + lo, fpsOf (*entry));
			return false;
		};
		if (agreed && matchesNeighbor (m.slot - 1) && matchesNeighbor (m.slot + 1) && v.matches (m.slot + lo, targetFps))
		{
			r.slot = m.slot + lo;
			r.how = lo ? "moved" : "exact";
		}
		return r;
	}

	// 1. confirm the method's own fingerprint where the anchors put it
	std::vector<int> hits;
	for (int d = lo; d <= hi; ++d)
		if (v.matches (m.slot + d, targetFps))
			hits.push_back (m.slot + d);
	// 2. a unique method may also be found by itself
	if (hits.empty () && target->anchor)
		for (int d = -kFpWindow; d <= kFpWindow; ++d)
			if (v.matches (m.slot + d, targetFps))
				hits.push_back (m.slot + d);
	if (hits.size () == 1)
	{
		r.slot = hits[0];
		r.how = r.slot == m.slot ? "exact" : "moved";
		return r;
	}
	// 3. slightly changed code, at the position consistent anchors agree on
	if (hits.empty () && agreed && r.anchors >= 2)
	{
		if (auto* f = v.at (m.slot + lo); f && !f->empty ())
		{
			double best = 0;
			// Additional implementations are exact evidence only.
			for (size_t i = 0; i < originalCount; ++i)
				best = std::max (best, similarity (*f, targetFps[i]));
			if (best >= kSimilar)
			{
				r.slot = m.slot + lo;
				r.how = "similar";
				return r;
			}
		}
	}
	return r; // slot -1
}

//------------------------------------------------------------------------
// code patterns
//------------------------------------------------------------------------
void* resolvePattern (const char* id);

/** Locate a pattern (cached); used for parents of PatternVia entries. Caller holds gMutex. */
void* locatePattern (const char* id)
{
	if (auto it = gAddrCache.find (id); it != gAddrCache.end ())
		return it->second;
	if (auto it = gMissCache.find (id); it != gMissCache.end ())
		throw std::runtime_error (it->second);
	CubaseMcp::BackgroundRead::deferPreparation ([key = std::string (id)] { Abi::function (key.c_str ()); }, id);
	void* p = nullptr;
	try
	{
		p = resolvePattern (id);
	}
	catch (const std::exception& e)
	{
		gMissCache[id] = e.what ();
		throw;
	}
	gAddrCache[id] = p;
	return p;
}

const PatternVia* viaOf (const char* id)
{
	for (auto& v : kPatternVias)
		if (!strcmp (v.pattern, id))
			return &v;
	return nullptr;
}

const CodePattern* pattern (const char* id)
{
	for (auto& p : kPatterns)
		if (!strcmp (p.id, id))
			return &p;
	return nullptr;
}

/** Address loaded by an adrp at ins and the add after it (same register), or 0. */
uint64_t adrpAddTarget (const uint32_t* ins)
{
	uint32_t adrp = ins[0], add = ins[1];
	if ((adrp & 0x9f000000) != 0x90000000 || (add & 0x7f800000) != 0x11000000 || ((add >> 5) & 0x1f) != (adrp & 0x1f))
		return 0;
	int64_t imm = ((int64_t)((adrp >> 5) & 0x7ffff) << 2) | ((adrp >> 29) & 3);
	if (imm & (1 << 20))
		imm -= 1 << 21;
	uint64_t page = ((uint64_t)ins & ~0xfffULL) + (uint64_t)(imm << 12);
	uint64_t lo12 = (add >> 10) & 0xfff;
	if (add & (1 << 22))
		lo12 <<= 12;
	return page + lo12;
}

bool readCString (uint64_t at, std::string& out, size_t max = 256)
{
	out.clear ();
	for (size_t i = 0; i < max; ++i)
	{
		char c = 0;
		if (!readMem ((const char*)at + i, &c, 1))
			return false;
		if (!c)
			return true;
		out += c;
	}
	return false;
}

/** Instructions with PC-relative operands replaced by their absolute targets: two places with equal forms
 *  are the same code doing the same thing (e.g. the complete- and base-object constructor of one class). */
std::vector<uint64_t> absoluteForm (const uint32_t* at, int len)
{
	std::vector<uint64_t> out;
	for (int k = 0; k < len; ++k)
	{
		uint32_t w = at[k];
		uint64_t pc = (uint64_t)(at + k);
		if ((w & 0x7c000000) == 0x14000000) // b / bl
		{
			int64_t imm = w & 0x3ffffff;
			if (imm & (1 << 25))
				imm -= 1 << 26;
			out.push_back (pc + 4 * imm);
		}
		else if ((w & 0x9f000000) == 0x90000000) // adrp
		{
			int64_t imm = ((int64_t)((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3);
			if (imm & (1 << 20))
				imm -= 1 << 21;
			out.push_back (((pc & ~0xfffULL) + (uint64_t)(imm << 12)) | (w & 0x1f));
		}
		else
			out.push_back (w | (1ULL << 63)); // anything else compares as is
		if (w == 0xd65f03c0)
			break;
	}
	return out;
}

/** Mask and value of the offset immediate of a load/store/add (same as imm_field in the generator). */
bool immField (uint32_t w, uint32_t& mask, int64_t& value)
{
	if ((w & 0x3b000000) == 0x39000000) // ldr/str unsigned offset: imm12 << size
	{
		mask = 0x3ffc00;
		value = (int64_t)((w >> 10) & 0xfff) << (w >> 30);
		return true;
	}
	if ((w & 0x7f800000) == 0x11000000) // add (immediate), no shift
	{
		mask = 0x3ffc00;
		value = (w >> 10) & 0xfff;
		return true;
	}
	if ((w & 0x7f800000) == 0x52800000) // movz: imm16 << (16 * hw)
	{
		mask = 0x7fffe0;
		value = (int64_t)((w >> 5) & 0xffff) << (16 * ((w >> 21) & 3));
		return true;
	}
	if ((w & 0x3e000000) == 0x28000000 && !(w & 0x04000000)) // ldp/stp (integer) signed offset
	{
		int64_t imm = (w >> 15) & 0x7f;
		if (imm & 0x40)
			imm -= 0x80;
		mask = 0x3f8000;
		value = imm << (2 + (w >> 31));
		return true;
	}
	return false;
}

/** Normalized words at `at`; for a field pattern the offset immediate is masked (false: not that kind of instruction). */
bool patternWords (const CodePattern& p, const uint32_t* at, int len, std::vector<uint32_t>& f)
{
	f = normalize (at, len);
	if (p.kind == 1 || p.kind == 2)
		f.resize (std::min<size_t> (f.size (), (size_t)kFpData[p.first]));
	if (p.kind != 2)
		return true;
	uint32_t mask = 0;
	int64_t v = 0;
	if ((int)f.size () <= p.before || !immField (at[p.before], mask, v))
		return false;
	f[p.before] &= ~mask;
	return true;
}

/** The pattern's constraints: what its adrp/add pairs load must be the same class's vtable / string. */
bool refsHold (const CodePattern& p, const uint32_t* at)
{
	for (auto& r : kPatternRefs)
	{
		if (strcmp (r.pattern, p.id))
			continue;
		uint64_t t = adrpAddTarget (at + r.at);
		std::string got;
		if (!t)
			return false;
		if (r.kind == 0)
			got = rttiName ((const void*)t);
		else if (!readCString (t, got))
			return false;
		if (got != r.value)
			return false;
	}
	for (auto& c : kPatternCalls)
	{
		if (strcmp (c.pattern, p.id))
			continue;
		uint32_t bl = at[c.word];
		if ((bl & 0xfc000000) != 0x94000000)
			return false;
		int64_t imm = bl & 0x3ffffff;
		if (imm & (1 << 25))
			imm -= 1 << 26;
		auto* t = at + c.word + imm;
		const CodePattern* cp = pattern (c.callee);
		if (!cp || !isCode (t))
			return false;
		FpRef want {kFpData + cp->first + 1, kFpData[cp->first]};
		auto f = normalize (t, (int)want.len); // the stored length: functions found through a call keep fewer words
		if (!equal (f, want))
			return false;
	}
	return true;
}

const PatternCall* callOf (const char* id)
{
	for (auto& c : kPatternCalls)
		if (!strcmp (c.pattern, id))
			return &c;
	return nullptr;
}

/** All places in the main executable's code where the pattern's normalized words occur. */
std::vector<const uint8_t*> findPattern (const CodePattern& p)
{
	FpRef want {kFpData + p.first + 1, kFpData[p.first]};
	int len = p.kind == 0 ? kFunctionFpLen : (int)want.len;
	auto [text, size] = mainText ();
	if (const PatternVia* via = viaOf (p.id))
	{
		// found through the call in its parent: check the callee's code instead of searching
		std::vector<const uint8_t*> out;
		const uint8_t* parent = (const uint8_t*)locatePattern (via->parent);
		uint32_t bl = 0;
		if (!readMem (parent + 4 * via->word, &bl, 4) || (bl & 0xfc000000) != 0x94000000)
			return out;
		int64_t imm = bl & 0x3ffffff;
		if (imm & (1 << 25))
			imm -= 1 << 26;
		auto* callee = (const uint32_t*)(parent + 4 * via->word + 4 * imm);
		std::vector<uint32_t> f;
		if (isCode (callee) && patternWords (p, callee, (int)want.len, f) && equal (f, want) && refsHold (p, callee))
			out.push_back ((const uint8_t*)callee);
		return out;
	}
	std::vector<const uint8_t*> found;
	if (!text || want.len == 0)
		return found;
	auto* w = (const uint32_t*)text;
	size_t n = size / 4;
	uint32_t first = want.words[0];
	const auto alt = alternative (p.id);
	if (alt.len && alt.len != want.len)
		throw std::runtime_error (std::string ("inconsistent pattern lengths for ") + p.id);
	for (size_t i = 0; i + want.len <= n; ++i)
	{
		bool page[32] = {false};
		uint32_t w0 = normWord (w[i], page);
		uint32_t m0 = 0;
		int64_t v0 = 0;
		if (p.kind == 2 && p.before == 0 && immField (w[i], m0, v0))
			w0 &= ~m0;
		if (w0 != first && (!alt.len || w0 != alt.words[0]))
			continue;
		std::vector<uint32_t> f;
		if (patternWords (p, w + i, (int)std::min<size_t> (len, n - i), f) &&
		    (equal (f, want) || (alt.len && equal (f, alt))) && refsHold (p, w + i))
			found.push_back ((const uint8_t*)(w + i));
	}
	return found;
}

void* resolvePattern (const char* id)
{
	const CodePattern* p = pattern (id);
	if (!p)
		throw std::runtime_error (std::string ("internal: unknown code pattern ") + id);
	auto found = findPattern (*p);
	if (found.size () > 1)
	{
		// identical copies (same instructions, same absolute targets) are one function in effect
		int len = p->kind == 0 ? kFunctionFpLen : p->kind == 1 ? p->before + 2 : (int)kFpData[p->first];
		auto form = absoluteForm ((const uint32_t*)found[0], len);
		bool same = true;
		for (size_t i = 1; i < found.size () && same; ++i)
			same = absoluteForm ((const uint32_t*)found[i], len) == form;
		if (same)
		{
			// prefer the copy at the analysed address, so an unchanged build reports "exact"
			uint64_t slide = gTestBase ? 0 : (uint64_t)_dyld_get_image_vmaddr_slide (0);
			auto it = std::find (found.begin (), found.end (), (const uint8_t*)(p->addr + slide));
			found = {it != found.end () ? *it : found[0]};
		}
	}
	if (found.size () != 1)
	{
		gLog[id] = {{"state", "missing"}, {"matches", found.size ()}};
		throw std::runtime_error (std::string ("Cubase internal '") + id + "' " +
		                          (found.empty () ? "was not found" : "was found more than once") +
		                          " in this Cubase build; the feature that needs it is unavailable");
	}
	const uint8_t* at = found[0];
	uint64_t slide = gTestBase ? 0 : (uint64_t)_dyld_get_image_vmaddr_slide (0);
	bool moved = (uint64_t)at != p->addr + slide;
	if (p->kind == 0 || p->kind == 2)
	{
		gLog[id] = {{"state", moved ? "moved" : "exact"}};
		return (void*)at; // kind 2: the caller decodes the offset (field ())
	}
	// data reference: decode adrp + add
	uint64_t target = adrpAddTarget ((const uint32_t*)at + p->before);
	if (!target)
		throw std::runtime_error (std::string ("internal: no adrp/add in pattern ") + id);
	gLog[id] = {{"state", moved ? "moved" : "exact"}};
	return (void*)target;
}

} // namespace

int slotOf (const void* obj, const Method& m)
{
	auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
	const void* vt = nullptr;
	if (!readMem (obj, &vt, sizeof (vt)))
		throw std::runtime_error (std::string ("internal: unreadable object for ") + m.id);
	auto key = std::make_pair (vt, std::string (m.id));
	if (auto it = gSlotCache.find (key); it != gSlotCache.end ())
		return it->second;
	if (auto it = gSlotMiss.find (key); it != gSlotMiss.end ())
		throw std::runtime_error (it->second);
	const MethodDef* def = methodDef (m.id);
	if (!def)
		throw std::runtime_error (std::string ("internal: no fingerprint definition for ") + m.id);
	Located r = locate (obj, *def);
	// log per class; the method's state is the worst over the classes seen
	json& e = gLog[m.id];
	if (!e.is_object ())
		e = {{"analysed_slot", m.slot}, {"classes", json::object ()}};
	std::string cls = rttiName (vt);
	e["classes"][cls] = r.slot < 0 ? json {{"state", "missing"}, {"anchors_found", r.anchors}}
	                               : json {{"state", r.how}, {"slot", r.slot}, {"anchors_found", r.anchors}};
	static const char* order[] = {"exact", "moved", "similar", "missing"};
	int worst = 0;
	for (auto& [k, v] : e["classes"].items ())
		for (int i = 0; i < 4; ++i)
			if (v.value ("state", "") == order[i])
				worst = std::max (worst, i);
	e["state"] = order[worst];
	if (r.slot < 0)
	{
		const std::string why = std::string ("Cubase internal '") + m.id + "' could not be located unambiguously in " + cls +
		                        " in this Cubase build; the feature that needs it is unavailable (it is never called at a guessed position)";
		gSlotMiss[key] = why; // the search is not repeated on every call
		throw std::runtime_error (why);
	}
	gSlotCache[key] = r.slot;
	return r.slot;
}

void* function (const char* id)
{
	auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
	return locatePattern (id);
}

void* dataRef (const char* id) { return function (id); }

size_t field (const char* id)
{
	auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
	const CodePattern* p = pattern (id);
	if (!p || p->kind != 2)
		throw std::runtime_error (std::string ("internal: no field pattern ") + id);
	if (auto it = gFieldCache.find (id); it != gFieldCache.end ())
		return it->second;
	CubaseMcp::BackgroundRead::deferPreparation ([key = std::string (id)] { Abi::field (key.c_str ()); }, id);
	uint32_t w = 0, mask = 0;
	int64_t v = 0;
	const PatternCall* call = callOf (id);
	if (call && call->consensus)
	{
		// every place that does it must agree, e.g. all allocations before the same constructor
		auto sites = findPattern (*p);
		std::set<int64_t> values;
		for (auto* at : sites)
			if (readMem ((const uint32_t*)at + p->before, &w, 4) && immField (w, mask, v))
				values.insert (v);
		if (values.size () != 1 || *values.begin () < 0)
		{
			gLog[id] = {{"state", "missing"}, {"sites", sites.size ()}, {"distinct_values", values.size ()}};
			throw std::runtime_error (std::string ("Cubase internal '") + id + "' " +
			                          (values.empty () ? "was not found" : "is not used consistently") +
			                          " in this Cubase build; the feature that needs it is unavailable");
		}
		v = *values.begin ();
		gLog[id] = {{"state", "exact"}, {"sites", sites.size ()}};
	}
	else
	{
		auto* at = (const uint32_t*)locatePattern (id);
		if (!readMem (at + p->before, &w, 4) || !immField (w, mask, v) || v < 0)
			throw std::runtime_error (std::string ("internal: no offset in field pattern ") + id);
	}
	gLog[id]["offset"] = v;
	gFieldCache[id] = (size_t)v;
	return (size_t)v;
}

bool plausibleObject (const void* obj, int slots)
{
	const void* vt = nullptr;
	if (!obj || ((uintptr_t)obj & 7) || !readMem (obj, &vt, sizeof (vt)) || !vt || ((uintptr_t)vt & 7))
		return false;
	for (int i = 0; i < slots; ++i)
	{
		const void* f = nullptr;
		if (!readMem ((const void* const*)vt + i, &f, sizeof (f)) || !isCode (f))
			return false;
	}
	return true;
}

bool read (const void* p, void* out, size_t n) { return readMem (p, out, n); }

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
	std::unique_lock<std::mutex> lock (gMutex, std::try_to_lock);
	if (!lock.owns_lock ()) return {{"resolved", json::object ()}, {"preparing", true}};
	return json {{"fingerprints_from_build", kFpSourceBuild}, {"resolved", gLog}};
}

json probe (const std::vector<std::string>& ids)
{
	json out = json::object ();
	for (auto& id : ids)
	{
		const CodePattern* p = nullptr;
		{
			auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
			p = pattern (id.c_str ());
		}
		if (p)
		{
			try
			{
				if (p->kind == 2)
					field (id.c_str ());
				else
					function (id.c_str ());
			}
			catch (const std::exception&) // recorded as missing in gLog
			{
			}
		}
		auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
		if (!gLog.contains (id))
		{
			out[id] = p ? "missing" : "not_used_yet";
			continue;
		}
		const json& e = gLog[id];
		if (e.contains ("state"))
		{
			out[id] = e["state"];
			continue;
		}
		// a virtual method: one state per class it was used on; the worst one counts
		static const std::vector<std::string> order = {"exact", "moved", "similar", "missing"};
		int worst = 0;
		const json classes = e.value ("classes", json::object ()); // a copy: items() of a temporary dangles
		for (auto& [cls, c] : classes.items ())
		{
			auto it = std::find (order.begin (), order.end (), c.value ("state", "missing"));
			worst = std::max (worst, it == order.end () ? 3 : (int)(it - order.begin ()));
		}
		out[id] = order[worst];
	}
	return out;
}

void setCodeRangeForTests (const void* base, size_t size)
{
	auto lock = CubaseMcp::BackgroundRead::lock (gMutex);
	gTestBase = (const uint8_t*)base;
	gTestSize = size;
	gSlotCache.clear ();
	gAddrCache.clear ();
	gMissCache.clear ();
	gSlotMiss.clear ();
	gFieldCache.clear ();
	gLog = json::object ();
}

} // namespace Abi
