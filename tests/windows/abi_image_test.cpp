// SPDX-License-Identifier: Apache-2.0
// Exercise the Windows resolver against a private, modified mapping of an installed Cubase. Nothing is executed, and
// the file is only read. Not part of ctest, because it needs a licensed Cubase:
//   cubase-mcp-windows-image-test "C:/Program Files/Steinberg/Cubase 16/Cubase 16.exe" tools/abi/windows/windows_abi_reference.json
// The Arm64EC image is relinked in memory in ways a Cubase update does it. The resolver has to find the new place or
// refuse. The reference addresses only judge the result.
#include "abi_resolver.h"
#include "arm64_operands.h"
#include "compat.h"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace A = CubaseMcp::Arm64;
namespace Abi {
void setImageForTests (const void*);
void resetForTests ();
nlohmann::json evidenceForTests (const char*);
uintptr_t witnessForTests (const char*);
std::vector<uintptr_t> tablesForTests (const std::string& type);
const nlohmann::json& catalogForTests ();
}
#if defined(_M_ARM64EC) || defined(_M_ARM64)
static constexpr bool arm = true;
#else
static constexpr bool arm = false;
#endif
namespace Compat {
const Build& build ()
{
	static const Build unknown {true, "99.12.34.5678", "future-build", arm ? "arm64ec" : "x86_64", "windows"};
	return unknown;
}
}

static int failures = 0;
static uintptr_t base = 0;
static size_t imageSize = 0;

static void check (const std::string& name, bool pass)
{
	printf ("%s %s\n", pass ? "ok" : "FAIL", name.c_str ());
	fflush (stdout);
	if (!pass) ++failures;
}
static std::optional<uintptr_t> find (const std::string& id)
{
	try { return reinterpret_cast<uintptr_t> (Abi::function (id.c_str ())); }
	catch (const std::exception&) { return {}; }
}
static uint32_t& word (uintptr_t at) { return *reinterpret_cast<uint32_t*> (at); }
static bool put (uint32_t& w, uint32_t mask, uint32_t bits) { w = (w & ~mask) | (bits & mask); return true; }

struct Unit { uintptr_t begin, end; intptr_t delta; };
static std::vector<Unit> units;
static uintptr_t moved (uintptr_t at)
{
	auto it = std::upper_bound (units.begin (), units.end (), at, [] (uintptr_t a, const Unit& u) { return a < u.begin; });
	return it != units.begin () && at < (--it)->end ? at + it->delta : at;
}

/** Point the branch at 'at', which was linked for 'from', to where its target went */
static void rebranch (uintptr_t at, uintptr_t from)
{
	uint32_t& w = word (at);
	if (auto d = A::branch (w))
	{
		int64_t n = int64_t (moved (from + *d) - at) / 4;
		if (n < -(1 << 25) || n >= (1 << 25)) throw std::runtime_error ("branch out of range");
		put (w, 0x3FFFFFF, uint32_t (n));
	}
	else if ((w & 0xFF000000) == 0x54000000 || (w & 0x7E000000) == 0x34000000)
	{
		int64_t n = int64_t (moved (from + A::extend (w >> 5 & 0x7FFFF, 19) * 4) - at) / 4;
		if (n >= -(1 << 18) && n < (1 << 18)) put (w, 0x7FFFF << 5, uint32_t (n) << 5);
	}
}
static void repage (uintptr_t at, uintptr_t from, uintptr_t target)
{
	int64_t n = (int64_t (target >> 12) - int64_t (at >> 12));
	put (word (at), 0x60FFFFE0, uint32_t (n & 3) << 29 | uint32_t (n >> 2 & 0x7FFFF) << 5);
	(void)from;
}

static size_t rejected (const std::map<std::string, uintptr_t>& expected, const char* what, size_t& wrong)
{
	size_t refused = 0;
	for (const auto& [id, want] : expected)
	{
		auto got = find (id);
		if (!got) { ++refused; printf ("   refused: %s\n", id.c_str ()); }
		else if (*got != want) { ++wrong; printf ("   WRONG (%s): %s %llx, expected %llx\n", what, id.c_str (), (unsigned long long)*got, (unsigned long long)want); }
	}
	return refused;
}

int main (int argc, char** argv)
try
{
	if (argc != 3) { printf ("usage: %s <Cubase.exe> <windows_abi_reference.json>\n", argv[0]); return 2; }
	const auto manifest = nlohmann::json::parse (std::ifstream (argv[2]));
	HANDLE file = CreateFileW (std::filesystem::path (argv[1]).c_str (), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	HANDLE section = file == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW (file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
	auto view = section ? static_cast<uint8_t*> (MapViewOfFile (section, FILE_MAP_COPY, 0, 0, 0)) : nullptr;
	if (!view) throw std::runtime_error ("Cannot map the image: error " + std::to_string (GetLastError ()));
	base = reinterpret_cast<uintptr_t> (view);
	const auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*> (view + reinterpret_cast<IMAGE_DOS_HEADER*> (view)->e_lfanew);
	imageSize = nt->OptionalHeader.SizeOfImage;
	std::vector<std::pair<uintptr_t, size_t>> data;
	auto* s = IMAGE_FIRST_SECTION (nt);
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
	{
		DWORD old = 0;
		const bool code = s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE;
		if (!VirtualProtect (view + s[i].VirtualAddress, s[i].Misc.VirtualSize, code ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY, &old))
			throw std::runtime_error ("Cannot make the private mapping writable");
		if (!code) data.push_back ({base + s[i].VirtualAddress, s[i].Misc.VirtualSize});
	}
	Abi::setImageForTests (view);

	// 1. The image as it is
	const auto& reference = manifest.at (arm ? "arm64ec" : "x64");
	std::map<std::string, uintptr_t> expected;
	for (const char* table : {"functions", "resources"})
		for (const auto& [id, rva] : reference.at (table).items ()) expected[id] = base + rva.get<size_t> ();
	for (const auto& [id, value] : manifest.at ("fields").items ()) expected[id] = value;
	if (reference.contains ("fields"))
		for (const auto& [id, value] : reference.at ("fields").items ()) expected[id] = value;
	const auto& patterns = Abi::catalogForTests ().at ("patterns");
	for (const auto& [id, row] : patterns.items ())
		if (!expected.count (id))
			if (auto v = find (id)) expected[id] = *v; // composed parts and call witnesses
			else check ("reference image: " + id, false);
	Abi::resetForTests ();
	size_t wrong = 0;
	const auto start = std::chrono::steady_clock::now ();
	size_t refused = rejected (expected, "reference", wrong);
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now () - start).count ();
	printf ("%zu dependencies resolved in %lld ms\n", expected.size () - refused, (long long)ms);
	check ("the reference image resolves every dependency to its reference", !refused && !wrong && expected.size () == patterns.size ());

	// 2. Methods: every class variant, then with one method less in front of it
	struct Virtual { std::string id; int slot; uintptr_t table; };
	std::vector<Virtual> methods;
	std::map<std::string, std::vector<uintptr_t>> byType;
	size_t noTable = 0, badSlot = 0;
	const auto slotOf = [] (const Virtual& m, uintptr_t table) -> int {
		const void* mock = reinterpret_cast<const void*> (table);
		try { return Abi::slotOf (&mock, {m.id.c_str (), m.slot}); }
		catch (const std::exception&) { return -1; }
	};
	for (const auto& [id, rows] : Abi::catalogForTests ().at ("methods").items ())
		for (const auto& row : rows)
		{
			const std::string type = row.at ("type");
			if (!byType.count (type)) byType[type] = Abi::tablesForTests (type);
			if (byType[type].empty ()) { ++noTable; continue; }
			methods.push_back ({id, row.at ("slot"), byType[type].front ()});
			if (slotOf (methods.back (), methods.back ().table) != methods.back ().slot) { ++badSlot; printf ("   %s on %s\n", id.c_str (), type.c_str ()); }
		}
	printf ("%zu class variants of virtual methods, %zu without a table\n", methods.size (), noTable);
	check ("the reference image resolves every virtual method to its slot", !noTable && !badSlot);
	size_t shifted = 0, lost = 0;
	wrong = 0;
	std::vector<uintptr_t> copy (1025 + 1);
	for (const auto& m : methods)
	{
		if (m.slot < 4) continue;
		// The mock table keeps the RTTI locator in front of it, so that it is a table of the same class.
		size_t n = 0;
		for (MEMORY_BASIC_INFORMATION i {}; n < 1024; ++n)
		{
			const auto fn = reinterpret_cast<uintptr_t*> (m.table)[n];
			if (fn - base >= imageSize || !VirtualQuery ((void*)fn, &i, sizeof i) || !(i.Protect & 0xF0)) break;
		}
		std::copy_n (reinterpret_cast<uintptr_t*> (m.table) - 1, n + 1, copy.begin ());
		std::copy (copy.begin () + 4, copy.begin () + 1 + n, copy.begin () + 3); // without the third method
		copy[n] = 0;
		Abi::resetForTests ();
		const int got = slotOf (m, reinterpret_cast<uintptr_t> (copy.data () + 1));
		if (got == m.slot - 1) ++shifted;
		else if (got < 0) ++lost;
		else { ++wrong; printf ("   WRONG: %s slot %d, expected %d\n", m.id.c_str (), got, m.slot - 1); }
	}
	printf ("%zu moved methods found, %zu refused\n", shifted, lost);
	check ("a method that moved in its table is found or refused, never mistaken", !wrong && shifted > lost);
	if (!arm) return failures ? 1 : 0;

	// 3. Changed evidence, one dependency at a time
	auto* config = reinterpret_cast<uint8_t*> (base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress);
	uintptr_t hybrid = *reinterpret_cast<uintptr_t*> (config + 0xC8);
	if (hybrid - base >= imageSize) hybrid = hybrid - 0x140000000 + base;
	const auto* meta = reinterpret_cast<uint32_t*> (hybrid);
	std::vector<std::pair<uintptr_t, uintptr_t>> armCode;
	uintptr_t cave = 0, caveEnd = 0;
	for (uint32_t i = 0; i < meta[2]; ++i)
	{
		const auto* r = reinterpret_cast<uint32_t*> (base + meta[1]) + 2 * i;
		const uintptr_t begin = base + (r[0] & ~3u), end = begin + r[1];
		if ((r[0] & 3) == 1) armCode.push_back ({begin, end});
		if ((r[0] & 3) == 2 && end - begin > caveEnd - cave) { cave = begin; caveEnd = end; } // x64 code: no evidence there
	}
	size_t followed = 0, refusedChange = 0, wrongChange = 0, kept = 0, refusedBroken = 0, wrongBroken = 0, refusedTwice = 0, sameTwice = 0, wrongTwice = 0;
	for (const auto& [id, row] : patterns.items ())
	{
		if (!row.contains ("bytes")) continue;
		Abi::resetForTests ();
		if (!find (id)) continue;
		const uintptr_t at = Abi::witnessForTests (id.c_str ());
		const auto again = [&] { Abi::resetForTests (); return find (id); };
		const std::string mask = row.at ("mask"), form = row.value ("decode", "");
		if (row.at ("kind") == "value")
		{
			// the same access with another operand
			uint32_t& w = word (at + row.at ("at").get<size_t> ());
			const uint32_t old = w;
			const auto before = A::operand (form, old, 0, row.value ("second", false));
			if (form == "a64.mem") put (w, 0x3FFC00, old + 0x400);
			else if (form == "a64.pair") put (w, 0x3F8000, old + 0x8000);
			else if (form == "a64.add") put (w, 0x3FFC00, old + (8 << 10));
			else put (w, 0x1FFFE0, old + (8 << 5));
			const auto after = A::operand (form, w, 0, row.value ("second", false));
			auto got = again ();
			if (!got) ++refusedChange;
			else if (before && after && *got == expected[id] + (*after - *before)) ++followed;
			else { ++wrongChange; printf ("   WRONG after a layout change: %s\n", id.c_str ()); }
			if (!got && !row.value ("consensus", false)) printf ("   refused after a layout change: %s\n", id.c_str ());
			w = old;
		}
		// one instruction of the evidence is another one
		size_t exact = 0;
		while (exact + 8 <= mask.size () && mask.compare (exact, 8, "ffffffff")) exact += 8;
		uint32_t& w = word (at + exact / 2);
		const uint32_t old = w;
		w ^= 1u << 21;
		auto got = again ();
		if (!got) ++refusedBroken;
		else if (row.value ("consensus", false) && *got == expected[id]) ++kept; // the other witnesses still agree
		else { ++wrongBroken; printf ("   WRONG with changed evidence: %s\n", id.c_str ()); }
		w = old;
		// the same evidence twice, the second time with other targets
		std::vector<uint8_t> saved (mask.size () / 2);
		memcpy (saved.data (), (void*)(cave + 64), saved.size ());
		memcpy ((void*)(cave + 64), (void*)at, saved.size ());
		got = again ();
		if (!got) ++refusedTwice;
		else if (*got == expected[id] && (row.contains ("refs") && !row.at ("refs").empty () || row.value ("consensus", false))) ++sameTwice;
		else { ++wrongTwice; printf ("   WRONG with ambiguous evidence: %s\n", id.c_str ()); }
		memcpy ((void*)(cave + 64), saved.data (), saved.size ());
	}
	printf ("changed operand: %zu followed, %zu refused; changed evidence: %zu refused, %zu confirmed by other witnesses; "
	        "ambiguous evidence: %zu refused, %zu told apart by class or agreement\n", followed, refusedChange, refusedBroken, kept, refusedTwice, sameTwice);
	check ("a changed layout is read from the code or refused", !wrongChange && followed > refusedChange);
	check ("changed evidence is refused", !wrongBroken && refusedBroken);
	check ("ambiguous evidence is refused", !wrongTwice && refusedTwice);

	// 4. Relink: every function that is a target or a witness moves, and everything that refers to it follows
	std::map<uintptr_t, uintptr_t> functions; // from the unwind data
	for (uint32_t i = 0; i < meta[17] / 8; ++i)
	{
		const auto* f = reinterpret_cast<uint32_t*> (base + meta[16]) + 2 * i;
		const uintptr_t begin = base + f[0];
		const uint32_t length = f[1] & 3 ? f[1] >> 2 & 0x7FF : word (base + f[1]) & 0x3FFFF;
		for (const auto& [a, z] : armCode) if (begin >= a && begin < z) functions[begin] = begin + 4 * uintptr_t (length);
	}
	Abi::resetForTests ();
	std::vector<Unit> found;
	const auto include = [&] (uintptr_t at) {
		auto next = functions.upper_bound (at);
		if (next != functions.begin ())
			if (auto own = std::prev (next); at < own->second) { found.push_back ({own->first, own->second, 0}); return; }
		if (next != functions.end () && next->first - at <= 256) found.push_back ({at, next->second, 0}); // code before the prologue
	};
	for (const auto& [id, row] : patterns.items ())
	{
		if (!find (id)) continue;
		if (row.at ("result") == "code") include (expected[id]);
		if (row.contains ("bytes")) include (Abi::witnessForTests (id.c_str ()));
	}
	std::sort (found.begin (), found.end (), [] (const Unit& a, const Unit& b) { return a.begin < b.begin; });
	for (const auto& u : found)
		if (!units.empty () && u.begin < units.back ().end) units.back ().end = std::max (units.back ().end, u.end);
		else units.push_back (u);
	uintptr_t to = cave + 0x104;
	for (auto& u : units)
	{
		u.delta = intptr_t (to - u.begin);
		to += u.end - u.begin + 0x2C;
		to &= ~uintptr_t (3);
	}
	if (to >= caveEnd) throw std::runtime_error ("No room to move the functions to");
	size_t branches = 0, pages = 0, pointers = 0;
	for (const auto& [a, z] : armCode)
		for (uintptr_t at = a & ~uintptr_t (3); at + 4 <= z; at += 4)
		{
			if (auto d = A::branch (word (at)); d && moved (at + *d) != at + *d && moved (at) == at) { rebranch (at, at); ++branches; }
			const auto page = A::adrp (word (at));
			if (!page) continue;
			for (uintptr_t low = at + 4; low < at + 64 && low + 4 <= z; low += 4)
				if (auto target = A::page (word (at), word (low), at))
				{
					const uintptr_t now = moved (uintptr_t (*target));
					if (now != *target && A::add (word (low)))
					{
						repage (at, at, now);
						put (word (low), 0x3FFC00, uint32_t (now & 0xFFF) << 10);
						++pages;
					}
					break;
				}
		}
	for (const auto& [a, n] : data)
		for (uintptr_t at = a; at + 8 <= a + n; at += 8)
		{
			auto& p = *reinterpret_cast<uintptr_t*> (at);
			if (p - base < imageSize && moved (p) != p) { p = moved (p); ++pointers; }
		}
	for (const auto& u : units)
	{
		memcpy ((void*)(u.begin + u.delta), (void*)u.begin, u.end - u.begin);
		for (uintptr_t from = u.begin; from < u.end; from += 4)
		{
			const uintptr_t at = from + u.delta;
			rebranch (at, from);
			if (auto page = A::adrp (word (from))) repage (at, from, (from & ~uintptr_t (0xFFF)) + page->displacement);
		}
	}
	for (const auto& u : units) for (uintptr_t at = u.begin; at < u.end; at += 4) word (at) = 0xD4200000; // brk
	printf ("moved %zu functions; %zu branches, %zu page references and %zu pointers follow\n", units.size (), branches, pages, pointers);
	auto relinked = expected;
	size_t movedTargets = 0;
	for (const auto& [id, row] : patterns.items ())
		if (row.at ("result") == "code" && moved (expected[id]) != expected[id]) { relinked[id] = moved (expected[id]); ++movedTargets; }
	Abi::resetForTests ();
	wrong = 0;
	refused = rejected (relinked, "relinked", wrong);
	printf ("%zu of %zu dependencies found again (%zu functions at a new address), %zu refused\n", relinked.size () - refused - wrong, relinked.size (), movedTargets, refused);
	check ("a relinked image resolves to the new places, never to an old or wrong one", !wrong && refused * 10 <= relinked.size ());
	return failures ? 1 : 0;
}
catch (const std::exception& e)
{
	printf ("FAIL %s\n", e.what ());
	return 1;
}
