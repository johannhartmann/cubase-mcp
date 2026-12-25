// SPDX-License-Identifier: Apache-2.0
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
int main ()
{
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
	return failures ? 1 : 0;
}
