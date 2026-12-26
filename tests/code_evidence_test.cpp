// SPDX-License-Identifier: Apache-2.0
#include "arm64_operands.h"
#include "code_evidence.h"
#include <cstdio>

using namespace CubaseMcp::CodeEvidence;
static int failures = 0;
static void check (const char* name, bool pass)
{
	printf ("%s %s\n", pass ? "ok" : "FAIL", name);
	if (!pass) ++failures;
}
static Pattern exact (std::initializer_list<uint8_t> bytes)
{
	return {bytes, std::vector<uint8_t> (bytes.size (), 255)};
}
/** One word per assembler line; the encodings are fixed by the architecture. */
static void arm64Operands ()
{
	namespace A = CubaseMcp::Arm64;
	const auto is = [] (const char* form, uint32_t word, int64_t value, bool second = false) {
		auto found = A::operand (form, word, 0x140001000, second);
		return found && *found == value;
	};
	const auto none = [] (const char* form, uint32_t word) { return !A::operand (form, word, 0x140001000); };
	check ("a64: b and bl, forward and backward",
	       is ("a64.branch", 0x94000002, 0x140001008) && is ("a64.branch", 0x17FFFFFF, 0x140000FFC) &&
	       is ("a64.branch", 0x96000000, 0x140001000 - 0x8000000));
	check ("a64: b.eq, cbz, br, ret and nop are no direct branches",
	       none ("a64.branch", 0x54000040) && none ("a64.branch", 0xB4000040) && none ("a64.branch", 0xD61F0100) &&
	       none ("a64.branch", 0xD65F03C0) && none ("a64.branch", 0xD503201F));
	check ("a64: scaled offsets of ldr x, ldr w, ldrh, strb, str d and str q",
	       is ("a64.mem", 0xF9404400, 0x88) && is ("a64.mem", 0xB9408800, 0x88) && is ("a64.mem", 0x79411000, 0x88) &&
	       is ("a64.mem", 0x39022000, 0x88) && is ("a64.mem", 0xFD004400, 0x88) && is ("a64.mem", 0x3D802400, 0x90));
	check ("a64: unscaled offsets, also negative ones", is ("a64.mem", 0xF85F8000, -8) && is ("a64.mem", 0xB8004001, 4));
	check ("a64: write-back, register offsets, prefetch, pairs and add are no plain load",
	       none ("a64.mem", 0xF8408400) && none ("a64.mem", 0xF8408C00) && none ("a64.mem", 0xF8616800) &&
	       none ("a64.mem", 0xF9800000) && none ("a64.mem", 0xA9400400) && none ("a64.mem", 0x91000400));
	check ("a64: both registers of ldp x and stp w, also negative",
	       is ("a64.pair", 0xA9428801, 0x28) && is ("a64.pair", 0xA9428801, 0x30, true) &&
	       is ("a64.pair", 0x290D0C02, 0x68) && is ("a64.pair", 0x290D0C02, 0x6C, true) && is ("a64.pair", 0xA97F0400, -16));
	check ("a64: a pair with write-back or a single load is no pair", none ("a64.pair", 0xA9BF7BFD) && none ("a64.pair", 0xF9404400));
	check ("a64: add, add with a shifted immediate and sub",
	       is ("a64.add", 0x9100A000, 0x28) && is ("a64.add", 0x91400400, 0x1000) && is ("a64.add", 0xD100A000, -0x28));
	check ("a64: adds, subs and a register add are no layout operand",
	       none ("a64.add", 0xB100A000) && none ("a64.add", 0xF100A01F) && none ("a64.add", 0x8B010000));
	check ("a64: movz, also shifted", is ("a64.mov", 0xD2800700, 0x38) && is ("a64.mov", 0x52800700, 0x38) && is ("a64.mov", 0xD2A00020, 0x10000));
	check ("a64: movn, movk and mov between registers are no size",
	       none ("a64.mov", 0x92800020) && none ("a64.mov", 0xF2800700) && none ("a64.mov", 0xAA0003E1));
	check ("a64: an unknown form has no operand", none ("a64.other", 0xD2800700) && none ("a64.page", 0x90000008));

	// adrp x8, #0x1000 ahead or behind, completed by the next instruction
	const uint32_t ahead = 0xB0000008, behind = 0xF0FFFFE8, addX8 = 0x910AE108, ldrX8 = 0xF9415D09;
	const auto page = [] (uint32_t a, uint32_t b, uint64_t at) { return A::page (a, b, at).value_or (0); };
	check ("a64: adrp with add and with ldr", page (ahead, addX8, 0x140001234) == 0x1400022B8 && page (ahead, ldrX8, 0x140001234) == 0x1400022B8);
	check ("a64: adrp to a page behind", page (behind, addX8, 0x140001234) == 0x1400002B8);
	check ("a64: the page follows the code that moved", page (ahead, addX8, 0x140009234) == 0x14000A2B8);
	check ("a64: another register does not complete the page", !A::page (ahead, 0x910AE129, 0x140001234) && !A::page (ahead, 0xF9415D29, 0x140001234));
	check ("a64: sub, a shifted add, a 32-bit add and an unscaled load do not complete a page",
	       !A::page (ahead, 0xD10AE108, 0) && !A::page (ahead, 0x914AE108, 0) && !A::page (ahead, 0x110AE108, 0) && !A::page (ahead, 0xF8408109, 0));
	check ("a64: adr is no page", !A::page (0x30000008, addX8, 0));

	// ldr x8, [x0, #0x88]; ret with only the offset masked
	const Pattern load {{0x08, 0, 0x40, 0xF9, 0xC0, 3, 0x5F, 0xD6}, {0xFF, 3, 0xC0, 0xFF, 255, 255, 255, 255}};
	const uint8_t code[] {0x08, 0x44, 0x40, 0xF9, 0xC0, 3, 0x5F, 0xD6};
	std::vector<uint8_t> image (256, 0);
	const auto find = [&] { return locate ({{image.data (), image.size (), 0x700000}}, load, {}, 4); };
	std::copy_n (code, 8, image.begin () + 66);
	check ("a64: bytes between two instructions are no evidence", find ().state == Match::Missing);
	std::copy_n (code, 8, image.begin () + 128);
	check ("a64: moved code is found at its instruction boundary", find ().state == Match::Unique && find ().address == 0x700080);
	std::copy_n (code, 8, image.begin () + 160);
	check ("a64: two places are refused", find ().state == Match::Ambiguous);
	image[160] = 0x09; // another register
	check ("a64: registers stay evidence", find ().state == Match::Unique && find ().address == 0x700080);
}
int main ()
{
	arm64Operands ();
	std::vector<uint8_t> image (256, 0xCC);
	Pattern load {{0x48, 0x8B, 0x81, 0x88, 0, 0, 0, 0xC3}, {255,255,255,0,0,0,0,255}};
	std::copy (load.bytes.begin (), load.bytes.end (), image.begin () + 64);
	auto find = [&] { return locate ({{image.data (), image.size (), 0x700000}}, load); };
	check ("code moved independently of build identity", find ().state == Match::Unique && find ().address == 0x700040);
	image[67] = 0xA8;
	auto field = integer (image.data (), image.size (), 67, 4, true);
	check ("changed field offset is decoded, never taken from the reference", find ().state == Match::Unique && field && *field == 0xA8);
	std::copy_n (image.begin () + 64, 8, image.begin () + 160);
	check ("two code locations are refused", find ().state == Match::Ambiguous);
	check ("semantic evidence may distinguish otherwise equal code", locate ({{image.data (), image.size (), 0x700000}}, load,
	       [] (uintptr_t at) { return at == 0x7000A0; }).address == 0x7000A0);
	image[65] = image[161] = 0x89;
	check ("changed opcode is refused", find ().state == Match::Missing);
	check ("truncated operands are refused", !integer (image.data (), 8, 7, 4, true));
	uint8_t displacement[] {0xFC,0xFF,0xFF,0xFF};
	check ("relative branches decode signed displacements", integer (displacement, 4, 0, 4, true) == -4);
	check ("a fully wildcarded signature cannot match", locate ({{image.data (), image.size (), 0}}, {{0},{0}}).state == Match::Missing);
	check ("pattern cannot overread a code section", locate ({{image.data (), 3, 0}}, load).state == Match::Missing);

	auto body = exact ({0xC3}), before = exact ({0x31,0xC0,0xC3}), after = exact ({0xB0,0x01,0xC3});
	std::vector<std::vector<uint8_t>> table (70, {0xCC});
	auto matches = [&] (int n, const Pattern& p) {
		return n >= 0 && size_t (n) < table.size () && p.matches (table[n].data (), table[n].size ());
	};
	table[12] = body.bytes;
	check ("method shifted forward", method (9, body, {}, matches) == 12);
	table[12] = {0xCC}; table[6] = body.bytes;
	check ("method shifted backward", method (9, body, {}, matches) == 6);
	table[12] = body.bytes;
	check ("identical trivial methods are not guessed", !method (9, body, {}, matches));
	table[11] = before.bytes; table[13] = after.bytes;
	check ("two independent anchors locate a shifted trivial method",
	       method (9, body, {{-1,before},{1,after}}, matches) == 12);
	table[13] = {0xCC}; table[7] = after.bytes;
	check ("disagreeing anchors are refused", !method (9, body, {{-1,before},{1,after}}, matches));
	check ("missing method is refused", !method (9, exact ({0x90,0xC3}), {}, matches));
	Pattern jump {{0xE9,1,2,3,4}, {255,0,0,0,0}};
	table.assign (70, {0xCC});
	table[9] = {0xE9,10,20,30,40}; table[12] = {0xE9,40,30,20,10};
	check ("different masked jump destinations do not distinguish methods", !method (9, jump, {}, matches));
	table[11] = before.bytes; table[13] = after.bytes;
	check ("unique neighbours locate an ambiguous jump thunk", method (9, jump, {{-1,before},{1,after}}, matches) == 12);
	table[36] = before.bytes;
	check ("an anchor duplicate anywhere in its full search range prevents guessing", !method (9, jump, {{-1,before},{1,after}}, matches, 30));

	const Pattern stub {{0, 0, 0, 0x14}, {0, 0, 0, 0xFC}}; // b, to anywhere
	table.assign (70, {0xCC});
	table[12] = {0x10, 0x20, 0x30, 0x15};
	check ("a64: the only jump nearby is not taken for the method", !method (9, stub, {}, matches));
	table[11] = before.bytes; table[13] = after.bytes;
	check ("a64: two neighbours locate a lone jump", method (9, stub, {{-1,before},{1,after}}, matches) == 12);
	return failures ? 1 : 0;
}
