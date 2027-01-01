// Unit test of the code-fingerprint resolver (source/abi_resolver.cpp) against simulated Cubase updates:
// fake vtables are built from the real fingerprints, then slots are inserted, removed or changed.
// The resolver only reads the code, so the fake "functions" are never executed.
#include "../source/abi_resolver.cpp"
#include "../source/feature_diagnostics.h"

#include <cstdio>
#include <deque>
#include <functional>

using namespace Abi;

namespace {

int failures = 0;
void check (const char* name, bool ok, const std::string& detail = {})
{
	printf ("%s %s%s\n", ok ? "ok  " : "FAIL", name, ok ? "" : ("  -> " + detail).c_str ());
	failures += ok ? 0 : 1;
}

constexpr uint32_t kRet = 0xd65f03c0;

/** A code region with fake functions, and vtables pointing into it. */
struct FakeCode
{
	std::vector<uint32_t> text = std::vector<uint32_t> (1 << 18, 0xd503201f); // nop
	size_t used = 64;

	const void* add (const std::vector<uint32_t>& words)
	{
		size_t at = used;
		std::copy (words.begin (), words.end (), text.begin () + at);
		used += words.size () + 8;
		return text.data () + at;
	}
	/** sub x0, x0, #16; b fn  (non-virtual adjustor thunk, as in secondary vtables) */
	const void* thunk (const void* fn)
	{
		size_t at = used;
		const uint32_t* pc = text.data () + at + 1;
		int64_t off = ((const uint32_t*)fn - pc);
		return add ({0xd1004000u, 0x14000000u | ((uint32_t)off & 0x3ffffff)});
	}
	const void* filler (int k) { return add ({0x52800009u | ((uint32_t)(0x1234 + k) << 5), kRet}); } // mov w9, #k; ret
};

/** Make the adrp/add pair at words[at] (placed at insAddr) load target. */
void encodeAdrpAdd (std::vector<uint32_t>& words, int at, uint64_t insAddr, uint64_t target)
{
	int64_t pages = (int64_t)((target & ~0xfffULL) - (insAddr & ~0xfffULL)) >> 12;
	uint32_t imm = (uint32_t)pages & 0x1fffff;
	words[at] = (words[at] & 0x9f00001f) | ((imm & 3) << 29) | ((imm >> 2) << 5);
	words[at + 1] = (words[at + 1] & 0xffc003ff) | ((uint32_t)(target & 0xfff) << 10);
}

/** Place a code pattern with its constraints satisfied (strings it loads); `wrong` breaks one of them. */
const void* placePattern (FakeCode& code, const CodePattern& p, bool wrong = false)
{
	std::vector<uint32_t> fp (kFpData + p.first + 1, kFpData + p.first + 1 + kFpData[p.first]);
	std::vector<std::pair<int, uint64_t>> refs;
	for (auto& r : kPatternRefs)
		if (!strcmp (r.pattern, p.id) && r.kind == 1)
		{
			// the string goes into the same buffer: adrp reaches only +-4 GB
			std::string str = wrong ? std::string ("Other") : std::string (r.value);
			std::vector<uint32_t> words ((str.size () + 4) / 4, 0);
			memcpy (words.data (), str.c_str (), str.size () + 1);
			refs.push_back ({r.at, (uint64_t)code.add (words)});
		}
	uint64_t addr = (uint64_t)(code.text.data () + code.used);
	for (auto& [at, target] : refs)
		encodeAdrpAdd (fp, at, addr + 4 * at, target);
	return code.add (fp);
}

std::vector<uint32_t> firstFp (const SlotFingerprints& s) { return {kFpData + s.first + 1, kFpData + s.first + 1 + kFpData[s.first]}; }

/** vtable of `base` as analysed, then edited: returns slots (function pointers). */
std::vector<const void*> vtableOf (FakeCode& code, const char* base)
{
	int maxSlot = 0;
	for (auto& s : kSlotFps)
		if (!strcmp (s.base, base))
			maxSlot = std::max (maxSlot, s.slot);
	std::vector<const void*> vt;
	for (int k = 0; k <= maxSlot + kFpWindow + 2; ++k)
	{
		const SlotFingerprints* e = nullptr;
		for (auto& s : kSlotFps)
			if (!strcmp (s.base, base) && s.slot == k)
				e = &s;
		vt.push_back (e ? code.add (firstFp (*e)) : code.filler (k));
	}
	vt.push_back (nullptr); // end of vtable
	return vt;
}

struct Obj
{
	const void* const* vt;
};

int resolve (const std::vector<const void*>& vt, const Abi::Method& m, std::string& how)
{
	Obj o {vt.data ()};
	int slot = Abi::slotOf (&o, m);
	how = Abi::report ()["resolved"][m.id].value ("state", "");
	return slot;
}

void reset (FakeCode& code) { Abi::setCodeRangeForTests (code.text.data (), code.text.size () * 4); }

} // namespace

int main ()
{
	const char* kBinding = "N9Steinberg7Binding5ValueE";
	const char* kVolume = "N9Steinberg14VSTVolumeValueE";
	const Abi::Method setValue {"Binding::Value::setValue", 29}, getNormalized {"Binding::Value::getNormalized", 36},
	    performEdit {"Binding::Value::performEdit", 50}, endEdit {"Binding::Value::endEdit", 52},
	    getGain {"VSTVolumeValue::getGain", 116};
	std::string how;

	{
		FakeCode code;
		reset (code);
		auto* predicate = pattern ("MTrackEvent::isDisabled");
		auto* expected = predicate ? placePattern (code, *predicate) : nullptr;
		check ("track activation has a resolvable predicate", expected && expected == Abi::function (predicate->id));
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, "N9Steinberg15IProjectObject2E");
		const Abi::Method setter {"IProjectObject2::setPriority", 17};
		check ("comp priority setter between matching accessors", resolve (vt, setter, how) == 17);
		reset (code);
		vt[18] = code.filler (2000);
		bool refused = false;
		try { resolve (vt, setter, how); }
		catch (const std::exception&) { refused = true; }
		check ("ambiguous comp setter without next accessor refused", refused);
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kBinding);
		bool all = true;
		for (auto& m : kMethodDefs)
			if (!strcmp (m.base, kBinding))
			{
				int s = resolve (vt, {m.id, m.slot}, how);
				all = all && s == m.slot && how == "exact";
			}
		check ("unchanged vtable: every Binding::Value method at its slot, exact", all);
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kBinding);
		vt.insert (vt.begin () + 40, code.filler (1000)); // a base class gained a virtual method
		int a = resolve (vt, setValue, how);
		int b = resolve (vt, performEdit, how);
		check ("method inserted at 40: setValue stays 29", a == 29, std::to_string (a));
		check ("method inserted at 40: performEdit found at 51 (moved)", b == 51 && how == "moved", std::to_string (b) + " " + how);
		int c = resolve (vt, endEdit, how);
		check ("method inserted at 40: endEdit (trivial code) placed by anchors at 53", c == 53, std::to_string (c));
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kBinding);
		vt.insert (vt.begin () + 10, code.filler (1001));
		int a = resolve (vt, setValue, how);
		check ("method inserted at 10: setValue (often a bare ret) found at 30", a == 30, std::to_string (a) + " " + how);
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kBinding);
		vt.erase (vt.begin () + 33); // a virtual method was removed
		int a = resolve (vt, getNormalized, how);
		check ("method removed at 33: getNormalized found at 35", a == 35 && how == "moved", std::to_string (a));
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kBinding);
		vt[50] = code.filler (2000); // performEdit's code replaced by something else
		bool threw = false;
		try
		{
			resolve (vt, performEdit, how);
		}
		catch (const std::exception&)
		{
			threw = true;
		}
		how = Abi::report ()["resolved"][performEdit.id].value ("state", "");
		check ("performEdit's code gone: refused, not guessed", threw && how == "missing", how);
	}
	{
		FakeCode code;
		reset (code);
		auto vt = vtableOf (code, kVolume);
		// recompiled with one instruction different (e.g. another register)
		const SlotFingerprints* e = nullptr;
		for (auto& s : kSlotFps)
			if (!strcmp (s.base, kVolume) && s.slot == 116)
				e = &s;
		auto words = firstFp (*e);
		words[2] ^= 0x1; // change a register field
		vt[116] = code.add (words);
		int a = resolve (vt, getGain, how);
		check ("getGain with one changed instruction: accepted as similar at the anchored slot",
		       a == 116 && how == "similar", std::to_string (a) + " " + how);
	}
	{
		FakeCode code;
		reset (code);
		const CodePattern* p = pattern ("FolderGroup::Services::createTrack");
		placePattern (code, *p, true); // same code, but loads other strings: not it
		const void* at = placePattern (code, *p);
		void* got = nullptr;
		try
		{
			got = Abi::function (p->id);
		}
		catch (...)
		{
		}
		check ("non-virtual function found by code + the strings it loads, not its look-alike", got == at);

		placePattern (code, *p); // a second identical copy: ambiguous
		reset (code);
		bool threw = false;
		try
		{
			Abi::function (p->id);
		}
		catch (const std::exception&)
		{
			threw = true;
		}
		check ("function found twice: refused", threw);
	}
	{
		FakeCode code;
		reset (code);
		const CodePattern* p = pattern ("AddTrack undo name");
		std::vector<uint32_t> fp (kFpData + p->first + 1, kFpData + p->first + 1 + kFpData[p->first]);
		// encode adrp x0, +1 page; add x0, x0, #0x123
		fp[p->before] = (fp[p->before] & 0x9f00001f) | (1u << 29);
		fp[p->before + 1] = (fp[p->before + 1] & 0xffc003ff) | (0x123u << 10);
		auto* at = (const uint32_t*)code.add (fp);
		uint64_t ins = (uint64_t)(at + p->before);
		uint64_t want = (ins & ~0xfffULL) + 0x1000 + 0x123;
		void* got = nullptr;
		try
		{
			got = Abi::dataRef (p->id);
		}
		catch (...)
		{
		}
		check ("data address decoded from the adrp/add found by pattern", (uint64_t)got == want);
	}

	{
		// interface vtable: every entry is an adjustor thunk to the implementation
		FakeCode code;
		reset (code);
		const char* kTrack = "N9Steinberg6ITrackE";
		auto impl = vtableOf (code, kTrack);
		std::vector<const void*> vt;
		for (auto* f : impl)
			vt.push_back (f ? code.thunk (f) : nullptr);
		const Abi::Method channel {"ITrack::channel", 7};
		int a = resolve (vt, channel, how);
		check ("interface of thunks: ITrack::channel found through its thunk, exact", a == 7 && how == "exact",
		       std::to_string (a) + " " + how);
		vt.insert (vt.begin () + 2, code.thunk (code.filler (3000))); // the interface gained a method
		reset (code);
		a = resolve (vt, channel, how);
		check ("interface gained a method before it: ITrack::channel found at 8", a == 8 && how == "moved",
		       std::to_string (a) + " " + how);
	}

	{
		FakeCode code;
		auto vt = vtableOf (code, "N9Steinberg9IProject4E");
		const Method tempo {"IProject4::tempoTrack", 13}, signature {"IProject4::signatureTrack", 14};
		auto pairAt = [&] (int index) {
			reset (code);
			return resolve (vt, tempo, how) == index && resolve (vt, signature, how) == index + 1;
		};
		auto refused = [&] (const Method& m) {
			reset (code);
			try { resolve (vt, m, how); }
			catch (const std::runtime_error&) { return true; }
			return false;
		};
		check ("16.0.5 track getters", pairAt (13));
		auto getter = [&] (uint32_t load) {
			return code.thunk (code.add ({load, 0x91058109, 0xf100011f, 0x9a8903e0, kRet}));
		};
		vt[12] = getter (0xf9403c08);
		vt[13] = getter (0xf9403408); // identical to 16.0.5 signature
		vt[14] = getter (0xf9403808); // identical to 16.0.5 marker
		check ("16.0.10 tempo must not become signature", pairAt (13));
		vt.insert (vt.begin () + 5, code.filler (77));
		check ("track getters shift as a group", pairAt (14));
		vt[13] = code.filler (78);
		check ("incomplete group refuses both getters", refused (tempo) && refused (signature));
		reset (code);
		auto failed = FeatureDiagnostics::inspect ([&] {
			resolve (vt, tempo, how);
		}, [&] { return probe ({tempo.id, signature.id}); });
		check ("diagnostics capture missing tempo on the first read", failed.at ("status") == "partial" &&
		       failed.at ("read_check") == "failed" && failed.at ("missing") == json::array ({tempo.id}) &&
		       failed.at ("internals").at (tempo.id) == "missing" && !failed.at ("internals").contains (signature.id));
		auto limited = FeatureDiagnostics::inspect ([] {}, [] {
			return json {{"PlugIn::parameterHost", "missing"}, {"UMenuValue::updateRange", "exact"}};
		});
		check ("a missing optional path does not disable a group", limited.at ("status") == "partial" &&
		       limited.at ("read_check") == "passed" && limited.at ("missing").size () == 1);
		auto other = FeatureDiagnostics::inspect ([] { throw std::runtime_error ("Private project name"); },
		                                          [] { return json::object (); });
		check ("read failure without a missing symbol stays private", other.at ("read_check") == "failed" &&
		       other.dump ().find ("Private project name") == std::string::npos && !other.contains ("missing"));
		auto passive = FeatureDiagnostics::inspect (nullptr, [] { return json {{"unused", "not_used_yet"}}; });
		check ("passive check does not claim a read", !passive.contains ("read_check") && !passive.contains ("status"));
		vt[13] = getter (0xf9403c08);
		vt[19] = getter (0xf9403808);
		vt[20] = getter (0xf9403008);
		vt[21] = getter (0xf9403408);
		check ("competing track layouts refused", refused (tempo) && refused (signature));
	}
	{
		FakeCode code;
		auto undo = code.add ({0xf940c008, 0xf9406900, kRet});
		auto folder = code.add ({0xf940c008, 0xf9406d00, kRet});
		reset (code);
		check ("16.0.10 project getters", function ("MProject::undoManager") == undo &&
		       function ("MProject::folder") == folder);
		placePattern (code, *pattern ("MProject::folder"));
		reset (code);
		check ("ambiguous project folder does not disable undo",
		       probe ({"MProject::folder"}).at ("MProject::folder") == "missing" &&
		       function ("MProject::undoManager") == undo);
	}
	{
		FakeCode code;
		auto fp = alternative ("MMidiTrack::setExpressionMap");
		auto at = code.add ({fp.words, fp.words + fp.len});
		auto create = alternative ("ExpressionMapPool::createFromTrack");
		auto pool = code.add ({create.words, create.words + create.len});
		reset (code);
		check ("16.0.10 expression map creation", function ("ExpressionMapPool::createFromTrack") == pool);
		check ("16.0.10 expression map fields agree with setter",
		       function ("MMidiTrack::setExpressionMap") == at && field ("MTrack::root") == 0x10 &&
		       field ("MMidiTrack::expressionDevice") == 0x4e0 && field ("PExpressionMapDevice::map") == 0x130);
	}
	for (auto id : {"IProject4::sampleRate", "IController::lookup"})
	{
		FakeCode code;
		auto* m = methodDef (id);
		auto vt = vtableOf (code, m->base);
		auto fp = alternative (id);
		vt[m->slot] = code.thunk (code.add ({fp.words, fp.words + fp.len}));
		reset (code);
		check (id, resolve (vt, {id, m->slot}, how) == m->slot && how == "exact");
	}
	for (uint32_t reg : {20u, 19u})
	{
		// field offsets read from code: the layout changed (0x5b0 -> 0x5c0, 0x28 -> 0x30); the controller helper
		// is found through the call in the parameter loop, not by its (ambiguous) shape
		FakeCode code;
		auto fpOf = [] (const char* id) {
			const CodePattern* p = pattern (id);
			return std::make_pair (p, std::vector<uint32_t> (kFpData + p->first + 1, kFpData + p->first + 1 + kFpData[p->first]));
		};
		auto [loopP, loop] = fpOf ("PlugIn::parameterHost");
		auto [helpP, helper] = fpOf ("ParameterHost::editController");
		auto setImm12 = [] (uint32_t& w, uint32_t bytes) { w |= ((bytes >> (w >> 30)) & 0xfff) << 10; }; // ldr/str
		auto decoy = helper;
		setImm12 (decoy[helpP->before], 0x10);
		code.add (decoy); // same shape, other offset: must not be taken
		auto h = helper;
		setImm12 (h[helpP->before], 0x30);
		const uint32_t* hAt = (const uint32_t*)code.add (h);
		code.filler (7);
		auto l = loop;
		l[4] = (l[4] & ~0x3e0u) | (reg << 5); // x20 in 16.0.5, x19 in 16.0.10
		setImm12 (l[loopP->before], 0x5c0);
		const uint32_t* lAt = (const uint32_t*)(code.text.data () + code.used);
		int64_t rel = hAt - (lAt + 7);
		l[7] = 0x94000000u | ((uint32_t)rel & 0x3ffffff); // bl helper
		code.add (l);
		reset (code);
		size_t host = 0, ctl = 0;
		std::string err;
		try
		{
			host = Abi::field ("PlugIn::parameterHost");
			ctl = Abi::field ("ParameterHost::editController");
		}
		catch (const std::exception& e)
		{
			err = e.what ();
		}
		check (reg == 20 ? "parameter host via x20 and controller helper" : "parameter host via x19 and controller helper",
		       host == 0x5c0 && ctl == 0x30, std::to_string (host) + " " + std::to_string (ctl) + " " + err);
	}

	{
		// sizeof (MMacroCommand) by consensus of every "new + constructor" site; a site before another
		// constructor does not count, a site that disagrees makes it refused
		auto run = [&] (uint32_t odd, bool oddCallsCtor) {
			FakeCode code;
			const CodePattern* ctorP = pattern ("MMacroCommand::MMacroCommand");
			const void* ctor = placePattern (code, *ctorP);
			const void* other = code.filler (11);
			const CodePattern* sizeP = pattern ("MMacroCommand::size");
			std::vector<uint32_t> site (kFpData + sizeP->first + 1, kFpData + sizeP->first + 1 + kFpData[sizeP->first]);
			auto place = [&] (uint32_t bytes, const void* target) {
				auto w = site;
				w[0] |= (bytes & 0xffff) << 5; // mov w0, #bytes
				const uint32_t* at = (const uint32_t*)(code.text.data () + code.used);
				w[3] = 0x94000000u | ((uint32_t)((const uint32_t*)target - (at + 3)) & 0x3ffffff);
				code.add (w);
			};
			place (0x48, ctor);
			place (0x48, ctor);
			place (odd, oddCallsCtor ? ctor : other);
			reset (code);
			try
			{
				return (int64_t)Abi::field ("MMacroCommand::size");
			}
			catch (const std::exception&)
			{
				return (int64_t)-1;
			}
		};
		int64_t a = run (0x60, false), b = run (0x60, true);
		check ("size by consensus of all sites; a look-alike before another constructor is ignored", a == 0x48, std::to_string (a));
		check ("sites that disagree on the size: refused", b == -1, std::to_string (b));
	}

	{
		// probe (diagnostics): found, missing and unknown ids, without throwing
		FakeCode code;
		reset (code);
		const CodePattern* p = pattern ("FolderGroup::Services::createTrack");
		placePattern (code, *p);
		reset (code);
		nlohmann::json st = Abi::probe ({p->id, "MediaApplier::apply", "IProjectEdit::commit"});
		check ("probe: a function that is there is found", st.value (p->id, "") == "exact" || st.value (p->id, "") == "moved", st.dump ());
		check ("probe: a function that is not there is missing", st.value ("MediaApplier::apply", "") == "missing", st.dump ());
		check ("probe: a virtual method not used yet is reported as such", st.value ("IProjectEdit::commit", "") == "not_used_yet", st.dump ());
	}

	printf ("\n%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
