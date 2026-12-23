// Build identity (docs/robustness.md, section 2). Informational only: nothing is enabled or disabled by it.
#include "compat.h"
#include "abi_resolver.h"
#include "source_hash.h" // generated: CUBASE_MCP_SOURCE_HASH (cmake/source_hash.cmake)

#ifdef _WIN32
#include "host_image.h"
#include <windows.h>
#include <cstddef>
#include <filesystem>
#else
#include <CoreFoundation/CoreFoundation.h>
#include <cstring>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

using json = nlohmann::json;

namespace Compat {
#ifdef _WIN32
static CubaseMcp::HostImage::Arch hostArch ()
{
	auto exe = (const char*)GetModuleHandleW (nullptr);
	auto nt = (const IMAGE_NT_HEADERS64*)(exe + ((const IMAGE_DOS_HEADER*)exe)->e_lfanew);
	const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG];
	bool hybrid = false;
	if (dir.VirtualAddress && dir.Size)
	{
		auto config = (const IMAGE_LOAD_CONFIG_DIRECTORY64*)(exe + dir.VirtualAddress);
		constexpr size_t end = offsetof (IMAGE_LOAD_CONFIG_DIRECTORY64, CHPEMetadataPointer) + sizeof (config->CHPEMetadataPointer);
		hybrid = config->Size >= end && config->CHPEMetadataPointer;
	}
	return CubaseMcp::HostImage::archOf (nt->FileHeader.Machine, hybrid);
}

const Build& build ()
{
	static const Build b = [] {
		Build r;
		const auto arch = hostArch ();
		r.arch = CubaseMcp::HostImage::archName (arch);
		r.platform = CubaseMcp::HostImage::platformName (arch);
		wchar_t path[32768] {};
		GetModuleFileNameW (nullptr, path, 32768);
		auto name = std::filesystem::path (path).filename ().wstring ();
		r.inCubase = !_wcsicmp (name.c_str (), L"Cubase 16.exe") || !_wcsicmp (name.c_str (), L"Cubase16.exe");
		DWORD unused = 0;
		std::vector<char> data (GetFileVersionInfoSizeW (path, &unused));
		VS_FIXEDFILEINFO* v = nullptr;
		UINT size = 0;
		if (GetFileVersionInfoW (path, 0, (DWORD)data.size (), data.data ()) &&
		    VerQueryValueW (data.data (), L"\\", (void**)&v, &size) && size >= sizeof (*v))
		{
			r.version = std::to_string (HIWORD (v->dwFileVersionMS)) + "." + std::to_string (LOWORD (v->dwFileVersionMS)) +
			            "." + std::to_string (HIWORD (v->dwFileVersionLS)) + "." + std::to_string (LOWORD (v->dwFileVersionLS));
			r.uuid = r.platform + "-" + r.version;
		}
		return r;
	}();
	return b;
}
#else
namespace {

std::string uuidOf (const mach_header_64* h)
{
	auto* lc = (const load_command*)(h + 1);
	for (uint32_t i = 0; i < h->ncmds; ++i)
	{
		if (lc->cmd == LC_UUID)
		{
			auto* u = ((const uuid_command*)lc)->uuid;
			char buf[40];
			snprintf (buf, sizeof (buf), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", u[0], u[1],
			          u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
			return buf;
		}
		lc = (const load_command*)((const char*)lc + lc->cmdsize);
	}
	return {};
}

std::string bundleVersion ()
{
	CFBundleRef b = CFBundleGetMainBundle ();
	if (!b)
		return {};
	auto v = (CFStringRef)CFBundleGetValueForInfoDictionaryKey (b, kCFBundleVersionKey);
	char buf[64] = {0};
	if (!v || CFGetTypeID (v) != CFStringGetTypeID () || !CFStringGetCString (v, buf, sizeof (buf), kCFStringEncodingUTF8))
		return {};
	return buf;
}

} // namespace

const Build& build ()
{
	static const Build b = [] {
		Build r;
		const char* name = _dyld_get_image_name (0);
		r.inCubase = name && strstr (name, "/Cubase") && strstr (name, ".app/Contents/MacOS/");
		auto* h = (const mach_header_64*)_dyld_get_image_header (0);
		if (h && h->magic == MH_MAGIC_64)
		{
			r.uuid = uuidOf (h);
			r.arch = h->cputype == CPU_TYPE_ARM64 ? "arm64" : h->cputype == CPU_TYPE_X86_64 ? "x86_64" : "other";
		}
		if (r.inCubase)
			r.version = bundleVersion ();
		return r;
	}();
	return b;
}

#endif

// Keep in step with docs/compatibility.md.
const Verified* verifiedBuild (const std::string& edition)
{
	const Build& b = build ();
	return verifiedFor (b.inCubase, b.uuid, edition, CUBASE_MCP_VERSION_STR, CUBASE_MCP_SOURCE_HASH);
}

const Verified* verifiedOtherVersion (const std::string& edition)
{
	const Build& b = build ();
	return verifiedWithOtherVersion (b.inCubase, b.uuid, edition, CUBASE_MCP_VERSION_STR, CUBASE_MCP_SOURCE_HASH);
}

const char* sourceHash ()
{
	return CUBASE_MCP_SOURCE_HASH;
}

json report ()
{
	const Build& b = build ();
	json c = {{"running_in_cubase", b.inCubase}, {"build_uuid", b.uuid}, {"arch", b.arch}};
	if (b.inCubase)
		c["version"] = b.version;
	json abi = Abi::report ();
	c["same_build_as_fingerprints"] = abi.value ("fingerprints_from_build", "") == b.uuid;
	return json {{"cubase", c}, {"internals", abi["resolved"]}};
}

} // namespace Compat
