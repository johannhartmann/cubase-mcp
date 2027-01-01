// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Which architecture a Windows host executable was built for, from its PE header. Pure logic, no Windows headers
// (tested in tests/unit_test.cpp). The x64 method table fits the x64 Cubase only: an Arm64EC Cubase carries the same
// machine type, but other code at other addresses.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <limits>

namespace CubaseMcp::HostImage {

enum class Arch { Unknown, X64, Arm64EC, Arm64 };

/** Host-name recognition, not a supported-version list. Capability checks happen on the actual interfaces. */
inline bool isCubaseExecutable (std::wstring_view filename)
{
	std::wstring name (filename);
	for (auto& ch : name) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
	if (name.size () < 10 || name.compare (0, 6, L"cubase") ||
	    name.compare (name.size () - 4, 4, L".exe")) return false;
	auto version = std::wstring_view (name).substr (6, name.size () - 10);
	if (version.empty ()) return true;
	if (version.front () == L' ') version.remove_prefix (1);
	if (version.empty ()) return false;
	for (auto ch : version) if (ch < L'0' || ch > L'9') return false;
	return true;
}

/** Numeric CLI selector; zero means automatic selection, not a supported-version list. */
inline int majorSelector (std::string_view text)
{
	if (text.empty ()) return 0;
	int value = 0;
	for (char c : text)
	{
		if (c < '0' || c > '9' || value > (std::numeric_limits<int>::max () - (c - '0')) / 10) return 0;
		value = value * 10 + c - '0';
	}
	return value;
}

/** A requested host identity must match; this is routing, never a compatibility gate. */
inline int majorFromVersion (std::string_view version)
{
    return majorSelector (version.substr (0, version.find ('.')));
}

inline bool matchesMajor (std::string_view selector, std::string_view version)
{
    return selector.empty () || (majorSelector (selector) > 0 &&
        majorSelector (selector) == majorFromVersion (version));
}

inline int majorFromName (std::wstring_view name)
{
	if (!isCubaseExecutable (name)) return 0;
	std::string number;
	for (auto c : name.substr (6, name.size () - 10)) if (c != L' ') number += char (c);
	return majorSelector (number);
}

/** machine is IMAGE_FILE_HEADER::Machine. An Arm64EC executable says AMD64 there and is told apart by the hybrid
 *  metadata of its load configuration (CHPEMetadataPointer), which an x64 executable does not have. */
constexpr Arch archOf (uint16_t machine, bool hybridMetadata)
{
	if (machine == 0xAA64)
		return Arch::Arm64;
	if (machine == 0x8664)
		return hybridMetadata ? Arch::Arm64EC : Arch::X64;
	return Arch::Unknown;
}

/** as cubase_status and diagnostics report it in "arch" */
inline std::string archName (Arch a)
{
	return a == Arch::X64 ? "x86_64" : a == Arch::Arm64EC ? "arm64ec" : a == Arch::Arm64 ? "arm64" : "other";
}

/** as diagnostics reports it in "platform"; also the prefix of the build identity, so that a run on one architecture
 *  never verifies the other */
inline std::string platformName (Arch a) { return "windows-" + (a == Arch::X64 ? "x64" : archName (a)); }

} // namespace CubaseMcp::HostImage
