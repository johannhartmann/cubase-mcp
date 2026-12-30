// SPDX-License-Identifier: Apache-2.0
// Read branch targets, image addresses and layout operands from A64 instructions.
// tools/abi/windows/windows_abi_arm64ec.py decodes the same forms offline. An instruction of any other form has no operand:
// the evidence that names it is then missing, never guessed.
#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace CubaseMcp::Arm64 {

inline int64_t extend (uint64_t value, unsigned bits)
{
	return int64_t (value << (64 - bits)) >> (64 - bits);
}

/** b, bl: byte displacement */
inline std::optional<int64_t> branch (uint32_t word)
{
	if ((word & 0x7C000000) != 0x14000000) return {};
	return extend (word & 0x3FFFFFF, 26) * 4;
}

struct Page { unsigned reg; int64_t displacement; };
/** adrp: byte displacement between the pages */
inline std::optional<Page> adrp (uint32_t word)
{
	if ((word & 0x9F000000) != 0x90000000) return {};
	return Page {word & 31, extend ((word >> 5 & 0x7FFFF) << 2 | (word >> 29 & 3), 21) * 4096};
}

struct Memory { unsigned base; int64_t displacement; bool scaled; };
/** ldr/str of any size, with a scaled 12-bit or an unscaled 9-bit offset and no write-back */
inline std::optional<Memory> memory (uint32_t word)
{
	unsigned size = word >> 30;
	const unsigned opc = word >> 22 & 3;
	const bool vector = word >> 26 & 1;
	if (vector && (opc & 2))
	{
		if (size) return {};
		size = 4; // 128 bits
	}
	if (!vector && ((size == 3 && opc >= 2) || (size == 2 && opc == 3))) return {}; // prefetch, unallocated
	if ((word & 0x3B000000) == 0x39000000)
		return Memory {word >> 5 & 31, int64_t (word >> 10 & 0xFFF) << size, true};
	if ((word & 0x3B200C00) == 0x38000000)
		return Memory {word >> 5 & 31, extend (word >> 12 & 0x1FF, 9), false};
	return {};
}

/** ldp/stp with a signed offset and no write-back: the offset of the first or second register */
inline std::optional<int64_t> pair (uint32_t word, bool second)
{
	if ((word & 0x3B800000) != 0x29000000) return {};
	const unsigned opc = word >> 30;
	const bool vector = word >> 26 & 1;
	if (opc == 3 || (opc == 1 && !vector && !(word >> 22 & 1))) return {}; // unallocated, tagged
	const int64_t size = vector ? int64_t (4) << opc : opc == 2 ? 8 : 4;
	return extend (word >> 15 & 127, 7) * size + (second ? size : 0);
}

struct Add { unsigned base; int64_t value; bool wide, shifted; };
/** add/sub (without flags) of an immediate */
inline std::optional<Add> add (uint32_t word)
{
	if ((word & 0x3F800000) != 0x11000000) return {};
	const bool shifted = word >> 22 & 1;
	const int64_t value = int64_t (word >> 10 & 0xFFF) << (shifted ? 12 : 0);
	return Add {word >> 5 & 31, word >> 30 & 1 ? -value : value, (word >> 31) != 0, shifted};
}

/** movz */
inline std::optional<int64_t> move (uint32_t word)
{
	if ((word & 0x7F800000) != 0x52800000) return {};
	if (!(word >> 31) && (word >> 22 & 1)) return {}; // a 32-bit register has no upper half
	return int64_t (uint64_t (word >> 5 & 0xFFFF) << (16 * (word >> 21 & 3)));
}

/** adrp and the add, ldr or str that completes it, which has to use the same register: the absolute address */
inline std::optional<uint64_t> page (uint32_t first, uint32_t second, uint64_t address)
{
	const auto high = adrp (first);
	if (!high) return {};
	int64_t low = 0;
	if (const auto a = add (second))
	{
		if (a->base != high->reg || !a->wide || a->shifted || a->value < 0) return {};
		low = a->value;
	}
	else if (const auto m = memory (second))
	{
		if (m->base != high->reg || !m->scaled) return {};
		low = m->displacement;
	}
	else return {};
	return (address & ~uint64_t (0xFFF)) + uint64_t (high->displacement) + uint64_t (low);
}

/** The operand of one instruction, by the name the catalog gives its form: an absolute address for a branch, a
 *  number for all others. A page needs two instructions, see page (). */
inline std::optional<int64_t> operand (std::string_view form, uint32_t word, uint64_t address, bool second = false)
{
	if (form == "a64.branch")
	{
		const auto displacement = branch (word);
		if (!displacement) return {};
		return int64_t (address + uint64_t (*displacement));
	}
	if (form == "a64.mem")
	{
		const auto m = memory (word);
		if (!m) return {};
		return m->displacement;
	}
	if (form == "a64.pair") return pair (word, second);
	if (form == "a64.add")
	{
		const auto a = add (word);
		if (!a) return {};
		return a->value;
	}
	if (form == "a64.mov") return move (word);
	return {};
}
} // namespace CubaseMcp::Arm64
