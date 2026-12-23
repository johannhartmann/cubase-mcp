// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Recognizes the few short instruction sequences the Windows adapter checks before it trusts a method: a getter for a
// field and a direct branch. Pure logic, no Windows headers (tested in tests/unit_test.cpp).
#pragma once
#include "host_image.h"
#include <cstdint>
#include <cstring>
#include <optional>

namespace CubaseMcp::HostCode {
using HostImage::Arch;

constexpr size_t kBytes = 8; // what every check here reads

/** the distance from code to the target of the direct branch there; nothing when it is not one. x64: jmp rel32.
 *  Arm64: b, or bl (the Arm build calls where the x64 build jumps). */
inline std::optional<int64_t> branch (Arch arch, const uint8_t (&code)[kBytes])
{
	if (arch == Arch::X64 && code[0] == 0xE9)
	{
		int32_t delta;
		memcpy (&delta, code + 1, sizeof delta);
		return 5 + int64_t (delta);
	}
	uint32_t word;
	memcpy (&word, code, sizeof word);
	if ((arch == Arch::Arm64EC || arch == Arch::Arm64) && (word & 0x7C000000) == 0x14000000)
		return int64_t (int32_t (word << 6) >> 6) * 4;
	return std::nullopt;
}

enum class Accessor
{
	Value,   // returns the pointer stored at the offset
	Address, // returns the address of the member at the offset
	Forward, // goes on to another method with the member at the offset as its object
};

/** whether code is that accessor for the member at offset (a multiple of 8 below 0x80) and nothing else */
inline bool isAccessor (Arch arch, const uint8_t (&code)[kBytes], Accessor kind, uint8_t offset)
{
	if (arch == Arch::X64)
	{
		const uint8_t value[] = {0x48, 0x8B, 0x41, offset, 0xC3};   // mov rax, [rcx+offset]; ret
		const uint8_t address[] = {0x48, 0x8D, 0x41, offset, 0xC3}; // lea rax, [rcx+offset]; ret
		const uint8_t forward[] = {0x48, 0x83, 0xC1, offset, 0xE9}; // add rcx, offset; jmp
		return !memcmp (code, kind == Accessor::Value ? value : kind == Accessor::Address ? address : forward, 5);
	}
	if (arch != Arch::Arm64EC && arch != Arch::Arm64)
		return false;
	uint32_t first, second;
	memcpy (&first, code, 4);
	memcpy (&second, code + 4, 4);
	const uint32_t load = 0xF9400000 | uint32_t (offset / 8) << 10; // ldr x0, [x0, #offset]
	const uint32_t add = 0x91000000 | uint32_t (offset) << 10;      // add x0, x0, #offset
	if (first != (kind == Accessor::Value ? load : add))
		return false;
	return kind == Accessor::Forward ? (second & 0xFC000000) == 0x14000000 /* b */ : second == 0xD65F03C0 /* ret */;
}

} // namespace CubaseMcp::HostCode
