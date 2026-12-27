// SPDX-License-Identifier: Apache-2.0
// Exercise the real Windows resolver against a host with no registered build profile.
#include "abi_resolver.h"
#include "arm64_operands.h"
#include "compat.h"
#include "windows_files.h"
#include "atomic_file.h"
#include <cstdio>
#include <stdexcept>
#include <vector>
#include <algorithm>

namespace Abi {
nlohmann::json evidenceForTests (const char*);
int methodForTests (const void* const*, const nlohmann::json&);
}

// The catalog of the architecture this test was built for
#if defined(_M_ARM64EC) || defined(_M_ARM64)
static constexpr bool arm = true;
#else
static constexpr bool arm = false;
#endif

namespace Compat {
const Build& build ()
{
	static const Build unknown {true, "99.12.34.5678", "future-build", arm ? "arm64ec" : "x86_64", arm ? "windows-arm64" : "windows-x64"};
	return unknown;
}
}

static int failures = 0;
static void check (const char* name, bool pass)
{
	printf ("%s %s\n", pass ? "ok" : "FAIL", name);
	if (!pass) ++failures;
}
static bool refuses (const Abi::Method& method, const void* obj)
{
	try { Abi::slotOf (obj, method); }
	catch (const std::runtime_error&) { return true; }
	return false;
}
static bool refusesField (const char* id)
{
	try { Abi::field (id); }
	catch (const std::runtime_error&) { return true; }
	return false;
}
/** Write another layout operand into the witness that starts at 'code' */
static void setOperand (uint8_t* code, const nlohmann::json& row, uint32_t value)
{
	if (!row.contains ("decode")) { memcpy (code + row.at ("capture").get<size_t> (), &value, sizeof value); return; }
	uint32_t word = 0;
	code += row.at ("at").get<size_t> ();
	memcpy (&word, code, sizeof word);
	const unsigned size = word >> 30; // a scaled load of a general register
	word = (word & ~uint32_t (0xFFF << 10)) | (value >> size) << 10;
	memcpy (code, &word, sizeof word);
}
static unsigned char running (const void*) { return 1; }
static unsigned char stopped (const void*) { return 0; }

int main ()
{
	const void* table[6] {};
	table[5] = reinterpret_cast<const void*> (&running);
	const void** object = table;
	const Abi::Method transport {"ITransportDevice3::isRunning", 5};
	check ("unknown Cubase build still resolves the host transport interface", Abi::slotOf (&object, transport) == 5);
	check ("resolved interface is callable", reinterpret_cast<unsigned char (*) (const void*)> (table[5]) (&object) == 1);
	check ("diagnostics report how the interface was resolved", Abi::probe ({transport.id})[transport.id] == "interface");
	check ("missing object is refused", refuses (transport, nullptr));
	table[5] = &object;
	check ("non-code vtable target is refused", refuses (transport, &object));
	table[5] = reinterpret_cast<const void*> (&running);
	check ("a later valid object recovers", Abi::slotOf (&object, transport) == 5);
	check ("negative interface slot is refused", refuses ({"ITest::invalid", -1}, &object));
	try { Abi::function ("ProjectEdit::addCommand"); check ("unvalidated native address is refused", false); }
	catch (const std::runtime_error&) { check ("unvalidated native address is refused", true); }
	auto states = Abi::probe ({"ProjectEdit::addCommand", transport.id, "IProjectInformation::projectCount"});
	check ("one missing native dependency does not disable unrelated interfaces",
	       states["ProjectEdit::addCommand"] == "missing" && states[transport.id] != "missing" &&
	       states["IProjectInformation::projectCount"] == "not_used_yet");

	const Abi::Method active {"IProjectInformation::activeProject", 5};
	table[4] = reinterpret_cast<const void*> (&running);
	table[5] = nullptr;
	check ("missing active project does not disable projectAt", refuses (active, &object) &&
	       Abi::slotOf (&object, {"IProjectInformation::projectAt", 4}) == 4);
	table[5] = reinterpret_cast<const void*> (&running);
	check ("active project revalidated after recovery", Abi::slotOf (&object, active) == 5);

	auto root = std::filesystem::temp_directory_path () / (L"Jörg-音-" + std::to_wstring (GetCurrentProcessId ()));
	check ("set Unicode LOCALAPPDATA", _wputenv_s (L"LOCALAPPDATA", root.c_str ()) == 0);
	auto policy = windowsData () / L"access.json";
	WinFileStat stat {};
	check ("no policy in Unicode home", !winFileStat (policy.u8string (), stat));
	std::filesystem::create_directories (policy.parent_path ());
	CubaseMcp::writeAtomic (policy, "{}");
	check ("policy in Unicode home", winFileStat (policy.u8string (), stat) && stat.st_size == 2);
	std::filesystem::remove (policy);
	std::filesystem::remove (policy.parent_path ());
	std::filesystem::remove (root);

	auto row = Abi::evidenceForTests ("VstParamValue::index");
	std::string hex = row.at ("bytes");
	std::vector<uint8_t> bytes;
	for (size_t i = 0; i < hex.size (); i += 2) bytes.push_back (uint8_t (std::stoul (hex.substr (i, 2), nullptr, 16)));
	std::vector<uint8_t> code (4096, 0xCC);
	std::copy (bytes.begin (), bytes.end (), code.begin () + 128);
	uint32_t changed = 0xD4;
	setOperand (code.data () + 128, row, changed);
	Abi::setCodeRangeForTests (code.data (), code.size ());
	check ("real resolver reads a changed layout on an unknown build", Abi::field ("VstParamValue::index") == changed);
	std::copy_n (code.begin () + 128, bytes.size (), code.begin () + 1024);
	std::fill_n (code.begin () + 128, bytes.size (), 0xCC);
	Abi::setCodeRangeForTests (code.data (), code.size ());
	check ("real resolver follows a moved field witness", Abi::field ("VstParamValue::index") == changed);
	std::copy_n (code.begin () + 1024, bytes.size (), code.begin () + 128);
	changed += 8;
	setOperand (code.data () + 128, row, changed);
	Abi::setCodeRangeForTests (code.data (), code.size ());
	try { Abi::field ("VstParamValue::index"); check ("conflicting layout evidence is refused", false); }
	catch (const std::runtime_error&) { check ("conflicting layout evidence is refused", true); }
	auto firstFailure = Abi::report ()["resolved"]["VstParamValue::index"];
    try { Abi::field ("VstParamValue::index"); } catch (const std::runtime_error&) {}
    check ("cached failures preserve their diagnostic reason", !firstFailure["reason"].get<std::string>().empty () &&
           Abi::report ()["resolved"]["VstParamValue::index"] == firstFailure);
	std::fill_n (code.begin () + 1024, bytes.size (), 0xCC);
	Abi::setCodeRangeForTests (code.data (), code.size ());
	check ("real resolver recovers when one witness is left", Abi::field ("VstParamValue::index") == changed);
	if (arm)
	{
		// The same bytes, but not where an instruction can start
		std::fill_n (code.begin () + 128, bytes.size (), 0xCC);
		std::copy (bytes.begin (), bytes.end (), code.begin () + 130);
		Abi::setCodeRangeForTests (code.data (), code.size ());
		check ("A64 evidence counts only at instruction boundaries", refusesField ("VstParamValue::index"));
		std::fill_n (code.begin () + 130, bytes.size (), 0xCC);
	}
	std::fill_n (code.begin () + 128, bytes.size (), 0xCC);
	Abi::setCodeRangeForTests (code.data (), code.size ());
	check ("a field without its witness is refused", refusesField ("VstParamValue::index"));
	Abi::setCodeRangeForTests (nullptr, 0);

	// Real executable targets, with a synthetic vtable and no known host identity.
	const void* methods[12] {};
	std::fill_n (methods, 8, reinterpret_cast<const void*> (&stopped));
	methods[6] = reinterpret_cast<const void*> (&running);
	unsigned char body[16] {};
	Abi::read (reinterpret_cast<const void*> (&running), body, sizeof body);
	std::string codeHex;
	for (auto b : body) { char hexByte[3]; snprintf (hexByte, sizeof hexByte, "%02x", b); codeHex += hexByte; }
	nlohmann::json methodRow {{"slot", 3}, {"pattern", {{"bytes", codeHex}, {"mask", std::string (32, 'f')}}}};
	check ("real resolver follows a moved method on an unknown build", Abi::methodForTests (methods, methodRow) == 6);
	methods[3] = reinterpret_cast<const void*> (&running);
	check ("real resolver refuses duplicate method bodies", Abi::methodForTests (methods, methodRow) == -1);
	methods[3] = reinterpret_cast<const void*> (&stopped);
	methods[5] = nullptr;
	check ("real resolver cannot use a method beyond the vtable boundary", Abi::methodForTests (methods, methodRow) == -1);
	return failures ? 1 : 0;
}
