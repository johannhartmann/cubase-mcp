// SPDX-License-Identifier: Apache-2.0
// Cubase Pro 16, x64 and Arm64EC. MSVC RTTI and interface layout are independent of Apple's arm64 ABI.
#include "abi_resolver.h"
#include "introspect.h"
#include "compat.h"
#include "host_code.h"
#include <windows.h>
#include <map>
#include <cmath>
#include <mutex>
#include <optional>
#include <string_view>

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

static std::mutex mutex;
static std::map<std::string, std::string> resolved;
[[noreturn]] static void missing (const char* id)
{
	std::lock_guard<std::mutex> lock (mutex);
	resolved[id] = "missing";
	throw std::runtime_error (std::string ("Unavailable on this Windows build: ") + id);
}
// Concrete methods can move independently of their macOS slots. Only accept
// the implementations checked on this build, including the track subclasses.
struct CheckedSlot { int slot; std::vector<uint32_t> targets; };
// RVAs in the x64 image, see profile(). These are native entry
// points, not arm64 addresses or interface slots. Keep the names in sync
// with project_api.cpp. Only this module knows the MSVC object layout.
static const std::map<std::string, uint32_t> functions {
	{"operator new", 0x3ba2fd4},
	{"ProjectEdit::addCommand", 0x2727bd0},
	{"MTrackList::removeCommand", 0x277bef0},
	{"MTrackList::insertCommand", 0x277be20},
	{"MProject::folder", 0x275e3f0},
	{"PArrangement::isModified", 0x1cfa740},
	// saveDocument tail-calls this writer. Its version check uses the three
	// PAppVersion helpers below. Never bypass saveDocument to call it directly.
	{"PSequencerApplication::writeProject", 0x1d580d0},
	{"PAppVersion::programName", 0x3639910},
	{"PAppVersion::programVersion", 0x3639a90},
	{"PAppVersion::isSame", 0x1cfa180},
	// Factory registered by the transport at 0x2b6bccc. It returns an owned
	// controller, initialized with the same settings as Metronome Setup.
	{"TMetronomeController::create", 0x2b69920},
	{"MAudioEvent::setVolume", 0x16722d0},
	{"MAudioEvent::pitchFactor", 0x166e2c0},
	{"MAudioEvent::stretchFactor", 0x166e720},
	{"PAudioPitchCommand::PAudioPitchCommand", 0x1686180},
	{"PAudioStretchCommand::PAudioStretchCommand", 0x1686400},
	{"MMacroCommand::MMacroCommand", 0x271bab0},
	{"MMacroCommand::add", 0x271fda0},
	{"ResourceString::get", 0x3a8d410},
	{"CommandManager::registerExecuted", 0x2724bc0},
	{"projectOf(MTrackEvent)", 0x2745990},
	{"GAction::GAction", 0x35e4690},
	{"GAction::setInt", 0x35e4930},
	{"GAction::interpret", 0x35e5280},
	{"AddTrack FX Channel drop", 0x163dec2},
	{"FolderGroup::Services::createTrack", 0x27b6c00},
	{"TrackVersions::count", 0x27b23f0},
	{"TrackVersions::at", 0x27b2910},
	{"TrackVersions::active", 0x27b27f0},
	{"TrackVersions::activateCommand", 0x27b5100},
	{"MPlayRangeEvent::create", 0x1c8f460},
	{"MPlayOrderList::name", 0x1c90320},
	{"PlayOrder::newChain", 0x1c94ac0},
	{"PlayOrder::duplicateChain", 0x1c94e30},
	{"PlayOrder::removeActiveChain", 0x1c98170},
	{"PlayOrder::renameActiveChain", 0x1c984d0},
	{"PlayOrder::appendSection", 0x1c96cf0},
	{"PlayOrder::setRepeats", 0x1c94480},
	{"PlayOrder::removeEntry", 0x1c97f60},
	{"MPlayOrderChangeActiveListCommand::create", 0x1c93fb0},
	{"MEvent::controller", 0x27455b0},
	{"ArrangerImpl::activate", 0x1c8d840},
	{"MEvent::controllerCreate", 0x2744c80},
	{"MProject::undoManager", 0x275e3e0},
	{"PChordTrackAtrributesController::setFollow", 0x19a2f80},
	{"CmAttributes::find", 0x166e020},
	{"MScoreEvent::MScoreEvent", 0x1f17060},
	{"MScoreEvent::addAttribute", 0x1ef8570},
	{"ScLyricAttrib::ScLyricAttrib", 0x1ef69a0},
	{"ExpressionMapPool::get", 0x1b29d70},
	{"ExpressionMapPool::createFromTrack", 0x1b29940},
	{"ExpressionMapPool::remove", 0x1b2a260},
	{"MMidiTrack::setExpressionMap", 0x2275380},
	{"ExpressionMap::articulationAt", 0x1aff270},
	{"USlotVisuals::matches", 0x1b26f70},
	{"USlotVisuals::makeAttribute", 0x1b528a0},
	{"PExpressionMapDevice::directionEvent", 0x1b35a00},
	{"MAddData::MAddData", 0x1ef6180},
	{"MRemoveData::MRemoveData", 0x1ef6340},
	{"FNPath::FNPath", 0x3b14690},
	{"VstPresetMedium::VstPresetMedium", 0x201ab90},
	{"VstPresetMedium::kind", 0x201b100},
	{"PathToVstPresetMedium::convert", 0x202a8b0},
	{"VSTChannel::ofTrack", 0x1d2d470},
	{"InsertSlots::firstFree", 0x1649c20},
	{"InsertSlots::loadPreset", 0x164afa0},
	{"ObjectList::init", 0x3a96e30},
	{"ObjectList::append", 0x3a970f0},
	{"ObjectList::destroy", 0x3a96ed0},
	{"MediaApplier::instance", 0x202aa20},
	{"MediaApplier::apply", 0x2029f50},
};
static const std::map<std::string, uint32_t> resources {
	{"GApplication::instance", 0x5980b60}, {"UDesktop::instance", 0x59811b0},
	{"SaveMode::flags", 0x58cf500},
	{"AddTrack undo name", 0x58cf660},
	{"Switch to Version undo name", 0x58ebc98},
};
// Both builds have the same MSVC object layouts.
static const std::map<std::string, size_t> fields {
	// VstParamValue's constructor stores the enumeration index separately
	// from the internal ID (ParamID + 0x1069) at +0xc0.
	{"VstParamValue::plugin", 0x88}, {"VstParamValue::index", 0xc4},
	{"PlugIn::parameterHost", 0x5b0}, {"ParameterHost::editController", 0x28},
	{"MContext::editTarget", 0xd0},
	{"PAudioPitchCommand::size", 0x40}, {"PAudioStretchCommand::size", 0x40},
	{"MMacroCommand::size", 0x58}, {"TrackVersions::activateSize", 0x38},
	{"GAction::size", 0xc0},
	{"FNPath::size", 0xe8}, {"VstPresetMedium::size", 0x48}, {"VSTChannel::inserts", 0x1620},
	{"FNPath::name", 0x20}, {"FNPath::folder", 0xd0}, {"GDocument::path", 0x30},
	{"PArrangement::project", 0x108}, {"PArrangement::fileVersion", 0x100},
	{"MPlayRangeTrackEvent::chains", 0x1b0}, {"MPlayRangeTrackEvent::activeChain", 0x1d8},
	{"MPlayRangeListItem::event", 0x10}, {"MPlayRangeListItem::repeats", 0x18},
	{"MPlayRangeListItem::fraction", 0x20}, {"MPlayOrderChangeActiveListCommand::size", 0x38},
	{"PChordTrackAtrributesController::follower", 0x28},
	{"PChordTrackParam::flags", 0x78}, {"PChordTrackParam::mode", 0x10}, {"PChordTrackParam::voice", 0x12},
	{"MTrackEvent::chordTrackParam", 0x10}, // relative to IChordTrackFollower
	{"GActionNode::previous", 0x10}, {"GUndoManager::current", 0x90}, // manager interface at +0x10
	{"CmObject::attributes", 0x28}, {"CmArray::count", 0x1c}, {"CmArray::items", 0x20},
	// LyricEntryController creates a score event of type 0x3e. The UTF-8
	// string is followed by a UTF-16 copy and the word position (docs/re/lyrics.md).
	{"MScoreEvent::size", 0xb0}, {"ScLyricAttrib::size", 0xb8},
	{"ScLyricAttrib::text", 0x28}, {"ScLyricAttrib::tail", 0x48},
	{"ScLyricAttrib::tailPosition", 0x20}, {"ScLyricAttrib::language", 0x98},
	{"MTrackEvent::track", 0x50}, {"MTrack::root", 0x18},
	{"MMidiTrack::expressionDevice", 0x4a8}, {"PExpressionMapDevice::map", 0x130},
	{"ExpressionMapPool::count", 0x2c}, {"ExpressionMapPool::maps", 0x30},
	{"ExpressionMap::name", 0x10}, {"ExpressionMap::articulations", 0x30},
	{"USlotVisuals::display", 0x10}, {"USlotVisuals::kind", 0x12},
	{"USlotVisuals::text", 0x28}, {"USlotVisuals::description", 0x68}, {"USlotVisuals::group", 0x90},
	{"MAddData::size", 0x40}, {"MRemoveData::size", 0x40},
};

static const std::map<std::string, CheckedSlot> checkedSlots {
	// MIDI input menus use a Binding::ValueProxy. Slot 72 returns the
	// underlying value at +0x48 used by its forwarding methods.
	{"Binding::ValueProxy::target", {72, {0x15f6210}}},
	{"GApplication::activeDocument", {56, {0x1d3a8d0}}},
	{"GApplication::saveDocument", {57, {0x1d58000}}},
	{"PArrangement::setPath", {27, {0x1cff510}}},
	{"UDesktop::isModal", {117, {0x3642200}}},
	{"MMidiPartEvent::clone", {25, {0x2256230}}},
	{"MTrackEvent::clone", {25, {0x226bd80, 0x174b9e0, 0x1ae7920}}},
	{"MAudioEvent::clone", {25, {0x166fe80}}},
	{"CmLinkedList::at", {33, {0x3a8f6f0}}},
};

} // namespace Abi

#include "windows_arm64ec.h"

namespace Abi {
using CubaseMcp::HostImage::Arch;

/** one executable the adapter knows, with the addresses that hold for it alone */
struct Profile
{
	Arch arch;
	const char* version;
	uint32_t timestamp, imageSize;
	const std::map<std::string, uint32_t>&functions, &resources;
	const std::map<std::string, CheckedSlot>& checkedSlots;
	uint32_t writerBranch; // in GApplication::saveDocument: where it goes on to PSequencerApplication::writeProject
};
static const Profile profiles[] {
	{Arch::X64, "16.0.10.208", 0x6b12cff4, 0x6272000, functions, resources, checkedSlots, 0xaf},
	{Arch::Arm64EC, "16.0.10.208", 0x6b12d0ea, 0x74e7000, Arm64ec::functions, Arm64ec::resources, Arm64ec::checkedSlots, 0x108},
};

/** the profile of the running Cubase, or null when it is none of them */
static const Profile* profile ()
{
	static const Profile* const match = [] () -> const Profile* {
		const auto& build = Compat::build ();
		auto exe = (const char*)GetModuleHandleW (nullptr);
		auto nt = (const IMAGE_NT_HEADERS64*)(exe + ((const IMAGE_DOS_HEADER*)exe)->e_lfanew);
		for (const auto& p : profiles)
			if (build.inCubase && build.arch == CubaseMcp::HostImage::archName (p.arch) && build.version == p.version &&
			    nt->FileHeader.TimeDateStamp == p.timestamp && nt->OptionalHeader.SizeOfImage == p.imageSize)
				return &p;
		return nullptr;
	}();
	return match;
}
static bool supported () { return profile () != nullptr; }

static void* address (const char* id, bool code)
{
	if (!supported ()) missing (id);
	const auto& table = code ? profile ()->functions : profile ()->resources;
	auto it = table.find (id);
	if (it == table.end ()) missing (id);
	auto module = GetModuleHandleW (nullptr);
	void* p = (char*)module + it->second;
	MEMORY_BASIC_INFORMATION m {};
	if (!VirtualQuery (p, &m, sizeof m) || m.AllocationBase != module || m.State != MEM_COMMIT ||
	    (code && !(m.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_WRITECOPY))))
		missing (id);
	std::lock_guard<std::mutex> lock (mutex);
	resolved[id] = "windows_profile";
	return p;
}
void* function (const char* id) { return address (id, true); }
void* dataRef (const char* id)
{
	// On arm64 this reference is resolved through the registration site.
	// The Windows profiles store the executable factory itself.
	if (std::string_view (id) == "TMetronomeController::create") return function (id);
	return address (id, false);
}
size_t field (const char* id)
{
	auto it = fields.find (id);
	if (!supported () || it == fields.end ()) missing (id);
	std::lock_guard<std::mutex> lock (mutex);
	resolved[id] = "windows_profile";
	return it->second;
}

// The MSVC build inlines the constructor at its call site. Use Cubase's
// factory for the base and reproduce the two assignments and retained chain.
void* activeChainCommand (void* track, void* chain)
{
	auto create = (void* (*) ())function ("MPlayOrderChangeActiveListCommand::create");
	if (!plausibleObject (chain, 3) || CubaseMcp::Introspect::className (chain) != "Steinberg::MPlayOrderList")
		throw std::runtime_error ("Unexpected arranger chain");
	auto cmd = (char*)create ();
	if (!cmd) throw std::bad_alloc ();
	((uint32_t (*) (void*))entry (chain, 1)) (chain);
	memcpy (cmd + 0x28, &track, sizeof track);
	memcpy (cmd + 0x30, &chain, sizeof chain);
	return cmd;
}
// MSVC puts the normalized getter on IValue2. The other methods are on
// Binding::Value's primary table. The IValue2 int getters and setters
// forward to slots 28 and 27. The float fader uses gain, not dB.
static const std::map<std::string, int> bindingSlots {
	{"Binding::Value::setValue", 27}, {"Binding::Value::getValue", 28},
	{"Binding::Value::maximum", 31}, {"Binding::Value::setNormalized", 34},
	{"Binding::Value::performEdit", 44}, {"Binding::Value::beginEdit", 45},
	{"Binding::Value::endEdit", 46}, {"VSTVolumeValue::getGain", 77}, {"VSTVolumeValue::setGain", 79},
	{"VSTVolumeValue::positionToGain", 76}
};
static bool isInterface (std::string_view id)
{
	return !id.empty () && id.front () == 'I' && id.find ("::") != id.npos;
}

static bool readCode (const void* p, uint8_t (&code)[CubaseMcp::HostCode::kBytes]) { return read (p, code, sizeof code); }

// These are primary C++ vtables. Check the actual getters before using them.
// MTrackEvent and MMidiPartEvent return the content node at +58h. MDataNode
// returns its time format at +38h and forwards assignment to the same member.
static int nodeSlot (const void* obj, std::string_view id)
{
	using CubaseMcp::HostCode::Accessor;
	int n = -1;
	uint8_t offset = 0x38;
	auto kind = Accessor::Address;
	if (id == "MMidiPartEvent::node" || id == "MTrackEvent::node")
		n = 70, offset = 0x58, kind = Accessor::Value;
	if (id == "MDataNode::timeFormat")
		n = 33;
	if (id == "MDataNode::setTimeFormat")
		n = 34, kind = Accessor::Forward;
	if (n < 0) return -1;
	const auto arch = profile ()->arch;
	auto p = static_cast<const char*> (entry (obj, n));
	uint8_t code[CubaseMcp::HostCode::kBytes];
	if (!readCode (p, code)) return -1;
	if (auto delta = CubaseMcp::HostCode::branch (arch, code); delta && !readCode (p + *delta, code)) return -1;
	return CubaseMcp::HostCode::isAccessor (arch, code, kind, offset) ? n : -1;
}

int slotOf (const void* obj, const Method& m)
{
	if (!supported ()) missing (m.id);
	int slot = isInterface (m.id) ? m.slot : nodeSlot (obj, m.id);
	if (auto it = bindingSlots.find (m.id); it != bindingSlots.end ())
	{
		using namespace CubaseMcp::Introspect;
		if (!subobject (obj, "Steinberg::Binding::Value") ||
		    (m.id[0] == 'V' && className (obj) != "Steinberg::VSTVolumeValue")) missing (m.id);
		slot = it->second;
	}
	const auto& checked = profile ()->checkedSlots;
	if (auto it = checked.find (m.id); it != checked.end ())
	{
		const auto& method = it->second;
		auto actual = entry (obj, method.slot);
		for (auto rva : method.targets)
			if (actual == (char*)GetModuleHandleW (nullptr) + rva) slot = method.slot;
	}
	if (slot < 0 || !entry (obj, slot)) missing (m.id);
	if (std::string_view (m.id) == "GApplication::saveDocument")
	{
		// Check the writer that the project's branch goes to before
		// changing a document path or entering automatic backup mode.
		auto at = static_cast<const char*> (entry (obj, slot)) + profile ()->writerBranch;
		uint8_t code[CubaseMcp::HostCode::kBytes];
		std::optional<int64_t> delta;
		if (readCode (at, code)) delta = CubaseMcp::HostCode::branch (profile ()->arch, code);
		if (!delta || at + *delta != function ("PSequencerApplication::writeProject"))
			missing ("PSequencerApplication::writeProject");
	}
	std::lock_guard<std::mutex> lock (mutex);
	resolved[m.id] = "windows_profile";
	return slot;
}

// IOptionMenu::populateMenu forwards to the primary table, whereas updateRange
// is implemented directly on IOptionMenu and reads each IMenuItem's tag.
struct Secondary { const char* base; Method method; };
static const std::map<std::string, Secondary> secondary {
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
		if (!obj) missing (m.id);
		return slotOf (obj, it->second.method);
	}
	return slotOf (obj, m);
}

float windowsVolume (const void* obj, const Method& m, float value)
{
	// Invert Cubase's own monotonic fader curve without touching the live fader.
	int slot = slotOf (obj, {"VSTVolumeValue::positionToGain", 76});
	auto gain = (float (*) (const void*, float))entry (obj, slot);
	if (!gain || gain (obj, 0) > 0.0001f || !(gain (obj, 1) >= 1)) missing (m.id);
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

json report ()
{
	std::lock_guard<std::mutex> lock (mutex);
	// Match the shared diagnostics schema. probe() returns state strings,
	// while cubase_status.internals carries a record per dependency.
	json records = json::object ();
	for (const auto& [id, state] : resolved) records[id] = {{"state", state}};
	return {{"resolved", records}, {"platform", Compat::build ().platform}};
}
json probe (const std::vector<std::string>& ids)
{
	std::lock_guard<std::mutex> lock (mutex);
	json result = json::object ();
	for (const auto& id : ids)
		result[id] = resolved.count (id) ? resolved.at (id) :
		             supported () && (isInterface (id) || bindingSlots.count (id) ||
		                               secondary.count (id) || id == "VSTVolumeValue::dbToPosition" ||
		                               id == "VSTVolumeValue::positionToDb" || fields.count (id) ||
		                               functions.count (id) || resources.count (id) || checkedSlots.count (id) ||
		                               id == "MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand" ||
		                               id == "PTrackController::chordTrackSettings") ? "not_used_yet" : "missing";
	return result;
}
}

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
