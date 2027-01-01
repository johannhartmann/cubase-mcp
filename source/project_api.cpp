// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "text_case.h"
#include "strict_number.h"
#include "host_classes.h"
#include "project_api.h"
#include "project_safety.h"
#include "watch.h"
#include "read_cursor.h"
#include "expiring_cache.h"
#include "background_read.h"
#include "windows_env.h"
#include "recording_setup.h"
#include "introspect.h"
#include "cubase_abi.h"
#include "abi_resolver.h"
#include "compat.h"
#include "edition.h"
#include "own_question.h"
#include "automation_shapes.h"
#include "tools.h"

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <algorithm>
#include <mutex>
#include <memory>
#include <chrono>
#include <thread>
#include <atomic>

#include <cmath>
#include <optional>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <filesystem>
#include "save_plan.h"
#include "track_layout.h"
#include "audio_regions.h"
#include <fstream>

using json = nlohmann::json;
using namespace Steinberg;

namespace CubaseMcp::ProjectApi {

// These objects are released by Cubase. Always allocate them on the host's heap.
static void* allocateHost (size_t size)
{
#ifdef _WIN32
	return ((void* (*) (size_t))Abi::function ("operator new")) (size);
#else
	return ::operator new (size);
#endif
}

static std::mutex gEditionMutex;
static std::string gEdition;

void setEdition (const std::string& edition)
{
	std::lock_guard<std::mutex> lock (gEditionMutex);
	gEdition = edition;
}

static std::string editionNow ()
{
	std::lock_guard<std::mutex> lock (gEditionMutex);
	return gEdition;
}

/** insert slots and sends per channel in the running edition (Pro's 16 and 8 when it is not known) */
static int insertSlots () { return std::min (Edition::limits (editionNow ()).inserts, (int)CubaseAbi::FxSlot::MaxInsertSlots); }
static int sendSlots () { return std::min (Edition::limits (editionNow ()).sends, 8); }

/** refuse a slot the edition does not have; "insert slot" or "send" */
static void requireSlot (const char* what, int slot)
{
	if (std::string why = Edition::slotRefusal (editionNow (), what, slot); !why.empty ())
		throw std::runtime_error (why);
}

/** Undo steps recorded in Cubase's history by this extension (edit transactions and registered macros). */
static std::atomic<int> gUndoSteps {0};
int undoStepsRecorded () { return gUndoSteps.load (); }

/** Refuses a change that would throw away settings nothing can restore, unless the call says discard: true. */
static void requireDiscard (const json& args, const std::string& what)
{
	if (!args.value ("discard", false))
		throw std::runtime_error ("this would replace " + what + ", and its settings cannot be restored afterwards (Cubase "
		                          "has no undo step for it). Pass discard: true to confirm, or use a free slot or another "
		                          "track.");
}

/** Each id once per edit: the lookups run before the edit is applied, so a repeated id would be removed or
 *  changed twice in one commit. */
struct OnceEach
{
	std::set<std::string> seen;
	void operator() (const json& id, const char* what = "id")
	{
		std::string k = id.is_string () ? id.get<std::string> () : id.dump (-1, ' ', false, json::error_handler_t::replace);
		if (!seen.insert (k).second)
			throw std::runtime_error (std::string ("the same ") + what + " appears twice: " + k);
	}
};

//========================================================================
// Time map
//========================================================================
//========================================================================
// Pitch names
//========================================================================
std::string noteName (int p)
{
	static const char* n[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
	if (p < 0 || p > 127)
		return "?";
	return std::string (n[p % 12]) + std::to_string (p / 12 - 2);
}

int parsePitch (const json& v)
{
	if (v.is_number_integer () || v.is_number ())
	{
		double d = v.get<double> ();
		if (!(d >= 0 && d <= 127 && d == std::trunc (d))) // also NaN
			throw std::runtime_error ("pitch out of range 0..127");
		int p = (int)std::lround (d);
		if (p < 0 || p > 127)
			throw std::runtime_error ("pitch out of range 0..127");
		return p;
	}
	if (!v.is_string ())
		throw std::runtime_error ("pitch must be a MIDI number or a name like \"C3\" (C3 = 60)");
	std::string s = v.get<std::string> ();
	static const std::map<char, int> base = {{'C', 0}, {'D', 2}, {'E', 4}, {'F', 5}, {'G', 7}, {'A', 9}, {'B', 11}};
	if (s.empty () || !base.count ((char)toupper (s[0])))
		throw std::runtime_error ("bad pitch name '" + s + "'");
	int p = base.at ((char)toupper (s[0]));
	size_t i = 1;
	while (i < s.size () && (s[i] == '#' || s[i] == 'b'))
		p += s[i++] == '#' ? 1 : -1;
	if (i >= s.size ())
		throw std::runtime_error ("note name needs an octave, e.g. C3");
	if (s.find_first_not_of ("+-0123456789", i) != std::string::npos)
		throw std::runtime_error ("bad pitch octave");
	int oct = strictInt (s.substr (i), "pitch octave", -3, 9);
	p += (oct + 2) * 12;
	if (p < 0 || p > 127)
		throw std::runtime_error ("pitch out of range");
	return p;
}

//========================================================================
// Cubase internal model access (all calls run on the main thread)
//========================================================================
using namespace CubaseAbi;

namespace {

/** how far a position may be off in seconds and still count as the same: a tenth of a millisecond, well under a tick
 *  at any tempo and well over the rounding between Cubase's musical time and seconds */
using MidiFile::kPositionSlackS;

template <typename R, typename... A>
R vcall (const void* obj, int slot, A... a)
{
	BackgroundRead::checkpoint ();
	if (!obj)
		throw std::runtime_error ("internal: null object");
	using Fn = R (*) (const void*, A...);
	return ((Fn)(*(void* const* const*)obj)[slot]) (obj, a...);
}

/** Virtual method of an internal Cubase class: called at the slot where its code is found in obj's vtable. */
template <typename R, typename... A>
R vcall (const void* obj, const Abi::Method& m, A... a)
{
	BackgroundRead::checkpoint ();
	if (!obj)
		throw std::runtime_error ("internal: null object");
#ifdef _WIN32
	if constexpr (std::is_same_v<R, float> && std::is_same_v<std::tuple<A...>, std::tuple<float>>)
		if (&m == &AutoSlot::DbToPosition || &m == &AutoSlot::PositionToDb)
			return Abi::windowsVolume (obj, m, a...);
	const int slot = Abi::windowsDispatch (obj, m);
	return vcall<R> (obj, slot, a...);
#else
	return vcall<R> (obj, Abi::slotOf (obj, m), a...);
#endif
}

/** the complete object of an interface pointer (Itanium C++ ABI: offset-to-top sits before the vtable) */
void* topOf (const void* obj)
{
#ifdef _WIN32
	auto top = Introspect::subobject (obj, Introspect::className (obj));
	if (!top) throw std::runtime_error ("unknown Windows object layout");
	return top;
#else
	auto vt = *(const std::ptrdiff_t* const*)obj;
	return (char*)obj + vt[-2];
#endif
}

/** interface pointer without keeping an extra reference (the object is owned elsewhere) */
FUnknown* qiNoRef (FUnknown* o, const TUID iid)
{
	void* p = nullptr;
	if (!o || o->queryInterface (iid, &p) != kResultOk || !p)
		return nullptr;
	((FUnknown*)p)->release ();
	return (FUnknown*)p;
}

enum class Kind { Track, Folder, MidiPart, AudioPart, Note, Other };

struct Node
{
	FUnknown* po = nullptr; // IProjectObject2
	std::string cls;
	Kind kind = Kind::Other;
	std::string type; // track type
	Node* parent = nullptr;
	std::vector<Node> kids;
	bool loaded = false;
	std::vector<Node>& children ();
};

std::string utf8 (const char16_t* s)
{
	std::string out;
	if (!s)
		return out;
	for (int i = 0; s[i] && i < 1024; ++i)
	{
		uint32_t c = s[i];
		if (c >= 0xD800 && c <= 0xDBFF && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF)
			c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
		if (c < 0x80)
			out += (char)c;
		else if (c < 0x800)
			out += (char)(0xC0 | (c >> 6)), out += (char)(0x80 | (c & 0x3F));
		else if (c < 0x10000)
			out += (char)(0xE0 | (c >> 12)), out += (char)(0x80 | ((c >> 6) & 0x3F)), out += (char)(0x80 | (c & 0x3F));
		else
			out += (char)(0xF0 | (c >> 18)), out += (char)(0x80 | ((c >> 12) & 0x3F)),
			    out += (char)(0x80 | ((c >> 6) & 0x3F)), out += (char)(0x80 | (c & 0x3F));
	}
	return out;
}

std::u16string utf16 (const std::string& s)
{
	std::u16string out;
	for (size_t i = 0; i < s.size ();)
	{
		uint32_t c = (unsigned char)s[i];
		int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
		if (n > 1)
		{
			c &= (0xFF >> (n + 1));
			for (int k = 1; k < n && i + k < s.size (); ++k)
				c = (c << 6) | ((unsigned char)s[i + k] & 0x3F);
		}
		i += n;
		if (c >= 0x10000)
		{
			c -= 0x10000;
			out += (char16_t)(0xD800 + (c >> 10));
			out += (char16_t)(0xDC00 + (c & 0x3FF));
		}
		else
			out += (char16_t)c;
	}
	return out;
}

std::string idOf (const char* prefix, const void* p)
{
	char b[48];
	snprintf (b, sizeof (b), "%s%llx", prefix, (unsigned long long)(uintptr_t)p);
	return b;
}

struct Session
{
	CubaseHost::IHostClasses* hc = nullptr;
	FUnknown* project = nullptr; // IProject4 of the active project (MRoot)
	FUnknown* rootPO = nullptr;
	Node root;

	enum class Tree { None, Tracks, Full };
	Tree tree;
	explicit Session (Tree mode = Tree::Tracks, int32* openProjects = nullptr) : tree (mode)
	{
		try
		{
		auto ctx = Introspect::lookup ("context");
		if (!ctx || ctx->queryInterface (CubaseHost::hostClasses, (void**)&hc) != kResultOk || !hc)
			throw std::runtime_error ("Cubase host interfaces not available (is the extension active?)");
		FUnknown* info = create (CubaseHost::projectInfo);
#ifdef _WIN32
		(void)openProjects; // The Windows status probe already reads the count.
		// Use the same queried subobject as the Windows diagnostic probe.
		tresult result;
		auto queried = CubaseHost::query<CubaseHost::IProjectInformation> (info, CubaseHost::projectInfo, result);
		if (!queried) throw std::runtime_error ("IProjectInformation query failed");
		info = queried.get ();
		const void* receiver = info;
		int activeSlot = -1;
		try { activeSlot = Abi::windowsDispatch (receiver, Slot::ActiveProject); }
		catch (const Abi::MissingDependency&) {} // Never swallow UI budget or cancellation errors.
		if (activeSlot >= 0) project = vcall<FUnknown*> (receiver, activeSlot);
		if (!project) project = ProjectSafety::uniqueProject (
			[&] { return vcall<int32> (info, Slot::ProjectCount); },
			[&] { return vcall<FUnknown*> (info, Slot::ProjectAt, (int32)0); });
#else
		project = vcall<FUnknown*> (info, Slot::ActiveProject);
		// Read the count from the same host interface, in the same main-thread turn.
		// Only status needs it when an active project is already available.
		if (!project || openProjects)
		{
			int32 count = -1;
			try { count = vcall<int32> (info, Slot::ProjectCount); }
			catch (const std::runtime_error&)
			{
				if (!project || BackgroundRead::interrupted ()) throw;
			}
			if (openProjects) *openProjects = count;
			if (!project && count == 1)
				project = vcall<FUnknown*> (info, Slot::ProjectAt, (int32)0);
		}
#endif
		// MProject is a process-wide singleton: keep the reference rather than risk an over-release
		if (!project)
			throw std::runtime_error ("no active project");
		rootPO = qiNoRef (project, CubaseHost::projectObject2);
		if (!rootPO)
			throw std::runtime_error ("internal: project object interface missing");
		root.po = rootPO;
		root.cls = "MRoot";
		if (tree != Tree::None) build (root, 0);
		}
		catch (...) { if (hc) hc->release (); throw; }
	}
	~Session ()
	{
		for (auto o : fresh)
			o->release (); // made for an edit that never took it
		if (hc)
			hc->release ();
	}

	FUnknown* create (const TUID cid)
	{
		FUnknown* o = nullptr;
		if (hc->createInstance (cid, &o) != kResultOk || !o)
			throw std::runtime_error ("internal: could not create host object");
		return o;
	}

	/** a new project object for an edit: released with the session unless an Edit hands it to Cubase (insert),
	 *  so a call that fails between creating and inserting leaks nothing */
	FUnknown* make (const TUID cid)
	{
		FUnknown* o = create (cid);
		fresh.insert (identity (o));
		return o;
	}
	static FUnknown* identity (FUnknown* o)
	{
		FUnknown* id = nullptr;
		if (o && o->queryInterface (FUnknown::iid, (void**)&id) == kResultOk && id)
		{
			id->release ();
			return id;
		}
		return o;
	}
	std::set<FUnknown*> fresh;

	static Kind kindOf (const std::string& cls, std::string& type)
	{
		auto ends = [&] (const char* s) { return cls.size () >= strlen (s) && cls.compare (cls.size () - strlen (s), std::string::npos, s) == 0; };
		if (ends ("MFolderTrack")) { type = "folder"; return Kind::Folder; }
		if (ends ("MMidiTrackEvent")) { type = "midi"; return Kind::Track; }
		if (ends ("MInstrumentTrackEvent")) { type = "instrument"; return Kind::Track; }
		if (ends ("MAudioTrackEvent")) { type = "audio"; return Kind::Track; }
		if (ends ("MDeviceTrackEvent")) { type = "device"; return Kind::Track; } // refined in build ()
		if (ends ("MChordTrackEvent")) { type = "chord"; return Kind::Track; }
		if (ends ("MPlayRangeTrackEvent")) { type = "arranger"; return Kind::Track; }
		if (ends ("MMarkerTrackEvent")) { type = "marker"; return Kind::Track; }
		if (ends ("MSignatureTrackEvent")) { type = "signature"; return Kind::Track; }
		if (ends ("MTempoTrackEvent")) { type = "tempo"; return Kind::Track; }
		if (ends ("TrackEvent") || ends ("Track"))
		{ // another kind of track: its name without Cubase's class decoration ("MVideoTrackEvent" -> "video")
			std::string n = cls.substr (cls.rfind (':') + 1);
			if (n.size () > 1 && n[0] == 'M' && isupper ((unsigned char)n[1]))
				n = n.substr (1);
			for (const char* suffix : {"TrackEvent", "Track"})
				if (n.size () > strlen (suffix) && n.compare (n.size () - strlen (suffix), std::string::npos, suffix) == 0)
				{
					n.resize (n.size () - strlen (suffix));
					break;
				}
			for (auto& ch : n)
				ch = (char)tolower ((unsigned char)ch);
			type = n.empty () ? "other" : n;
			return Kind::Track;
		}
		if (ends ("MMidiPartEvent")) return Kind::MidiPart;
		if (ends ("MAudioEvent") || ends ("MAudioPartEvent")) return Kind::AudioPart;
		if (ends ("MMidiNote")) return Kind::Note;
		return Kind::Other;
	}

	static std::vector<FUnknown*> children (FUnknown* po)
	{
		std::vector<FUnknown*> out;
		auto it = vcall<FUnknown*> (po, Slot::Children);
		if (!it)
			return out;
		struct Release { FUnknown* p; ~Release () { p->release (); } } release {it};
		vcall<void> (it, Slot::First);
		for (int i = 0; i < 200000; ++i)
		{
			auto c = vcall<FUnknown*> (it, Slot::Next);
			if (!c)
				break;
			out.push_back (c);
		}
		return out;
	}

	/** Mixer channel tracks (MDeviceTrackEvent): "group", "fx", "vca" ... from the channel class. */
	static std::string deviceType (FUnknown* po)
	{
		void* itrack = Introspect::subobject (po, "Steinberg::ITrack");
		void* ch = itrack ? vcall<void*> (itrack, MixSlot::Channel) : nullptr;
		std::string cls = ch ? Introspect::className (ch) : "";
		if (cls.find ("GroupChannel") != std::string::npos)
			return "group";
		if (cls.find ("FxChannel") != std::string::npos)
			return "fx";
		if (cls.find ("VCA") != std::string::npos || cls.find ("Vca") != std::string::npos)
			return "vca";
		if (cls.find ("Output") != std::string::npos)
			return "output";
		if (cls.find ("Input") != std::string::npos)
			return "input";
		return "channel";
	}

	void build (Node& n, int depth)
	{
		if (depth > 128) throw std::runtime_error ("project nesting exceeds safe inspection depth");
		if (n.loaded) return;
		for (auto c : children (n.po))
		{
			Node k;
			k.po = c;
			k.cls = Introspect::className (c);
			k.kind = kindOf (k.cls, k.type);
			if (k.type == "device")
				k.type = deviceType (c);
			k.parent = &n;
			n.kids.push_back (std::move (k));
		}
		n.loaded = true;
		for (auto& k : n.kids)
		{
			k.parent = &n;
			// descend into folders and tracks (parts); parts' notes are read on demand
			if (k.kind == Kind::Folder || (tree == Tree::Full && k.kind == Kind::Track))
				build (k, depth + 1);
		}
	}

	void tracks (Node& n, std::vector<Node*>& out)
	{
		for (auto& k : n.kids)
		{
			if (k.kind == Kind::Track || k.kind == Kind::Folder)
				out.push_back (&k);
			if (k.kind == Kind::Folder)
				tracks (k, out);
		}
	}
	std::vector<Node*> tracks ()
	{
		std::vector<Node*> v;
		tracks (root, v);
		return v;
	}

	Node& track (const json& sel)
	{
		auto all = tracks ();
		if (sel.is_number ())
		{
			int i = sel.get<int> ();
			if (i < 1 || i > (int)all.size ())
				throw std::runtime_error ("track index out of range (1.." + std::to_string (all.size ()) + ")");
			return *all[i - 1];
		}
		if (!sel.is_string ())
			throw std::runtime_error ("track: give its id, 1-based index or name");
		std::string s = sel.get<std::string> ();
		for (auto t : all)
			if (idOf ("trk_", t->po) == s)
				return *t;
		using CubaseMcp::Text::lower;
		Node* found = nullptr;
		for (auto t : all)
			if (lower (name (t->po)) == lower (s))
			{
				if (found)
					throw std::runtime_error ("track name '" + s + "' is ambiguous; use the id");
				found = t;
			}
		if (!found)
			throw std::runtime_error ("no track '" + s + "'");
		return *found;
	}

	/** name of a track (IProjectObject slot 10 returns its UTF-16 name; not valid for parts) */
	static std::string name (FUnknown* po)
	{
		auto p = vcall<const char16_t*> (po, Slot::Name);
		char16_t buf[257] = {0};
		if (!p)
			return {};
		for (int i = 0; i < 256; ++i)
		{
			if (!Introspect::readSafe (p + i, &buf[i], sizeof (char16_t)))
				return {};
			if (!buf[i])
				break;
			if (buf[i] < 0x20 || (buf[i] >= 0xDC00 && buf[i] <= 0xDFFF && (i == 0 || buf[i - 1] < 0xD800 || buf[i - 1] > 0xDBFF)))
				return {}; // not a string
		}
		return utf8 (buf);
	}

	FUnknown* context (FUnknown* eventOrNull)
	{
		auto c = vcall<FUnknown*> (project, Slot::EditContext, eventOrNull);
		if (!c)
			throw std::runtime_error ("internal: no edit context");
		return c;
	}

	static double start (FUnknown* po, FUnknown* ctx) { return vcall<double> (po, Slot::Start, ctx); }
	static double end (FUnknown* po, FUnknown* ctx) { return vcall<double> (po, Slot::End, ctx); }
};

// A track's parts are materialized only by operations that actually inspect them.
std::vector<Node>& Node::children ()
{
    if (!loaded) {
        std::vector<Node> found;
        for (auto c : Session::children (po)) {
            Node n; n.po = c; n.cls = Introspect::className (c);
            n.kind = Session::kindOf (n.cls, n.type);
            if (n.type == "device") n.type = Session::deviceType (c);
            n.parent = this; found.push_back (std::move (n));
        }
        kids = std::move (found); loaded = true;
    }
    return kids;
}

void* objectTop (FUnknown* iface); // most derived object of an interface pointer (below)

/** one Cubase undo step */
struct Edit
{
	Session& s;
	FUnknown* e;
	int changes = 0;
	explicit Edit (Session& ss) : s (ss), e (ss.create (CubaseHost::kProjectEditCID)) {}
	~Edit () { if (e) e->release (); }
	void insert (FUnknown* ctx, FUnknown* obj)
	{
		// A directly constructed score event can return a new temporary adapter on
		// each queryInterface(FUnknown). Keep its constructor reference, not the
		// address of an adapter that identity() has already released.
		auto owned = s.fresh.count (obj) ? obj : Session::identity (obj);
		if (vcall<int32> (e, Slot::Insert, ctx, obj) != 0)
			throw std::runtime_error ("Cubase refused to insert the object"); // a made object stays with the session
		s.fresh.erase (owned);
		++changes;
	}
	void remove (FUnknown* ctx, FUnknown* obj)
	{
		if (vcall<int32> (e, Slot::Remove, ctx, obj) != 0)
			throw std::runtime_error ("Cubase refused to remove the object");
		++changes;
	}
	void setStart (FUnknown* po, FUnknown* ctx, double t) { vcall<int32> (po, Slot::SetStart, ctx, t, e); ++changes; }
	void setEnd (FUnknown* po, FUnknown* ctx, double t) { vcall<int32> (po, Slot::SetEnd, ctx, t, e); ++changes; }
	void setVelocity (FUnknown* me, FUnknown* ctx, int v) { vcall<int32> (me, Slot::SetVelocity, ctx, (int32)v, e); ++changes; }
	void setMuted (FUnknown* po, FUnknown* ctx, bool m) { check (vcall<int32> (po, Slot::SetMuted, ctx, (int32)m, e), "mute"); }
	void setOffset (FUnknown* po, FUnknown* ctx, double t) { check (vcall<int32> (po, Slot::SetOffset, ctx, t, e), "offset"); }
	void setVolume (FUnknown* ae, FUnknown* ctx, float g) { check (vcall<int32> (ae, AudioSlot::SetVolume, ctx, g, e), "volume"); }
	void setFadeIn (FUnknown* ae, FUnknown* ctx, double t) { check (vcall<int32> (ae, AudioSlot::SetFadeIn, ctx, t, e), "fade-in"); }
	void setFadeOut (FUnknown* ae, FUnknown* ctx, double t) { check (vcall<int32> (ae, AudioSlot::SetFadeOut, ctx, t, e), "fade-out"); }
	void check (int32 r, const char* what)
	{
		if (r != 0)
			throw std::runtime_error (std::string ("Cubase refused to change the ") + what);
		++changes;
	}
	void setName (FUnknown* po, FUnknown* ctx, const std::string& n)
	{
		auto u = utf16 (n);
		vcall<int32> (po, Slot::SetName, ctx, u.c_str (), e);
		++changes;
	}
	/** Pitch of an audio event as the info line sets it (Transpose / Fine-Tune): IAudioEvent2 has no setter,
	 *  so this follows IAudioEvent2::setVolume's own recipe with the pitch command: PAudioPitchCommand
	 *  (factor, MAudioEvent, the context's edit target) appended to this edit (docs/internals.md). */
	void setPitch (FUnknown* ae, FUnknown* ctx, double factor) { eventFactor (ae, ctx, "PAudioPitchCommand", factor); }
	/** Realtime time stretch of an audio event (the "StrF" factor, as "Sizing applies time stretch" sets it):
	 *  PAudioStretchCommand, same recipe as the pitch. */
	void setStretch (FUnknown* ae, FUnknown* ctx, double factor) { eventFactor (ae, ctx, "PAudioStretchCommand", factor); }
	void eventFactor (FUnknown* ae, FUnknown* ctx, const std::string& command, double factor)
	{
		using Ctor = void* (*) (void* self, void* event, void* target, double factor);
		using Add = void (*) (void* edit, void* command);
		using Target = void* (*) (void* context);
		auto ctor = (Ctor)Abi::function ((command + "::" + command).c_str ());
		auto add = (Add)Abi::function ("ProjectEdit::addCommand");
		size_t size = Abi::field ((command + "::size").c_str ());
		size_t slot = Abi::field ("MContext::editTarget");
		void* event = objectTop (ae);
		void* context = objectTop (ctx);
		void* edit = objectTop (e);
		if (Introspect::className (event).find ("AudioEvent") == std::string::npos ||
		    Introspect::className (context).find ("Context") == std::string::npos)
			throw std::runtime_error ("internal: unexpected objects for the " + command);
		void** vt = *(void***)context;
		void* target = ((Target)vt[slot / sizeof (void*)]) (context);
		if (!target)
			throw std::runtime_error ("internal: the event has no edit target");
		void* cmd = allocateHost (size);
		ctor (cmd, event, target, factor);
		add (edit, cmd);
		++changes;
	}
	/** Remove an automation lane with its points, as Cubase's "Remove Parameter" does: the remove command
	 *  PProjectEdit::remove builds for a track event (MTrackList::removeCommand), but with the lane's own list,
	 *  its track's MAutomationNode (the edit context of a lane only hands out the project's track list). */
	void removeLane (FUnknown* lane, void* automation)
	{
		using Make = void* (*) (void* event, void* list);
		using Add = void (*) (void* edit, void* command);
		auto make = (Make)Abi::function ("MTrackList::removeCommand");
		auto add = (Add)Abi::function ("ProjectEdit::addCommand");
		void* event = objectTop (lane);
		void* list = objectTop ((FUnknown*)automation);
		if (Introspect::className (event).find ("MAutomationTrackEvent") == std::string::npos ||
		    Introspect::className (list).find ("MAutomationNode") == std::string::npos)
			throw std::runtime_error ("internal: unexpected objects for removing an automation lane");
		void* cmd = make (event, list);
		if (!cmd)
			throw std::runtime_error ("Cubase refused to remove the automation lane");
		add (objectTop (e), cmd);
		++changes;
	}
	/** a track into the list of 'parent' (a folder track or the project's root) at an index, as Cubase's own insert
	 *  does it at the end */
	void insertTrackAt (void* track, FUnknown* parent, int32 index)
	{
		using Make = void* (*) (void* event, void* list, int32 index, int64_t, int64_t);
		using Add = void (*) (void* edit, void* command);
		auto make = (Make)Abi::function ("MTrackList::insertCommand");
		auto add = (Add)Abi::function ("ProjectEdit::addCommand");
		void* list = vcall<void*> (objectTop (parent), NodeSlot::TrackNode);
		auto cls = Introspect::className (track);
		if ((cls.find ("TrackEvent") == std::string::npos && cls != "Steinberg::MFolderTrack") ||
		    Introspect::className (list) != "Steinberg::MTrackList")
			throw std::runtime_error ("internal: unexpected objects for inserting a track");
		void* cmd = make (track, list, index, 0, 0);
		if (!cmd)
			throw std::runtime_error ("Cubase refused to insert the track");
		add (objectTop (e), cmd);
		++changes;
	}
	// Windows x64 passes bpm in xmm2 and the edit in r9. On arm64 the float
	// and pointer registers are allocated separately, masking a reversed order.
	void setBpm (FUnknown* to, FUnknown* ctx, double bpm) { check (vcall<int32> (to, MusicSlot::SetBpm, ctx, (float)bpm, e), "tempo"); }
	void setTempoType (FUnknown* to, FUnknown* ctx, int t) { check (vcall<int32> (to, MusicSlot::SetType, ctx, (int32)t, e), "tempo type"); }
	void setSignature (FUnknown* so, FUnknown* ctx, int num, int den)
	{
		check (vcall<int32> (so, MusicSlot::SetSignature, ctx, (int32)num, (int32)den, e), "time signature");
	}
	/** Cubase's insertTime takes the position and the LENGTH of the inserted time (deleteTime takes from, to) */
	void insertTime (double from, double to) { vcall<int32> (e, Slot::InsertTime, s.project, from, to - from); ++changes; }
	void deleteTime (double from, double to, bool shift)
	{
		// MS x64 assigns registers by argument position. The two times
		// arrive in XMM2 and XMM3 and the flag is the fifth argument.
		vcall<int32> (e, Slot::DeleteTime, s.project, from, to, (int32)(shift ? 1 : 0));
		++changes;
	}
	void commit (const std::string& label)
	{
		if (changes)
		{
			vcall<void> (e, Slot::Commit, s.project, label.c_str ());
			++gUndoSteps;
		}
		changes = 0;
	}
};

/** The edit context of a part's content. Event times through it are project seconds; Cubase brings the context
 *  up to date with the part's position only on its next idle pass (see settle()). */
struct PartCtx
{
	FUnknown* ctx = nullptr;
};

PartCtx partCtx (Session& s, FUnknown* part, Node* = nullptr) { return {s.context (part)}; }

struct NoteData
{
	int pitch = 60, velocity = 100, channel = 0;
	double start = 0, end = 0; // seconds
};

NoteData readNote (FUnknown* npo, const PartCtx& ctx)
{
	NoteData d;
	auto me = qiNoRef (npo, CubaseHost::kMidiEventIID);
	if (!me)
		throw std::runtime_error ("internal: note without MIDI event interface");
	d.pitch = vcall<uint16> (me, Slot::Pitch, ctx.ctx) & 0x7F;
	d.velocity = vcall<int32> (me, Slot::Velocity, ctx.ctx);
	d.channel = vcall<uint8> (me, Slot::Channel, ctx.ctx) & 0x0F;
	d.start = Session::start (npo, ctx.ctx);
	d.end = Session::end (npo, ctx.ctx);
	return d;
}

/** a new note object, fully set up but not yet inserted */
FUnknown* makeNote (Session& s, const PartCtx& partCtx, const NoteData& d)
{
	FUnknown* me = s.make (CubaseHost::kMidiNoteCID); // IMidiEvent; owned by the part after insertion
	vcall<int32> (me, Slot::SetPitch, partCtx.ctx, (int32)d.pitch, (FUnknown*)nullptr);
	vcall<int32> (me, Slot::SetVelocity, partCtx.ctx, (int32)std::clamp (d.velocity, 1, 127), (FUnknown*)nullptr);
	if (d.channel)
		vcall<int32> (me, Slot::SetChannel, partCtx.ctx, (int32)d.channel, (FUnknown*)nullptr);
	auto po = qiNoRef (me, CubaseHost::projectObject2);
	vcall<int32> (po, Slot::SetStart, partCtx.ctx, d.start, (FUnknown*)nullptr);
	vcall<int32> (po, Slot::SetEnd, partCtx.ctx, d.end, (FUnknown*)nullptr);
	return me;
}

/** event types inside a MIDI part */
enum class Ev { Note, CC, PitchBend, Aftertouch, PolyPressure, Program, Other };

Ev evType (FUnknown* po)
{
	std::string c = Introspect::className (po);
	auto ends = [&] (const char* x) { return c.size () >= strlen (x) && c.compare (c.size () - strlen (x), std::string::npos, x) == 0; };
	if (ends ("MMidiNote")) return Ev::Note;
	if (ends ("MMidiController")) return Ev::CC;
	if (ends ("MMidiPitchBend")) return Ev::PitchBend;
	if (ends ("MMidiAfterTouch")) return Ev::Aftertouch;
	if (ends ("MMidiPolyPressure")) return Ev::PolyPressure;
	if (ends ("MMidiProgramChange")) return Ev::Program;
	return Ev::Other;
}

std::vector<FUnknown*> eventsOf (FUnknown* part, Ev type)
{
	std::vector<FUnknown*> v;
	for (auto c : Session::children (part))
		if (evType (c) == type)
			v.push_back (c);
	return v;
}
std::vector<FUnknown*> notesOf (FUnknown* part) { return eventsOf (part, Ev::Note); }

json noteJson (Session& s, FUnknown* npo, const NoteData& d, const TimeMap& tm, double anchorBeats)
{
	(void)s;
	double sb = tm.secondsToBeats (d.start), eb = tm.secondsToBeats (d.end);
	auto r3 = [] (double x) { return std::round (x * 1000.0) / 1000.0; };
	return {{"id", idOf ("note_", npo)},
	        {"pitch", d.pitch},
	        {"name", noteName (d.pitch)},
	        {"pos", tm.format (d.start)},
	        {"start", r3 (sb - anchorBeats)},
	        {"length", r3 (eb - sb)},
	        {"velocity", d.velocity},
	        {"channel", d.channel + 1}};
}

/** Transpose (semitones) and fine-tune (cents) of an audio event, from its pitch factor
 *  2^((100 * semitones + cents) / 1200); the semitones are the nearest, cents within +-50 as in the info line. */
/** Realtime stretch factor of an audio event (1.0 = original speed, 2.0 = twice as long). */
double stretchOf (FUnknown* ae)
{
	using Get = double (*) (void* event);
	double f = ((Get)Abi::function ("MAudioEvent::stretchFactor")) (objectTop (ae));
	return f > 0 ? f : 1.0;
}

std::pair<int, int> pitchOf (FUnknown* ae)
{
	using Get = double (*) (void* event);
	double f = ((Get)Abi::function ("MAudioEvent::pitchFactor")) (objectTop (ae));
	if (!(f > 0))
		f = 1.0;
	double total = 1200.0 * std::log2 (f);
	int semi = (int)std::lround (total / 100.0);
	int cents = (int)std::lround (total - 100.0 * semi);
	return {semi, cents};
}

json partJson (Session& s, Node& p, FUnknown* trackCtx, const TimeMap& tm, int* selectedNotes = nullptr)
{
	double a = Session::start (p.po, trackCtx), b = Session::end (p.po, trackCtx);
	json j = {{"id", idOf ("prt_", p.po)},
	          {"type", p.kind == Kind::MidiPart ? "midi" : "audio"},
	          {"start", tm.format (a)},
	          {"end", tm.format (b)},
	          {"start_s", std::round (a * 1000) / 1000},
	          {"end_s", std::round (b * 1000) / 1000}};
	if (p.kind == Kind::MidiPart)
	{
		int notes = 0, controllers = 0;
		for (auto c : Session::children (p.po))
			{
			auto kind = evType (c);
			notes += kind == Ev::Note;
            if (selectedNotes && kind == Ev::Note && (vcall<int32> (c, Slot::IsSelected) & 1))
                ++*selectedNotes;
			controllers += kind != Ev::Note && kind != Ev::Other;
		}
		j["notes"] = notes;
		if (controllers)
			j["controller_events"] = controllers;
	}
	j["muted"] = (vcall<int32> (p.po, Slot::IsMuted) & 1) != 0;
	j["name"] = Session::name (p.po);
	if (auto ae = qiNoRef (p.po, CubaseHost::kAudioEvent2IID))
	{
		try
		{
			j["priority"] = vcall<int32> (p.po, Slot::Priority);
			j["vertical"] = vcall<int32> (p.po, Slot::Vertical);
		}
		catch (const std::exception&) {}
		auto r3 = [] (double x) { return std::round (x * 1000) / 1000; };
		float g = vcall<float> (ae, AudioSlot::Volume);
		j["volume_db"] = g > 0 ? json (r3 (20.0 * std::log10 (g))) : json (nullptr);
		j["fade_in_s"] = r3 (vcall<double> (ae, AudioSlot::FadeIn, trackCtx));
		j["fade_out_s"] = r3 (vcall<double> (ae, AudioSlot::FadeOut, trackCtx));
		j["clip_offset_s"] = r3 (std::max (0.0, vcall<double> (p.po, Slot::Offset, trackCtx)));
		try
		{
			auto [semi, cents] = pitchOf (ae);
			j["transpose"] = semi;
			j["fine_tune"] = cents;
			j["stretch"] = std::round (stretchOf (ae) * 10000) / 10000;
		}
		catch (const std::exception&)
		{
			// pitch not readable in this Cubase build: the rest of the event stays available
		}
	}
	(void)s;
	return j;
}

std::string trackType (const Node& t) { return t.kind == Kind::Folder ? "folder" : t.type; }

json run (const std::function<json ()>& fn)
{
	json out;
	std::string err;
	bool ok = Introspect::runGuarded ([&] { out = fn (); }, err);
	if (!ok)
		return {{"error", err}};
	return out;
}

Node* findPart (Session& s, const std::string& id, Node** trackOut)
{
	for (auto t : s.tracks ())
		for (auto& p : t->children ())
			if (idOf ("prt_", p.po) == id)
			{
				if (trackOut)
					*trackOut = t;
				return &p;
			}
	return nullptr;
}

/** Cubase updates a part's content context with the part's new position only on its next idle pass; until then
 *  event times through it are those of the old position. A probe remembers one event per MIDI part before an
 *  edit; settle() waits until every probe reads its old time plus the distance its part moved. */
struct Probe
{
	FUnknown* part;
	FUnknown* ev;
	double evTime, partStart;
};

std::vector<Probe> takeProbes (Session& s)
{
	std::vector<Probe> v;
	for (auto t : s.tracks ())
		for (auto& p : t->children ())
			if (p.kind == Kind::MidiPart)
			{
				auto kids = Session::children (p.po);
				if (!kids.empty ())
					v.push_back ({p.po, kids.front (), Session::start (kids.front (), s.context (p.po)),
					              Session::start (p.po, s.context (t->po))});
			}
	return v;
}

/** true when every probe whose part and event still exist reads the time its part's position implies */
bool probesSettled (Session& s, const std::vector<Probe>& probes)
{
	for (auto& pr : probes)
		for (auto t : s.tracks ())
			for (auto& p : t->children ())
			{
				if (p.po != pr.part)
					continue;
				auto kids = Session::children (p.po);
				if (std::find (kids.begin (), kids.end (), pr.ev) == kids.end ())
					continue; // the event went away with the edit (pointers are compared, never followed)
				double moved = Session::start (p.po, s.context (t->po)) - pr.partStart;
				if (std::fabs (Session::start (pr.ev, s.context (p.po)) - (pr.evTime + moved)) > 1e-6)
					return false;
			}
	return true;
}

/** After an edit that may move parts: give Cubase its idle passes until the probes agree (off the main thread). */
void settle (const std::vector<Probe>& probes, json& result)
{
	if (result.contains ("error") || probes.empty ())
		return;
	for (int i = 0; i < 200; ++i)
	{
		json r = run ([&] {
			Session s;
			return json (probesSettled (s, probes));
		});
		if (r.is_boolean () && r.get<bool> ())
			return;
		std::this_thread::sleep_for (std::chrono::milliseconds (10));
	}
	result["warning"] = "Cubase has not updated the event positions of the moved parts yet; read them again shortly";
}

std::vector<Node*> midiParts (Node& t)
{
	std::vector<Node*> v;
	for (auto& p : t.children ())
		if (p.kind == Kind::MidiPart)
			v.push_back (&p);
	return v;
}

/** A new MIDI part's content in the time format of its track, as for parts Cubase creates inside a track.
 * initContent takes the format from the part's parent; a part that is not inserted yet has none and gets the
 * linear default, so its notes would sit at fixed seconds and not follow tempo changes. */
void adoptTrackTimeFormat (FUnknown* partPo, FUnknown* trackPo)
{
	void* trackNode = vcall<void*> (topOf (trackPo), NodeSlot::TrackNode);
	void* partNode = vcall<void*> (topOf (partPo), NodeSlot::PartNode);
	if (!trackNode || !partNode)
		throw std::runtime_error ("internal: MIDI part or track without content node");
	const void* fmt = vcall<const void*> (trackNode, NodeSlot::TimeFormat);
	if (!fmt)
		throw std::runtime_error ("internal: track without time format");
	vcall<void> (partNode, NodeSlot::SetTimeFormat, fmt);
}

/** The MIDI part for writing at [startS, rangeEnd): the part containing startS, else one ending exactly there
    (to be extended), else a new part on bar lines (its own undo step). Returns its IProjectObject2. */
FUnknown* targetPart (Session& s, Node& t, double startS, double rangeEndB, const TimeMap& tm, bool& created)
{
	auto tctx = s.context (t.po);
	created = false;
	for (auto p : midiParts (t))
		if (MidiFile::inRange (startS, Session::start (p->po, tctx), Session::end (p->po, tctx)))
			return p->po;
	for (auto p : midiParts (t))
		if (std::fabs (Session::end (p->po, tctx) - startS) <= kPositionSlackS)
			return p->po;
	double startB = tm.secondsToBeats (startS);
	double ps = tm.barStartBeats (startB);
	double pe = tm.barStartBeats (rangeEndB - 1e-6);
	pe += tm.barLengthBeats (pe);
	FUnknown* mp = s.make (CubaseHost::kMidiPartCID); // IMidiPart
	vcall<int32> (mp, Slot::InitContent, (FUnknown*)nullptr, mp);
	FUnknown* part = qiNoRef (mp, CubaseHost::projectObject2);
	adoptTrackTimeFormat (part, t.po);
	vcall<int32> (part, Slot::SetStart, tctx, tm.beatsToSeconds (ps), (FUnknown*)nullptr);
	vcall<int32> (part, Slot::SetEnd, tctx, tm.beatsToSeconds (pe), (FUnknown*)nullptr);
	Edit e (s);
	e.insert (tctx, mp);
	e.commit ("MCP: MIDI-Part anlegen");
	created = true;
	return part;
}

void requireMidiTrack (Node& t)
{
	if (t.kind != Kind::Track || (t.type != "midi" && t.type != "instrument"))
		throw std::runtime_error ("track '" + Session::name (t.po) + "' is not a MIDI/instrument track");
}

} // namespace

//========================================================================
// Tools
//========================================================================
std::map<std::string, std::pair<double, double>> eventSpans ()
{
	std::map<std::string, std::pair<double, double>> m;
	run ([&] {
		Session s;
		for (auto t : s.tracks ())
			if (t->kind == Kind::Track)
			{
				auto ctx = s.context (t->po);
				for (auto& p : t->children ())
					if (p.kind == Kind::MidiPart || p.kind == Kind::AudioPart)
						m[idOf ("prt_", p.po)] = {Session::start (p.po, ctx), Session::end (p.po, ctx)};
			}
		return json ();
	});
	return m;
}

/** A track's Track Versions (issue #50, docs/research/track-versions.md): [{index, name, id, active}], read only; empty
 *  when the track has none of its own (one implicit version) or this build's functions were not found. Each version is
 *  checked by its class (MTrackVariation) before its name (an FString member) and id are read. */
json trackVersions (void* track, bool* verified = nullptr)
{
	if (verified) *verified = false;
	json out = json::array ();
	try
	{
		using Count = int32 (*) (void*);
		using Active = void* (*) (void*, int32*);
		using At = void* (*) (void*, int64_t);
		const int32 n = ((Count)Abi::function ("TrackVersions::count")) (track);
		if (verified && (n == 0 || n == 1)) *verified = true;
		if (n < 2 || n > 256)
			return out;
		int32 activeIndex = -1;
		((Active)Abi::function ("TrackVersions::active")) (track, &activeIndex);
		for (int32 i = 0; i < n; ++i)
		{
			void* v = ((At)Abi::function ("TrackVersions::at")) (track, i);
			if (!v || Introspect::className (v) != "Steinberg::MTrackVariation" ||
			    Introspect::className ((const char*)v + 0x10) != "Steinberg::FString")
				return json::array (); // not the layout checked on 16.0.5.174: say nothing rather than guess
			const void* buf = nullptr;
			uint32_t len = 0;
			int32 id = -1;
			Introspect::readSafe ((const char*)v + 0x18, &buf, sizeof (buf));
			Introspect::readSafe ((const char*)v + 0x20, &len, sizeof (len));
			Introspect::readSafe ((const char*)v + 0x38, &id, sizeof (id));
			std::string name;
			const uint32_t chars = len & 0x3fffffff;
			if (buf && chars < 256)
			{
				if (len & 0x40000000)
				{ // UTF-16 to UTF-8 (a version name; no surrogate pairs expected, replaced by '?')
					std::vector<char16_t> u (chars);
					if (Introspect::readSafe (buf, u.data (), chars * 2))
						for (char16_t c : u)
						{
							if (c < 0x80)
								name += (char)c;
							else if (c < 0x800)
								name += (char)(0xc0 | (c >> 6)), name += (char)(0x80 | (c & 0x3f));
							else if (c >= 0xd800 && c < 0xe000)
								name += '?';
							else
								name += (char)(0xe0 | (c >> 12)), name += (char)(0x80 | ((c >> 6) & 0x3f)), name += (char)(0x80 | (c & 0x3f));
						}
				}
				else
				{
					std::vector<char> c (chars);
					if (Introspect::readSafe (buf, c.data (), chars))
						name.assign (c.begin (), c.end ());
				}
			}
			out.push_back ({{"index", i + 1}, {"name", name}, {"id", id}, {"active", i == activeIndex}});
		}
	}
	catch (const std::exception&) // a function not found on this build
	{
		return json::array ();
	}
	if (verified) *verified = true;
	return out;
}

json overview (const TimeMap& tm, bool includeSelection)
{
	return run ([&] {
		Session s;
		json tracks = json::array (), selected = json::array ();
		int idx = 0, selectedNotes = 0;
		for (auto t : s.tracks ())
		{
			++idx;
			json tj = {{"index", idx}, {"id", idOf ("trk_", t->po)}, {"name", Session::name (t->po)}, {"type", trackType (*t)}};
			if (t->parent && t->parent != &s.root)
				tj["folder"] = Session::name (t->parent->po);
			if (t->kind == Kind::Track)
			{
				auto ctx = s.context (t->po);
				json parts = json::array ();
				for (auto& p : t->children ())
					if (p.kind == Kind::MidiPart || p.kind == Kind::AudioPart)
					{
						auto part = partJson (s, p, ctx, tm, includeSelection ? &selectedNotes : nullptr);
						if (includeSelection && (vcall<int32> (p.po, Slot::IsSelected) & 1))
							selected.push_back ({{"id", part.at ("id")}, {"start", part.at ("start")}});
						parts.push_back (std::move (part));
					}
					else if (p.kind == Kind::Other || p.kind == Kind::Note)
					{
						// Never guess an unknown event's time unit or expose internal class names.
						auto& counts = tj["unrecognized"];
						if (counts.is_null ()) counts = json::object ();
						std::string type = p.cls.find ("Pattern") != std::string::npos ? "pattern" : "other";
						counts[type] = counts.value (type, 0) + 1;
					}
					else
						tj["child_tracks"] = tj.value ("child_tracks", 0) + 1;
				if (t->children ().size () >= 200000) tj["inspection_incomplete"] = true;
				tj["parts"] = parts;
				bool verified = false;
				json versions = trackVersions (topOf (t->po), &verified);
				if (!verified && (t->type == "audio" || t->type == "midi" || t->type == "instrument"))
					tj["inspection_incomplete"] = true;
				if (!versions.empty ())
					tj["versions"] = versions; // Track Versions: the active one plays (switch them in Cubase)
			}
			else if (t->kind == Kind::Folder && !t->children ().empty ())
				tj["child_tracks"] = t->children ().size ();
			tracks.push_back (tj);
		}
		json j = tm.describe ();
		if (includeSelection)
			j["selection"] = {{"parts", selected}, {"note_count", selectedNotes}, {"empty", selected.empty () && !selectedNotes}};
		j["tracks"] = std::move (tracks);
		return j;
	});
}

static json selectedTrackRows (Session& s)
{
	json rows = json::array ();
	for (auto* t : s.tracks ())
		if (vcall<int32> (t->po, Slot::IsSelected) & 1)
			rows.push_back ({{"id", idOf ("trk_", t->po)}, {"name", Session::name (t->po)}, {"type", trackType (*t)}});
	return rows;
}

json selectedTracksForCommand ()
{
	Session s (Session::Tree::Tracks);
	return selectedTrackRows (s);
}

static json selectionOf (Session& s, const json& args, const TimeMap& tm)
{
		const int maxNotes = std::clamp (args.value ("max_notes", 500), 0, 5000);
		auto sel = [] (FUnknown* po) { return (vcall<int32> (po, Slot::IsSelected) & 1) != 0; };
		// Track reads are requested only by get_selection, never by the event watcher.
		json parts = json::array (), notes = json::array ();
		std::set<std::string> touched; // names of the tracks the selection is on
		int noteCount = 0;
		std::map<std::string, int> nameCount;
		for (auto t : s.tracks ())
			++nameCount[Session::name (t->po)];
		for (auto t : s.tracks ())
		{
			std::string tid = idOf ("trk_", t->po), tname = Session::name (t->po);
			if (t->kind != Kind::Track)
				continue;
			auto tctx = s.context (t->po);
			for (auto& p : t->children ())
			{
				if (p.kind != Kind::MidiPart && p.kind != Kind::AudioPart)
					continue;
				if (sel (p.po))
				{
					json pj = partJson (s, p, tctx, tm);
					json brief = {{"id", pj["id"]}, {"type", pj["type"]}, {"track", tid}, {"track_name", tname}, {"start", pj["start"]}, {"end", pj["end"]}};
					if (!pj["name"].get<std::string> ().empty ())
						brief["name"] = pj["name"];
					parts.push_back (brief);
					touched.insert (tname);
				}
				if (p.kind != Kind::MidiPart)
					continue;
				PartCtx pctx {};
				bool haveCtx = false;
				for (auto n : notesOf (p.po))
				{
					if (!sel (n))
						continue;
					if (!haveCtx)
					{
						pctx = partCtx (s, p.po);
						haveCtx = true;
					}
					if (++noteCount > maxNotes)
						continue;
					json nj = noteJson (s, n, readNote (n, pctx), tm, 0.0);
					nj.erase ("start");
					nj["track"] = tid;
					nj["part"] = idOf ("prt_", p.po);
					notes.push_back (nj);
					touched.insert (tname);
				}
			}
		}
		json selectedTracks = json::array ();
		const bool includeTracks = args.value ("_read_tracks", false);
		bool tracksReadable = includeTracks;
		if (includeTracks) try
		{
			selectedTracks = selectedTrackRows (s);
			for (const auto& track : selectedTracks)
				touched.insert (track.at ("name").get<std::string> ());
		}
		catch (const std::runtime_error&)
		{
			tracksReadable = false;
			selectedTracks.clear ();
		}
		json dup = json::array ();
		for (auto& n : touched)
			if (nameCount[n] > 1)
				dup.push_back (n);
		json j = {{"parts", parts}, {"notes", notes}, {"note_count", noteCount}};
		if (noteCount > maxNotes)
			j["notes_truncated"] = true;
		if (!dup.empty ())
			j["duplicate_track_names"] = dup; // address these tracks by id
		if (tracksReadable) j["tracks"] = selectedTracks;
		j["empty"] = parts.empty () && noteCount == 0 && selectedTracks.empty ();
		return j;
}

namespace { json editorRange (Session&, const TimeMap&); }

json getSelection (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		auto result = selectionOf (s, args, tm);
		// Only the explicit tool requests editor data. Watcher reads never walk windows.
		if (args.value ("_read_tracks", false))
		{
			try
			{
				auto range = editorRange (s, tm);
				if (!range.is_null ()) result["empty"] = false;
				result["selection_range"] = std::move (range);
			}
			catch (const std::runtime_error& error)
			{
				result["selection_range_unavailable"] = error.what ();
			}
		}
		return result;
	});
}

namespace {
struct Lyric
{
	std::string text;     // UTF-8
	int position = 0;     // 0 a whole word, 1 the start of a word, 2 its middle, 3 its end
	std::string language; // "en", "ja"
};
bool readLyric (FUnknown* po, Lyric& out);
size_t scoreAttributeCount (FUnknown* note);
void copyNoteAttributes (Edit& e, FUnknown* part, FUnknown* oldNote, FUnknown* replacement);
FUnknown* makeLyric (Session& s, const PartCtx& c, double start, const Lyric& l);
std::vector<Lyric> lyricsOf (const json& notes, const std::string& language);
}

json getNotes (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e18;
		double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
		double anchor = args.contains ("from") ? tm.secondsToBeats (from) : 0.0;
		const bool exact = args.value ("_exact", false) == true; // internal (the analyses), not in the schema
		auto tctx = s.context (t.po);
		json parts = json::array ();
		int total = 0;
		for (auto p : midiParts (t))
		{
			double ps = Session::start (p->po, tctx), pe = Session::end (p->po, tctx);
			if (pe <= from + kPositionSlackS || ps >= to - kPositionSlackS)
				continue;
			auto pctx = partCtx (s, p->po);
			json notes = json::array ();
			std::vector<std::pair<double, Lyric>> lyrics;
			for (auto c : Session::children (p->po))
				if (Lyric l; readLyric (c, l))
					lyrics.push_back ({Session::start (c, pctx.ctx), l});
			for (auto n : notesOf (p->po))
			{
				auto d = readNote (n, pctx);
				if (!MidiFile::inRange (d.start, from, to))
					continue;
				notes.push_back (noteJson (s, n, d, tm, anchor));
				if (args.value ("_score", false))
					notes.back ()["score_attributes"] = scoreAttributeCount (n);
				for (auto& [at, l] : lyrics)
					if (std::fabs (at - d.start) < kPositionSlackS)
						notes.back ()["lyric"] = l.text + (l.position == 1 || l.position == 2 ? "-" : "");
				if (exact) // for the analyses: the start without rounding (a move is applied to the exact one)
					notes.back ()["beat_exact"] = tm.secondsToBeats (d.start);
			}
			std::sort (notes.begin (), notes.end (), [] (auto& a, auto& b) {
				return a["start"].template get<double> () < b["start"].template get<double> () ||
				       (a["start"] == b["start"] && a["pitch"].template get<int> () < b["pitch"].template get<int> ());
			});
			total += (int)notes.size ();
			json pj = partJson (s, *p, tctx, tm);
			pj["notes"] = notes;
			parts.push_back (pj);
		}
		return json {{"track", Session::name (t.po)},
		             {"track_id", idOf ("trk_", t.po)},
		             {"anchor", args.contains ("from") ? tm.format (from) : "1.1.1.0"},
		             {"note_count", total},
		             {"parts", parts}};
	});
}

namespace {
FUnknown* newPart (Session& s, Edit& e, Node& t, double a, double b);
}

json createPart (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		requireMidiTrack (t);
		double a = tm.parsePosition (args.value ("start", json (1)));
		double b = args.contains ("end") ? tm.parsePosition (args["end"])
		                                 : tm.beatsToSeconds (tm.secondsToBeats (a) + tm.barLengthBeats (tm.secondsToBeats (a)));
		if (b <= a + 1e-6)
			throw std::runtime_error ("the end must be after the start");
		auto tctx = s.context (t.po);
		for (auto p : midiParts (t))
			if (Session::start (p->po, tctx) < b - 1e-9 && a < Session::end (p->po, tctx) - 1e-9)
				throw std::runtime_error ("part '" + idOf ("prt_", p->po) + "' already covers part of that range");
		Edit e (s);
		FUnknown* part = newPart (s, e, t, a, b);
		std::string name = args.value ("name", "");
		if (!name.empty ())
			e.setName (part, tctx, name);
		e.commit ("MCP: MIDI-Part anlegen");
		std::string id = idOf ("prt_", part);
		Session s2;
		Node* t2 = nullptr;
		Node* p2 = findPart (s2, id, &t2);
		if (!p2 || !t2)
			throw std::runtime_error ("Cubase did not create the part");
		json j = partJson (s2, *p2, s2.context (t2->po), tm);
		j["undo_steps"] = 1;
		return j;
	});
}

json writeNotes (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		if (t.kind != Kind::Track || (t.type != "midi" && t.type != "instrument"))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' is not a MIDI/instrument track");
		double startS = tm.parsePosition (args.value ("start", json (1)));
		double startB = tm.secondsToBeats (startS);
		std::string mode = args.value ("mode", "add");
		if (mode != "add" && mode != "replace")
			throw std::runtime_error ("mode must be 'add' or 'replace'");
		json notesIn = args.value ("notes", json::array ());

		std::vector<NoteData> notes;
		double maxEndB = startB;
		for (auto& n : notesIn)
		{
			NoteData d;
			d.pitch = parsePitch (n.value ("pitch", json ()));
			d.velocity = strictInt (n.value ("velocity", json (100)), "velocity", 1, 127);
			d.channel = strictInt (n.value ("channel", json (1)), "channel", 1, 16) - 1;
			double sb = n.contains ("pos") ? tm.secondsToBeats (tm.parsePosition (n["pos"])) : startB + strictNumber (n.value ("start", json (0)), "start");
			double len = strictNumber (n.value ("length", json (1)), "length");
			if (len <= 0)
				throw std::runtime_error ("note length must be > 0 beats");
			d.start = tm.beatsToSeconds (sb);
			d.end = tm.beatsToSeconds (sb + len);
			maxEndB = std::max (maxEndB, sb + len);
			notes.push_back (d);
		}
		// the range replace clears: [start, start + length), or up to the end of the last note given. Never a guess
		// (it used to fall back to one bar): an empty replace needs an explicit positive length (issue #27)
		if (args.contains ("length"))
		{
			double l = args["length"].is_number () ? args["length"].get<double> () : -1;
			if (!(l > 0) || !std::isfinite (l))
				throw std::runtime_error ("length must be a positive number of beats; nothing was changed");
		}
		else if (mode == "replace" && notes.empty ())
			throw std::runtime_error ("replace without notes clears a range: give its 'length' in beats (> 0); nothing was changed");
		double rangeEndB = args.contains ("length") ? startB + args["length"].get<double> () : maxEndB;
		double rangeEndS = tm.beatsToSeconds (rangeEndB);
		const std::vector<Lyric> lyrics = lyricsOf (notesIn, args.value ("lyric_language", "en")); // checks them too

		// A second lyric at the same tick replaces the first in Cubase.
		// Validate the full batch before targetPart can create an undo step.
		auto tick = [&] (double sec) { return std::llround (tm.secondsToBeats (sec) * MidiFile::kWritePpq); };
		std::set<long long> lyricTicks;
		for (size_t i = 0; i < notes.size (); ++i)
			if (!lyrics[i].text.empty () && !lyricTicks.insert (tick (notes[i].start)).second)
				throw std::runtime_error ("two lyrics share a MIDI tick; nothing was changed");
		if (!lyricTicks.empty ())
			for (auto p : midiParts (t))
			{
				if (args.contains ("_part") && args.at ("_part") != idOf ("prt_", p->po))
					continue;
				auto ctx = partCtx (s, p->po);
				for (auto ev : Session::children (p->po))
				{
					Lyric old;
					if (!readLyric (ev, old))
						continue;
					double at = Session::start (ev, ctx.ctx);
					if (lyricTicks.count (tick (at)) && !(mode == "replace" && MidiFile::inRange (at, startS, rangeEndS)))
						throw std::runtime_error ("a lyric already occupies this MIDI tick; use replace for an intentional rewrite. Nothing was changed");
				}
			}
		auto tctx = s.context (t.po);
		{ // checked before a part is made (its own undo step): every note must start in a part that will hold it
			double capAfter = 1e18;
			for (auto p : midiParts (t))
				if (Session::start (p->po, tctx) > startS + kPositionSlackS)
					capAfter = std::min (capAfter, Session::start (p->po, tctx));
			for (auto& d : notes)
			{
				if (d.start >= startS - kPositionSlackS && d.start < capAfter - kPositionSlackS)
					continue;
				bool inPart = false;
				for (auto p : midiParts (t))
					inPart = inPart || (Session::start (p->po, tctx) <= d.start + kPositionSlackS && d.start < Session::end (p->po, tctx) - kPositionSlackS);
				if (!inPart)
					throw std::runtime_error ("a note at " + tm.format (d.start) + " starts " + (d.start < startS ? "before 'start' (" + tm.format (startS) + ")" : "after the next part (" + tm.format (capAfter) + ")") +
					                          " and in no part, so it would not play. Nothing was changed; write it with its own 'start'.");
			}
		}
		bool created = false;
		FUnknown* part = nullptr;
		const std::string only = args.value ("_part", std::string ()); // an explicit part: never one found by position
		if (!only.empty ())
		{
			for (auto p : midiParts (t))
				if (idOf ("prt_", p->po) == only)
					part = p->po;
			if (!part)
				throw std::runtime_error ("part " + only + " is not on '" + Session::name (t.po) + "' any more (deleted or recreated); nothing was changed");
			if (std::fabs (Session::start (part, tctx) - startS) > 0.002) // positions in the overview are rounded to the ms
				throw std::runtime_error ("part " + only + " moved (it starts at " + tm.format (Session::start (part, tctx)) + "); nothing was changed");
		}
		else
			part = targetPart (s, t, startS, rangeEndB, tm, created);
		const double partStart = Session::start (part, tctx);
		// the target part grows to hold its notes (and the range), never over the next part: a note goes into the
		// part its start is in, and one that starts in no part at all is refused (it would not play)
		double cap = 1e18;
		for (auto p : midiParts (t))
			if (p->po != part && Session::start (p->po, tctx) >= partStart + kPositionSlackS)
				cap = std::min (cap, Session::start (p->po, tctx));
		auto containing = [&] (double sec) -> FUnknown* {
			for (auto p : midiParts (t))
				if (p->po != part && Session::start (p->po, tctx) <= sec + kPositionSlackS && sec < Session::end (p->po, tctx) - kPositionSlackS)
					return p->po;
			return nullptr;
		};
		std::vector<FUnknown*> home (notes.size (), part);
		double needEndB = rangeEndB;
		// Cubase keeps part positions in its own musical time; seconds from a tempo such as 99.999992 BPM differ from
		// ours in the last digits, so a note written right at the part's start can come out a hair before it
		for (auto& d : notes)
			if (d.start < partStart && d.start >= partStart - kPositionSlackS)
			{
				d.end += partStart - d.start;
				d.start = partStart;
			}
		for (size_t i = 0; i < notes.size (); ++i)
		{
			const auto& d = notes[i];
			if (d.start >= partStart - kPositionSlackS && d.start < cap - kPositionSlackS)
			{
				needEndB = std::max (needEndB, tm.secondsToBeats (d.end));
				continue;
			}
			if (!only.empty ())
				throw std::runtime_error ("a note at " + tm.format (d.start) + " is outside part " + only + "; nothing was changed");
			if (FUnknown* other = containing (d.start))
				home[i] = other;
			else
				throw std::runtime_error ("a note at " + tm.format (d.start) + " starts outside the part being written (" + tm.format (partStart) +
				                          (cap < 1e17 ? " to the next part at " + tm.format (cap) : std::string (" on")) +
				                          ") and in no other part, so it would not play. Nothing was changed; write it with its own 'start'.");
		}
		double newEnd = std::min (cap, tm.beatsToSeconds (tm.barStartBeats (needEndB - 1e-6) + tm.barLengthBeats (needEndB - 1e-6)));
		auto pctx = partCtx (s, part, &t);
		Edit e (s);
		if (Session::end (part, tctx) < newEnd - 1e-9)
			e.setEnd (part, tctx, newEnd);
		int removed = 0;
		if (mode == "replace") // every part of the track: the range may cross parts (with _part: that part only)
			for (auto p : midiParts (t))
			{
				if (!only.empty () && p->po != part)
					continue;
				auto c = partCtx (s, p->po, &t);
				for (auto n : notesOf (p->po))
				{
					auto d = readNote (n, c);
					if (MidiFile::inRange (d.start, only.empty () ? startS : std::min (startS, partStart), rangeEndS))
					{
						e.remove (c.ctx, n);
						++removed;
					}
				}
			}
		// a lyric is an event of its own beside the note: it goes with the notes replace removes, and a new one takes
		// the place of the one that was there
		for (auto p : midiParts (t))
		{
			if (!only.empty () && p->po != part)
				continue;
			auto c = partCtx (s, p->po, &t);
			for (auto ev : Session::children (p->po))
			{
				Lyric old;
				if (!readLyric (ev, old))
					continue;
				const double at = Session::start (ev, c.ctx);
				bool gone = mode == "replace" && MidiFile::inRange (at, only.empty () ? startS : std::min (startS, partStart), rangeEndS);
				for (size_t i = 0; i < notes.size () && !gone; ++i)
					gone = home[i] == p->po && !lyrics[i].text.empty () && std::fabs (notes[i].start - at) < kPositionSlackS;
				if (gone)
					e.remove (c.ctx, ev);
			}
		}
		json ids = json::array (), written = json::array ();
        std::vector<std::pair<FUnknown*, FUnknown*>> madeNotes;
		std::set<FUnknown*> used;
		int sung = 0;
		for (size_t i = 0; i < notes.size (); ++i)
		{
			auto c = home[i] == part ? pctx : partCtx (s, home[i], &t);
			FUnknown* me = makeNote (s, c, notes[i]);
			e.insert (c.ctx, me);
			auto* po = qiNoRef (me, CubaseHost::projectObject2);
            ids.push_back (idOf ("note_", po));
            madeNotes.emplace_back (po, home[i]);
			used.insert (home[i]);
			if (!lyrics[i].text.empty ())
			{
				e.insert (c.ctx, makeLyric (s, c, notes[i].start, lyrics[i]));
				++sung;
			}
		}
		e.commit (mode == "replace" ? "MCP: Noten ersetzen" : "MCP: Noten schreiben");
        // A commit can replace the context. Reacquire it once per run of notes in the same part.
        FUnknown* lastOwner = nullptr;
        PartCtx ctx;
        for (auto [note, owner] : madeNotes) {
            if (owner != lastOwner) {
                ctx = partCtx (s, owner, &t);
                lastOwner = owner;
            }
            auto d = readNote (note, ctx);
            auto n = noteJson (s, note, d, tm, 0);
            n.erase ("name"); n.erase ("start");
            n["part"] = idOf ("prt_", owner);
            written.push_back (std::move (n));
        }
		json out {{"track", Session::name (t.po)},
		             {"part_id", idOf ("prt_", part)},
		             {"part_created", created},
		             {"range", {tm.format (startS), tm.format (rangeEndS)}},
		             {"parts_written", (int)std::max<size_t> (1, used.size ())},
		             {"added", (int)notes.size ()},
		             {"removed", removed},
		             {"note_ids", ids},
                 {"track_id", idOf ("trk_", t.po)},
                 {"written_notes", written},
		             {"undo_steps", created ? 2 : 1}};
		if (sung)
			out["lyrics"] = sung;
		return out;
	});
}

json checkLyrics (const json& notes, const std::string& language)
{
	return run ([&] {
		lyricsOf (notes, language);
		return json {{"ok", true}};
	});
}

json editNotes (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		// index all notes of all MIDI parts: id -> (note, part)
		struct Ref { FUnknown* note; FUnknown* part; FUnknown* track; };
		std::map<std::string, Ref> notes;
		for (auto t : s.tracks ())
			for (auto p : midiParts (*t))
				for (auto n : notesOf (p->po))
					notes[idOf ("note_", n)] = {n, p->po, t->po};
		auto get = [&] (const json& id) -> Ref& {
			auto it = notes.find (id.is_string () ? id.get<std::string> () : "");
			if (it == notes.end ())
				throw std::runtime_error ("unknown note id " + id.dump () + " (ids change when a note is replaced; re-read with get_notes)");
			return it->second;
		};
		// Text is stored at an onset, not on a particular note. Validate all
		// destinations together (including stationary notes) before scheduling edits.
		json changes = args.value ("changes", json::array ());
		const bool groove = args.value ("_groove", false);
		std::map<FUnknown*, std::map<FUnknown*, size_t>> moving;
		for (size_t i = 0; i < changes.size (); ++i)
		{
			const auto& c = changes[i];
			if (c.contains ("pos") || c.contains ("move"))
			{
				auto& ref = get (c.at ("id"));
				auto ctx = s.context (ref.track);
				double start = c.contains ("pos") ? tm.parsePosition (c["pos"]) : readNote (ref.note, partCtx (s, ref.part)).start;
				double to = tm.beatsToSeconds (tm.secondsToBeats (start) + strictNumber (c.value ("move", json (0)), "move"));
				if (!MidiFile::inRange (to, Session::start (ref.part, ctx), Session::end (ref.part, ctx)))
					throw std::runtime_error ("move would put a note outside its part, where it cannot play or export; nothing was changed");
				moving[ref.part][ref.note] = i;
			}
		}
		std::set<std::string> deleting;
		for (auto& id : args.value ("delete", json::array ()))
			deleting.insert (id.get<std::string> ());
		json kept = json::array ();
		for (const auto& [part, indices] : moving)
		{
			auto ctx = partCtx (s, part);
			auto tick = [&] (double sec) { return std::llround (tm.secondsToBeats (sec) * MidiFile::kWritePpq); };
			std::set<long long> words;
			for (auto* ev : Session::children (part))
				if (Lyric lyric; readLyric (ev, lyric))
					words.insert (tick (Session::start (ev, ctx.ctx)));
			if (words.empty ())
				continue;
			struct Start { long long from, to; size_t index; };
			std::vector<Start> starts;
			for (auto* n : notesOf (part))
			{
				if (deleting.count (idOf ("note_", n)))
					continue;
				double at = readNote (n, ctx).start;
				auto it = indices.find (n);
				if (it == indices.end ())
					starts.push_back ({tick (at), tick (at), changes.size ()});
				else
				{
					const auto& c = changes[it->second];
					double beat = tm.secondsToBeats (c.contains ("pos") ? tm.parsePosition (c["pos"]) : at);
					starts.push_back ({tick (at), std::llround ((beat + strictNumber (c.value ("move", json (0)), "move")) * MidiFile::kWritePpq), it->second});
				}
			}
			// Restoring one onset can expose another collision. Each pass
			// either fixes at least one moving event or terminates.
			for (;;)
			{
				std::map<long long, std::vector<size_t>> at;
				for (size_t i = 0; i < starts.size (); ++i)
					at[starts[i].to].push_back (i);
				bool reset = false;
				for (auto& [pos, group] : at)
				{
					if (group.size () < 2)
						continue;
					bool sung = false;
					for (auto i : group)
						sung |= words.count (starts[i].from) != 0;
					if (!sung)
						continue;
					for (auto i : group)
					{
						auto& x = starts[i];
						if (x.to == x.from)
							continue;
						if (!groove)
							throw std::runtime_error ("move would merge a sung onset with another note at the same MIDI tick; nothing was changed");
						auto& c = changes.at (x.index);
						kept.push_back (c.at ("id"));
						c.erase ("move");
						x.to = x.from;
						reset = true;
					}
				}
				if (!reset)
					break;
			}
		}
		if (groove)
		{
			json safe = json::array ();
			for (auto& c : changes)
				if (c.size () > 1)
					safe.push_back (c);
			changes = std::move (safe);
			if (args.value ("_dry_run", false) || changes.empty ())
				return json {{"changed", changes.size ()}, {"protected", kept}, {"replaced_ids", json::object ()}};
		}
		// Resolve every id and musical value before scheduling even the first deletion.
		OnceEach unique;
		for (auto& id : args.value ("delete", json::array ())) { unique (id, "note"); get (id); }
		std::vector<NoteData> planned;
		for (const auto& c : changes)
		{
			unique (c.at ("id"), "note");
			auto& r = get (c.at ("id"));
			auto d = readNote (r.note, partCtx (s, r.part));
			NoteData nd = d;
			if (c.contains ("pitch"))
				nd.pitch = parsePitch (c["pitch"]);
			if (c.contains ("transpose"))
				nd.pitch = nd.pitch + strictInt (c["transpose"], "transpose", -nd.pitch, 127 - nd.pitch);
			if (c.contains ("velocity"))
				nd.velocity = strictInt (c["velocity"], "velocity", 1, 127);
			double sb = tm.secondsToBeats (d.start), lenB = tm.secondsToBeats (d.end) - sb;
			if (c.contains ("pos"))
				sb = tm.secondsToBeats (tm.parsePosition (c["pos"]));
			if (c.contains ("move"))
				sb += strictNumber (c["move"], "move");
			if (c.contains ("length"))
				lenB = strictNumber (c["length"], "length");
			if (lenB <= 0)
				throw std::runtime_error ("note length must be > 0 beats");
			nd.start = tm.beatsToSeconds (sb);
			nd.end = tm.beatsToSeconds (sb + lenB);
			planned.push_back (nd);
		}
		size_t nextEdit = 0;
		Edit e (s);
		int changed = 0, deleted = 0;
		json newIds = json::object ();
		// A lyric is an event of its own at the note's start: it goes along when the note moves. Cubase drops the lyric
		// of a deleted note itself.
		struct Move { FUnknown* part; double from, to; };
		std::vector<Move> moves;
		std::set<FUnknown*> gone; // notes that leave their start
		for (auto& id : args.value ("delete", json::array ()))
		{
			auto& r = get (id);
			e.remove (s.context (r.part), r.note);
			++deleted;
		}
		for (auto& c : changes)
		{
			auto& r = get (c.value ("id", json ()));
			auto pctx = partCtx (s, r.part);
			auto d = readNote (r.note, pctx);
			const auto& nd = planned.at (nextEdit++);
			bool onlyVelocity = nd.pitch == d.pitch && std::fabs (nd.start - d.start) < 1e-9 && std::fabs (nd.end - d.end) < 1e-9;
			if (onlyVelocity)
			{
				if (nd.velocity != d.velocity)
					e.setVelocity (qiNoRef (r.note, CubaseHost::kMidiEventIID), pctx.ctx, nd.velocity);
			}
			else
			{
				// replace the note in the same undo step (pitch has no undoable setter in Cubase)
				FUnknown* me = makeNote (s, pctx, nd);
				e.remove (pctx.ctx, r.note);
				e.insert (pctx.ctx, me);
				if (std::fabs (nd.start - d.start) >= 1e-9)
				{
					moves.push_back ({r.part, d.start, nd.start});
					gone.insert (r.note);
				}
				copyNoteAttributes (e, r.part, r.note, me);
				newIds[c["id"].get<std::string> ()] = idOf ("note_", qiNoRef (me, CubaseHost::projectObject2));
			}
			++changed;
		}
		std::set<FUnknown*> scanned;
		for (auto& m : moves)
		{
			if (!scanned.insert (m.part).second)
				continue;
			auto pctx = partCtx (s, m.part);
			for (auto ev : Session::children (m.part))
			{
				Lyric l;
				if (!readLyric (ev, l))
					continue;
				const double at = Session::start (ev, pctx.ctx);
				auto mv = std::find_if (moves.begin (), moves.end (), [&] (const Move& x) { return x.part == m.part && std::fabs (x.from - at) < kPositionSlackS; });
				if (mv == moves.end ())
					continue;
				bool stays = false; // another note of a chord keeps it
				for (auto n : notesOf (m.part))
					stays = stays || (!gone.count (n) && std::fabs (readNote (n, pctx).start - at) < kPositionSlackS);
				if (stays)
					continue;
				e.remove (pctx.ctx, ev);
				e.insert (pctx.ctx, makeLyric (s, pctx, mv->to, l));
			}
		}
		e.commit ("MCP: Noten bearbeiten");
		json result = {{"changed", changed}, {"deleted", deleted}, {"replaced_ids", newIds}};
		if (groove)
			result["protected"] = kept;
		return result;
	});
}

//------------------------------------------------------------------------
// Group channels: created the way Cubase's own folder-group service does it
//------------------------------------------------------------------------
namespace {

/** Most derived object of a Steinberg interface pointer (RTTI offset-to-top). */
void* objectTop (FUnknown* iface)
{
#ifdef _WIN32
	return topOf (iface);
#else
	void** vptr = *(void***)iface;
	int64_t offsetToTop = 0;
	if (!Introspect::readSafe (vptr - 2, &offsetToTop, sizeof (offsetToTop)))
		throw std::runtime_error ("internal: unreadable vtable");
	return (char*)iface + offsetToTop;
#endif
}

bool isGroupTrack (const Node& n)
{
	return n.kind == Kind::Track && n.type == "group";
}

/** Create a group channel track in folder (MFolderTrack, most derived) as one undo step.
 *  Mirrors FolderGroup::Services::createTrack's caller: new MMacroCommand, createTrack(group,
 *  folder, default configuration, macro), register the macro with the project's command manager.
 *  The configuration comes from the folder: output = the folder's group channel or the default
 *  output, channel format of that output. Returns the new MTrackEvent (most derived) or nullptr. */
void* createGroupIn (void* folderTop, const std::function<void (void* track)>& beforeRegister)
{
	using MacroCtor = void* (*) (void*);
	using CreateTrack = void* (*) (uint64_t, void*, void*, void*);
	using ProjectOf = void* (*) (void*);
	using ResString = void* (*) (void*);
	using Register = uint64_t (*) (void*, void*, void*);
	auto ctor = (MacroCtor)Abi::function ("MMacroCommand::MMacroCommand");
	auto create = (CreateTrack)Abi::function ("FolderGroup::Services::createTrack");
	auto projectOf = (ProjectOf)Abi::function ("projectOf(MTrackEvent)");
	auto resString = (ResString)Abi::function ("ResourceString::get");
	auto reg = (Register)Abi::function ("CommandManager::registerExecuted");

	// everything that can fail is looked up before Cubase runs anything: once the macro ran, its undo step must be
	// registered whatever happens after
	void* undoName = resString (Abi::dataRef ("AddTrack undo name"));
	void* macro = allocateHost (Abi::field ("MMacroCommand::size"));
	ctor (macro);
	void* track = create (1, folderTop, nullptr, macro); // performs the macro's commands
	std::exception_ptr failed;
	if (track)
		try
		{
			beforeRegister (track);
		}
		catch (...)
		{
			failed = std::current_exception ();
		}
	void* project = projectOf (folderTop);
	reg (macro, undoName, project); // registers the executed macro as one undo step
	++gUndoSteps;
	((FUnknown*)macro)->release ();
	if (failed)
		std::rethrow_exception (failed);
	return track;
}

/** Create an FX channel the way MixConsole does for a plug-in dropped on empty space: the GAction
 *  "AddTrack" / "FX Channel" with "CreatedByDropOperation" (no Add Track dialog), interpreted by the
 *  active project window. Cubase builds the channel (default configuration, its FX folder) and registers
 *  one undo step. Returns the new track's project object, found by comparing the track lists. */
FUnknown* createFxChannel ()
{
	using Ctor = void* (*) (void*, const char*, const char*);
	using SetInt = void (*) (void*, const char*, int64_t);
	using Interpret = int64_t (*) (void*, int64_t);
	auto ctor = (Ctor)Abi::function ("GAction::GAction");
	auto setInt = (SetInt)Abi::function ("GAction::setInt");
	auto interpret = (Interpret)Abi::function ("GAction::interpret");
	size_t size = Abi::field ("GAction::size");

	std::set<FUnknown*> before;
	{
		Session s;
		for (auto t : s.tracks ())
			before.insert (t->po);
	}
	void* action = allocateHost (size);
	ctor (action, "AddTrack", "FX Channel");
	setInt (action, "CreatedByDropOperation", 1);
	setInt (action, "NoAutoSelect", 1);
	interpret (action, 1);
	((FUnknown*)action)->release ();

	Session s;
	for (auto t : s.tracks ())
		if (!before.count (t->po) && t->type == "fx")
		{
			++gUndoSteps; // Cubase's own action is one undo step (the channel, and its "FX" folder when it makes one)
			return t->po;
		}
	return nullptr;
}

} // namespace

json addTrack (const json& args)
{
	return run ([&] {
		Session s;
		std::string type = args.value ("type", "midi");
		if (Edition::trackLimit (Edition::limits (editionNow ()), type) >= 0)
		{ // the edition's own limit, before Cubase is asked (which may answer with a dialog)
			int count = 0;
			for (auto t : s.tracks ())
				count += t->kind == Kind::Track && t->type == type;
			if (std::string why = Edition::trackLimitRefusal (editionNow (), type, count); !why.empty ())
				throw std::runtime_error (why);
		}
		if (type == "fx")
		{
			FUnknown* po = createFxChannel ();
			if (!po)
				throw std::runtime_error ("Cubase did not create the FX channel (is a project window open?)");
			int steps = 1;
			std::string name = args.value ("name", "");
			if (!name.empty ())
			{
				Session s2;
				Edit e (s2);
				e.setName (po, s2.context (nullptr), name);
				e.commit ("MCP: Spur umbenennen");
				++steps;
			}
			Session s3;
			json out = {{"id", idOf ("trk_", po)}, {"type", type}, {"name", Session::name (po)}, {"undo_steps", steps}};
			for (auto t : s3.tracks ())
				if (t->po == po && t->parent && t->parent->po != s3.rootPO)
					out["folder"] = Session::name (t->parent->po);
			return out;
		}
		if (type == "group")
		{
			// createTrack("group") + insert gives a channel the audio engine never processes:
			// use Cubase's own creation path, inside the folder that already holds group channels.
			Node* folder = nullptr;
			for (auto& k : s.root.kids)
				if (k.kind == Kind::Folder)
					for (auto& c : k.children ())
						if (!folder && isGroupTrack (c))
							folder = &k;
			int steps = 1;
			FUnknown* folderPo = folder ? folder->po : nullptr;
			FUnknown* rctx = s.context (nullptr);
			if (!folderPo)
			{
				// no group channel yet: a new folder "Gruppen" holds it (and later ones)
				FUnknown* f = vcall<FUnknown*> (s.project, Slot::CreateTrack, "folder");
				if (!f)
					throw std::runtime_error ("Cubase could not create a folder track");
				folderPo = qiNoRef (f, CubaseHost::projectObject2);
				auto u = utf16 ("Gruppen");
				vcall<int32> (folderPo, Slot::SetName, rctx, u.c_str (), (FUnknown*)nullptr);
				Edit e (s);
				e.insert (rctx, f);
				e.commit ("MCP: Spur anlegen");
				++steps;
			}
			std::string name = args.value ("name", "");
			FUnknown* po = nullptr;
			void* trackTop = createGroupIn (objectTop (folderPo), [&] (void* top) {
				po = (FUnknown*)Introspect::subobject (top, "Steinberg::IProjectObject2");
				if (po && !name.empty ()) // named before the undo step is registered: part of it
				{
					auto u = utf16 (name);
					vcall<int32> (po, Slot::SetName, rctx, u.c_str (), (FUnknown*)nullptr);
				}
			});
			if (!trackTop || !po)
				throw std::runtime_error ("Cubase did not create the group channel");
			json out = {{"id", idOf ("trk_", po)}, {"type", type}, {"name", Session::name (po)},
			            {"folder", Session::name (folderPo)}, {"undo_steps", steps}};
			if (!folder)
				out["created_folder_id"] = idOf ("trk_", folderPo);
			return out;
		}
		static const std::map<std::string, const char*> cls = {
		    {"midi", "midi"}, {"audio", "audio"}, {"folder", "folder"}, {"instrument", "instrument"}, {"group", "group"}};
		if (!cls.count (type))
			throw std::runtime_error ("type must be one of midi, audio, instrument, folder, group, fx");
		FUnknown* trk = vcall<FUnknown*> (s.project, Slot::CreateTrack, cls.at (type));
		if (!trk)
			throw std::runtime_error ("Cubase could not create a '" + type + "' track");
		auto po = qiNoRef (trk, CubaseHost::projectObject2);
		auto rctx = s.context (nullptr);
		std::string name = args.value ("name", "");
		if (!name.empty ())
		{
			auto u = utf16 (name);
			vcall<int32> (po, Slot::SetName, rctx, u.c_str (), (FUnknown*)nullptr);
		}
		Edit e (s);
		e.insert (rctx, trk);
		e.commit ("MCP: Spur anlegen");
		return json {{"id", idOf ("trk_", po)}, {"type", type}, {"name", Session::name (po)}};
	});
}

/** Make one of a track's Track Versions the active one (issue #50): what Cubase's "Switch to Version" does for each
 *  selected track (MSwitchToVariation), for this track only: the activate command in a macro, run and registered as
 *  one undo step named "Switch to Version". 'want' is a 1-based index or a version name. Checked by a fresh read. */
json switchTrackVersion (void* track, const json& want)
{
	json versions = trackVersions (track);
	if (versions.empty ())
		throw std::runtime_error ("the track has no Track Versions of its own (create them in Cubase: Track Versions > New Version); "
		                          "project_overview lists a track's versions");
	int index = -1;
	if (want.is_number_integer ())
		index = want.get<int> ();
	else if (want.is_string ())
		for (auto& v : versions)
			if (v["name"] == want)
			{
				if (index > 0)
					throw std::runtime_error ("two versions are named '" + want.get<std::string> () + "': give the index");
				index = v["index"];
			}
	if (index < 1 || index > (int)versions.size ())
		throw std::runtime_error ("version: 1.." + std::to_string (versions.size ()) + " or a version's name (" + versions.dump () + ")");
	json out = {{"version", versions[index - 1]}};
	if (versions[index - 1]["active"] == true)
	{
		out["changed"] = false;
		return out;
	}
	using MacroCtor = void* (*) (void*);
	using CmdCtor = void (*) (void*, void*, int64_t);
	using Add = bool (*) (void*, void*);
	using ProjectOf = void* (*) (void*);
	using ResString = void* (*) (void*);
	using Register = uint64_t (*) (void*, void*, void*);
	auto macroCtor = (MacroCtor)Abi::function ("MMacroCommand::MMacroCommand");
	auto cmdCtor = (CmdCtor)Abi::function ("TrackVersions::activateCommand");
	auto add = (Add)Abi::function ("MMacroCommand::add");
	auto projectOf = (ProjectOf)Abi::function ("projectOf(MTrackEvent)");
	auto resString = (ResString)Abi::function ("ResourceString::get");
	auto reg = (Register)Abi::function ("CommandManager::registerExecuted");
	void* undoName = resString (Abi::dataRef ("Switch to Version undo name"));
	const size_t cmdSize = Abi::field ("TrackVersions::activateSize");
	void* project = projectOf (track);
	if (!project)
		throw std::runtime_error ("internal: the track's project was not found");
	void* macro = allocateHost (Abi::field ("MMacroCommand::size"));
	macroCtor (macro);
	void* cmd = allocateHost (cmdSize);
	cmdCtor (cmd, track, index - 1);
	add (macro, cmd); // the macro owns the command now
	reg (macro, undoName, project); // runs the macro: one undo step, "Switch to Version"
	++gUndoSteps;
	((FUnknown*)macro)->release ();
	json now = trackVersions (track);
	if (now.size () != versions.size () || now[index - 1]["active"] != true)
		throw std::runtime_error ("Cubase did not switch to version " + std::to_string (index) + " (now: " + now.dump () + ")");
	out["changed"] = true;
	out["versions"] = now;
	return out;
}

// Called inside the guarded dispatch callback for Disable/Enable Track.
static std::set<std::string> trackSet (const json& tracks)
{
	std::set<std::string> ids;
	for (const auto& t : tracks) ids.insert (t.at ("id").get<std::string> ());
	return ids;
}

static void selectOnly (Session& s, const std::set<std::string>& wanted)
{
	auto ctx = s.context (nullptr);
	for (auto* t : s.tracks ())
	{
		bool select = wanted.count (idOf ("trk_", t->po)) != 0;
		if (bool (vcall<int32> (t->po, Slot::IsSelected) & 1) != select &&
		    vcall<int32> (t->po, Slot::SetSelected, ctx, int32 (select)) != kResultOk)
			throw std::runtime_error ("track selection failed");
	}
	if (trackSet (selectedTrackRows (s)) != wanted)
		throw std::runtime_error ("Cubase selection differs from the requested IDs");
}

json selectTrackIds (const json& refs, const std::string& project)
{
	return run ([&] {
		Session s;
		if (idOf ("prj_", s.project) != project) throw std::runtime_error ("active project changed");
		std::set<std::string> ids;
		for (auto& ref : refs) ids.insert (idOf ("trk_", s.track (ref).po));
		auto before = trackSet (selectedTrackRows (s));
		try { selectOnly (s, ids); }
		catch (...) { selectOnly (s, before); throw; }
		return json (before);
	});
}

static bool activeTrack (Node& t)
{
	if (t.type != "audio" && t.type != "midi" && t.type != "instrument")
		throw std::runtime_error ("unsupported activation target");
	auto disabled = (bool (*) (void*))Abi::function ("MTrackEvent::isDisabled");
	return !disabled (topOf (t.po));
}

void verifyActivationTargets (const json& request)
{
	Session s;
	if (idOf ("prj_", s.project) != request.at ("project_id"))
		throw std::runtime_error ("active project changed");
	std::set<std::string> ids;
	for (auto& id : request.at ("tracks"))
	{
		auto& t = s.track (id);
		if (activeTrack (t) == request.at ("active").get<bool> ())
			throw std::runtime_error ("activation changed during dispatch");
		ids.insert (idOf ("trk_", t.po));
	}
	if (trackSet (selectedTrackRows (s)) != ids)
		throw std::runtime_error ("track selection changed during dispatch");
}

// The organizer uses the direct parent and local order. Names are display labels only.
static json layoutRows (Session& s)
{
	using Disabled = bool (*) (void*);
	Disabled disabled = nullptr;
	try { disabled = (Disabled)Abi::function ("MTrackEvent::isDisabled"); }
	catch (const std::exception&) {}
	json rows = json::array ();
	std::map<Node*, int> order;
	auto ctx = s.context (nullptr);
	for (auto* t : s.tracks ())
	{
		auto* parent = t->parent;
		json row = {{"id", idOf ("trk_", t->po)}, {"name", Session::name (t->po)},
		            {"type", trackType (*t)}, {"index", rows.size () + 1},
		            {"parent_id", parent == &s.root ? json (nullptr) : json (idOf ("trk_", parent->po))},
		            {"position", ++order[parent]}, {"color", nullptr}, {"active", nullptr}};
		if (parent != &s.root) row["folder"] = Session::name (parent->po);
		uint32 color = 0;
		try
		{
			if (vcall<int32> (t->po, Slot::Color, ctx, &color) == kResultOk)
				row["color"] = color;
		}
		catch (const std::exception&) {}
		if (t->kind == Kind::Folder)
		{
			row["group_channel"] = nullptr;
			try
			{
				if (auto* track = Introspect::subobject (t->po, "Steinberg::ITrack"))
					row["group_channel"] = vcall<void*> (track, MixSlot::Channel) != nullptr;
			}
			catch (const std::exception&) {}
		}
		if (disabled && (t->type == "audio" || t->type == "midi" || t->type == "instrument"))
			row["active"] = !disabled (topOf (t->po));
		rows.push_back (std::move (row));
	}
	return rows;
}

json trackLayout ()
{
	return run ([] {
		Session s (Session::Tree::Tracks);
		return json {{"project_id", idOf ("prj_", s.project)}, {"tracks", layoutRows (s)}};
	});
}

static json editLayout (Session& s, const json& args)
{
	auto out = Layout::plan (idOf ("prj_", s.project), layoutRows (s), args);
	auto& steps = out.at ("steps");
	out["applied"] = false;
	if (!args.contains ("revision") || steps.empty ()) return out;

	std::map<std::string, Node*> tracks;
	for (auto* t : s.tracks ()) tracks.emplace (idOf ("trk_", t->po), t);
	std::map<std::pair<std::string, int>, Node*> moves;
	Edit e (s);
	auto ctx = s.context (nullptr);
	for (auto& step : steps)
	{
		const auto& after = step.at ("after");
		auto* t = tracks.at (after.at ("id").get<std::string> ());
		if (after.contains ("name"))
			e.setName (t->po, ctx, after.at ("name").get<std::string> ());
		if (after.contains ("color"))
		{
			e.check (vcall<int32> (t->po, Slot::SetColor, ctx, after.at ("color").get<uint32> (), e.e), "color");
			++e.changes;
		}
		if (after.contains ("position"))
		{
			e.remove (t->parent == &s.root ? ctx : s.context (t->parent->po), t->po);
			moves.emplace (std::make_pair (Layout::parent (after), after.at ("position").get<int> ()), t);
		}
	}
	// Remove movers first, then insert in final sibling order. The entire edit
	// uses one Cubase transaction, even when two tracks exchange positions.
	for (auto& [dest, t] : moves)
	{
		auto* parent = dest.first.empty () ? &s.root : tracks.at (dest.first);
		e.insertTrackAt (topOf (t->po), parent->po, dest.second - 1);
	}
	e.commit ("MCP: Track layout");
	out["applied"] = true;
	Session fresh;
	auto rows = layoutRows (fresh);
	out["verified"] = true;
	json reverse = json::array ();
	for (auto& step : steps)
	{
		auto& after = step.at ("after");
		auto it = std::find_if (rows.begin (), rows.end (), [&] (const json& r) { return r.at ("id") == after.at ("id"); });
		bool matches = it != rows.end ();
		if (matches)
		{
			step["actual"] = *it;
			for (auto& [key, val] : after.items ())
				if (it->at (key) != val) matches = false;
		}
		step["verified"] = matches;
		if (!matches) out["verified"] = false;
		else reverse.push_back (step.at ("before"));
	}
	if (out.at ("verified") == true)
		out["restore_layout"] = {{"layout", reverse}, {"project_id", out.at ("project_id")},
		                         {"revision", Layout::revision (out.at ("project_id").get<std::string> (), rows, reverse)}};
	return out;
}

json updateTrack (const json& args)
{
	return run ([&] {
		Session s;
		if (args.contains ("layout")) return editLayout (s, args);
		Node& t = s.track (args.value ("track", json ()));
		std::string before = Session::name (t.po);
		json switched;
		if (args.contains ("version"))
		{
			if (t.kind != Kind::Track)
				throw std::runtime_error ("only tracks with events have Track Versions");
			switched = switchTrackVersion (topOf (t.po), args["version"]);
			if (!args.contains ("name") && !args.contains ("folder") && !args.value ("delete", false))
			{
				switched["id"] = idOf ("trk_", t.po);
				switched["name"] = before;
				return switched;
			}
		}
		Edit e (s);
		if (args.value ("delete", false))
		{
			if (args.value ("_empty_folder", false) && (t.kind != Kind::Folder || !t.children ().empty ()))
				throw std::runtime_error ("the created folder is no longer empty");
			FUnknown* pctx = (t.parent && t.parent != &s.root) ? s.context (t.parent->po) : s.context (nullptr);
			e.remove (pctx, t.po);
			e.commit ("MCP: Spur löschen");
			return json {{"deleted", before}};
		}
		if (args.contains ("name"))
			e.setName (t.po, s.context (nullptr), args["name"].get<std::string> ());
		json out = {{"id", idOf ("trk_", t.po)}, {"was", before}};
		if (args.contains ("folder"))
		{
			// a move is a remove and an insert of the same track object in one edit (one undo step): the
			// track keeps its parts and its channel (settings, inserts, routing)
			if (t.type == "output" || t.type == "input")
				throw std::runtime_error ("input and output buses stay in their folder");
			Node* dest = nullptr;
			if (!args["folder"].is_null ())
			{
				dest = &s.track (args["folder"]);
				if (dest->kind != Kind::Folder)
					throw std::runtime_error ("'" + Session::name (dest->po) + "' is not a folder track");
				for (Node* p = dest; p; p = p->parent)
					if (p == &t)
						throw std::runtime_error ("a folder cannot go into itself");
			}
			Node* from = (t.parent && t.parent != &s.root) ? t.parent : nullptr;
			if (from != dest)
			{
				e.remove (from ? s.context (from->po) : s.context (nullptr), t.po);
				e.insert (dest ? s.context (dest->po) : s.context (nullptr), t.po);
			}
			out["folder"] = dest ? json (Session::name (dest->po)) : json (nullptr);
		}
		e.commit ("MCP: Spur ändern");
		out["name"] = Session::name (t.po);
		if (!switched.is_null ())
			out["version"] = switched["version"], out["version_changed"] = switched["changed"];
		return out;
	});
}

json duplicateTrack (const json& args)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		const std::string was = Session::name (t.po);
		if (t.kind != Kind::Track || (t.type != "audio" && t.type != "midi" && t.type != "instrument"))
			throw std::runtime_error ("'" + was + "' is a " + (t.kind == Kind::Folder ? std::string ("folder") : t.type) +
			                          " track: only audio, MIDI and instrument tracks can be duplicated. Nothing was changed");
		std::set<std::string> names;
		int count = 0;
		for (auto k : s.tracks ())
		{
			names.insert (Session::name (k->po));
			count += k->kind == Kind::Track && k->type == t.type;
		}
		if (std::string why = Edition::trackLimitRefusal (editionNow (), t.type, count); Edition::trackLimit (Edition::limits (editionNow ()), t.type) >= 0 && !why.empty ())
			throw std::runtime_error (why);
		std::string name = args.value ("name", std::string ());
		for (int n = 1; name.empty (); ++n) // as Cubase names them, but no two alike
			if (std::string x = was + (n == 1 ? " (D)" : " (D" + std::to_string (n) + ")"); !names.count (x))
				name = x;

		void* top = topOf (t.po);
		void* copy = vcall<void*> (top, NodeSlot::CloneTrack, (int32)0);
		if (!copy || Introspect::className (copy) != Introspect::className (top))
			throw std::runtime_error ("Cubase did not copy the track. Nothing was changed");
		auto po = (FUnknown*)Introspect::subobject (copy, "Steinberg::IProjectObject2");
		if (!po)
			throw std::runtime_error ("internal: the copied track was not recognized");
		auto u = utf16 (name);
		vcall<int32> (po, Slot::SetName, s.context (nullptr), u.c_str (), (FUnknown*)nullptr);
		Node* parent = t.parent ? t.parent : &s.root;
		auto siblings = Session::children (parent->po);
		const auto at = std::find (siblings.begin (), siblings.end (), t.po) - siblings.begin ();
		{
			Edit e (s);
			e.insertTrackAt (copy, parent->po, at < (ptrdiff_t)siblings.size () ? (int32)at + 1 : -1);
			e.commit ("MCP: Spur duplizieren");
		}
		int steps = 1;
		Session s2;
		Node* made = nullptr;
		for (auto k : s2.tracks ())
			if (k->po == po)
				made = k;
		if (!made)
			throw std::runtime_error ("Cubase did not insert the copied track");
		if (made->children ().size () != t.children ().size ())
			throw std::runtime_error ("the copy has " + std::to_string (made->children ().size ()) + " parts instead of " + std::to_string (t.children ().size ()) + " (undo to restore)");
		if (!args.value ("parts", true) && !made->children ().empty ())
		{
			Edit e (s2);
			for (auto& k : made->children ())
				e.remove (s2.context (po), k.po);
			e.commit ("MCP: Spur duplizieren (ohne Parts)");
			++steps;
			Session s3;
			for (auto k : s3.tracks ())
				if (k->po == po && !k->children ().empty ())
					throw std::runtime_error ("Cubase did not remove the parts of the copy (undo to restore)");
		}
		json parts = json::array ();
		if (steps == 1)
			for (auto& k : made->children ())
				parts.push_back (idOf ("prt_", k.po));
		json out = {{"id", idOf ("trk_", po)}, {"name", Session::name (po)}, {"type", t.type}, {"source", idOf ("trk_", t.po)}, {"parts", parts}, {"undo_steps", steps}};
		int index = 0;
		for (auto k : s2.tracks ())
			if (++index; k->po == po)
				out["index"] = index;
		return out;
	});
}

json editTime (const json& args, const TimeMap& tm)
{
	std::vector<Probe> probes;
	json r = run ([&] {
		Session s;
		probes = takeProbes (s);
		std::string action = args.value ("action", "");
		double from = tm.parsePosition (args.value ("from", json ()));
		double to = tm.parsePosition (args.value ("to", json ()));
		if (to <= from)
			throw std::runtime_error ("'to' must be after 'from'");
		Edit e (s);
		if (action == "insert")
			e.insertTime (from, to), e.commit ("MCP: Zeit einfügen");
		else if (action == "delete")
			e.deleteTime (from, to, true), e.commit ("MCP: Zeit löschen");
		else if (action == "clear")
			e.deleteTime (from, to, false), e.commit ("MCP: Bereich leeren");
		else
			throw std::runtime_error ("action must be insert, delete or clear");
		return json {{"action", action}, {"from", tm.format (from)}, {"to", tm.format (to)}};
	});
	settle (probes, r);
	return r;
}

//------------------------------------------------------------------------
// Arrangement: parts and audio events as a whole
//------------------------------------------------------------------------
json moveEvents (const json& moves, const TimeMap& tm)
{
	std::vector<Probe> probes;
	json r = run ([&] {
		Session s;
		probes = takeProbes (s);
		struct M { Node* p; Node* t; double to, len, lenB; };
		std::vector<M> ms;
		for (auto& m : moves)
		{
			Node* t = nullptr;
			std::string id = m.value ("id", "");
			Node* p = findPart (s, id, &t);
			if (!p)
				throw std::runtime_error ("no part or audio event '" + id + "' (see project_overview)");
			auto ctx = s.context (t->po);
			double a0 = Session::start (p->po, ctx), b0 = Session::end (p->po, ctx);
			ms.push_back ({p, t, tm.parsePosition (m.value ("to", json ())), b0 - a0, tm.secondsToBeats (b0) - tm.secondsToBeats (a0)});
		}
		Edit e (s);
		for (auto& m : ms)
			e.setStart (m.p->po, s.context (m.t->po), m.to);
		e.commit ("MCP: Verschieben");
		json out = json::array ();
		for (auto& m : ms)
		{
			auto ctx = s.context (m.t->po);
			double a = Session::start (m.p->po, ctx), b = Session::end (m.p->po, ctx);
			// a part in musical time keeps its length in beats (into another tempo its seconds change), one in
			// linear time its seconds: either is moved as a whole
			bool whole = std::fabs ((b - a) - m.len) <= 1e-6 || std::fabs ((tm.secondsToBeats (b) - tm.secondsToBeats (a)) - m.lenB) <= 1e-6;
			if (std::fabs (a - m.to) > 1e-6 || !whole)
				throw std::runtime_error ("Cubase did not move '" + idOf ("prt_", m.p->po) + "' as a whole (undo to restore)");
			out.push_back ({{"id", idOf ("prt_", m.p->po)}, {"start", tm.format (a)}, {"end", tm.format (b)}});
		}
		return json {{"moved", out}, {"undo_steps", 1}};
	});
	settle (probes, r);
	return r;
}

json deleteEvents (const json& ids)
{
	return run ([&] {
		Session s;
		Edit e (s);
		json out = json::array ();
		OnceEach once;
		for (auto& id : ids)
		{
			once (id, "part");
			Node* t = nullptr;
			Node* p = findPart (s, id.get<std::string> (), &t);
			if (!p)
				throw std::runtime_error ("no part or audio event '" + id.get<std::string> () + "' (see project_overview)");
			e.remove (s.context (t->po), p->po);
			out.push_back (id);
		}
		e.commit ("MCP: Löschen");
		return json {{"deleted", out}, {"undo_steps", 1}};
	});
}

//------------------------------------------------------------------------
// Controller events (CC, pitch bend, aftertouch, poly pressure, program change)
//------------------------------------------------------------------------
namespace {

struct CtlData
{
	Ev type = Ev::CC;
	int controller = 0; // CC number, or pitch for poly pressure
	int value = 0;      // CC 0..127, pitch bend -8192..8191, aftertouch/poly 0..127, program 0..127
	int channel = 0;
	double start = 0;   // seconds
};

const char* evName (Ev t)
{
	switch (t)
	{
		case Ev::CC: return "cc";
		case Ev::PitchBend: return "pitchbend";
		case Ev::Aftertouch: return "aftertouch";
		case Ev::PolyPressure: return "poly_pressure";
		case Ev::Program: return "program";
		default: return "other";
	}
}

Ev evFromName (const std::string& n)
{
	if (n == "cc") return Ev::CC;
	if (n == "pitchbend") return Ev::PitchBend;
	if (n == "aftertouch") return Ev::Aftertouch;
	if (n == "poly_pressure") return Ev::PolyPressure;
	if (n == "program") return Ev::Program;
	throw std::runtime_error ("controller type must be cc, pitchbend, aftertouch, poly_pressure or program");
}

bool isController (Ev t) { return t == Ev::CC || t == Ev::PitchBend || t == Ev::Aftertouch || t == Ev::PolyPressure || t == Ev::Program; }

// IMidiEvent data bytes: slot 6/7 = data1, slot 8/9 = data2 (verified per type via the ICurvePoint value)
CtlData readCtl (FUnknown* po, const PartCtx& ctx)
{
	CtlData d;
	d.type = evType (po);
	auto me = qiNoRef (po, CubaseHost::kMidiEventIID);
	if (!me)
		throw std::runtime_error ("internal: event without MIDI event interface");
	int d1 = vcall<uint16> (me, Slot::Pitch, ctx.ctx) & 0x7F;
	int d2 = vcall<int32> (me, Slot::Velocity, ctx.ctx) & 0x7F;
	d.channel = vcall<uint8> (me, Slot::Channel, ctx.ctx) & 0x0F;
	switch (d.type)
	{
		case Ev::CC: d.controller = d1, d.value = d2; break;
		case Ev::PitchBend: d.value = ((d2 << 7) | d1) - 8192; break;
		case Ev::Aftertouch: d.value = d2; break;
		case Ev::PolyPressure: d.controller = d1, d.value = d2; break;
		case Ev::Program: d.value = d1; break;
		default: break;
	}
	d.start = Session::start (po, ctx.ctx);
	return d;
}

FUnknown* makeCtl (Session& s, const PartCtx& partCtx, const CtlData& d)
{
	const TUID* cid = nullptr;
	int d1 = 0, d2 = 0;
	switch (d.type)
	{
		case Ev::CC: cid = &CubaseHost::kMidiControllerCID, d1 = d.controller, d2 = std::clamp (d.value, 0, 127); break;
		case Ev::PitchBend:
		{
			int v = std::clamp (d.value, -8192, 8191) + 8192;
			cid = &CubaseHost::kMidiPitchBendCID, d1 = v & 0x7F, d2 = v >> 7;
			break;
		}
		case Ev::Aftertouch: cid = &CubaseHost::kMidiAfterTouchCID, d2 = std::clamp (d.value, 0, 127); break;
		case Ev::PolyPressure: cid = &CubaseHost::kMidiPolyPressureCID, d1 = d.controller, d2 = std::clamp (d.value, 0, 127); break;
		case Ev::Program: cid = &CubaseHost::kMidiProgramCID, d1 = std::clamp (d.value, 0, 127); break;
		default: throw std::runtime_error ("internal: not a controller type");
	}
	FUnknown* me = s.make (*cid);
	vcall<int32> (me, Slot::SetPitch, partCtx.ctx, (int32)d1, (FUnknown*)nullptr);
	vcall<int32> (me, Slot::SetVelocity, partCtx.ctx, (int32)d2, (FUnknown*)nullptr);
	if (d.channel)
		vcall<int32> (me, Slot::SetChannel, partCtx.ctx, (int32)d.channel, (FUnknown*)nullptr);
	auto po = qiNoRef (me, CubaseHost::projectObject2);
	vcall<int32> (po, Slot::SetStart, partCtx.ctx, d.start, (FUnknown*)nullptr);
	vcall<int32> (po, Slot::SetEnd, partCtx.ctx, d.start, (FUnknown*)nullptr);
	return me;
}

/** controller number for CC: number or common name */
int ccNumber (const json& v)
{
	if (v.is_number ())
		return std::clamp (v.get<int> (), 0, 127);
	static const std::map<std::string, int> names = {
	    {"modulation", 1}, {"mod", 1}, {"breath", 2}, {"foot", 4}, {"portamento_time", 5}, {"volume", 7}, {"balance", 8},
	    {"pan", 10}, {"expression", 11}, {"sustain", 64}, {"portamento", 65}, {"sostenuto", 66}, {"soft", 67},
	    {"resonance", 71}, {"release", 72}, {"attack", 73}, {"cutoff", 74}, {"brightness", 74}};
	std::string n = v.is_string () ? v.get<std::string> () : "";
	for (auto& c : n)
		c = (char)tolower ((unsigned char)c);
	auto it = names.find (n);
	if (it == names.end ())
		throw std::runtime_error ("unknown controller '" + n + "' (give a number 0-127 or modulation, volume, pan, expression, sustain, cutoff, ...)");
	return it->second;
}

bool ctlMatches (const CtlData& d, Ev type, int controller)
{
	return d.type == type && ((type != Ev::CC && type != Ev::PolyPressure) || controller < 0 || d.controller == controller);
}

} // namespace

json getControllers (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e18;
		double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
		double anchor = args.contains ("from") ? tm.secondsToBeats (from) : 0.0;
		int controller = args.contains ("controller") ? ccNumber (args["controller"]) : -1;
		bool filterType = args.contains ("type") || controller >= 0; // a controller alone means that CC
		Ev type = args.contains ("type") ? evFromName (args["type"].get<std::string> ()) : filterType ? Ev::CC : Ev::Other;
		std::vector<std::pair<CtlData, json>> rows;
		std::map<std::string, int> lanes;
		for (auto p : midiParts (t))
		{
			auto pctx = partCtx (s, p->po);
			for (auto c : Session::children (p->po))
			{
				if (!isController (evType (c)))
					continue;
				auto d = readCtl (c, pctx);
				if (d.start < from || d.start >= to)
					continue;
				if (filterType && !ctlMatches (d, type, controller))
					continue;
				json j = {{"id", idOf ("ctl_", c)},
				          {"type", evName (d.type)},
				          {"pos", tm.format (d.start)},
				          {"start", std::round ((tm.secondsToBeats (d.start) - anchor) * 1000.0) / 1000.0},
				          {"value", d.value},
				          {"channel", d.channel + 1}};
				std::string lane = evName (d.type);
				if (d.type == Ev::CC || d.type == Ev::PolyPressure)
				{
					j["controller"] = d.controller;
					lane += " " + std::to_string (d.controller);
				}
				lanes[lane]++;
				rows.push_back ({d, j});
			}
		}
		std::sort (rows.begin (), rows.end (), [] (auto& a, auto& b) { return a.first.start < b.first.start; });
		json events = json::array ();
		for (auto& r : rows)
			events.push_back (r.second);
		return json {{"track", Session::name (t.po)},
		             {"anchor", args.contains ("from") ? tm.format (from) : "1.1.1.0"},
		             {"lanes", lanes},
		             {"count", events.size ()},
		             {"events", events}};
	});
}

json writeControllers (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		requireMidiTrack (t);
		double startS = tm.parsePosition (args.value ("start", json (1)));
		double startB = tm.secondsToBeats (startS);
		std::string mode = args.value ("mode", "add");
		if (mode != "add" && mode != "replace")
			throw std::runtime_error ("mode must be 'add' or 'replace'");

		std::vector<CtlData> out;
		std::vector<std::pair<Ev, int>> lanes; // what replace clears
		auto lane = [&] (Ev type, int ctl) {
			for (auto& l : lanes)
				if (l.first == type && l.second == ctl)
					return;
			lanes.push_back ({type, ctl});
		};
		auto parseOne = [&] (const json& e, CtlData& d) {
			d.type = evFromName (e.value ("type", "cc"));
			if (d.type == Ev::CC)
				d.controller = ccNumber (e.value ("controller", json ()));
			else if (d.type == Ev::PolyPressure)
				d.controller = parsePitch (e.value ("pitch", json ()));
			d.channel = strictInt (e.value ("channel", json (1)), "channel", 1, 16) - 1;
		};
		double maxB = startB;
		for (auto& e : args.value ("events", json::array ()))
		{
			CtlData d;
			parseOne (e, d);
			d.value = strictInt (e.value ("value", json ()), "value", -8192, 16383);
			double b = e.contains ("pos") ? tm.secondsToBeats (tm.parsePosition (e["pos"])) : startB + strictNumber (e.value ("start", json (0)), "start");
			d.start = tm.beatsToSeconds (b);
			maxB = std::max (maxB, b);
			lane (d.type, d.controller);
			out.push_back (d);
		}
		for (auto& r : args.value ("ramps", json::array ()))
		{
			CtlData proto;
			parseOne (r, proto);
			double b0 = r.contains ("pos") ? tm.secondsToBeats (tm.parsePosition (r["pos"])) : startB + strictNumber (r.value ("start", json (0)), "start");
			double len = strictNumber (r.value ("length", json (4)), "length");
			double step = strictNumber (r.value ("resolution", json (0.25)), "resolution");
			double v0 = strictNumber (r.value ("from_value", json ()), "from_value"), v1 = strictNumber (r.value ("to_value", json ()), "to_value");
			std::string curve = r.value ("curve", "linear");
			if (len <= 0 || step <= 0)
				throw std::runtime_error ("ramp length and resolution must be > 0 beats");
			if (len / step > 4096.000000001 || std::abs (v0) > 16383 || std::abs (v1) > 16383)
				throw std::runtime_error ("ramp resolution or values out of range");
			int n = (int)std::ceil (len / step - 1e-9);
			if (n > 4096)
				throw std::runtime_error ("ramp has too many points; use a coarser resolution");
			int last = INT32_MIN;
			for (int i = 0; i <= n; ++i)
			{
				double x = std::min (1.0, i * step / len);
				double y = curve == "exponential" ? x * x : curve == "logarithmic" ? std::sqrt (x) : curve == "sine" ? 0.5 - 0.5 * std::cos (M_PI * x) : x;
				CtlData d = proto;
				d.value = (int)std::lround (v0 + (v1 - v0) * y);
				if (d.value == last && i != n)
					continue; // skip repeated values
				last = d.value;
				// a ramp covers [start, start+length): its end value goes one tick before the end, so a ramp up to a part's
				// end does not grow the part, and a ramp that starts where this one ends does not double the point
				d.start = tm.beatsToSeconds (b0 + std::min (std::max (0.0, len - 1.0 / 480.0), i * step));
				out.push_back (d);
			}
			maxB = std::max (maxB, b0 + std::max (0.0, len - 1.0 / 480.0)); // its last point, not its end: no part growth
			lane (proto.type, proto.controller);
		}
		for (auto& c : args.value ("clear", json::array ()))
		{
			Ev type = evFromName (c.value ("type", "cc"));
			int ctl = -1;
			if (type == Ev::CC && c.contains ("controller"))
				ctl = ccNumber (c["controller"]);
			lane (type, ctl);
		}
		if (out.empty () && mode != "replace")
			throw std::runtime_error ("nothing to write: give events or ramps (or mode replace with clear)");

		double rangeEndB = args.contains ("length") ? startB + strictNumber (args["length"], "length") : std::max (maxB + 1e-6, startB + 1e-6);
		if (mode == "replace" && !args.contains ("length") && out.empty ())
			throw std::runtime_error ("give 'length' for the range to clear");
		double rangeEndS = tm.beatsToSeconds (rangeEndB);
		auto tctx = s.context (t.po);
		bool created = false;
		FUnknown* part = nullptr;
		if (out.empty ())
		{ // only clearing: use the parts that overlap
			for (auto p : midiParts (t))
				if (Session::start (p->po, tctx) < rangeEndS && Session::end (p->po, tctx) > startS)
				{
					part = p->po;
					break;
				}
			if (!part)
				return json {{"track", Session::name (t.po)}, {"added", 0}, {"removed", 0}};
		}
		else
		{ // as write_notes: every event must start in a part that will hold it (checked before a part is made)
			double capAfter = 1e18;
			for (auto p : midiParts (t))
				if (Session::start (p->po, tctx) > startS + 1e-9)
					capAfter = std::min (capAfter, Session::start (p->po, tctx));
			for (auto& d : out)
			{
				if (d.start >= startS - 1e-9 && d.start < capAfter - 1e-9)
					continue;
				bool inPart = false;
				for (auto p : midiParts (t))
					inPart = inPart || (Session::start (p->po, tctx) <= d.start + kPositionSlackS && d.start < Session::end (p->po, tctx) - 1e-9);
				if (!inPart)
					throw std::runtime_error ("an event at " + tm.format (d.start) + " starts " + (d.start < startS ? "before 'start' (" + tm.format (startS) + ")" : "after the next part (" + tm.format (capAfter) + ")") +
					                          " and in no part, so it would not play. Nothing was changed; write it with its own 'start'.");
			}
			part = targetPart (s, t, startS, std::max (rangeEndB, maxB + 1e-3), tm, created);
		}
		auto pctx = partCtx (s, part, &t);
		const double partStart = Session::start (part, tctx);
		double cap = 1e18;
		for (auto p : midiParts (t))
			if (p->po != part && Session::start (p->po, tctx) >= partStart + 1e-9)
				cap = std::min (cap, Session::start (p->po, tctx));
		Edit e (s);
		double needEndB = std::max (rangeEndB, maxB + 1e-3);
		if (!out.empty () && Session::end (part, tctx) < tm.beatsToSeconds (needEndB) - 1e-9)
			e.setEnd (part, tctx, std::min (cap, tm.beatsToSeconds (tm.barStartBeats (needEndB - 1e-6) + tm.barLengthBeats (needEndB - 1e-6))));
		int removed = 0;
		if (mode == "replace")
			for (auto p : midiParts (t))
			{
				auto ctx2 = partCtx (s, p->po);
				for (auto c : Session::children (p->po))
				{
					if (!isController (evType (c)))
						continue;
					auto d = readCtl (c, ctx2);
					if (d.start < startS - 1e-9 || d.start >= rangeEndS - 1e-9)
						continue;
					for (auto& l : lanes)
						if (ctlMatches (d, l.first, l.second))
						{
							e.remove (ctx2.ctx, c);
							++removed;
							break;
						}
				}
			}
		for (auto& d : out)
		{ // into the target part, or the part the event starts in (the target never grows over the next part)
			FUnknown* home = part;
			if (d.start < partStart - 1e-9 || d.start >= cap - 1e-9)
				for (auto p : midiParts (t))
					if (p->po != part && Session::start (p->po, tctx) <= d.start + 1e-9 && d.start < Session::end (p->po, tctx) - 1e-9)
						home = p->po;
			auto c = home == part ? pctx : partCtx (s, home, &t);
			e.insert (c.ctx, makeCtl (s, c, d));
		}
		e.commit (mode == "replace" ? "MCP: Controller ersetzen" : "MCP: Controller schreiben");
		return json {{"track", Session::name (t.po)},
		             {"part_id", idOf ("prt_", part)},
		             {"part_created", created},
		             {"range", {tm.format (startS), tm.format (rangeEndS)}},
		             {"added", out.size ()},
		             {"removed", removed}};
	});
}

//------------------------------------------------------------------------
// Arrangement: copies and splits of MIDI parts, built on the object model (no commands, no window focus)
//------------------------------------------------------------------------
namespace {

/** every event of a MIDI part as data, absolute times; refuses kinds it cannot rebuild */
struct PartContent
{
	std::vector<NoteData> notes;
	std::vector<CtlData> ctls;
};

PartContent readContent (Session& s, Node& part, Node& track)
{
	PartContent c;
	auto pctx = partCtx (s, part.po, &track);
	for (auto ev : Session::children (part.po))
	{
		Ev t = evType (ev);
		if (t == Ev::Note)
			c.notes.push_back (readNote (ev, pctx));
		else if (isController (t))
			c.ctls.push_back (readCtl (ev, pctx));
		else
			throw std::runtime_error ("part '" + idOf ("prt_", part.po) +
			                          "' holds MIDI events other than notes and controllers (SysEx, text ...); "
			                          "copying it would lose them");
	}
	return c;
}

/** a new, empty MIDI part [a, b) on track t, inserted within e (its content context exists only after the commit) */
FUnknown* newPart (Session& s, Edit& e, Node& t, double a, double b)
{
	auto tctx = s.context (t.po);
	FUnknown* mp = s.make (CubaseHost::kMidiPartCID);
	vcall<int32> (mp, Slot::InitContent, (FUnknown*)nullptr, mp);
	FUnknown* part = qiNoRef (mp, CubaseHost::projectObject2);
	adoptTrackTimeFormat (part, t.po);
	vcall<int32> (part, Slot::SetStart, tctx, a, (FUnknown*)nullptr);
	vcall<int32> (part, Slot::SetEnd, tctx, b, (FUnknown*)nullptr);
	e.insert (tctx, mp);
	return part;
}

/** Copy matching events to an inserted part. The shift maps source seconds to destination seconds. */
size_t fillPart (Session& s, Edit& e, FUnknown* part, double a, const PartContent& c, const std::function<double (double)>& shift,
                 const std::function<bool (double)>& take)
{
	PartCtx pctx {s.context (part)};
	size_t n = 0;
	for (auto x : c.notes)
		if (take (x.start))
		{
			x.start = shift (x.start), x.end = shift (x.end);
			e.insert (pctx.ctx, makeNote (s, pctx, x));
			++n;
		}
	for (auto k : c.ctls)
		if (take (k.start))
		{
			k.start = shift (k.start);
			e.insert (pctx.ctx, makeCtl (s, pctx, k));
			++n;
		}
	return n;
}

Node& eventNode (Session& s, const std::string& id, Node*& track)
{
	Node* p = findPart (s, id, &track);
	if (!p)
		throw std::runtime_error ("no part or audio event '" + id + "' (see project_overview)");
	if (p->kind != Kind::MidiPart && !qiNoRef (p->po, CubaseHost::kAudioEvent2IID))
		throw std::runtime_error ("'" + id + "' is an audio part (a container of audio events): not supported");
	return *p;
}

/** a copy of an audio event (same clip, offset, volume, fades), not inserted yet */
FUnknown* cloneAudioEvent (FUnknown* po)
{
	void* top = topOf (po);
	if (!Abi::plausibleObject (top, 30))
		throw std::runtime_error ("internal: audio event object not recognized");
	void* c = vcall<void*> (top, AudioSlot::Clone, (int32)0);
	FUnknown* cpo = c ? qiNoRef ((FUnknown*)c, CubaseHost::projectObject2) : nullptr;
	if (!cpo || !qiNoRef (cpo, CubaseHost::kAudioEvent2IID))
		throw std::runtime_error ("Cubase did not copy the audio event");
	return cpo;
}

/** whether a MIDI part's content counts time as the track's does (both musical, or both the same linear format): only
 *  then can the part be copied there as it is */
bool sameTimeBase (FUnknown* partPo, FUnknown* trackPo)
{
	void* trackNode = vcall<void*> (topOf (trackPo), NodeSlot::TrackNode);
	void* partNode = vcall<void*> (topOf (partPo), NodeSlot::PartNode);
	if (!trackNode || !partNode)
		throw std::runtime_error ("internal: MIDI part or track without content node");
	auto musical = [] (void* node) { // the format's first field: 0 and 0x11 are the musical ones (they hold tempo and signature track)
		const void* fmt = vcall<const void*> (node, NodeSlot::TimeFormat);
		int32 type = -1;
		if (!fmt || !Introspect::readSafe (fmt, &type, sizeof (type)))
			throw std::runtime_error ("internal: content without time format");
		return type == 0x11 ? 0 : type;
	};
	return musical (partNode) == musical (trackNode);
}

/** a copy of a MIDI part with everything in and on it (events of every kind, name, colour, part parameters), not inserted yet */
FUnknown* cloneMidiPart (FUnknown* po)
{
	void* top = topOf (po);
	if (Introspect::className (top) != "Steinberg::MMidiPartEvent")
		throw std::runtime_error ("internal: MIDI part object not recognized");
	void* c = vcall<void*> (top, NodeSlot::ClonePart, (int32)0);
	FUnknown* cpo = c ? qiNoRef ((FUnknown*)c, CubaseHost::projectObject2) : nullptr;
	if (!cpo || Session::children (cpo).size () != Session::children (po).size ())
		throw std::runtime_error ("Cubase did not copy the MIDI part");
	return cpo;
}

} // namespace

json copyParts (const json& copies, const json& target, bool move, const TimeMap& tm)
{
	std::vector<Probe> probes;
	json r = run ([&] {
		Session s;
		probes = takeProbes (s);
		Node* onto = target.is_null () ? nullptr : &s.track (target);
		struct C { Node* p; Node* from; Node* t; bool midi, rebuild; PartContent c; double a, b, to; size_t events = 0; std::string source; FUnknown* made = nullptr; };
		std::vector<C> cs;
		bool anyRebuilt = false;
		OnceEach once;
		for (auto& c : copies)
		{
			if (move)
				once (c["id"], "part");
			Node* from = nullptr;
			Node& p = eventNode (s, c.value ("id", ""), from);
			Node* t = onto ? onto : from;
			const bool midi = p.kind == Kind::MidiPart;
			if (onto && midi)
				requireMidiTrack (*onto);
			if (onto && !midi && (onto->kind != Kind::Track || onto->type != "audio"))
				throw std::runtime_error ("'" + idOf ("prt_", p.po) + "' is an audio event and goes only onto an audio track; '" + Session::name (onto->po) + "' is none. Nothing was changed");
			// a part whose content counts time differently than the track is built anew from its notes and controllers
			const bool rebuild = midi && !(move && t == from) && !sameTimeBase (p.po, t->po);
			anyRebuilt |= rebuild;
			auto ctx = s.context (from->po);
			C x {&p, from, t, midi, rebuild, rebuild ? readContent (s, p, *from) : PartContent {}, Session::start (p.po, ctx), Session::end (p.po, ctx),
			     tm.parsePosition (c.value ("to", json ())), midi ? Session::children (p.po).size () : 0, idOf ("prt_", p.po)};
			cs.push_back (std::move (x));
		}
		{
			Edit e (s);
			for (auto& c : cs)
			{
				auto tctx = s.context (c.t->po);
				const double end = tm.beatsToSeconds (tm.secondsToBeats (c.to) + tm.secondsToBeats (c.b) - tm.secondsToBeats (c.a));
				if (move && c.t == c.from) // it is on that track already
				{
					c.made = c.p->po;
					if (std::fabs (c.to - c.a) > 1e-9)
						e.setStart (c.made, tctx, c.to);
					continue;
				}
				if (c.rebuild) // the empty part; its content follows once it is inserted
				{
					c.made = newPart (s, e, *c.t, c.to, end);
					e.setName (c.made, tctx, Session::name (c.p->po));
				}
				else
				{
					c.made = c.midi ? cloneMidiPart (c.p->po) : cloneAudioEvent (c.p->po);
					vcall<int32> (c.made, Slot::SetStart, tctx, c.to, (FUnknown*)nullptr);
					if (c.midi)
						vcall<int32> (c.made, Slot::SetEnd, tctx, end, (FUnknown*)nullptr);
					e.insert (tctx, c.made);
				}
				if (move && !anyRebuilt)
					e.remove (s.context (c.from->po), c.p->po);
			}
			if (!e.changes)
				throw std::runtime_error ("the parts are already there. Nothing was changed");
			e.commit (move ? "MCP: Auf Spur verschieben" : "MCP: Kopieren");
		}
		if (anyRebuilt)
		{
			Edit e (s);
			for (auto& c : cs)
			{
				if (c.rebuild)
				{
					const double dB = tm.secondsToBeats (c.to) - tm.secondsToBeats (c.a);
					c.events = fillPart (s, e, c.made, c.to, c.c, [&tm, dB] (double x) { return tm.beatsToSeconds (tm.secondsToBeats (x) + dB); },
					                     [] (double) { return true; });
				}
				if (move && c.made != c.p->po) // the sources go together with the content's arrival
					e.remove (s.context (c.from->po), c.p->po);
			}
			if (e.changes)
				e.commit (move ? "MCP: Auf Spur verschieben (Inhalt)" : "MCP: Kopieren (Inhalt)");
			else
				anyRebuilt = false;
		}
		json out = json::array ();
		for (auto& c : cs)
		{
			auto tctx = s.context (c.t->po);
			double a = Session::start (c.made, tctx), b = Session::end (c.made, tctx);
			// MIDI parts keep their length in beats, audio events in seconds (or in beats on a track in musical time)
			bool whole = std::fabs ((tm.secondsToBeats (b) - tm.secondsToBeats (a)) - (tm.secondsToBeats (c.b) - tm.secondsToBeats (c.a))) <= 1e-6 ||
			             (!c.midi && std::fabs ((b - a) - (c.b - c.a)) <= 1e-6);
			if (std::fabs (a - c.to) > 1e-6 || !whole)
				throw std::runtime_error ("the copy of '" + c.source + "' is not where it belongs (undo to restore)");
			json o = {{"source", c.source}, {"id", idOf ("prt_", c.made)}, {"start", tm.format (a)}, {"end", tm.format (b)}};
			if (onto)
				o["track"] = Session::name (onto->po);
			if (c.midi)
			{
				size_t have = Session::children (c.made).size ();
				if (have != c.events)
					throw std::runtime_error ("the copy of '" + c.source + "' holds " + std::to_string (have) + " events instead of " +
					                          std::to_string (c.events) + " (undo to restore)");
				o["events"] = have;
			}
			out.push_back (o);
		}
		json result = {{move ? "moved" : "copies", out}, {"undo_steps", anyRebuilt ? 2 : 1}};
		if (onto) // what was there before plays along with it
		{
			json over = json::array ();
			auto tctx = s.context (onto->po);
			for (auto& k : onto->children ())
			{
				if (k.kind != Kind::MidiPart && k.kind != Kind::AudioPart)
					continue;
				if (std::any_of (cs.begin (), cs.end (), [&] (const C& c) { return c.made == k.po; }))
					continue;
				const double ka = Session::start (k.po, tctx), kb = Session::end (k.po, tctx);
				if (std::any_of (cs.begin (), cs.end (), [&] (const C& c) {
					    return ka < Session::end (c.made, tctx) - 1e-6 && Session::start (c.made, tctx) < kb - 1e-6;
				    }))
					over.push_back ({{"id", idOf ("prt_", k.po)}, {"name", Session::name (k.po)}, {"start", tm.format (ka)}, {"end", tm.format (kb)}});
			}
			if (!over.empty ())
				result["overlaps"] = over;
		}
		return result;
	});
	settle (probes, r);
	return r;
}

MidiFile::File exportMidi (const json& tracks, const json& fromPos, const json& toPos, bool controllers, const TimeMap& tm, json& report)
{
	MidiFile::File f;
	report = run ([&] {
		Session s;
		std::vector<Node*> chosen;
		if (tracks.is_null ())
		{
			for (auto t : s.tracks ())
				if (t->kind == Kind::Track && !midiParts (*t).empty ())
					chosen.push_back (t);
		}
		else
		{
			std::set<Node*> seen;
			for (auto& sel : tracks)
			{
				Node& t = s.track (sel);
				if (t.kind != Kind::Track || (t.type != "midi" && t.type != "instrument"))
					throw std::runtime_error ("'" + Session::name (t.po) + "' is not a MIDI or instrument track");
				if (!seen.insert (&t).second)
					throw std::runtime_error ("the track '" + Session::name (t.po) + "' appears twice");
				chosen.push_back (&t);
			}
		}
		const double from = fromPos.is_null () ? tm.beatsToSeconds (0) : tm.parsePosition (fromPos);
		const double to = toPos.is_null () ? 1e18 : tm.parsePosition (toPos);
		if (to <= from)
			throw std::runtime_error ("'to' must be after 'from'");
		const double fromB = tm.secondsToBeats (from), toB = toPos.is_null () ? 1e18 : tm.secondsToBeats (to);
		json rows = json::array ();
		int total = 0, mutedParts = 0, mutedNotes = 0, other = 0, overlapping = 0, cutIn = 0;
		for (auto t : chosen)
		{
			MidiFile::Track out;
			out.name = Session::name (t->po);
			auto tctx = s.context (t->po);
			int lo = 128, hi = -1;
			for (auto p : midiParts (*t))
			{
				// a part plays what starts within its borders
				const double a = std::max (from, Session::start (p->po, tctx)), b = std::min (to, Session::end (p->po, tctx));
				std::map<double, double> onsets;
				std::vector<std::pair<double, std::string>> syllables;
				if (b <= a)
					continue;
				if (vcall<int32> (p->po, Slot::IsMuted) & 1)
				{
					++mutedParts;
					continue;
				}
				auto pctx = partCtx (s, p->po);
				for (auto ev : Session::children (p->po))
				{
					const Ev type = evType (ev);
					if (type == Ev::Note)
					{
						auto d = readNote (ev, pctx);
						if (d.start >= b - kPositionSlackS)
							continue;
						if (d.start < a - kPositionSlackS)
						{
							cutIn += d.end > a + 1e-6 && a == from && from > Session::start (p->po, tctx);
							continue;
						}
						if (vcall<int32> (ev, Slot::IsMuted) & 1)
						{
							++mutedNotes;
							continue;
						}
						MidiFile::Note n;
						n.beat = tm.secondsToBeats (d.start) - fromB;
						n.length = std::min (tm.secondsToBeats (d.end), toB) - fromB - n.beat;
						n.pitch = d.pitch, n.velocity = d.velocity, n.channel = d.channel;
						lo = std::min (lo, n.pitch), hi = std::max (hi, n.pitch);
						out.channels.insert (n.channel);
						f.end = std::max (f.end, n.beat + n.length);
						out.notes.push_back (n);
						onsets.emplace (d.start, n.beat);
					}
					else if (!isController (type))
					{
						Lyric l;
						if (readLyric (ev, l))
						{
							const double at = Session::start (ev, pctx.ctx);
							if (MidiFile::inRange (at, a, b))
								syllables.emplace_back (at, l.text + (l.position == 1 || l.position == 2 ? "-" : ""));
						}
						else
							++other;
					}
					else if (controllers)
					{
						auto d = readCtl (ev, pctx);
						if (d.start < a - 1e-6 || d.start >= b - 1e-6)
							continue;
						MidiFile::Ctl c;
						c.type = type == Ev::CC ? MidiFile::CtlType::CC : type == Ev::PitchBend ? MidiFile::CtlType::PitchBend :
						         type == Ev::Aftertouch ? MidiFile::CtlType::Aftertouch : type == Ev::PolyPressure ? MidiFile::CtlType::PolyPressure :
						         MidiFile::CtlType::Program;
						c.beat = tm.secondsToBeats (d.start) - fromB;
						c.controller = d.controller, c.value = d.value, c.channel = d.channel;
						out.channels.insert (c.channel);
						f.end = std::max (f.end, c.beat);
						out.ctls.push_back (c);
					}
				}
				// Score events can precede their notes. Skip orphaned syllables
				// and muted notes, and emit only one event for a chord.
				for (const auto& [at, text] : syllables)
				{
					auto it = onsets.lower_bound (at - kPositionSlackS);
					if (it != onsets.end () && it->first < at + kPositionSlackS)
					{
						out.lyrics.emplace_back (it->second, text);
						onsets.erase (it);
					}
				}
			}
			if (out.notes.empty () && out.ctls.empty () && tracks.is_null ())
				continue;
			overlapping += MidiFile::overlaps (out);
			total += (int)(out.notes.size () + out.ctls.size ());
			json ch = json::array ();
			for (int c : out.channels)
				ch.push_back (c + 1);
			json row = {{"track", out.name}, {"track_id", idOf ("trk_", t->po)}, {"notes", out.notes.size ()}, {"controllers", out.ctls.size ()}, {"channels", ch}};
			if (!out.lyrics.empty ()) row["lyrics"] = out.lyrics.size ();
			if (hi >= 0)
				row["range"] = {noteName (lo), noteName (hi)};
			rows.push_back (row);
			f.tracks.push_back (std::move (out));
		}
		if (!total)
			throw std::runtime_error (std::string ("there are no MIDI notes ") + (controllers ? "or controllers " : "") + "to export there" +
			                          (mutedParts || mutedNotes ? " that are not muted" : ""));
		if (!toPos.is_null ())
			f.end = toB - fromB;
		const int ramps = tm.writeTo (f, fromB);
		json left = json::object ();
		if (mutedParts) left["muted_parts"] = mutedParts;
		if (mutedNotes) left["muted_notes"] = mutedNotes;
		if (cutIn) left["notes_started_before_from"] = cutIn;
		if (other) left["sysex_and_text"] = other;
		json out = {{"from", tm.format (from)}, {"length_beats", std::round (f.end * 1000) / 1000}, {"tracks", rows}};
		if (!left.empty ())
			out["left_out"] = left;
		json notes = json::array ();
		if (ramps)
			notes.push_back ("tempo ramps are written as small steps: a MIDI file has no ramps");
		if (overlapping)
			notes.push_back (std::to_string (overlapping) + " notes start while the same pitch still sounds; another program may swap the two lengths");
		if (!notes.empty ())
			out["notes"] = notes;
		return out;
	});
	return f;
}

json importMidi (const std::vector<MidiFile::Track>& tracks, const json& target, const std::string& targetType, double startBeat,
                 const TimeMap& tm, bool check)
{
	return run ([&] {
		// the parts to make: one per file track, or one for all of them on an existing track
		struct Part { std::string name; PartContent c; double a, b; FUnknown* track = nullptr; FUnknown* made = nullptr; std::map<double, Lyric> words; };
		std::vector<Part> parts;
		const bool existing = !target.is_null ();
		auto at = [&] (double beat) { return tm.beatsToSeconds (startBeat + beat); };
		double end = 0;
		for (auto& f : tracks)
		{
			if (parts.empty () || !existing)
			{
				parts.push_back ({f.name, {}, tm.beatsToSeconds (tm.barStartBeats (startBeat)), 0});
				end = 0;
			}
			Part& p = parts.back ();
			for (auto& n : f.notes)
			{
				NoteData d;
				d.pitch = n.pitch, d.velocity = n.velocity, d.channel = n.channel;
				d.start = at (n.beat), d.end = at (n.beat + n.length);
				end = std::max (end, n.beat + n.length);
				p.c.notes.push_back (d);
			}
			if (!f.lyrics.empty ())
			{
				json words = json::array ();
				for (const auto& l : f.lyrics)
					words.push_back ({{"lyric", l.second}});
				auto parsed = lyricsOf (words, "en");
				for (size_t i = 0; i < parsed.size (); ++i)
					if (!p.words.emplace (at (f.lyrics[i].first), parsed[i]).second)
						throw std::runtime_error ("overlapping lyrics: import onto separate tracks or use lyrics: false");
			}
			for (auto& k : f.ctls)
			{
				CtlData d;
				switch (k.type)
				{
					case MidiFile::CtlType::CC: d.type = Ev::CC; break;
					case MidiFile::CtlType::PitchBend: d.type = Ev::PitchBend; break;
					case MidiFile::CtlType::Aftertouch: d.type = Ev::Aftertouch; break;
					case MidiFile::CtlType::PolyPressure: d.type = Ev::PolyPressure; break;
					case MidiFile::CtlType::Program: d.type = Ev::Program; break;
				}
				d.controller = k.controller, d.value = k.value, d.channel = k.channel;
				d.start = at (k.beat);
				end = std::max (end, k.beat + 1e-3); // an event right on the part's end would not be in it
				p.c.ctls.push_back (d);
			}
			const double last = startBeat + std::max (end, 1e-3) - 1e-6; // whole bars; at least the bar at 'pos'
			p.b = tm.beatsToSeconds (tm.barStartBeats (last) + tm.barLengthBeats (last));
		}
		if (parts.empty ())
			throw std::runtime_error ("nothing to import");

		Session s;
		if (existing)
		{
			Node& t = s.track (target);
			requireMidiTrack (t);
			auto tctx = s.context (t.po);
			for (auto p : midiParts (t))
				if (Session::start (p->po, tctx) < parts[0].b - 1e-9 && parts[0].a < Session::end (p->po, tctx) - 1e-9)
					throw std::runtime_error ("part '" + idOf ("prt_", p->po) + "' on '" + Session::name (t.po) + "' already covers part of " + tm.format (parts[0].a) + " to " +
					                          tm.format (parts[0].b) + ". Nothing was changed; import onto a new track (leave 'track' out) or at another 'pos'.");
			parts[0].track = t.po;
		}
		else
		{
			int count = 0;
			for (auto t : s.tracks ())
				count += t->kind == Kind::Track && t->type == targetType;
			const int max = Edition::trackLimit (Edition::limits (editionNow ()), targetType);
			if (max >= 0 && count + (int)parts.size () > max)
				throw std::runtime_error ("the import needs " + std::to_string (parts.size ()) + " new " + targetType + " tracks; this Cubase edition allows " + std::to_string (max) +
				                          " in a project, and this one has " + std::to_string (count) + ". Nothing was changed; choose fewer 'file_tracks' or another 'type'.");
		}
		if (check)
			return json {{"ok", true}};

		if (!existing)
		{
			auto rctx = s.context (nullptr);
			Edit e (s);
			for (auto& p : parts)
			{
				FUnknown* trk = vcall<FUnknown*> (s.project, Slot::CreateTrack, targetType.c_str ());
				if (!trk)
					throw std::runtime_error ("Cubase could not create a '" + targetType + "' track");
				p.track = qiNoRef (trk, CubaseHost::projectObject2);
				auto u = utf16 (p.name);
				vcall<int32> (p.track, Slot::SetName, rctx, u.c_str (), (FUnknown*)nullptr);
				e.insert (rctx, trk);
			}
			e.commit ("MCP: MIDI importieren (Spuren)");
		}
		Session s2; // knows the new tracks
		auto nodeOf = [&] (FUnknown* po) -> Node& {
			for (auto t : s2.tracks ())
				if (t->po == po)
					return *t;
			throw std::runtime_error ("Cubase did not create the track");
		};
		{ // the empty parts first: a part's content context exists once it is inserted
			Edit e (s2);
			for (auto& p : parts)
			{
				Node& t = nodeOf (p.track);
				p.made = newPart (s2, e, t, p.a, p.b);
				e.setName (p.made, s2.context (t.po), p.name);
			}
			e.commit ("MCP: MIDI importieren (Parts)");
		}
		{
			Edit e (s2);
			for (auto& p : parts)
			{
					fillPart (s2, e, p.made, p.a, p.c, [] (double x) { return x; }, [] (double) { return true; });
				if (!p.words.empty ())
				{
					auto ctx = partCtx (s2, p.made, &nodeOf (p.track));
					for (const auto& word : p.words)
						e.insert (ctx.ctx, makeLyric (s2, ctx, word.first, word.second));
				}
			}
			e.commit ("MCP: MIDI importieren (Inhalt)");
		}
		json out = json::array ();
		for (auto& p : parts)
		{
			const size_t want = p.c.notes.size () + p.c.ctls.size () + p.words.size (), have = Session::children (p.made).size ();
			if (have != want)
				throw std::runtime_error ("the part '" + p.name + "' holds " + std::to_string (have) + " events instead of " + std::to_string (want));
			out.push_back ({{"track_id", idOf ("trk_", p.track)}, {"track", Session::name (p.track)}, {"part_id", idOf ("prt_", p.made)},
			                {"start", tm.format (p.a)}, {"end", tm.format (p.b)}, {"notes", p.c.notes.size ()}, {"controllers", p.c.ctls.size ()}});
			if (!p.words.empty ()) out.back ()["lyrics"] = p.words.size ();
		}
		return json {{"tracks", out}};
	});
}

json splitParts (const json& ids, double at, const TimeMap& tm)
{
	std::vector<Probe> probes;
	json r = run ([&] {
		Session s;
		probes = takeProbes (s);
		struct S { Node* p; Node* t; bool midi; double a, b; FUnknown* right = nullptr; };
		std::vector<S> ss;
		bool anyMidi = false;
		OnceEach once;
		for (auto& id : ids)
		{
			once (id, "part");
			Node* t = nullptr;
			Node& p = eventNode (s, id.get<std::string> (), t);
			auto tctx = s.context (t->po);
			double a = Session::start (p.po, tctx), b = Session::end (p.po, tctx);
			if (at <= a + 1e-9 || at >= b - 1e-9)
				throw std::runtime_error ("the split point " + tm.format (at) + " is not inside '" + id.get<std::string> () +
				                          "' (" + tm.format (a) + " .. " + tm.format (b) + ")");
			bool midi = p.kind == Kind::MidiPart;
			if (!midi)
			{
				auto ae = qiNoRef (p.po, CubaseHost::kAudioEvent2IID);
				if (!ae || at - a < vcall<double> (ae, AudioSlot::FadeIn, tctx) - 1e-6 ||
				    b - at < vcall<double> (ae, AudioSlot::FadeOut, tctx) - 1e-6)
					throw std::runtime_error ("split inside an audio fade would change its level; choose a point outside the fade. Nothing was changed");
			}
			anyMidi |= midi;
			ss.push_back ({&p, t, midi, a, b});
		}
		// Clone MIDI parts with their score events, note attributes and part properties. Audio plays on from
		// 'at' (clip offset moved by the same distance), the original ends at 'at'; the fades stay at the outer ends
		{
			Edit e (s);
			for (auto& x : ss)
			{
				auto tctx = s.context (x.t->po);
				if (x.midi)
				{
					x.right = cloneMidiPart (x.p->po);
					const double off = vcall<double> (x.p->po, Slot::Offset, tctx);
					vcall<int32> (x.right, Slot::SetStart, tctx, at, (FUnknown*)nullptr);
					vcall<int32> (x.right, Slot::SetEnd, tctx, x.b, (FUnknown*)nullptr);
					vcall<int32> (x.right, Slot::SetOffset, tctx, off + (at - x.a), (FUnknown*)nullptr);
					e.insert (tctx, x.right);
				}
				else
				{
					double off = std::max (0.0, vcall<double> (x.p->po, Slot::Offset, tctx));
					x.right = cloneAudioEvent (x.p->po);
					auto rae = qiNoRef (x.right, CubaseHost::kAudioEvent2IID);
					vcall<int32> (x.right, Slot::SetStart, tctx, at, (FUnknown*)nullptr);
					vcall<int32> (x.right, Slot::SetEnd, tctx, x.b, (FUnknown*)nullptr);
					vcall<int32> (x.right, Slot::SetOffset, tctx, off + (at - x.a), (FUnknown*)nullptr);
					vcall<int32> (rae, AudioSlot::SetFadeIn, tctx, 0.0, (FUnknown*)nullptr);
					e.insert (tctx, x.right);
					auto ae = qiNoRef (x.p->po, CubaseHost::kAudioEvent2IID);
					if (vcall<double> (ae, AudioSlot::FadeOut, tctx) > 0)
						e.setFadeOut (ae, tctx, 0.0);
					e.setEnd (x.p->po, tctx, at);
				}
			}
			e.commit ("MCP: Teilen");
		}
		int crossing = 0;
		if (anyMidi)
		{
			Edit e (s);
			for (auto& x : ss)
			{
				if (!x.midi)
					continue;
				auto left = partCtx (s, x.p->po, x.t);
				auto right = partCtx (s, x.right, x.t);
				for (auto ev : Session::children (x.p->po))
				{
					if (Session::start (ev, left.ctx) >= at - 1e-9)
						e.remove (left.ctx, ev);
					else if (evType (ev) == Ev::Note && readNote (ev, left).end > at + 1e-9)
						++crossing;
				}
				for (auto ev : Session::children (x.right))
					if (Session::start (ev, right.ctx) < at - 1e-9)
						e.remove (right.ctx, ev);
				e.setEnd (x.p->po, s.context (x.t->po), at);
			}
			e.commit ("MCP: Teilen (Inhalt)");
		}
		json out = json::array ();
		for (auto& x : ss)
		{
			auto tctx = s.context (x.t->po);
			double la = Session::start (x.p->po, tctx), lb = Session::end (x.p->po, tctx);
			double ra = Session::start (x.right, tctx), rb = Session::end (x.right, tctx);
			if (std::fabs (lb - at) > 1e-6 || std::fabs (ra - at) > 1e-6 || std::fabs (rb - x.b) > 1e-6 || std::fabs (la - x.a) > 1e-6)
				throw std::runtime_error ("Cubase did not split '" + idOf ("prt_", x.p->po) + "' as asked (undo to restore)");
			out.push_back ({{"left", {{"id", idOf ("prt_", x.p->po)}, {"start", tm.format (la)}, {"end", tm.format (lb)}}},
			                {"right", {{"id", idOf ("prt_", x.right)}, {"start", tm.format (ra)}, {"end", tm.format (rb)}}}});
		}
		json r = {{"split", out}, {"undo_steps", anyMidi ? 2 : 1}};
		if (crossing)
			r["notes_across_split"] = crossing; // they stay in the left part and are cut off at its end
		return r;
	});
	settle (probes, r);
	return r;
}

json updateEvents (const json& changes, const TimeMap& tm)
{
	json r = run ([&] {
		Session s;
		struct U { Node* p; Node* t; const json* c; };
		std::vector<U> us;
		for (auto& c : changes)
		{
			Node* t = nullptr;
			Node& p = eventNode (s, c.value ("id", ""), t);
			bool audio = qiNoRef (p.po, CubaseHost::kAudioEvent2IID) != nullptr;
			for (auto k : {"volume_db", "fade_in", "fade_out", "transpose", "fine_tune", "stretch"})
				if (c.contains (k) && !audio)
					throw std::runtime_error (std::string (k) + " applies to audio events; '" + c.value ("id", "") + "' is a MIDI part");
			for (auto field : {"fade_in", "fade_out"})
				if (c.contains (field))
				{
					const auto& raw = c.at (field);
					double value;
					if (raw.is_string ())
					{
						const auto& text = raw.get_ref<const std::string&> ();
						if (text.empty () || text.back () != 's') throw std::runtime_error (std::string (field) + ": expected seconds ending in s or a beat count");
						value = strictNumber (text.substr (0, text.size () - 1), field);
					}
					else value = strictNumber (raw, field);
					if (value < 0) throw std::runtime_error (std::string (field) + ": negative fades are not allowed");
				}
			us.push_back ({&p, t, &c});
		}
		// fade lengths: beats (number) at the event's tempo, or seconds as "1.5s"
		auto len = [&] (const json& v, double at) {
			if (v.is_string () && !v.get<std::string> ().empty () && v.get<std::string> ().back () == 's')
				return strictNumber (v.get<std::string> ().substr (0, v.get_ref<const std::string&> ().size () - 1), "fade seconds");
			double b = v.get<double> ();
			double ab = tm.secondsToBeats (at);
			return tm.beatsToSeconds (ab + b) - at;
		};
		Edit e (s);
		for (auto& u : us)
		{
			auto& c = *u.c;
			auto tctx = s.context (u.t->po);
			double a = Session::start (u.p->po, tctx), b = Session::end (u.p->po, tctx);
			auto ae = qiNoRef (u.p->po, CubaseHost::kAudioEvent2IID);
			// trim: new start and/or end; the audio stays where it is in the project (the clip offset follows)
			if (c.contains ("start") || c.contains ("end"))
			{
				std::string id = c.value ("id", "");
				double na = c.contains ("start") ? tm.parsePosition (c["start"]) : a;
				double nb = c.contains ("end") ? tm.parsePosition (c["end"]) : b;
				if (c.contains ("start") && !ae)
					throw std::runtime_error ("start applies to audio events; to move the MIDI part '" + id + "' use edit_arrangement");
				if (nb <= na + 1e-3)
					throw std::runtime_error ("'" + id + "': the end must be after the start");
				if (std::fabs (na - a) > 1e-9)
				{
					double off = vcall<double> (u.p->po, Slot::Offset, tctx);
					if (off + (na - a) < -1e-6)
						throw std::runtime_error ("'" + id + "' cannot start before " + tm.format (a - off) +
						                          ": its audio begins there");
					// the edit's commands are built against the event as it is now and keep its length: setStart
					// moves the event as a whole, so the end is given as the start-relative end it must have
					// before that move (measured: start 2 + end 4 otherwise ends at 5)
					e.setStart (u.p->po, tctx, na);
					e.setOffset (u.p->po, tctx, std::max (0.0, off + (na - a)));
					e.setEnd (u.p->po, tctx, a + (nb - na));
				}
				else if (std::fabs (nb - b) > 1e-9)
					e.setEnd (u.p->po, tctx, nb);
				a = na, b = nb;
			}
			// time stretch: the audio plays slower/faster without changing pitch; the event's length, clip
			// offset and fades scale with it (as "Sizing applies time stretch" does)
			if (c.contains ("stretch"))
			{
				if (c.contains ("start") || c.contains ("end"))
					throw std::runtime_error ("stretch and start/end in one change: stretch first, then trim");
				double want = c["stretch"].get<double> ();
				if (!(want >= 0.1 && want <= 10.0))
					throw std::runtime_error ("stretch: 0.1..10 (1 = original speed, 2 = twice as long)");
				double old = stretchOf (ae);
				double r = want / old;
				if (std::fabs (r - 1.0) > 1e-6)
				{
					double off = vcall<double> (u.p->po, Slot::Offset, tctx);
					double fin = vcall<double> (ae, AudioSlot::FadeIn, tctx), fout = vcall<double> (ae, AudioSlot::FadeOut, tctx);
					e.setStretch (ae, tctx, want);
					if (off > 1e-9) // the offset first: setting it moves the end along
						e.setOffset (u.p->po, tctx, off * r);
					e.setEnd (u.p->po, tctx, a + (b - a) * r);
					if (fin > 0 && !c.contains ("fade_in"))
						e.setFadeIn (ae, tctx, fin * r);
					if (fout > 0 && !c.contains ("fade_out"))
						e.setFadeOut (ae, tctx, fout * r);
					b = a + (b - a) * r;
				}
			}
			if (c.contains ("name"))
				e.setName (u.p->po, tctx, c["name"].get<std::string> ());
			if (c.contains ("muted"))
				e.setMuted (u.p->po, tctx, c["muted"].get<bool> ());
			if (c.contains ("volume_db"))
			{
				double db = c["volume_db"].is_null () ? -1e9 : c["volume_db"].get<double> ();
				if (db > 6.0 + 1e-9)
					throw std::runtime_error ("volume_db: at most +6 dB");
				e.setVolume (ae, tctx, db < -120 ? 0.0f : (float)std::pow (10.0, db / 20.0));
			}
			double fi = c.contains ("fade_in") ? len (c["fade_in"], a) : -1, fo = c.contains ("fade_out") ? len (c["fade_out"], b) : -1;
			double curIn = ae ? vcall<double> (ae, AudioSlot::FadeIn, tctx) : 0, curOut = ae ? vcall<double> (ae, AudioSlot::FadeOut, tctx) : 0;
			if ((fi >= 0 ? fi : curIn) + (fo >= 0 ? fo : curOut) > (b - a) + 1e-6)
				throw std::runtime_error ("fade-in and fade-out together are longer than '" + c.value ("id", "") + "'");
			if (c.contains ("transpose") || c.contains ("fine_tune"))
			{
				auto [semi, cents] = pitchOf (ae);
				if (c.contains ("transpose"))
					semi = c["transpose"].get<int> ();
				if (c.contains ("fine_tune"))
					cents = c["fine_tune"].get<int> ();
				if (semi < -48 || semi > 48)
					throw std::runtime_error ("transpose: -48..48 semitones");
				if (cents < -100 || cents > 100)
					throw std::runtime_error ("fine_tune: -100..100 cents");
				e.setPitch (ae, tctx, std::pow (2.0, (100.0 * semi + cents) / 1200.0));
			}
			if (fi >= 0)
				e.setFadeIn (ae, tctx, fi);
			if (fo >= 0)
				e.setFadeOut (ae, tctx, fo);
		}
		e.commit ("MCP: Events ändern");
		json out = json::array ();
		for (auto& u : us)
			out.push_back (partJson (s, *u.p, s.context (u.t->po), tm));
		return json {{"events", out}, {"undo_steps", 1}};
	});
	return r;
}

//------------------------------------------------------------------------
// Timing: quantize and humanize
//------------------------------------------------------------------------
namespace {

/** grid in beats: "1/16", "1/8T" (triplet), "1/8." (dotted), or a number of beats */
double parseGrid (const json& g)
{
	if (g.is_number ())
	{
		double v = g.get<double> ();
		if (!(v >= 1.0 / 480) || v > 4096) // also NaN
			throw std::runtime_error ("grid must be between 1/480 and 4096 beats");
		return v;
	}
	std::string s = g.is_string () ? g.get<std::string> () : "1/16";
	double mult = 1;
	if (!s.empty () && (s.back () == 'T' || s.back () == 't'))
		mult = 2.0 / 3.0, s.pop_back ();
	else if (!s.empty () && s.back () == '.')
		mult = 1.5, s.pop_back ();
	auto slash = s.find ('/');
	if (slash == std::string::npos)
		throw std::runtime_error ("grid like \"1/16\", \"1/8T\", \"1/8.\" or a number of beats");
	double den = atof (s.c_str () + slash + 1), numr = atof (s.substr (0, slash).c_str ());
	double beats = 4.0 * numr / den * mult;
	if (!(den > 0) || !(numr > 0) || !std::isfinite (den) || !std::isfinite (numr) || !(beats >= 1.0 / 480) || beats > 4096)
		throw std::runtime_error ("bad grid '" + g.dump (-1, ' ', false, json::error_handler_t::replace) + "'");
	return beats;
}

/** deterministic pseudo-random numbers in [-1, 1] with a bell-shaped distribution */
struct Rng
{
	uint64_t x;
	explicit Rng (uint64_t seed) : x (seed * 0x9E3779B97F4A7C15ull + 1) {}
	double uni ()
	{
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		return (x >> 11) * (1.0 / 9007199254740992.0);
	}
	double bell () { return (uni () + uni () + uni () - 1.5) / 1.5; }
};

struct NoteRef
{
	FUnknown* note;
	FUnknown* part;
	NoteData d;
};

std::vector<NoteRef> notesInRange (Session& s, Node& t, const json& args, const TimeMap& tm)
{
	double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e18;
	double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
	std::set<int> pitches;
	for (auto& p : args.value ("pitches", json::array ()))
		pitches.insert (parsePitch (p));
	// explicit note ids (from get_selection or get_notes): exactly these, never more
	std::set<std::string> ids;
	const bool byId = args.contains ("notes");
	if (byId)
	{
		for (auto& id : args["notes"])
			ids.insert (id.is_string () ? id.get<std::string> () : id.dump ());
		if (ids.empty ())
			throw std::runtime_error ("'notes' is empty: nothing to change (leave it out to work on the whole track or range)");
	}
	std::vector<NoteRef> v;
	std::set<std::string> found;
	for (auto p : midiParts (t))
	{
		auto pctx = partCtx (s, p->po);
		for (auto n : notesOf (p->po))
		{
			if (byId)
			{
				std::string id = idOf ("note_", n);
				if (!ids.count (id))
					continue;
				found.insert (id);
			}
			auto d = readNote (n, pctx);
			if (d.start >= from - 1e-9 && d.start < to - 1e-9 && (pitches.empty () || pitches.count (d.pitch)))
				v.push_back ({n, p->po, d});
		}
	}
	if (byId && found.size () != ids.size ())
	{
		std::string missing;
		int k = 0;
		for (auto& id : ids)
			if (!found.count (id) && k++ < 5)
				missing += (missing.empty () ? "" : ", ") + id;
		throw std::runtime_error (std::to_string (ids.size () - found.size ()) + " of the given notes are not on track '" +
		                          Session::name (t.po) + "' any more (" + missing + (k > 5 ? ", ..." : "") +
		                          "): they were moved, replaced or deleted, or belong to another track. Nothing was changed; "
		                          "read get_selection or get_notes again.");
	}
	return v;
}

/** A lyric is a separate score event keyed by onset. Protect against collisions
 *  with both selected and unselected notes, including at the MIDI export grid. */
json applyNoteChanges (Session& s, std::vector<NoteRef>& notes, std::vector<NoteData>& changed,
                       const char* label, const TimeMap& tm)
{
	Edit e (s);
	int moved = 0, protectedStarts = 0;
	bool replaced = false;
	std::map<FUnknown*, std::map<FUnknown*, size_t>> selected;
	for (size_t i = 0; i < notes.size (); ++i)
		selected[notes[i].part][notes[i].note] = i;
	for (auto& [part, indices] : selected)
	{
		auto ctx = partCtx (s, part);
		struct Word { FUnknown* event; Lyric lyric; double at; };
		std::vector<Word> words;
		for (auto* ev : Session::children (part))
			if (Lyric lyric; readLyric (ev, lyric))
				words.push_back ({ev, lyric, Session::start (ev, ctx.ctx)});
		if (words.empty ())
			continue;
		struct Onset { double at, target; size_t index; Word* word; };
		std::vector<Onset> starts;
		for (auto* n : notesOf (part))
		{
			double at = readNote (n, ctx).start;
			auto it = indices.find (n);
			size_t i = it == indices.end () ? notes.size () : it->second;
			starts.push_back ({at, i == notes.size () ? at : changed[i].start, i, nullptr});
		}
		std::sort (starts.begin (), starts.end (), [] (const Onset& a, const Onset& b) { return a.at < b.at; });
		for (auto& w : words)
		{
			auto it = std::lower_bound (starts.begin (), starts.end (), w.at - kPositionSlackS,
			                            [] (const Onset& a, double t) { return a.at < t; });
			if (it != starts.end () && std::fabs (it->at - w.at) < kPositionSlackS)
				it->word = &w;
		}
		// Restore the original onset of a colliding pair. Walk back if this
		// creates a new collision. Each moving onset can be restored only once.
		auto keep = [&] (Onset& x) {
			if (x.index == notes.size () || x.target == x.at)
				return false;
			auto& d = changed[x.index];
			d.end += x.at - x.target;
			d.start = x.target = x.at;
			++protectedStarts;
			return true;
		};
		auto tick = [&] (double sec) { return std::llround (tm.secondsToBeats (sec) * MidiFile::kWritePpq); };
		for (size_t i = 1; i < starts.size (); )
		{
			auto& a = starts[i - 1];
			auto& b = starts[i];
			if ((a.word || b.word) && (tick (a.target) >= tick (b.target) || b.at - a.at < kPositionSlackS))
			{
				bool reset = keep (a);
				reset |= keep (b);
				if (reset && i > 1)
				{
					--i;
					continue;
				}
			}
			++i;
		}
		for (auto& x : starts)
			if (x.word && std::fabs (x.at - x.target) >= 1e-7)
			{
				e.remove (ctx.ctx, x.word->event);
				e.insert (ctx.ctx, makeLyric (s, ctx, x.target, x.word->lyric));
			}
	}
	for (size_t i = 0; i < notes.size (); ++i)
	{
		auto& a = notes[i].d;
		auto& b = changed[i];
		if (std::fabs (a.start - b.start) < 1e-7 && std::fabs (a.end - b.end) < 1e-7 && a.velocity == b.velocity)
			continue;
		auto pctx = partCtx (s, notes[i].part);
		if (std::fabs (a.start - b.start) < 1e-7 && std::fabs (a.end - b.end) < 1e-7)
			e.setVelocity (qiNoRef (notes[i].note, CubaseHost::kMidiEventIID), pctx.ctx, b.velocity);
		else
		{
			e.remove (pctx.ctx, notes[i].note);
			auto* replacement = makeNote (s, pctx, b);
			e.insert (pctx.ctx, replacement);
			copyNoteAttributes (e, notes[i].part, notes[i].note, replacement);
			replaced = true;
		}
		++moved;
	}
	e.commit (label);
	json result = {{"notes", notes.size ()}, {"changed", moved}, {"note_ids_changed", replaced}};
	if (protectedStarts)
		result["starts_kept_for_lyrics"] = protectedStarts;
	return result;
}

} // namespace

double gridBeats (const json& g) { return parseGrid (g); }

/** the nearest grid point, counted from the bar line; the next bar line counts too (in 7/8 with a quarter grid a
    note just before it belongs there, not to the bar's last quarter). k: the grid step in its bar */
static double snapToGrid (const TimeMap& tm, double beats, double grid, double& k)
{
	double bar = tm.barStartBeats (beats + 1e-9);
	k = std::round ((beats - bar) / grid);
	double pos = bar + k * grid;
	double next = bar + tm.barLengthBeats (bar + 1e-9);
	if (std::fabs (next - beats) < std::fabs (pos - beats) || pos > next + 1e-9)
	{
		pos = next;
		k = 0;
	}
	return pos;
}

json quantizeNotes (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		requireMidiTrack (t);
		double grid = parseGrid (args.value ("grid", json ("1/16")));
		double strength = std::clamp (strictNumber (args.value ("strength", json (1)), "strength"), 0.0, 1.0);
		double swing = std::clamp (strictNumber (args.value ("swing", json (0)), "swing"), 0.0, 1.0);
		bool ends = args.value ("ends", false);
		auto notes = notesInRange (s, t, args, tm);
		std::vector<NoteData> out;
		for (auto& n : notes)
		{
			NoteData d = n.d;
			double sb = tm.secondsToBeats (d.start), eb = tm.secondsToBeats (d.end);
			double k = 0;
			double target = snapToGrid (tm, sb, grid, k);
			if (swing > 0 && ((long long)k & 1))
				target += swing * grid / 3.0; // 100 % = triplet feel
			double ns = sb + strength * (target - sb);
			double ne = ns + (eb - sb);
			if (ends)
			{
				double len = std::max (grid, std::round ((eb - sb) / grid) * grid);
				ne = ns + (eb - sb) + strength * (len - (eb - sb));
			}
			d.start = tm.beatsToSeconds (ns);
			d.end = tm.beatsToSeconds (ne);
			out.push_back (d);
		}
		json r = applyNoteChanges (s, notes, out, "MCP: Quantisieren", tm);
		r["grid_beats"] = grid;
		return r;
	});
}

namespace {
/** audio events of an audio track (audio parts, which hold events of their own, are left out and counted) */
std::vector<Node*> audioEventsOf (Node& t, int* containers = nullptr)
{
	if (t.kind != Kind::Track || t.type != "audio")
		throw std::runtime_error ("track '" + Session::name (t.po) + "' is not an audio track");
	std::vector<Node*> v;
	for (auto& p : t.children ())
		if (qiNoRef (p.po, CubaseHost::kAudioEvent2IID))
			v.push_back (&p);
		else if (p.kind == Kind::AudioPart && containers)
			++*containers;
	return v;
}
} // namespace

json audioSpan (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		auto ctx = s.context (t.po);
		double a = 1e300, b = -1e300;
		for (auto p : audioEventsOf (t))
			a = std::min (a, Session::start (p->po, ctx)), b = std::max (b, Session::end (p->po, ctx));
		if (args.contains ("from"))
			a = std::max (a, tm.parsePosition (args["from"]));
		if (args.contains ("to"))
			b = std::min (b, tm.parsePosition (args["to"]));
		if (!(b > a))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio events in the range");
		return json {{"from_s", a}, {"to_s", b}, {"track", idOf ("trk_", t.po)}};
	});
}

json quantizeAudio (const json& args, const TimeMap& tm, const std::vector<std::pair<double, double>>& onsets)
{
	std::vector<Probe> probes;
	json r = run ([&] {
		Session s;
		probes = takeProbes (s);
		Node& t = s.track (args.value ("track", json ()));
		auto ctx = s.context (t.po);
		double grid = parseGrid (args.value ("grid", json ("1/16")));
		double strength = std::clamp (strictNumber (args.value ("strength", json (1)), "strength"), 0.0, 1.0);
		double swing = std::clamp (strictNumber (args.value ("swing", json (0)), "swing"), 0.0, 1.0);
		bool dry = args.value ("dry_run", false);
		std::string gaps = args.value ("gaps", "stretch");
		if (gaps != "stretch" && gaps != "silent")
			throw std::runtime_error ("gaps: \"stretch\" or \"silent\"");
		double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e300;
		double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e300;
		const double preroll = 0.005, minSlice = 0.02, fadeLen = 0.003;
		// measured corrections of a previous pass (tools.cpp): [attack target in s, shift in s]. Cubase's time
		// stretch moves an attack by up to a few ms (élastique in Pro less, Elements' algorithm more, and not in
		// proportion to the ratio); a stretched slice whose attack target is listed is placed that much later.
		std::vector<std::pair<double, double>> corrections;
		if (args.contains ("_corrections") && args["_corrections"].is_array ())
			for (auto& c : args["_corrections"])
				if (c.is_array () && c.size () == 2)
					corrections.push_back ({c[0].get<double> (), c[1].get<double> ()});
		auto target = [&] (double sec) {
			double sb = tm.secondsToBeats (sec);
			double k = 0;
			double tb = snapToGrid (tm, sb, grid, k);
			if (swing > 0 && ((long long)k & 1))
				tb += swing * grid / 3.0;
			return tm.beatsToSeconds (tm.secondsToBeats (sec) + strength * (tb - sb));
		};
		int containers = 0;
		auto events = audioEventsOf (t, &containers);

		struct Hit { double at, rise, to; };
		// att: where the slice's attack is, from its start (0: no attack of its own); r: its stretch ratio
		struct Slice { Node* ev; double srcA, srcB, newA, newB, att; double fadeIn = 0, fadeOut = 0, r = 1, f0 = 1; FUnknown* made = nullptr;
		               double plannedA = 0; }; // plannedA: the start without a measured correction
		std::vector<Slice> slices;
		json hits = json::array ();
		int merged = 0;
		bool fadeBlocked = false;
		for (auto ev : events)
		{
			const double left = Session::start (ev->po, ctx), right = Session::end (ev->po, ctx);
			const double a = std::max (left, from), b = std::min (right, to);
			if (b - a < minSlice)
				continue;
			// the event's attacks in the range, in order; two that land on the same grid point stay one slice
			std::vector<Hit> hs;
			for (auto& o : onsets)
			{
				if (o.first < std::max (a, from) - 1e-9 || o.first >= std::min (b, to) || o.first > b - minSlice)
					continue;
				Hit h {o.first, o.second, std::clamp (target (o.first), from, to - 0.005)};
				if (!hs.empty () && h.to < hs.back ().to + minSlice)
				{
					++merged;
					continue;
				}
				hs.push_back (h);
			}
			if (!strength || std::none_of (hs.begin (), hs.end (), [] (const Hit& h) { return std::fabs (h.to - h.at) > 1e-9; }))
			{
				for (const auto& h : hs)
					hits.push_back ({{"at", tm.format (h.at)}, {"to", tm.format (h.at)}, {"shift_ms", 0}, {"rise_db", std::round (h.rise * 10) / 10}});
				continue;
			}
			auto ae = qiNoRef (ev->po, CubaseHost::kAudioEvent2IID);
			if (left + vcall<double> (ae, AudioSlot::FadeIn, ctx) > a + 1e-9 ||
			    right - vcall<double> (ae, AudioSlot::FadeOut, ctx) < b - 1e-9)
			{
				if (!dry)
					throw std::runtime_error ("quantize_audio: range intersects an event fade; narrow the range to preserve it");
				// Timing analysis is read-only, including on slices faded by an earlier pass.
				// Report the attacks but do not propose edits that would discard a fade.
				fadeBlocked = true;
				for (const auto& h : hs)
					hits.push_back ({{"at", tm.format (h.at)}, {"to", tm.format (h.to)},
					                 {"shift_ms", std::round ((h.to - h.at) * 10000) / 10}, {"rise_db", std::round (h.rise * 10) / 10}});
				continue;
			}
			// slice borders just before each attack; an attack at the event start moves the first slice
			std::vector<std::pair<double, double>> cuts; // (border, shift)
			double shift0 = 0, att0 = 0;
			for (auto& h : hs)
			{
				double c = h.at - preroll;
				if (c < a + minSlice)
					shift0 = h.to - h.at, att0 = std::max (0.0, h.at - a);
				else if (cuts.empty () || c > cuts.back ().first + minSlice)
					cuts.push_back ({c, h.to - h.at});
				else
					++merged;
				hits.push_back ({{"at", tm.format (h.at)}, {"to", tm.format (h.to)},
				                 {"shift_ms", std::round ((h.to - h.at) * 10000) / 10}, {"rise_db", std::round (h.rise * 10) / 10}});
			}
			double segA = a, sh = shift0;
			for (size_t i = 0; i <= cuts.size (); ++i)
			{
				double segB = i < cuts.size () ? cuts[i].first : b;
				const double start = std::max (from, segA + sh);
				slices.push_back ({ev, segA, segB, start, std::min (to, segB + sh), i == 0 ? att0 : preroll});
				if (i < cuts.size ())
					segA = cuts[i].first, sh = cuts[i].second;
			}
		}
		// neighbouring slices of one event never overlap: a slice that a moved one covers shrinks, one left
		// shorter than 5 ms (e.g. the silence before an attack that moved earlier) goes away
		auto sameEventNext = [&] (size_t i) { return i + 1 < slices.size () && slices[i + 1].ev == slices[i].ev; };
		for (bool again = true; again;)
		{
			again = false;
			for (size_t i = 0; i < slices.size (); ++i)
				if (sameEventNext (i) && slices[i].newB > slices[i + 1].newA)
					slices[i].newB = slices[i + 1].newA;
			for (size_t i = 0; i < slices.size (); ++i)
				if (slices[i].newB - slices[i].newA < 0.005)
				{
					slices.erase (slices.begin () + i);
					again = true;
					break;
				}
		}
		// gaps: "silent" leaves them (playing on would bring in the next attack); "stretch" time-stretches each
		// slice to end where the next one starts, like Cubase's closing of gaps, and compresses one that a
		// moved slice would cut short. Its attack stays on its target: the slice starts att * r before it.
		// From the last slice of an event backwards, so each one knows where its successor finally starts.
		int stretched = 0;
		double maxR = 1, minR = 1;
		json targets = json::array (); // the attack targets of the stretched slices, for the measured correction
		if (gaps == "stretch")
			for (size_t i = slices.size (); i-- > 0;)
			{
				Slice& x = slices[i];
				if (!sameEventNext (i))
					continue; // the last slice of an event keeps its length
				// the ratio comes from the planned positions only, so a correction moves the stretched slice as it is:
				// Elements' stretch places the attack differently for a slightly different ratio
				const Slice& y = slices[i + 1];
				double next = y.r != 1 ? y.plannedA : y.newA, len = x.srcB - x.srcA;
				const double target = x.newA + x.att; // the attack's target
				if (len - x.att < 0.005)
					continue;
				double r = std::clamp ((next - target) / (len - x.att), 0.5, 2.0);
				if (std::fabs (r - 1.0) < 1e-4)
					continue;
				double shift = 0;
				for (auto& c : corrections)
					if (std::fabs (c.first - target) < 0.002)
						shift = c.second;
				x.r = r;
				x.plannedA = target - x.att * r;
				x.newA = std::max (from, x.plannedA + shift);
				x.newB = std::min ({x.newA + len * r, y.newA, to}); // never into the next slice
				++stretched, maxR = std::max (maxR, r), minR = std::min (minR, r);
				targets.push_back (target);
			}
		for (size_t i = 0; i + 1 < slices.size (); ++i)
		{
			Slice& x = slices[i];
			Slice& y = slices[i + 1];
			if (x.ev != y.ev)
				continue;
			if (std::fabs ((y.newA - y.srcA) - (x.newA - x.srcA)) > 1e-9 || x.r != 1 || y.r != 1)
				x.fadeOut = fadeLen, y.fadeIn = fadeLen;
		}
		// Keep the exterior fragments out of overlap removal, stretching and crossfades.
		std::vector<Slice> bounded;
		for (size_t i = 0; i < slices.size (); ++i)
		{
			const auto& x = slices[i];
			if (x.newB <= x.newA)
				throw std::runtime_error ("quantize_audio: correction exceeds the selected range");
			if (!i || !sameEventNext (i - 1))
			{
				double left = Session::start (x.ev->po, ctx);
				if (left < from)
					bounded.push_back ({x.ev, left, from, left, from, 0});
			}
			bounded.push_back (x);
			if (!sameEventNext (i))
			{
				double right = Session::end (x.ev->po, ctx);
				if (right > to)
					bounded.push_back ({x.ev, to, right, to, right, 0});
			}
		}
		slices.swap (bounded);
		json res = {{"onsets", hits.size ()}, {"slices", slices.size ()}, {"grid_beats", grid}, {"gaps", gaps}};
		if (fadeBlocked)
			res["cannot_apply"] = "range intersects an event fade; narrow the range to preserve it";
		if (stretched)
		{
			res["stretched"] = {{"slices", stretched}, {"min", std::round (minR * 1000) / 1000}, {"max", std::round (maxR * 1000) / 1000}};
			res["_targets"] = targets;
		}
		if (merged)
			res["onsets_merged"] = merged;
		if (containers)
			res["audio_parts_skipped"] = containers;
		json shown = json::array ();
		for (size_t i = 0; i < hits.size () && i < 64; ++i)
			shown.push_back (hits[i]);
		res["hits"] = shown;
		if (hits.size () > 64)
			res["hits_truncated"] = true;
		if (dry || slices.empty ())
		{
			res["changed"] = false;
			return res;
		}
		{
			// every slice is a copy of its event (same clip, volume); the event itself goes away
			Edit e (s);
			std::vector<FUnknown*> originals;
			for (auto& x : slices)
			{
				FUnknown* po = x.ev->po;
				if (originals.empty () || originals.back () != po)
					originals.push_back (po);
				double evA = Session::start (po, ctx), evB = Session::end (po, ctx);
				auto ae = qiNoRef (po, CubaseHost::kAudioEvent2IID);
				double off = std::max (0.0, vcall<double> (po, Slot::Offset, ctx));
				x.made = cloneAudioEvent (po);
				auto rae = qiNoRef (x.made, CubaseHost::kAudioEvent2IID);
				double len = x.srcB - x.srcA, srcOff = off + (x.srcA - evA);
				vcall<int32> (x.made, Slot::SetStart, ctx, x.newA, (FUnknown*)nullptr);
				vcall<int32> (x.made, Slot::SetEnd, ctx, x.r != 1 ? x.newA + len : x.newB, (FUnknown*)nullptr);
				vcall<int32> (x.made, Slot::SetOffset, ctx, srcOff, (FUnknown*)nullptr);
				// the event's own fades stay at its outer ends
				double fin = x.srcA <= evA + 1e-9 ? vcall<double> (ae, AudioSlot::FadeIn, ctx) : x.fadeIn;
				double fout = x.srcB >= evB - 1e-9 && x.newB - x.newA >= x.srcB - x.srcA - 1e-9 ? vcall<double> (ae, AudioSlot::FadeOut, ctx) : x.fadeOut;
				vcall<int32> (rae, AudioSlot::SetFadeIn, ctx, fin, (FUnknown*)nullptr);
				vcall<int32> (rae, AudioSlot::SetFadeOut, ctx, fout, (FUnknown*)nullptr);
				e.insert (ctx, x.made);
				if (x.r != 1)
				{ // as update_events stretches: the stretch command, then offset and end scaled by the same ratio
					x.f0 = stretchOf (ae);
					e.setStretch (rae, ctx, x.f0 * x.r);
					if (srcOff > 1e-9) // the offset first: setting it moves the end along
						e.setOffset (x.made, ctx, srcOff * x.r);
					e.setEnd (x.made, ctx, x.newB);
				}
			}
			for (auto po : originals)
				e.remove (ctx, po);
			e.commit ("MCP: Audio quantisieren");
		}
		json ids = json::array ();
		for (auto& x : slices)
		{
			FUnknown* po = x.made;
			double a = Session::start (po, ctx), b = Session::end (po, ctx);
			if (std::fabs (a - x.newA) > 1e-6 || std::fabs (b - x.newB) > 1e-6)
				throw std::runtime_error ("Cubase did not place the slice at " + tm.format (x.newA) + " as asked (undo to restore)");
			if (x.r != 1 && std::fabs (stretchOf (qiNoRef (po, CubaseHost::kAudioEvent2IID)) - x.f0 * x.r) > 1e-4)
				throw std::runtime_error ("Cubase did not stretch the slice at " + tm.format (x.newA) + " (undo to restore)");
			ids.push_back (idOf ("prt_", po));
		}
		res["ids"] = ids;
		res["changed"] = true;
		res["undo_steps"] = 1;
		return res;
	});
	settle (probes, r);
	return r;
}

json humanizeNotes (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		requireMidiTrack (t);
		double timingMs = std::max (0.0, strictNumber (args.value ("timing_ms", json (10)), "timing_ms"));
		double velAmt = std::max (0.0, strictNumber (args.value ("velocity", json (8)), "velocity"));
		double lenPct = std::clamp (strictNumber (args.value ("length_pct", json (0)), "length_pct"), 0.0, 50.0);
		Rng rng (args.value ("seed", uint64_t (1)));
		auto notes = notesInRange (s, t, args, tm);
		std::vector<NoteData> out;
		for (auto& n : notes)
		{
			NoteData d = n.d;
			double len = d.end - d.start;
			double dt = rng.bell () * timingMs / 1000.0;
			d.start = std::max (0.0, d.start + dt);
			len *= 1.0 + rng.bell () * lenPct / 100.0;
			d.end = d.start + std::max (0.005, len);
			d.velocity = std::clamp ((int)std::lround (d.velocity + rng.bell () * velAmt), 1, 127);
			out.push_back (d);
		}
		(void)tm;
		return applyNoteChanges (s, notes, out, "MCP: Humanisieren", tm);
	});
}

//------------------------------------------------------------------------
// Mixer: a track's channel strip (volume, pan, mute, solo)
//------------------------------------------------------------------------
namespace {

/** Set a Binding value the way a UI control does: beginEdit, set, performEdit, endEdit.
 *  The setters alone only change the model; performEdit is what hands the value to its
 *  owner (audio engine, plug-in, automation state). Without it a mute lights the button
 *  but stays inaudible. */
template <typename T>
void editValue (void* v, const Abi::Method& setSlot, T value)
{
	vcall<void> (v, MixSlot::BeginEdit);
	vcall<void> (v, setSlot, value);
	vcall<void> (v, MixSlot::PerformEdit);
	vcall<void> (v, MixSlot::EndEdit, (int32)0);
}

struct Strip
{
	void* volume = nullptr; // VSTVolumeValue
	void* pan = nullptr;    // VstParamValue, normalized 0..1 (0.5 = centre)
	void* mute = nullptr;
	void* solo = nullptr;
};

/** Channel strip values of a track, or false when the track has no audio channel (MIDI, folder, marker ...). */
/** A track's mixer channel object (VST or MIDI channel), or nullptr; its class name in lower case. */
void* trackChannel (Node& t, std::string* cls = nullptr)
{
	if (t.kind != Kind::Track)
		return nullptr;
	void* itrack = Introspect::subobject (t.po, "Steinberg::ITrack");
	void* ch = itrack ? vcall<void*> (itrack, MixSlot::Channel) : nullptr;
	if (!ch)
		return nullptr;
	std::string name = Introspect::className (ch);
	for (auto& c : name)
		c = (char)tolower ((unsigned char)c);
	if (cls)
		*cls = name;
	return name.find ("channel") == std::string::npos ? nullptr : ch;
}

/** IController of a track's VST mixer channel (audio, instrument, group), or nullptr. */
void* channelController (Node& t)
{
	std::string cls;
	void* ch = trackChannel (t, &cls);
	if (!ch || cls.find ("vst") == std::string::npos)
		return nullptr; // only VST audio/instrument/group channels have these values
	return Introspect::subobject (ch, "Steinberg::IController");
}

void* lookupValue (void* ctl, const std::string& name, const char* wantCls)
{
	void* v = vcall<void*> (ctl, MixSlot::Lookup, name.c_str ());
	if (v && wantCls && Introspect::className (v).find (wantCls) == std::string::npos)
		return nullptr;
	return v;
}

bool stripOf (Node& t, Strip& out)
{
	void* ctl = channelController (t);
	if (!ctl)
		return false;
	auto look = [&] (const char* n, const char* wantCls) -> void* {
		void* v = vcall<void*> (ctl, MixSlot::Lookup, n);
		if (v && wantCls && Introspect::className (v).find (wantCls) == std::string::npos)
			return nullptr;
		return v;
	};
	out.volume = look ("volume", "VSTVolumeValue");
	out.pan = look ("panner/PanPosCenterX", "VstParamValue");
	out.mute = look ("mute", nullptr);
	out.solo = look ("solo", nullptr);
	return out.volume != nullptr;
}

std::string valueString (void* value);
json shownNumber (void* v);
float parsedNormalized (void* v, const std::string& text, bool* understood);
int busTag (void* bus, const json& dest, const std::string& what);
void setBus (void* bus, int value, const std::string& what);
void chooseBus (void* bus, const json& dest, const std::string& what);

double gainToDb (double g) { return g <= 1e-6 ? -INFINITY : 20.0 * std::log10 (g); }

/** a level in dB: a number, a number as text ("-6", "-6 dB"), or "-inf" for silence. Any other text is an error
    (it used to mean silence, so a typo muted the channel). */
double parseDb (const json& v)
{
	if (v.is_string ())
	{
		std::string t = v.get<std::string> ();
		std::string l;
		for (char c : t)
			if (c != ' ')
				l += (char)std::tolower ((unsigned char)c);
		if (l == "-inf" || l == "-infdb" || l == "-infinity")
			return -INFINITY;
		if (l.size () > 2 && l.compare (l.size () - 2, 2, "db") == 0)
			l.resize (l.size () - 2);
		size_t used = 0;
		double d = 0;
		try { d = std::stod (l, &used); } catch (...) { used = 0; }
		if (used == 0 || used != l.size () || !std::isfinite (d))
			throw std::runtime_error ("not a level in dB: '" + t + "' (a number, or \"-inf\" for silence)");
		return d;
	}
	if (!v.is_number () || !std::isfinite (v.get<double> ()))
		throw std::runtime_error ("not a level in dB: " + v.dump (-1, ' ', false, json::error_handler_t::replace));
	return v.get<double> ();
}
/** Reads for the recovery of a change (internal argument "_exact", not in the schemas): levels, pan and normalized
    values come unrounded, so putting them back restores the very value, not the one rounded for display. */
thread_local bool tExact = false;
struct ExactScope
{
	bool old;
	explicit ExactScope (const json& args) : old (tExact) { tExact = tExact || (args.is_object () && args.value ("_exact", false) == true); }
	~ExactScope () { tExact = old; }
};
double round1 (double v) { return tExact ? v : std::round (v * 10.0) / 10.0; }

void* iface (void* obj, const char* base);

json stripJson (Node& t, const Strip& st)
{
	json j = {{"track", Session::name (t.po)}, {"id", idOf ("trk_", t.po)}};
	double db = gainToDb (vcall<float> (st.volume, MixSlot::GetGain));
	j["volume_db"] = std::isfinite (db) ? json (round1 (db)) : json ("-inf");
	if (st.pan)
	{
		double pan = (vcall<float> (st.pan, MixSlot::GetNormalized) - 0.5) * 200.0;
		j["pan"] = tExact ? pan : std::round (pan);
	}
	if (st.mute)
		j["mute"] = vcall<int32> (st.mute, MixSlot::GetValue) != 0;
	if (st.solo)
		j["solo"] = vcall<int32> (st.solo, MixSlot::GetValue) != 0;
	if (void* ctl = channelController (t))
	{
		if (void* out = lookupValue (ctl, "outputBus", "VSTBusValue"))
			j["output"] = vcall<int32> (out, MixSlot::GetValue) != 0 ? json (valueString (out)) : json (nullptr);
		if (void* d = lookupValue (ctl, "userDelay", nullptr))
			j["delay_ms"] = shownNumber (d);
		// the track's R and W buttons (one switch each for all of the channel's lanes)
		if (void* r = lookupValue (ctl, "readEnable", nullptr))
		{
			j["automation_read"] = vcall<int32> (r, MixSlot::GetValue) != 0;
			if (j["automation_read"].get<bool> ())
				if (void* itrack = iface (t.po, "Steinberg::ITrack"))
					if (void* au = vcall<void*> (itrack, AutoSlot::Automation))
					{ // with R on, playback moves these from their lanes (looked up only, never created)
						json follows = json::array ();
						for (int k = 0; k < 3; ++k)
							if (vcall<void*> (au, AutoSlot::TrackFor, (int32)k, (int32)0))
								follows.push_back (k == 0 ? "volume" : k == 1 ? "pan" : "mute");
						if (!follows.empty ())
							j["follows_automation"] = follows;
					}
		}
		if (void* w = lookupValue (ctl, "writeEnable", nullptr))
			j["automation_write"] = vcall<int32> (w, MixSlot::GetValue) != 0;
	}
	return j;
}

} // namespace

namespace {
struct MenuEntry;
std::vector<std::string> outputChoices (void* bus);
}

json getMixer (const json& args)
{
	return run ([&] {
		ExactScope exact (args);
		Session s (Session::Tree::Tracks);
		std::vector<Node*> sel;
		if (args.contains ("track"))
			sel.push_back (&s.track (args["track"]));
		else
			sel = s.tracks ();
		json channels = json::array ();
		json without = json::array ();
		for (auto t : sel)
		{
			Strip st;
			if (stripOf (*t, st))
			{
				channels.push_back (stripJson (*t, st));
				// one channel asked for: where its output can go (as set_mixer's 'output' takes it)
				if (args.contains ("track"))
					if (void* ctl = channelController (*t))
						if (void* out = lookupValue (ctl, "outputBus", "VSTBusValue"))
							channels.back ()["output_choices"] = outputChoices (out);
				continue;
			}
			if (t->kind == Kind::Track)
				without.push_back (Session::name (t->po));
		}
		json out = {{"channels", channels}};
		if (!without.empty ())
			out["no_audio_channel"] = without;
		return out;
	});
}

// CreateTracks defaults to mono even for a stereo event. Use the channel's
// explicit format command, never a blind toggle on an existing user track.
// Cubase asks before it changes a channel's format, even of an empty one. The track was created by the same
// import, so the question is confirmed here; the user's preference for that question stays as it is.
json configureImportedAudio (const json& track, int channels)
{
	OwnQuestion question;
	return run ([&] {
		Session s;
		Node& t = s.track (track);
		void* ctl = t.type == "audio" ? channelController (t) : nullptr;
		if (!ctl)
			throw std::runtime_error ("imported track has no audio channel");
		auto state = [&] () {
			auto* v = lookupValue (ctl, "toggleChannelArrangementValue", nullptr);
			return v ? vcall<int32> (v, MixSlot::GetValue) : -1;
		};
		int before = state ();
		if (before != channels - 1)
		{
			auto* cmd = lookupValue (ctl, channels == 2 ? "stereoChannelArrangementValue" : "monoChannelArrangementValue", nullptr);
			if (!cmd)
				throw std::runtime_error ("imported track has no channel format control");
			question.during ([&] { editValue (cmd, MixSlot::SetValue, (int32)1); });
		}
		// after a refusal the control still shows the format asked for, the channel keeps the one it had
		int after = question.refused () ? before : state ();
		json result = {{"requested_channels", channels}, {"verified", after == channels - 1}};
		if (after == 0 || after == 1)
			result["channels"] = after + 1;
		if (after != channels - 1)
			result["warning"] = after == 0 && channels == 2
			                        ? "Cubase kept the new track mono, so left and right are mixed together. Set its channel to stereo in Cubase, or undo the import."
			                        : "Could not verify the imported channel format. Check the track before mixing.";
		return result;
	});
}

json setMixer (const json& args)
{
    auto result = run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		Strip st;
		if (!stripOf (t, st))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio mixer channel (MIDI tracks: use write_controllers with volume/pan)");
		// Resolve every control and menu item on this same UI turn before editing.
		std::vector<std::function<void ()>> apply;
		auto planSwitch = [&] (void* control, const char* field) {
			if (!control) throw std::runtime_error (std::string ("channel has no ") + field);
			int32 value = args.at (field).get<bool> () ? 1 : 0;
			apply.emplace_back ([=] { editValue (control, MixSlot::SetValue, value); });
		};
		if (args.contains ("volume_db"))
		{
			const json& v = args["volume_db"];
			double db = parseDb (v);
			if (db > 6.0)
				throw std::runtime_error ("volume_db: at most +6 dB");
			float gain = (!std::isfinite (db) || db <= -120.0) ? 0.0f : (float)std::pow (10.0, db / 20.0);
			apply.emplace_back ([=] { editValue (st.volume, MixSlot::SetGain, gain); });
		}
		if (args.contains ("pan"))
		{
			if (!st.pan)
				throw std::runtime_error ("this channel has no stereo panner");
			double p = strictNumber (args.at ("pan"), "pan");
			if (std::abs (p) > 100) throw std::runtime_error ("pan: expected -100..100");
			apply.emplace_back ([=] { editValue (st.pan, MixSlot::SetNormalized, (float)(0.5 + p / 200.0)); });
		}
		if (args.contains ("mute")) planSwitch (st.mute, "mute");
		if (args.contains ("solo")) planSwitch (st.solo, "solo");
		if (args.contains ("output"))
		{
			void* out = lookupValue (channelController (t), "outputBus", "VSTBusValue");
			if (!out)
				throw std::runtime_error ("this channel has no output routing");
			int tag = busTag (out, args["output"], "output");
			apply.emplace_back ([=] { setBus (out, tag, "output"); });
		}
		if (args.contains ("delay_ms"))
		{
			void* d = lookupValue (channelController (t), "userDelay", nullptr);
			if (!d)
				throw std::runtime_error ("this channel has no track delay control");
			double ms = strictNumber (args.at ("delay_ms"), "delay_ms");
			if (std::abs (ms) > 800.0)
				throw std::runtime_error ("delay_ms: expected -800..800 ms");
			char buf[32];
			std::snprintf (buf, sizeof (buf), "%.2f", ms);
			bool ok = false;
			float target = parsedNormalized (d, buf, &ok);
			if (!ok)
			{
				std::snprintf (buf, sizeof (buf), "%.2f ms", ms);
				target = parsedNormalized (d, buf, &ok);
			}
			if (!ok)
				throw std::runtime_error ("delay_ms: Cubase rejected value '" + std::string (buf) + "'");
			apply.emplace_back ([=] { editValue (d, MixSlot::SetNormalized, target); });
		}
		for (const char* k : {"automation_read", "automation_write"})
			if (args.contains (k))
			{ // R / W: through the channel's Binding value with the edit protocol, as a click on the button
				if (!args[k].is_boolean ())
					throw std::runtime_error (std::string (k) + ": true or false");
				void* v = lookupValue (channelController (t), k == std::string ("automation_read") ? "readEnable" : "writeEnable", nullptr);
				if (!v)
					throw std::runtime_error (std::string ("this channel has no automation ") + (k[11] == 'r' ? "read" : "write") + " switch");
				planSwitch (v, k);
			}
		for (auto& write : apply) write ();
		return stripJson (t, st);
	});
    // A transport stop can leave Cubase flushing its write pass. If W is
    // still armed, finish disarming just that switch on a fresh UI turn.
    // Never replay other mixer changes or re-arm a track automatically.
    if (args.contains ("automation_write") && !result.contains ("error")) {
        const bool wanted = args.at ("automation_write").get<bool> ();
        for (int attempt = 0; !wanted && result.value ("automation_write", true) && attempt < 4; ++attempt) {
            const auto id = result.at ("id");
            std::this_thread::sleep_for (std::chrono::milliseconds (15));
            result = run ([&] {
                Session s;
                Node& t = s.track (id);
                Strip st;
                if (!stripOf (t, st)) throw std::runtime_error ("automation write: channel disappeared");
                auto* w = lookupValue (channelController (t), "writeEnable", nullptr);
                if (!w) throw std::runtime_error ("automation write: switch unavailable");
                if (vcall<int32> (w, MixSlot::GetValue))
                    editValue (w, MixSlot::SetValue, (int32)0);
                return stripJson (t, st);
            });
            if (result.contains ("error")) return result;
        }
        if (!result.contains ("automation_write") || result.at ("automation_write") != wanted)
            return json {{"error", wanted ? "Cubase did not enable automation write" : "Automation write is still enabled after the disarm request"}};
    }
    return result;
}

json soloOnly (const json& tracks, json& recovery)
{
	return run ([&] {
		Session s;
		if (!tracks.is_array () || tracks.empty ())
			throw std::runtime_error ("tracks: a list of track names or ids");
		std::set<void*> want;
		for (auto& id : tracks)
		{
			Node& t = s.track (id);
			if (t.type == "output" || t.type == "input")
				throw std::runtime_error ("'" + Session::name (t.po) + "' is an output or input bus: leave out 'tracks' to hear the whole mix");
			Strip st;
			if (!stripOf (t, st) || !st.solo)
				throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio mixer channel to listen to");
			want.insert (t.po);
		}
		// every solo is read before anything is switched: soloing a track makes the groups and FX channels it feeds
		// follow it, and a state read after that would be restored as the user's
		struct Ch
		{
			std::string id;
			std::string name;
			void* solo;
			void* mute;
			bool on;
			bool wanted;
		};
		std::vector<Ch> chs;
		json before = json::object (), mutes = json::object (), targets = json::array (), buses = json::array ();
		for (auto t : s.tracks ())
		{
			// output and input buses show solo while anything feeding them is soloed; soloing one explicitly
			// makes everything routed to it audible, so they are never switched here
			bool bus = t->type == "output" || t->type == "input";
			Strip st;
			if (!stripOf (*t, st) || !st.solo)
				continue;
			Ch c {idOf ("trk_", t->po), Session::name (t->po), st.solo, st.mute, vcall<int32> (st.solo, MixSlot::GetValue) != 0,
			      want.count (t->po) != 0};
			before[c.id] = c.on;
			if (c.wanted) targets.push_back (c.id);
			if (c.mute) mutes[c.id] = vcall<int32> (c.mute, MixSlot::GetValue) != 0;
			if (bus) buses.push_back (c.id);
			else chs.push_back (c);
		}
		// Publish recovery before the first edit, including on partial setup failure.
		recovery = {{"project", idOf ("prj_", s.project)}, {"before", before}, {"mutes", mutes}, {"targets", targets}, {"buses", buses}};
		// solos that are not wanted go off first, then the tracks asked for go on; a channel that follows them
		// (an FX return they send to) is not touched, so it stays audible with them
		for (auto& c : chs)
			if (!c.wanted && vcall<int32> (c.solo, MixSlot::GetValue) != 0)
				editValue (c.solo, MixSlot::SetValue, (int32)0);
		// with no other solo on, the mute button is the track's own (while another channel is soloed Cubase shows the
		// rest as muted). Cubase plays a soloed channel even while it is muted: a muted track is left unsoloed, so it
		// stays silent as the mixer has it
		json names = json::array (), muted = json::array ();
		std::set<std::string> mutedIds;
		for (auto& c : chs)
			if (c.wanted && c.mute && vcall<int32> (c.mute, MixSlot::GetValue) != 0)
			{
				muted.push_back (c.name);
				mutedIds.insert (c.id);
			}
		for (auto& id : tracks) // in the order asked for
		{
			auto* po = s.track (id).po;
			if (!mutedIds.count (idOf ("trk_", po)))
				names.push_back (Session::name (po));
		}
		if (names.empty ())
		{
			for (auto& c : chs) // nothing to play: the solos go back as they were
				if (c.on && vcall<int32> (c.solo, MixSlot::GetValue) == 0)
					editValue (c.solo, MixSlot::SetValue, (int32)1);
			throw std::runtime_error ("every track asked for is muted in the mixer, so it plays nothing (mute is left as it is): unmute it or "
			                          "name other tracks");
		}
		for (auto& c : chs)
			if (c.wanted && !mutedIds.count (c.id) &&
			    vcall<int32> (c.solo, MixSlot::GetValue) == 0)
				editValue (c.solo, MixSlot::SetValue, (int32)1);
		for (auto& c : chs)
			recovery["applied"][c.id] = vcall<int32> (c.solo, MixSlot::GetValue) != 0;
		json out = {{"before", before}, {"tracks", names}};
		if (!muted.empty ())
			out["muted"] = muted;
		return out;
	});
}

json restoreSolo (const json& previous)
{
	json warnings = json::array ();
	if (previous.is_null ()) return warnings;
	const auto applied = previous.value ("applied", json::object ());
	std::map<std::string, bool> external;
	bool inspected = false;
	const auto& before = previous.at ("before");
	const auto& mutes = previous.at ("mutes");
	const auto buses = previous.at ("buses").get<std::set<std::string>> ();
	const auto targets = previous.at ("targets").get<std::set<std::string>> ();
	// The host can still be leaving the export dialog. Retry on separate main-thread
	// turns, outside the signal guard. Cancellation must not cancel recovery.
	std::string last;
	for (int attempt = 0; attempt < 12; ++attempt)
	{
		if (attempt) std::this_thread::sleep_for (std::chrono::milliseconds (50));
		auto result = run ([&] () -> json {
			Session s;
			if (idOf ("prj_", s.project) != previous.at ("project"))
				return {{"changed_project", true}};
			std::map<std::string, Strip> strips;
			for (auto* t : s.tracks ())
			{
				auto id = idOf ("trk_", t->po);
				if (!before.contains (id)) continue;
				Strip st;
				if (stripOf (*t, st) && st.solo) strips.emplace (id, st);
			}
			auto on = [] (void* v) { return vcall<int32> (v, MixSlot::GetValue) != 0; };
			if (!inspected)
			{
				for (auto& [id, st] : strips)
				{
					const bool live = on (st.solo);
					if (ProjectSafety::soloConflict (applied, id, live))
					{
						external[id] = live;
						warnings.push_back (id + ": solo changed during export, kept current setting");
					}
				}
				inspected = true;
			}
			// Clear temporary solos first. Derived mutes follow Cubase's solo graph.
			// Never turn a derived mute into a permanent manual mute.
			for (int pass = 0; pass < 3; ++pass)
				for (auto& [id, st] : strips)
				{
					if (buses.count (id)) continue;
					bool wanted = external.count (id) ? external.at (id) : before.at (id).get<bool> ();
					if ((wanted ? 2 : targets.count (id) ? 0 : 1) != pass) continue;
					if (on (st.solo) != wanted)
						editValue (st.solo, MixSlot::SetValue, (int32)wanted);
				}
			json mismatch = json::array ();
			for (auto& [id, expected] : before.items ())
			{
				auto it = strips.find (id);
				if (it == strips.end ()) { mismatch.push_back (id + " unavailable"); continue; }
				auto& st = it->second;
				if (buses.count (id) && !external.empty ()) continue;
				if (on (st.solo) != (external.count (id) ? external.at (id) : expected.get<bool> ())) mismatch.push_back (id + " solo");
				if (mutes.contains (id) && (!st.mute || on (st.mute) != mutes.at (id).get<bool> ()))
				{
					if (!st.mute) mismatch.push_back (id + " mute unavailable");
					else if (attempt == 11 || !external.empty ())
						warnings.push_back (id + ": mute differs after export, left untouched");
					else mismatch.push_back (id + " mute");
				}
			}
			return mismatch;
		});
		if (result.is_array () && result.empty ()) return warnings;
		if (result.contains ("changed_project")) throw std::runtime_error ("project changed during solo recovery");
		last = result.dump ();
	}
	throw std::runtime_error ("mixer restoration failed after export: " + last);
}

json muteExcluded (const json& tracks, json& recovery)
{
	return run ([&] {
		Session s;
		if (!tracks.is_array () || tracks.empty ())
			throw std::runtime_error ("exclude_tracks: a non-empty list of track names or ids");
		struct Ch
		{
			std::string id;
			std::string name;
			void* mute;
			bool wasMuted;
		};
		std::vector<Ch> chs;
		std::set<std::string> seen;
		json before = json::object (), names = json::array ();
		for (auto& ref : tracks)
		{
			Node& t = s.track (ref);
			if (t.type == "output" || t.type == "input")
				throw std::runtime_error ("exclude_tracks: '" + Session::name (t.po) + "' is an output or input bus");
			Strip st;
			if (!stripOf (t, st) || !st.mute)
				throw std::runtime_error ("exclude_tracks: track '" + Session::name (t.po) + "' has no audio mixer mute control");
			auto id = idOf ("trk_", t.po);
			if (!seen.insert (id).second) continue;
			bool wasMuted = vcall<int32> (st.mute, MixSlot::GetValue) != 0;
			before[id] = wasMuted;
			names.push_back (Session::name (t.po));
			chs.push_back ({id, Session::name (t.po), st.mute, wasMuted});
		}
		recovery = {{"project", idOf ("prj_", s.project)}, {"before", before}};
		for (auto& c : chs)
			if (!c.wasMuted)
				editValue (c.mute, MixSlot::SetValue, (int32)1);
		for (auto& c : chs)
			recovery["applied"][c.id] = vcall<int32> (c.mute, MixSlot::GetValue) != 0;
		return json {{"before", before}, {"excluded_tracks", names}};
	});
}

json restoreMute (const json& previous)
{
	json warnings = json::array ();
	if (previous.is_null ()) return warnings;
	const auto& before = previous.at ("before");
	const auto applied = previous.value ("applied", json::object ());
	std::map<std::string, bool> external;
	bool inspected = false;
	std::string last;
	for (int attempt = 0; attempt < 12; ++attempt)
	{
		if (attempt) std::this_thread::sleep_for (std::chrono::milliseconds (50));
		auto result = run ([&] () -> json {
			Session s;
			if (idOf ("prj_", s.project) != previous.at ("project"))
				return {{"changed_project", true}};
			std::map<std::string, void*> mutes;
			for (auto* t : s.tracks ())
			{
				auto id = idOf ("trk_", t->po);
				if (!before.contains (id)) continue;
				Strip st;
				if (stripOf (*t, st) && st.mute) mutes.emplace (id, st.mute);
			}
			auto on = [] (void* v) { return vcall<int32> (v, MixSlot::GetValue) != 0; };
			if (!inspected)
			{
				for (auto& [id, m] : mutes)
				{
					const bool live = on (m);
					if (applied.contains (id) && live != applied.at (id).get<bool> ())
					{
						external[id] = live;
						warnings.push_back (id + ": mute changed during export, kept current setting");
					}
				}
				inspected = true;
			}
			for (auto& [id, m] : mutes)
			{
				bool wanted = external.count (id) ? external.at (id) : before.at (id).get<bool> ();
				if (on (m) != wanted)
					editValue (m, MixSlot::SetValue, (int32)wanted);
			}
			json mismatch = json::array ();
			for (auto& [id, expected] : before.items ())
			{
				auto it = mutes.find (id);
				if (it == mutes.end ()) { mismatch.push_back (id + " unavailable"); continue; }
				bool wanted = external.count (id) ? external.at (id) : expected.get<bool> ();
				if (on (it->second) != wanted) mismatch.push_back (id + " mute");
			}
			return mismatch;
		});
		if (result.is_array () && result.empty ()) return warnings;
		if (result.contains ("changed_project")) throw std::runtime_error ("project changed during mute recovery");
		last = result.dump ();
	}
	throw std::runtime_error ("mute restoration failed after export: " + last);
}

//------------------------------------------------------------------------
// Insert effects and their parameters
//------------------------------------------------------------------------
namespace {

void* iface (void* obj, const char* base)
{
	void* p = Introspect::subobject (obj, base);
	if (!p)
		throw std::runtime_error (std::string ("internal: ") + base + " not found");
	return p;
}

std::string valueString (void* value)
{
	char16_t buf[130] = {0};
	vcall<void> (iface (value, "Steinberg::IValue2"), FxSlot::GetString, buf);
	buf[128] = 0;
	return utf8 (buf);
}

std::string readU16 (const char16_t* p, size_t maxLen = 256)
{
	char16_t buf[257] = {0};
	for (size_t i = 0; p && i < maxLen; ++i)
	{
		if (!Introspect::readSafe (p + i, &buf[i], sizeof (char16_t)) || !buf[i])
			break;
	}
	return utf8 (buf);
}

/** "inserts:slot3:bypass", "strips:slot1:param:0" ...: values of a channel's insert or channel-strip slots */
std::string slotValue (const char* group, int slot, const std::string& what)
{
	return std::string (group) + ":slot" + std::to_string (slot) + ":" + what;
}

/** slot 0: the instrument of an instrument track ("effectType" on the channel; its parameters: instrumentParamController) */
void* effectType (void* ctl, int slot, const char* group = "inserts")
{
	return lookupValue (ctl, slot == 0 ? std::string ("effectType") : slotValue (group, slot, "effectType"), "VstEffectTypeValue");
}

struct MenuEntry { std::string path, name; int tag; };

/** The value behind a Binding::ValueProxy (the input and output menus of a MIDI channel are such proxies). */
void* proxied (void* value)
{
	for (int i = 0; i < 4 && value && Introspect::className (value).find ("ValueProxy") != std::string::npos; ++i)
		value = vcall<void*> (value, MixSlot::ProxyTarget);
	if (!value)
		throw std::runtime_error ("internal: a value without a target");
	return value;
}

/** Effects offered by an insert slot's menu (exactly what the UI offers there: no instruments). */
std::vector<MenuEntry> menuEntries (void* typeValue)
{
	typeValue = proxied (typeValue);
	vcall<int64> (typeValue, FxSlot::PopulateMenu);
	vcall<void> (typeValue, FxSlot::UpdateRange);
	void* menu = vcall<void*> (iface (typeValue, "Steinberg::IOptionMenu"), FxSlot::Menu);
	std::vector<MenuEntry> out;
	std::function<void (void*, const std::string&, int)> walk = [&] (void* m, const std::string& path, int depth) {
		for (int i = 0; i < 2000 && m; ++i)
		{
			void* item = vcall<void*> (m, FxSlot::ItemAt, (int32)i);
			if (!item)
				break;
			std::string title = readU16 (vcall<const char16_t*> (item, FxSlot::Title));
			title.erase (0, title.find_first_not_of (' '));
			std::string cls = Introspect::className (item);
			void* top = Introspect::subobject (item, cls);
			if (cls.size () >= 5 && cls.compare (cls.size () - 5, 5, "UMenu") == 0)
			{
				if (depth < 4)
					walk (Introspect::subobject (top, "Steinberg::IMenu"), path + title + "/", depth + 1);
			}
			else if (cls.find ("CommandMenuItem") != std::string::npos && !title.empty () && title != "~-~" && top)
			{
				int tag = vcall<int32> (top, FxSlot::Tag);
				if (tag > 0)
					out.push_back ({path + title, title, tag});
			}
		}
	};
	walk (menu, "", 0);
	return out;
}

using CubaseMcp::Text::lower;

void* insertController (Session& s, const json& args, Node** trackOut = nullptr)
{
	Node& t = s.track (args.value ("track", json ()));
	void* ctl = channelController (t);
	if (!ctl)
		throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio channel (inserts need an audio, instrument or group track)");
	if (trackOut)
		*trackOut = &t;
	return ctl;
}

int slotArg (const json& args);

/** get/set_plugin_params: an insert slot 1-16, or "instrument" = 0, the instrument of an instrument track (issue #64) */
int fxSlotArg (const json& args)
{
	if (args.contains ("slot") && args["slot"].is_string () && args["slot"].get<std::string> () == "instrument")
		return 0;
	if (args.contains ("slot") && args["slot"].is_string ())
		throw std::runtime_error ("slot: an insert slot 1-16, or \"instrument\" for the instrument of an instrument track");
	return slotArg (args);
}

/** the effect (or instrument) whose parameters a call reads or writes, checked: loaded, and an instrument only on an
 *  instrument track. Throws when the instrument exposes no host parameters this build can find. */
void* loadedFx (void* ctl, const Node* t, int slot)
{
	void* et = effectType (ctl, slot);
	if (slot == 0)
	{
		if (!t || t->type != "instrument")
			throw std::runtime_error ("slot \"instrument\" is for instrument tracks; '" + (t ? Session::name (t->po) : std::string ("?")) + "' is not one");
		if (!et || vcall<int32> (et, MixSlot::GetValue) <= 0)
			throw std::runtime_error ("no instrument is loaded on '" + Session::name (t->po) + "'");
		return et;
	}
	if (!et || vcall<int32> (et, MixSlot::GetValue) <= 0)
		throw std::runtime_error ("insert slot " + std::to_string (slot) + " is empty");
	return et;
}

int slotArg (const json& args)
{
	int slot = args.value ("slot", 0);
	if (slot < 1 || slot > FxSlot::MaxInsertSlots)
		throw std::runtime_error ("slot: 1.." + std::to_string (FxSlot::MaxInsertSlots));
	requireSlot ("insert slot", slot);
	return slot;
}

struct Param { int index; void* value; std::string title, units; bool readOnly = false; int64_t id = -1; int32 steps = 0; };
std::vector<Param> paramsOf (void* ctl, int slot, const char* group = "inserts");

/** The plug-in's VST3 class ID (32 hex digits, as in Cubase's VST3 cache), or "" (issue #61).
 *  The plug-in instance (VstCtrlEffect) holds its class as an embedded Steinberg::FUID: the first one in the object
 *  that is not empty (a second one, later in the object, stays empty). Found by its RTTI, not by an offset; checked
 *  live on 16.0.5.174 for Steinberg and third-party plug-ins (docs/internals.md). */
std::string pluginClassId (void* plugin)
{
	static std::atomic<uintptr_t> fuidVtable {0};
	if (!Abi::plausibleObject (plugin, 3))
		return {};
	constexpr size_t kScan = 0x800;
	std::vector<uintptr_t> w (kScan / 8);
	if (!Introspect::readSafe (plugin, w.data (), kScan))
		return {};
	for (size_t i = 1; i + 2 < w.size (); ++i)
	{
		if (w[i] < 0x100000000ull)
			continue;
		uintptr_t known = fuidVtable.load ();
		if (known ? w[i] != known : Introspect::className ((const char*)plugin + i * 8) != "Steinberg::FUID")
			continue;
		if (!known)
			fuidVtable = w[i];
		const unsigned char* b = (const unsigned char*)&w[i + 1];
		bool empty = true;
		for (int k = 0; k < 16; ++k)
			empty = empty && b[k] == 0;
		if (empty)
			continue;
		static const char* hex = "0123456789ABCDEF";
		std::string out;
		for (int k = 0; k < 16; ++k)
			out += hex[b[k] >> 4], out += hex[b[k] & 15];
		return out;
	}
	return {};
}

json insertsJson (void* ctl)
{
	json slots = json::array ();
	for (int n = 1; n <= insertSlots (); ++n)
	{
		void* et = effectType (ctl, n);
		if (!et)
			break;
		if (vcall<int32> (et, MixSlot::GetValue) <= 0)
			continue;
		json j = {{"slot", n}, {"plugin", valueString (et)}};
		if (void* b = lookupValue (ctl, "inserts:slot" + std::to_string (n) + ":bypass", nullptr))
			j["bypass"] = vcall<int32> (b, MixSlot::GetValue) != 0;
		void* first = nullptr; // one parameter is enough to reach the plug-in instance
		for (int i = 0; i < 64 && !first; ++i)
		{
			void* v = lookupValue (ctl, slotValue ("inserts", n, "param:" + std::to_string (i)), nullptr);
			if (!v)
				break;
			if (Introspect::className (v) == "Steinberg::VstParamValue")
				first = v;
		}
		void* plugin = nullptr;
		if (first && Abi::read ((const char*)first + Abi::field ("VstParamValue::plugin"), &plugin, sizeof (plugin)))
		{
			std::string cid = pluginClassId (plugin);
			if (!cid.empty ())
				j["class_id"] = cid;
			if (Tools::debugEnabled ())
			{ // reverse engineering only: where the plug-in instance lives
				char buf[32];
				snprintf (buf, sizeof (buf), "%p", plugin);
				j["debug_plugin_object"] = buf;
			}
		}
		slots.push_back (j);
	}
	return slots;
}

/** title and units of a VstParamValue (Steinberg::String members, see docs/internals.md) */
std::string paramString (void* v, size_t off)
{
	const char16_t* p = nullptr;
	uint32_t len = 0;
	if (!Introspect::readSafe ((char*)v + off, &p, sizeof (p)) || !Introspect::readSafe ((char*)v + off + 8, &len, sizeof (len)))
		return {};
	len &= 0x3fffffff;
	if (!p || len >= 256)
		return {};
	// raw field (CubaseAbi::Offset): accept only plausible text, so a changed layout yields no name, not garbage
	std::u16string u (len, 0);
	if (len && !Introspect::readSafe (p, u.data (), len * 2))
		return {};
	for (char16_t c : u)
		if (c < 0x20 || (c >= 0xd800 && c < 0xe000) || c == 0xfffe || c == 0xffff)
			return {};
	return readU16 (p, len);
}

std::atomic<int> gNamesVst3 {0}, gNamesCubaseCopy {0}, gNamesNone {0};

// Only for one synchronous parameter enumeration on the host thread. Hold the
// queried interface until the scan ends. Never reuse it across calls or plug-ins.
struct ParamController
{
	void* plugin = nullptr;
	IPtr<Vst::IEditController> controller;
};

/** The plug-in's own IEditController behind a VstParamValue (official VST3 interface), or nullptr.
 *  Path, every offset read from Cubase's code (abi_fingerprints.inc, fields): VstParamValue -> plug-in
 *  -> parameter host -> IEditController; confirmed with queryInterface before anything else is called. */
Steinberg::Vst::IEditController* editControllerOf (void* v, int32& index, ParamController& scan)
{
	auto ptrAt = [] (const void* base, size_t off) -> void* {
		void* p = nullptr;
		return base && Abi::read ((const char*)base + off, &p, sizeof (p)) ? p : nullptr;
	};
	void* plugin = ptrAt (v, Abi::field ("VstParamValue::plugin"));
	if (!plugin || !Abi::read ((const char*)v + Abi::field ("VstParamValue::index"), &index, sizeof (index)) || index < 0)
		return nullptr;
	if (plugin == scan.plugin)
		return scan.controller.get ();
	void* host = Abi::plausibleObject (plugin, 3) ? ptrAt (plugin, Abi::field ("PlugIn::parameterHost")) : nullptr;
	auto* ctl = (Steinberg::FUnknown*)(host ? ptrAt (host, Abi::field ("ParameterHost::editController")) : nullptr);
	if (!Abi::plausibleObject (ctl, 10))
		return nullptr;

	Steinberg::Vst::IEditController* ec = nullptr;
	if (ctl->queryInterface (INLINE_UID_OF (Steinberg::Vst::IEditController), (void**)&ec) != Steinberg::kResultOk || !ec)
		return nullptr;
	scan.controller = owned (ec);
	scan.plugin = plugin;
	return ec;
}

/** Name and units from the plug-in itself (IEditController::getParameterInfo). */
bool vst3ParamInfo (ParamController& scan, void* v, std::string& title, std::string& units, bool* readOnly = nullptr, int64_t* paramId = nullptr, int32* steps = nullptr)
{
	int32 index = -1;
	auto* ec = editControllerOf (v, index, scan);
	if (!ec || index >= ec->getParameterCount ())
		return false;
	Steinberg::Vst::ParameterInfo info {};
	if (ec->getParameterInfo (index, info) != Steinberg::kResultOk)
		return false;
	auto str = [] (const Steinberg::Vst::String128 s) {
		size_t n = 0;
		while (n < 128 && s[n])
			++n;
		return readU16 ((const char16_t*)s, (uint32_t)n);
	};
	title = str (info.title);
	units = str (info.units);
	if (readOnly)
		*readOnly = (info.flags & Steinberg::Vst::ParameterInfo::kIsReadOnly) != 0; // meters, displays
	if (paramId)
		*paramId = info.id; // the plug-in's own, stable parameter identifier (VST3 ParamID)
	if (steps)
		*steps = info.stepCount;
	return !title.empty ();
}

/** A parameter that only changes what the plug-in's window shows, not the sound (the channel EQ's "Show Spectrum"):
 *  writable, so not read-only, but no change of the mix either. Plug-ins mark such parameters only by name. */
static bool displayOnly (const std::string& title)
{
	std::string t = title;
	for (auto& c : t)
		c = (char)tolower ((unsigned char)c);
	return t.rfind ("show ", 0) == 0 || t.find ("spectrum") != std::string::npos || t.rfind ("display", 0) == 0;
}

/** the first pointer field (of the first 'count' words) whose object's RTTI class is 'cls' or ends with it */
static void* fieldOfClass (const void* obj, const char* cls, int count)
{
	const size_t n = strlen (cls);
	for (int i = 0; i < count; ++i)
	{
		void* q = nullptr;
		void* vp = nullptr;
		if (!Introspect::readSafe ((const char*)obj + i * 8, &q, sizeof q) || !q || !Introspect::readSafe (q, &vp, sizeof vp) || !vp)
			continue;
		std::string c = Introspect::className (q);
		if (c.size () >= n && c.compare (c.size () - n, n, cls) == 0)
			return q;
	}
	return nullptr;
}

/** The instrument's own parameter controller (issue #64). An instrument channel resolves only "effectType" for its
 *  instrument; the parameters ("param:N", VstParamValue) live on the plug-in's VstCtrlInternalEffect, which the
 *  synth slot holds (effectType -> its ASynthSlot -> VstCtrlInternalEffect). Found by RTTI class, not by offset; the
 *  same chain from an insert's effectType reaches the object that "inserts:slotN:param:i" resolves to. */
void* instrumentParamController (void* ctl)
{
	void* et = lookupValue (ctl, "effectType", "VstEffectTypeValue");
	if (!et)
		return nullptr;
	void* slot = fieldOfClass (et, "SynthSlot", 64);
	if (!slot)
		return nullptr;
	void* eff = fieldOfClass (slot, "VstCtrlInternalEffect", 256);
	return eff ? Introspect::subobject (eff, "Steinberg::IController") : nullptr;
}

std::vector<Param> paramsOf (void* ctl, int slot, const char* group)
{
	std::vector<Param> out;
	if (slot == 0 && !(ctl = instrumentParamController (ctl)))
		return out;
	ParamController scan;
	for (int i = 0; i < 4096; ++i)
	{
		void* v = lookupValue (ctl, slot == 0 ? "param:" + std::to_string (i) : slotValue (group, slot, "param:" + std::to_string (i)), nullptr);
		if (!v)
			break;
		if (Introspect::className (v) != "Steinberg::VstParamValue")
			continue;
		Param p {i, v};
		bool viaVst3 = false;
		try
		{
			viaVst3 = vst3ParamInfo (scan, v, p.title, p.units, &p.readOnly, &p.id, &p.steps);
		}
		catch (const std::exception&) // a field not found in this build: use Cubase's own copy below
		{
			if (BackgroundRead::interrupted ())
				throw; // the read only ran out of its time: it goes on later, with the plug-in's own names
		}
		if (!viaVst3) // alternative: the copy Cubase made from the same ParameterInfo (raw offsets, checked)
			p.title = paramString (v, Offset::ParamTitle), p.units = paramString (v, Offset::ParamUnits);
		(viaVst3 ? gNamesVst3 : !p.title.empty () ? gNamesCubaseCopy : gNamesNone)++;
		out.push_back (p);
	}
	return out;
}

//------------------------------------------------------------------------
// Automation lanes of sends and plug-in parameters (issue #57): found, never created
//------------------------------------------------------------------------
constexpr uint32_t kSendLevelTag = 0x1001;  // a send's level lane (owner: its ASendSlot)
constexpr uint32_t kPluginTagBase = 0x1069; // a plug-in parameter's lane: base + its VST3 param id (owner: the instance; HiCut id 11 -> 0x1074)

template <typename T>
bool readAt (const void* base, size_t off, T& out)
{
	return Introspect::readSafe ((const char*)base + off, &out, sizeof out);
}

/** A lane of a track's automation: the lane object, the device it automates and its parameter tag. */
struct LaneRef { void* lane; void* owner; uint32_t tag; };

/** Every lane of a track's automation node (its list of MAutomationTrackEvent), each pointer checked by its RTTI class:
 *  nothing is called (docs/research/automation-lanes-sends-plugins.md). */
std::vector<LaneRef> lanesOf (void* automation)
{
	std::vector<LaneRef> v;
	void* node = automation ? Introspect::subobject (automation, "Steinberg::MAutomationNode") : nullptr;
	void* lane = nullptr;
	if (!node || !readAt (node, CubaseAbi::Offset::AutoLaneHead, lane))
		return v;
	for (int n = 0; lane && n < 4096; ++n)
	{
		if (Introspect::className (lane) != "Steinberg::MAutomationTrackEvent")
			break;
		void* entry = nullptr;
		void* owner = nullptr;
		uint32_t tag = 0;
		if (readAt (lane, CubaseAbi::Offset::LaneEntry, entry) && entry && Introspect::className (entry) == "Steinberg::MAutomationTrack" &&
		    readAt (entry, CubaseAbi::Offset::EntryOwner, owner) && owner && readAt (lane, CubaseAbi::Offset::LaneTag, tag))
			v.push_back ({lane, owner, tag});
		void* next = nullptr;
		if (!readAt (lane, CubaseAbi::Offset::LaneNext, next))
			break;
		lane = next;
	}
	return v;
}

/** the lane (as IProjectObject2, as pointsOf reads it) of one device and tag, or nullptr */
FUnknown* laneFor (const std::vector<LaneRef>& lanes, const void* owner, uint32_t tag)
{
	for (auto& l : lanes)
		if (l.owner == owner && l.tag == tag)
			return (FUnknown*)Introspect::subobject (l.lane, "Steinberg::IProjectObject2");
	return nullptr;
}

/** the device that owns send 'slot''s lanes: its ASendSlot, which the send's level value points to */
void* sendOwner (void* ctl, int slot)
{
	void* vol = lookupValue (ctl, "sends:slot" + std::to_string (slot) + ":volume", "VSTVolumeValue");
	return vol ? fieldOfClass (vol, "ASendSlot", 16) : nullptr;
}

/** the plug-in instance that owns an insert's (slot 1-16) or the instrument's (0) parameter lanes */
void* pluginOwner (void* ctl, int slot)
{
	void* et = slot == 0 ? lookupValue (ctl, "effectType", "VstEffectTypeValue") : effectType (ctl, slot);
	void* ps = et ? fieldOfClass (et, slot == 0 ? "SynthSlot" : "APluginSlot", 64) : nullptr;
	return ps ? fieldOfClass (ps, "VstCtrlInternalEffect", 256) : nullptr;
}

uint32_t pluginTag (const Param& p) { return kPluginTagBase + (uint32_t)p.id; }

/** A device's name: the Steinberg::String at +0x18 (buffer, then length and a wide flag in bit 30). */
std::string deviceName (void* dev)
{
	const char* buf = nullptr;
	uint32_t bits = 0;
	if (!readAt (dev, CubaseAbi::Offset::DeviceName + 8, buf) || !readAt (dev, CubaseAbi::Offset::DeviceName + 16, bits) || !buf)
		return "";
	const size_t len = bits & 0x3fffffff;
	if (len == 0 || len > 256)
		return "";
	std::string out;
	if (bits & (1u << 30))
	{
		std::vector<char16_t> w (len);
		if (!Introspect::readSafe (buf, w.data (), len * sizeof (char16_t)))
			return "";
		for (char16_t c : w)
		{
			if (c == 0 || c > 0x7e)
				return ""; // device names are plain ASCII ids; anything else is not what was analysed
			out += (char)c;
		}
		return out;
	}
	out.resize (len);
	if (!Introspect::readSafe (buf, out.data (), len))
		return "";
	for (char c : out)
		if (c == 0 || (unsigned char)c > 0x7e)
			return "";
	return out;
}

/** The path of 'dev' below the channel device of a track's automation ("Sends\\Slot 2", "Inserts\\Slot\\<class id>-0"),
 *  as IAutomationEx::laneFor resolves it: the device names up the parent chain. Empty when the chain does not reach
 *  the channel device (the first entry's owner) within a few steps or a name is unreadable. */
std::string devicePath (void* automation, void* dev)
{
	void* node = automation ? Introspect::subobject (automation, "Steinberg::MAutomationNode") : nullptr;
	int32_t count = 0;
	void** entries = nullptr;
	void* entry0 = nullptr;
	void* channel = nullptr;
	if (!node || !readAt (node, CubaseAbi::Offset::AutoEntryCount, count) || count < 1 || !readAt (node, CubaseAbi::Offset::AutoEntries, entries) ||
	    !entries || !Introspect::readSafe (entries, &entry0, sizeof entry0) || !entry0 ||
	    Introspect::className (entry0) != "Steinberg::MAutomationTrack" || !readAt (entry0, CubaseAbi::Offset::EntryOwner, channel) || !channel)
		return "";
	std::vector<std::string> parts;
	for (int depth = 0; dev && dev != channel; ++depth)
	{
		if (depth >= 6)
			return "";
		std::string n = deviceName (dev);
		if (n.empty () || n.find ('\\') != std::string::npos)
			return "";
		parts.push_back (n);
		void* parent = nullptr;
		if (!readAt (dev, CubaseAbi::Offset::DeviceParent, parent))
			return "";
		dev = parent;
	}
	if (dev != channel || parts.empty ())
		return "";
	std::string path;
	for (auto it = parts.rbegin (); it != parts.rend (); ++it)
		path += (path.empty () ? "" : "\\") + *it;
	return path;
}

/** Create the lane of a send level or plug-in parameter (owner device, tag) through IAutomationEx::laneFor, then find
 *  it again in the node's list by owner and tag: a lane that does not show up there is reported, not used. Creating a
 *  lane is no undo step in Cubase (as for volume). */
FUnknown* createLane (void* automation, void* owner, uint32_t tag)
{
	std::string path = devicePath (automation, owner);
	if (path.empty ())
		throw std::runtime_error ("MCP for Cubase cannot name this device for Cubase on this build (its path below the channel is "
		                          "not readable); nothing was changed and no lane was created");
	void* ex = Introspect::subobject (automation, "Steinberg::IAutomationEx");
	if (!ex)
		throw std::runtime_error ("internal: the track's automation has no IAutomationEx");
	void* at = vcall<void*> (ex, AutoSlot::LaneFor, path.c_str (), (uint32_t)tag, (int32)1);
	FUnknown* lane = laneFor (lanesOf (automation), owner, tag);
	if (!at || !lane || Introspect::subobject (at, "Steinberg::IProjectObject2") != (void*)lane)
		throw std::runtime_error ("Cubase did not create the automation lane for '" + path + "' as expected; nothing was written");
	return lane;
}

json paramJson (const Param& p)
{
	json j = {{"index", p.index}, {"name", p.title}, {"value", valueString (p.value)},
	          {"normalized", tExact ? (double)vcall<float> (p.value, MixSlot::GetNormalized)
	                                : std::round (vcall<float> (p.value, MixSlot::GetNormalized) * 10000.0) / 10000.0}};
	if (!p.units.empty ())
		j["units"] = p.units;
	if (p.readOnly)
		j["read_only"] = true; // a meter or display: the plug-in sets it, a write has no effect
	else if (displayOnly (p.title))
		j["display_only"] = true; // changes the plug-in window, not the sound
	if (p.id >= 0)
		j["param_id"] = p.id;
	return j;
}

/** text in a value's own units, parsed by the value itself (fromString), as the normalized value it stands for;
 *  the model is restored, so applying the result with editValue is a real, audible change */
float parsedNormalized (void* v, const std::string& text, bool* understood = nullptr)
{
	float before = vcall<float> (v, MixSlot::GetNormalized);
	auto u = utf16 (text);
	void* v2 = iface (v, "Steinberg::IValue2");
	auto parseFrom = [&] (float start) {
		vcall<void> (v, MixSlot::SetNormalized, start);
		vcall<void> (v2, FxSlot::FromString, u.c_str (), (int32)0);
		return vcall<float> (v, MixSlot::GetNormalized);
	};
	// text the value cannot read leaves it where it was: parsed from both ends of the range, a value it understood
	// comes out the same (issue #28), one it did not stays at 0 and at 1
	float target = parseFrom (0.0f), fromTop = parseFrom (1.0f);
#ifdef _WIN32
	// Some Windows controls parse arbitrary words as zero from both
	// directions. A label must round-trip through the display text.
	bool labelMatches = !understood || text.find_first_of ("0123456789") != std::string::npos ||
	                    (!text.empty () && lower (valueString (v)) == lower (text));
#endif
	vcall<void> (v, MixSlot::SetNormalized, before);
	if (understood)
	{
		*understood = std::fabs (target - fromTop) < 1e-6f;
#ifdef _WIN32
		*understood = *understood && labelMatches;
#endif
	}
	return target;
}

/** the step of a stepped value whose shown text is 'text' (spaces and case ignored); the value is put back */
float steppedNormalized (void* v, int32 steps, const std::string& text, bool* understood)
{
	*understood = false;
	if (steps <= 0 || steps > 512)
		return 0.0f;
	auto squash = [] (std::string x) {
		std::string o;
		for (char c : x)
			if (!std::isspace ((unsigned char)c))
				o += (char)std::tolower ((unsigned char)c);
		return o;
	};
	const std::string want = squash (text);
	float before = vcall<float> (v, MixSlot::GetNormalized), found = 0.0f;
	for (int32 k = 0; k <= steps && !*understood; ++k)
	{
		vcall<void> (v, MixSlot::SetNormalized, (float)k / (float)steps);
		if (squash (valueString (v)) == want)
			found = (float)k / (float)steps, *understood = true;
	}
	vcall<void> (v, MixSlot::SetNormalized, before);
	return found;
}

/** parameter changes [{name|index, value|normalized}] applied through the edit protocol; returns the new values */
json applyParams (const std::vector<Param>& params, const json& changes)
{
	// the whole batch is resolved and checked before the first value changes (issue #28): an unknown, ambiguous or
	// read-only parameter or a bad value later in the list must not leave the earlier ones applied
	struct Step { const Param* p; float target, before; };
	std::vector<Step> steps;
	for (auto& c : changes)
	{
		const Param* p = nullptr;
		if (c.contains ("index"))
		{
			if (!c["index"].is_number_integer ())
				throw std::runtime_error ("parameter index must be an integer: " + c.dump () + ". Nothing was changed.");
			int i = c["index"].get<int> ();
			for (auto& x : params)
				if (x.index == i)
					p = &x;
		}
		else
		{
			std::string n = lower (c.value ("name", ""));
			for (auto& x : params)
				if (lower (x.title) == n)
				{
					if (p)
						throw std::runtime_error ("parameter name '" + c.value ("name", "") + "' is ambiguous; use index. Nothing was changed.");
					p = &x;
				}
		}
		if (!p)
			throw std::runtime_error ("no parameter " + c.dump () + " (see the parameter list). Nothing was changed.");
		if (p->readOnly)
			throw std::runtime_error ("parameter '" + p->title + "' is read-only (a meter or display the plug-in sets itself). Nothing was changed.");
		float target;
		if (c.contains ("normalized"))
		{
			if (!c["normalized"].is_number () || c["normalized"].get<double> () < 0.0 || c["normalized"].get<double> () > 1.0)
				throw std::runtime_error ("'normalized' of '" + p->title + "' must be a number from 0 to 1 (got " + c["normalized"].dump () +
				                          "). Nothing was changed.");
			target = (float)c["normalized"].get<double> ();
		}
		else if (c.contains ("value"))
		{
			std::string v = c["value"].is_string () ? c["value"].get<std::string> () : c["value"].dump ();
			std::string lv = lower (v);
			if (c["value"].is_boolean () || lv == "on" || lv == "off")
				target = (c["value"].is_boolean () ? c["value"].get<bool> () : lv == "on") ? 1.0f : 0.0f;
			else
			{ // the model only, put back right away (fromString alone never reaches the plug-in)
				bool understood = false;
				// a stepped value (a list such as "1 / 4", "1 / 8 D") is matched against its steps as shown: Cubase's
				// own parser reads such text as a number and lands on another step
				target = steppedNormalized (p->value, p->steps, v, &understood);
				if (!understood)
					target = parsedNormalized (p->value, v, &understood);
				if (!understood)
					throw std::runtime_error ("'" + p->title + "' cannot take the value '" + v + "' (it shows values like '" +
					                          paramJson (*p).value ("value", std::string ()) + "'; or give 'normalized' 0..1). Nothing was changed.");
			}
		}
		else
			throw std::runtime_error ("give 'value' (as shown, e.g. \"300 ms\", \"On\") or 'normalized' (0..1) for '" + p->title +
			                          "'. Nothing was changed.");
		steps.push_back ({p, target, vcall<float> (p->value, MixSlot::GetNormalized)});
	}
	json changed = json::array ();
	size_t done = 0;
	try
	{
		for (; done < steps.size (); ++done)
		{
			editValue (steps[done].p->value, MixSlot::SetNormalized, steps[done].target);
			changed.push_back (paramJson (*steps[done].p));
		}
	}
	catch (const std::exception& e)
	{ // Cubase refused one on the way: put back the ones already written, newest first
		std::string notBack;
		for (size_t k = done; k-- > 0;)
			try
			{
				editValue (steps[k].p->value, MixSlot::SetNormalized, steps[k].before);
			}
			catch (...)
			{
				notBack += (notBack.empty () ? "" : ", ") + steps[k].p->title;
			}
		throw std::runtime_error (std::string ("setting '") + steps[done].p->title + "' failed: " + e.what () +
		                          (notBack.empty () ? ". The values set before it were put back."
		                                            : ". Could not put back: " + notBack + " (check them)."));
	}
	return changed;
}

} // namespace

json parameterNameSources ()
{
	return {{"plugin_vst3", gNamesVst3.load ()}, {"cubase_copy", gNamesCubaseCopy.load ()}, {"none", gNamesNone.load ()}};
}

json listPlugins (const json& args)
{
	return run ([&] {
		Session s;
		bool instruments = args.value ("kind", "effect") == "instrument";
		auto typeOf = [&] (void* c) { return instruments ? lookupValue (c, "effectType", "VstEffectTypeValue") : effectType (c, 1); };
		void* et = nullptr;
		if (args.contains ("track"))
			et = typeOf (insertController (s, args));
		else
			for (auto t : s.tracks ())
				if (void* c = channelController (*t))
					if ((et = typeOf (c)))
						break;
		if (!et)
			throw std::runtime_error (instruments ? "needs an instrument track to read the instrument list (add_track type instrument)"
			                                      : "needs a track with an audio channel to read the effect list (add an audio track first)");
		std::string filter = lower (args.value ("filter", ""));
		json list = json::array ();
		std::set<std::string> seen;
		for (auto& e : menuEntries (et))
			if ((filter.empty () || lower (e.path).find (filter) != std::string::npos) && seen.insert (e.path).second)
				list.push_back (e.path);
		return json {{"count", list.size ()}, {instruments ? "instruments" : "effects", list}};
	});
}

namespace {
json sideChainState (Session& s, const json& args); // side-chain of an insert slot or strip module (below)
}

json getInserts (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		json out = {{"track", Session::name (t->po)}, {"track_id", idOf ("trk_", t->po)}, {"inserts", insertsJson (ctl)}};
		for (auto& j : out["inserts"])
		{
			json a = {{"track", args.value ("track", json ())}, {"slot", j["slot"]}};
			try
			{
				j["sidechain"] = sideChainState (s, a);
			}
			catch (const std::exception&) // no side-chain switch in this slot
			{
			}
		}
		if (void* inst = lookupValue (ctl, "effectType", "VstEffectTypeValue"))
			out["instrument"] = vcall<int32> (inst, MixSlot::GetValue) > 0 ? json (valueString (inst)) : json (nullptr);
		return out;
	});
}

json setInstrument (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		void* et = lookupValue (ctl, "effectType", "VstEffectTypeValue");
		if (!et || t->type != "instrument")
			throw std::runtime_error ("track '" + Session::name (t->po) + "' is not an instrument track");
		int value = 0;
		if (args.contains ("plugin") && !args["plugin"].is_null () && args["plugin"] != "")
		{
			std::string want = lower (args["plugin"].get<std::string> ());
			std::set<int> tags;
			for (auto& e : menuEntries (et))
				if (lower (e.path) == want || lower (e.name) == want)
					tags.insert (e.tag);
			if (tags.empty ())
				throw std::runtime_error ("no instrument '" + args["plugin"].get<std::string> () + "' (see list_plugins kind instrument)");
			if (tags.size () > 1)
				throw std::runtime_error ("'" + args["plugin"].get<std::string> () + "' is ambiguous; use \"Category/Name\"");
			value = *tags.begin ();
		}
		else
			vcall<void> (et, FxSlot::UpdateRange);
		int32 current = vcall<int32> (et, MixSlot::GetValue);
		if (current == value)
			return json {{"track", Session::name (t->po)}, {"instrument", value ? json (valueString (et)) : json (nullptr)}, {"unchanged", true}};
		if (current > 0)
			requireDiscard (args, "the instrument " + valueString (et) + " of '" + Session::name (t->po) + "'");
		vcall<void> (iface (et, "Steinberg::IValue2"), FxSlot::SetInt, (int32)value);
		if (vcall<int32> (et, MixSlot::GetValue) != value)
			throw std::runtime_error ("Cubase did not accept the instrument");
		return json {{"track", Session::name (t->po)}, {"instrument", value ? json (valueString (et)) : json (nullptr)}};
	});
}

//========================================================================
// Presets: the MediaBay database lists them, Cubase's media applier loads them
//========================================================================
namespace {

/** MediaBay database of the running Cubase (~/Library/Preferences/Cubase <major>/mediabay3.db). */
/** The MediaBay index: the Steinberg MediaBay Server's (which current Cubase versions keep up to date) or
 *  this Cubase version's own, whichever was written last. */
std::string mediaBayPath ()
{
#ifdef _WIN32
	const std::string home = envUtf8 ("APPDATA"), local = envUtf8 ("LOCALAPPDATA");
	if (home.empty ()) return {};
	const std::string v = Compat::build ().version, major = v.substr (0, v.find ('.'));
	std::vector<std::string> candidates {home + "/Steinberg/Cubase " + (major.empty () ? "16" : major) + "_64/mediabay3.db"};
	if (!local.empty ())
		candidates.push_back (local + "/Steinberg/Steinberg MediaBay Server/mediabay3.db");
#else
	const char* home = getenv ("HOME");
	if (!home)
		return {};
	std::string v = Compat::build ().version;
	std::string major = v.substr (0, v.find ('.'));
	std::vector<std::string> candidates {std::string (home) + "/Library/Preferences/Steinberg MediaBay Server/mediabay3.db"};
	if (!major.empty ())
		candidates.push_back (std::string (home) + "/Library/Preferences/Cubase " + major + "/mediabay3.db");
#endif
	std::string best;
	std::filesystem::file_time_type newest {};
	for (auto& c : candidates)
	{
		std::error_code ec;
		auto t = std::filesystem::last_write_time (std::filesystem::u8path (c), ec);
		if (!ec && (best.empty () || t > newest))
			best = c, newest = t;
	}
	return best;
}

struct Db
{
	sqlite3* db = nullptr;
	explicit Db (const std::string& path)
	{
		if (sqlite3_open_v2 (path.c_str (), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
		{
			std::string err = db ? sqlite3_errmsg (db) : "cannot open";
			sqlite3_close (db);
			db = nullptr;
			throw std::runtime_error ("MediaBay database " + path + ": " + err);
		}
		sqlite3_busy_timeout (db, 2000);
	}
	~Db () { sqlite3_close (db); }
};

std::string col (sqlite3_stmt* st, int i)
{
	auto* t = sqlite3_column_text (st, i);
	return t ? std::string ((const char*)t) : std::string ();
}

std::string stripExt (std::string n)
{
	auto d = n.rfind (".vstpreset");
	return d == std::string::npos ? n : n.substr (0, d);
}

/** kind of a preset from its PlugInCategory: "Instrument..." -> instrument, "Fx..." -> effect */
std::string presetKind (const std::string& category)
{
	if (category.rfind ("Instrument", 0) == 0)
		return "instrument";
	if (category.rfind ("Fx", 0) == 0 || category.find ("EQ") != std::string::npos)
		return "effect";
	return category.empty () ? "" : "other";
}

/** Plug-in name and category of a .vstpreset file from its Info chunk (MetaInfo XML). */
std::pair<std::string, std::string> presetFileInfo (const std::string& path)
{
	std::ifstream f (std::filesystem::u8path (path), std::ios::binary);
	char head[48];
	if (!f.read (head, 48) || memcmp (head, "VST3", 4))
		return {};
	int64_t listAt;
	memcpy (&listAt, head + 40, 8);
	f.seekg (listAt);
	char lh[8];
	if (!f.read (lh, 8) || memcmp (lh, "List", 4))
		return {};
	int32_t n;
	memcpy (&n, lh + 4, 4);
	for (int i = 0; i < n && i < 16; ++i)
	{
		char e[20];
		if (!f.read (e, 20))
			return {};
		if (memcmp (e, "Info", 4))
			continue;
		int64_t at, size;
		memcpy (&at, e + 4, 8);
		memcpy (&size, e + 12, 8);
		if (size <= 0 || size > 1 << 20)
			return {};
		std::string xml ((size_t)size, '\0');
		f.seekg (at);
		f.read (xml.data (), size);
		auto attr = [&] (const char* id) {
			std::string key = std::string ("id=\"") + id + "\"";
			auto k = xml.find (key);
			if (k == std::string::npos)
				return std::string ();
			auto v = xml.find ("value=\"", k);
			auto end = v == std::string::npos ? v : xml.find ('"', v + 7);
			return end == std::string::npos ? std::string () : xml.substr (v + 7, end - v - 7);
		};
		return {attr ("PlugInName"), attr ("PlugInCategory")};
	}
	return {};
}

/** .vstpreset files in the VST3 preset folders (user and system), which the MediaBay may not list. In debug mode
 *  also ~/Library/Caches/cubase-mcp/test-presets: the live suite's preset of a plug-in no Mac has goes there, since
 *  the preset folders may not be writable (an installer can leave ~/Library/Audio/Presets owned by root). */
std::shared_ptr<const std::vector<json>> presetFiles ()
{
    static std::mutex cacheMutex;
    static std::string cacheRoots;
    static std::shared_ptr<const std::vector<json>> cached;
    static auto expires = std::chrono::steady_clock::time_point::min ();
    // Worker-only catalogue, shared by searches. A single refresh every 30 seconds
    // discovers additions/removals/edits without repeated recursive I/O per query.
    std::lock_guard<std::mutex> lock (cacheMutex);
	std::vector<json> out;
#ifdef _WIN32
	std::vector<std::string> roots;
	if (auto h = envUtf8 ("USERPROFILE"); !h.empty ()) roots.push_back (h + "/Documents/VST3 Presets");
	if (auto h = envUtf8 ("PROGRAMDATA"); !h.empty ()) roots.push_back (h + "/VST3 Presets");
#else
	std::vector<std::string> roots = {"/Library/Audio/Presets"};
	if (const char* home = getenv ("HOME"))
	{
		roots.insert (roots.begin (), std::string (home) + "/Library/Audio/Presets");
		if (Tools::debugEnabled ())
			roots.push_back (std::string (home) + "/Library/Caches/cubase-mcp/test-presets");
	}
#endif
    const auto now = std::chrono::steady_clock::now ();
    const std::string rootsKey = json (roots).dump ();
    if (cached && rootsKey == cacheRoots && now < expires) return cached;
	for (auto& r : roots)
	{
		std::error_code ec;
		for (auto it = std::filesystem::recursive_directory_iterator (std::filesystem::u8path (r), std::filesystem::directory_options::skip_permission_denied, ec);
		     it != std::filesystem::recursive_directory_iterator (); it.increment (ec))
		{
			if (ec || !it->is_regular_file (ec) || it->path ().extension () != ".vstpreset")
				continue;
			auto [plugin, category] = presetFileInfo (it->path ().u8string ());
			if (plugin.empty ())
				plugin = it->path ().parent_path ().filename ().u8string ();
			out.push_back ({{"name", stripExt (it->path ().filename ().u8string ())},
			                {"plugin", plugin},
			                {"kind", presetKind (category)},
			                {"plugin_category", category},
			                {"preset", it->path ().u8string ()}});
		}
	}
    cacheRoots = rootsKey;
    expires = std::chrono::steady_clock::now () + std::chrono::seconds (30);
    cached = std::make_shared<const std::vector<json>> (std::move (out));
    return cached;
}

bool contains (const std::string& hay, const std::string& needle) { return lower (hay).find (lower (needle)) != std::string::npos; }

void releaseObject (void* o) { ((void (*) (void*)) (*(void***)o)[2]) (o); }

/** A VstPresetMedium for a preset URL / path (as a drop of that file creates it); the caller releases it.
 *  kind: 0 instrument, 1 effect, 2 modulator, 3 not readable (or another category). */
void* presetMedium (const std::string& preset, uint32_t& kind)
{
	using PathCtor = void* (*) (void* self, const char16_t* path, int64_t flag); // UTF-16 text
	using MediumCtor = void* (*) (void* self, void* path);
#ifdef _WIN32
	// MSVC returns the preset category through a caller-supplied result.
	using KindFn = void* (*) (void* medium, uint32_t* result);
#else
	using KindFn = uint32_t (*) (void* medium);
#endif
	// every lookup first: one that fails must not leave constructed objects behind
	auto pathCtor = (PathCtor)Abi::function ("FNPath::FNPath");
	auto mediumCtor = (MediumCtor)Abi::function ("VstPresetMedium::VstPresetMedium");
	auto kindOf = (KindFn)Abi::function ("VstPresetMedium::kind");
	size_t pathSize = Abi::field ("FNPath::size"), mediumSize = Abi::field ("VstPresetMedium::size");
	auto wide = utf16 (preset);
	void* path = allocateHost (pathSize);
	pathCtor (path, wide.c_str (), 0);
	void* medium = allocateHost (mediumSize);
	mediumCtor (medium, path);
	releaseObject (path); // the medium holds its own reference
#ifdef _WIN32
	kindOf (medium, &kind);
#else
	kind = kindOf (medium);
#endif
	return medium;
}

/** whether Cubase can read the presets of a VST Sound container (the MediaBay also lists content that is no
 *  longer installed); checked once per container with one of its presets */
bool containerReadable (const std::string& guid, const std::string& sample)
{
	static std::mutex mutex; // list_presets changes nothing, so two can run at once
	static std::map<std::string, bool> known;
	{
		std::lock_guard<std::mutex> l (mutex);
		auto it = known.find (guid);
		if (it != known.end ())
			return it->second;
	}
	json r = run ([&] {
		uint32_t kind = 3;
		void* m = presetMedium (sample, kind);
		releaseObject (m);
		return json (kind != 3);
	});
	if (!r.is_boolean ())
		return false; // could not check: not cached, so the next call tries again
	std::lock_guard<std::mutex> l (mutex);
	known[guid] = r.get<bool> ();
	return r.get<bool> ();
}

} // namespace

json listPresets (const json& args)
{
	std::string query = args.value ("query", ""), plugin = args.value ("plugin", ""), category = args.value ("category", "");
	std::string kind = args.value ("kind", "any");
	int limit = strictInt (args.value ("limit", json (50)), "limit", 1, 500);
	if (kind != "any" && kind != "instrument" && kind != "effect")
		throw std::runtime_error ("kind must be instrument, effect or any");
    json list = json::array ();
    size_t total = 0;
    std::map<std::string, int> plugins, categories;
    auto accept = [&] (const json& j) {
        if (kind != "any" && j.value ("kind", "") != kind) return;
        const std::string url = j.at ("preset");
        if (url.rfind ("vstsound://", 0) == 0 && j.value ("kind", "") != "other" && !j.value ("kind", "").empty ()) {
            std::string guid = url.substr (11, url.find ('/', 11) - 11);
            if (!containerReadable (guid, url)) return;
        }
        ++total; ++plugins[j.at ("plugin")];
        if (j.contains ("category")) ++categories[j.at ("category")];
        if (int (list.size ()) < limit) list.push_back (j);
    };
	std::string path = mediaBayPath ();
    static ExpiringCache<json> searches (32, std::chrono::seconds (30));
    auto stamp = [] (const std::string& file) {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time (std::filesystem::u8path (file), ec);
        return ec ? std::string ("absent") : std::to_string (static_cast<long long> (time.time_since_epoch ().count ()));
    };
    const auto files = category.empty () ? presetFiles () : std::shared_ptr<const std::vector<json>> {};
    const auto key = json ({query, plugin, category, kind, std::to_string (limit), path, stamp (path), stamp (path + "-wal"),
        std::to_string (reinterpret_cast<uintptr_t> (files.get ()))}).dump ();
    if (auto result = searches.get (key)) return *result;
	if (!path.empty () && std::filesystem::exists (std::filesystem::u8path (path)))
	{
		Db db (path);
		sqlite3_stmt* st = nullptr;
		const char* sql =
		    "SELECT FileName, PlugInName, PlugInCategory, MusicalCategory, MusicalSubStyle, MusicalCharacter, MusicalStyle, url "
		    "FROM media WHERE MediaType = 'VstPreset' AND url LIKE 'vstsound://%' "
		    "AND (?1 = '' OR FileName LIKE '%' || ?1 || '%' OR MusicalCharacter LIKE '%' || ?1 || '%' OR MusicalStyle LIKE '%' || ?1 || '%') "
		    "AND (?2 = '' OR PlugInName LIKE '%' || ?2 || '%') "
		    "AND (?3 = '' OR MusicalCategory LIKE '%' || ?3 || '%' OR MusicalSubStyle LIKE '%' || ?3 || '%') "
		    "ORDER BY PlugInName, FileName";
		if (sqlite3_prepare_v2 (db.db, sql, -1, &st, nullptr) != SQLITE_OK)
			throw std::runtime_error (std::string ("MediaBay database: ") + sqlite3_errmsg (db.db));
		sqlite3_bind_text (st, 1, query.c_str (), -1, SQLITE_TRANSIENT);
		sqlite3_bind_text (st, 2, plugin.c_str (), -1, SQLITE_TRANSIENT);
		sqlite3_bind_text (st, 3, category.c_str (), -1, SQLITE_TRANSIENT);
		while (sqlite3_step (st) == SQLITE_ROW)
		{
			json j = {{"name", stripExt (col (st, 0))}, {"plugin", col (st, 1)}, {"kind", presetKind (col (st, 2))}};
			if (auto c = col (st, 3); !c.empty ())
				j["category"] = c;
			if (auto c = col (st, 4); !c.empty ())
				j["sub_category"] = c;
			if (auto c = col (st, 5); !c.empty ())
				j["character"] = c;
			if (auto c = col (st, 6); !c.empty ())
				j["style"] = c;
			j["preset"] = col (st, 7);
			accept (j);
		}
		sqlite3_finalize (st);
	}
	if (category.empty ())
		for (const auto& j : *files)
			if ((query.empty () || contains (j["name"], query)) && (plugin.empty () || contains (j["plugin"], plugin)))
				accept (j);
	auto top = [] (const std::map<std::string, int>& m) {
		std::vector<std::pair<std::string, int>> v (m.begin (), m.end ());
		std::sort (v.begin (), v.end (), [] (auto& a, auto& b) { return a.second > b.second; });
		json o = json::object ();
		for (size_t i = 0; i < v.size () && i < 25; ++i)
			o[v[i].first] = v[i].second;
		return o;
	};
	json result {{"total", total}, {"presets", list}, {"plugins", top (plugins)}, {"categories", top (categories)}};
    searches.put (key, result);
    return result;
}

json loadPreset (const json& args)
{
	std::string preset = args.value ("preset", "");
	if (preset.empty ())
		throw std::runtime_error ("preset: a 'preset' value from list_presets (vstsound:// URL or .vstpreset path)");
	if (preset.rfind ("vstsound://", 0) != 0)
	{ // only preset files reach Cubase's and the plug-in's state parsers, not whatever file a client names
		std::error_code ec;
		auto pp = std::filesystem::u8path (preset);
		if (!std::filesystem::is_regular_file (pp, ec))
			throw std::runtime_error ("no preset file " + preset + " (use the 'preset' value from list_presets)");
		std::string ext = pp.extension ().u8string ();
		std::transform (ext.begin (), ext.end (), ext.begin (), [] (unsigned char c) { return (char)tolower (c); });
		if (ext != ".vstpreset")
			throw std::runtime_error ("preset: a .vstpreset file or a vstsound:// URL from list_presets, not " + pp.filename ().u8string ());
	}
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		using ListInit = void (*) (void* list, int32 a, int32 b);
		using ListAdd = void (*) (void* list, void* obj);
		using ListFree = void (*) (void* list);
		using Instance = void* (*) ();
		using Apply = uint64_t (*) (void* applier, void* medium, void* list, int32 flags);
		uint32_t kind = 3;
		void* medium = presetMedium (preset, kind);
		struct Guard { void* m; ~Guard () { releaseObject (m); } } guard {medium};
		if (kind == 3)
			throw std::runtime_error ("Cubase cannot read the preset " + preset + " (its content may not be installed)");
		if (kind != 0 && kind != 1)
			throw std::runtime_error ("'" + preset + "' is neither an instrument nor an effect preset");
		if (t.kind != Kind::Track || (kind == 0 && t.type != "instrument"))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' is not an instrument track");
		void* track = objectTop (t.po);
		if (Introspect::className (track).find ("Track") == std::string::npos)
			throw std::runtime_error ("internal: unexpected track object");
		if (kind == 1)
		{
			// as a drop on an insert slot does: the effect with the preset's state into the slot
			using ChannelOf = void* (*) (void* track);
			using FirstFree = int32 (*) (void* inserts);
			using LoadInto = uint64_t (*) (void* inserts, int32 index, void* medium);
			void* channel = ((ChannelOf)Abi::function ("VSTChannel::ofTrack")) (track);
			void* inserts = channel ? *(void**)((char*)channel + Abi::field ("VSTChannel::inserts")) : nullptr;
			if (!inserts)
				throw std::runtime_error ("track '" + Session::name (t.po) + "' has no insert slots");
			int32 index = args.contains ("slot") ? slotArg (args) - 1
			                                     : ((FirstFree)Abi::function ("InsertSlots::firstFree")) (inserts);
			if (index < 0 || index >= insertSlots ())
				throw std::runtime_error ("no free insert slot on '" + Session::name (t.po) + "' (give a slot to replace)");
			{
				void* et = effectType (insertController (s, args), index + 1);
				if (et && vcall<int32> (et, MixSlot::GetValue) > 0)
					requireDiscard (args, valueString (et) + " in insert slot " + std::to_string (index + 1));
			}
			if (!(((LoadInto)Abi::function ("InsertSlots::loadPreset")) (inserts, index, medium) & 1))
				throw std::runtime_error ("Cubase did not load the preset into insert slot " + std::to_string (index + 1));
			void* ctl = insertController (s, args);
			return json {{"track", Session::name (t.po)},
			             {"preset", stripExt (preset.substr (preset.find_last_of ("/\\") + 1))},
			             {"slot", index + 1},
			             {"loaded", true},
			             {"inserts", insertsJson (ctl)}};
		}
		{
			void* inst = lookupValue (insertController (s, args), "effectType", "VstEffectTypeValue");
			if (inst && vcall<int32> (inst, MixSlot::GetValue) > 0)
				requireDiscard (args, "the instrument " + valueString (inst) + " and its sound on '" + Session::name (t.po) + "'");
		}
		// every lookup before the list exists: a failing one must not leave it allocated
		auto listInit = (ListInit)Abi::function ("ObjectList::init");
		auto listAdd = (ListAdd)Abi::function ("ObjectList::append");
		auto listFree = (ListFree)Abi::function ("ObjectList::destroy");
		auto instance = (Instance)Abi::function ("MediaApplier::instance");
		auto apply = (Apply)Abi::function ("MediaApplier::apply");
		alignas (16) unsigned char list[64] = {0};
		listInit (list, 0, -1);
		struct ListGuard { ListFree f; void* l; ~ListGuard () { f (l); } } listGuard {listFree, list};
		listAdd (list, track);
		void* applier = instance ();
		uint64_t ok = apply (applier, medium, list, 0);
		if (!(ok & 1))
			throw std::runtime_error ("Cubase did not load the preset onto '" + Session::name (t.po) + "'");
		return json {{"track", Session::name (t.po)}, {"preset", stripExt (preset.substr (preset.find_last_of ("/\\") + 1))}, {"loaded", true}};
	});
}

json setInsert (const json& args)
{
    OwnQuestion question;
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		int slot = slotArg (args);
		void* et = effectType (ctl, slot);
		if (!et)
			throw std::runtime_error ("this channel has no insert slot " + std::to_string (slot));
		if (args.contains ("plugin"))
		{
			int value = 0;
			if (!args["plugin"].is_null () && args["plugin"] != "")
			{
				std::string want = lower (args["plugin"].get<std::string> ());
				std::vector<MenuEntry> hits;
				for (auto& e : menuEntries (et))
					if (lower (e.path) == want || lower (e.name) == want)
						hits.push_back (e);
				if (hits.empty ())
					throw std::runtime_error ("no effect '" + args["plugin"].get<std::string> () + "' (see list_plugins; instruments cannot be inserts)");
				std::set<int> tags;
				for (auto& h : hits)
					tags.insert (h.tag);
				if (tags.size () > 1)
				{
					std::string paths;
					for (auto& h : hits)
						paths += (paths.empty () ? "" : ", ") + h.path;
					throw std::runtime_error ("'" + args["plugin"].get<std::string> () + "' is ambiguous: " + paths);
				}
				value = hits[0].tag;
			}
			else
				vcall<void> (et, FxSlot::UpdateRange);
			int32 current = vcall<int32> (et, MixSlot::GetValue);
			if (current != value) // the same plug-in again keeps the running one and its settings
			{
				if (current > 0)
					requireDiscard (args, valueString (et) + " in insert slot " + std::to_string (slot));
                auto replace = [&] { vcall<void> (iface (et, "Steinberg::IValue2"), FxSlot::SetInt, (int32)value); };
                if (current > 0) question.during (replace); // requireDiscard above authorizes this exact replacement
                else replace ();
				if (vcall<int32> (et, MixSlot::GetValue) != value)
					throw std::runtime_error ("Cubase did not accept the plug-in for this slot");
			}
		}
		if (args.contains ("bypass"))
		{
			void* b = lookupValue (ctl, "inserts:slot" + std::to_string (slot) + ":bypass", nullptr);
			if (!b)
				throw std::runtime_error ("slot has no bypass switch");
			editValue (b, MixSlot::SetValue, (int32)(args["bypass"].get<bool> () ? 1 : 0));
		}
		return json {{"track", Session::name (t->po)}, {"inserts", insertsJson (ctl)}};
	});
}

json getPluginParams (const json& args)
{
	return run ([&] {
		ExactScope exact (args);
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		if ((args.contains ("_lookup") || args.contains ("_scan")) && std::getenv ("CUBASE_MCP_DEBUG"))
		{ // reverse engineering (debug environment only): which value names a controller resolves, and what an
		  // object points to (each pointer field with its RTTI class)
			auto hexp = [] (const void* p) { char b[32]; snprintf (b, sizeof b, "0x%llx", (unsigned long long)p); return std::string (b); };
			void* on = ctl;
			if (args.contains ("_on"))
			{
				void* o = (void*)strtoull (args["_on"].get<std::string> ().c_str (), nullptr, 0);
				on = Introspect::subobject (o, "Steinberg::IController");
				if (!on)
					return json {{"error", "no IController in " + Introspect::className (o)}};
			}
			json out = {{"controller", hexp (on)}, {"controller_class", Introspect::className (on)}};
			json found = json::object ();
			for (auto& n : args.value ("_lookup", json::array ()))
			{
				void* v = lookupValue (on, n.get<std::string> (), nullptr);
				found[n.get<std::string> ()] = v ? json (hexp (v) + " " + Introspect::className (v) + " = " + valueString (v)) : json (nullptr);
			}
			out["lookup"] = found;
			if (args.contains ("_scan"))
			{
				auto base = (const char*)strtoull (args["_scan"].get<std::string> ().c_str (), nullptr, 0);
				json fields = json::array ();
				for (int i = 0; i < args.value ("_count", 96); ++i)
				{
					void* q = nullptr;
					if (!Introspect::readSafe (base + i * 8, &q, sizeof q) || !q)
						continue;
					void* vp = nullptr;
					if (!Introspect::readSafe (q, &vp, sizeof vp) || !vp)
						continue;
					std::string cls = Introspect::className (q);
					if (!cls.empty ())
						fields.push_back (std::to_string (i * 8) + ": " + hexp (q) + " " + cls);
				}
				out["scan"] = fields;
			}
			return out;
		}
		int slot = fxSlotArg (args);
		void* et = loadedFx (ctl, t, slot);
		std::string filter = lower (args.value ("filter", ""));
		json list = json::array ();
		auto all = paramsOf (ctl, slot);
		if (slot == 0 && all.empty ())
			throw std::runtime_error ("the instrument " + valueString (et) + " exposes no parameters MCP for Cubase can read on this Cubase build");
		// which parameters have an automation lane (they move by themselves while the track reads automation)
		void* automation = vcall<void*> (iface (t->po, "Steinberg::ITrack"), AutoSlot::Automation);
		const auto lanes = lanesOf (automation);
		void* owner = pluginOwner (ctl, slot);
		for (auto& p : all)
			if (filter.empty () || lower (p.title).find (filter) != std::string::npos)
			{
				json j = paramJson (p);
				if (owner && !p.readOnly && laneFor (lanes, owner, pluginTag (p)))
					j["automated"] = true;
				list.push_back (j);
			}
		json out = {{"plugin", valueString (et)}, {"slot", slot == 0 ? json ("instrument") : json (slot)}, {"params", list}};
		if (void* re = lookupValue (ctl, "readEnable", nullptr))
			out["automation_read"] = vcall<int32> (re, MixSlot::GetValue) != 0; // the track's R button
		return out;
	});
}

json setPluginParams (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		int slot = fxSlotArg (args);
		void* et = loadedFx (ctl, t, slot);
		auto all = paramsOf (ctl, slot);
		if (slot == 0 && all.empty ())
			throw std::runtime_error ("the instrument " + valueString (et) + " exposes no parameters MCP for Cubase can write on this Cubase build");
		json changed = applyParams (all, args.value ("params", json::array ()));
		return json {{"plugin", valueString (et)}, {"slot", slot == 0 ? json ("instrument") : json (slot)}, {"changed", changed}};
	});
}

//------------------------------------------------------------------------
// Channel strip: the channel EQ and the strip modules (gate, compressor, tools, saturation, limiter)
//------------------------------------------------------------------------
namespace {

constexpr int kEqBands = 4;
constexpr int kStripSlots = 8;

void* eqValue (void* ctl, int band, const char* what)
{
	return lookupValue (ctl, "eqs:band" + std::to_string (band) + ":" + what, nullptr);
}

bool switchedOn (void* v) { return v && vcall<float> (v, MixSlot::GetNormalized) >= 0.5f; }

/** a switch (VstParamValue or Binding value) set the way its button does */
void setSwitch (void* v, bool on)
{
	if (Introspect::className (v).find ("VstParamValue") != std::string::npos)
		editValue (v, MixSlot::SetNormalized, on ? 1.0f : 0.0f);
	else
		editValue (v, MixSlot::SetValue, (int32)(on ? 1 : 0));
}

/** the number a value shows ("100.0Hz", "1.5kHz", "-3.0dB", "1.0") */
json shownNumber (void* v)
{
	std::string t = valueString (v);
	char* end = nullptr;
	double x = strtod (t.c_str (), &end);
	if (end == t.c_str ())
		return t; // "-oo" and the like
	if (*end == 'k' || *end == 'K')
		x *= 1000.0;
	return std::round (x * 100.0) / 100.0;
}

/** names of a stepped value (filter types ...): each step shown once in the model, then the old value back */
std::vector<std::string> stepNames (void* v)
{
	int steps = vcall<int32> (v, MixSlot::Max);
	std::vector<std::string> out;
	if (steps <= 0 || steps > 64)
		return out;
	float before = vcall<float> (v, MixSlot::GetNormalized);
	for (int k = 0; k <= steps; ++k)
	{
		vcall<void> (v, MixSlot::SetNormalized, (float)k / (float)steps);
		out.push_back (valueString (v));
	}
	vcall<void> (v, MixSlot::SetNormalized, before);
	return out;
}

/** Waking the channel EQ. In a loaded project the EQ of a channel does not process the values it is given until
 *  audio runs through it while something is registered with its spectrum display: the EQ view registers when it
 *  opens (eqs:fftUseCount, VstCtrlEQ "enableSpectrum"); after one processed block the EQ follows every change, also
 *  once the view is gone. Cubase processes nothing while the transport stands still and the channel is silent, so
 *  MCP for Cubase registers when it sets the EQ and unregisters after the next render (releaseEqUsers), when the EQ has
 *  certainly processed audio. Playback in Cubase wakes it as well. */
void* eqUsers (void* ctl) { return lookupValue (ctl, "eqs:fftUseCount", nullptr); }

void addEqUser (void* ctl, int32 delta)
{
	if (void* users = eqUsers (ctl))
		editValue (users, MixSlot::SetValue, std::max<int32> (0, vcall<int32> (users, MixSlot::GetValue) + delta));
}

std::set<std::string> gEqUsers; // tracks ("trk_...") registered by MCP for Cubase, released after the next render (main thread)

json eqJson (void* ctl)
{
	json bands = json::array ();
	for (int b = 1; b <= kEqBands; ++b)
	{
		void* on = eqValue (ctl, b, "on");
		if (!on)
			break;
		json j = {{"band", b}, {"on", switchedOn (on)}};
		if (void* v = eqValue (ctl, b, "type"))
			j["type"] = valueString (v);
		if (void* v = eqValue (ctl, b, "freq"))
			j["freq_hz"] = shownNumber (v);
		if (void* v = eqValue (ctl, b, "gain"))
			j["gain_db"] = shownNumber (v);
		if (void* v = eqValue (ctl, b, "q"))
			j["q"] = shownNumber (v);
		if (void* v = eqValue (ctl, b, "inv"))
			j["inverted"] = switchedOn (v);
		if (tExact) // the shown numbers are rounded: the recovery puts the normalized values back
			for (const char* what : {"freq", "gain", "q"})
				if (void* v = eqValue (ctl, b, what))
					j["_normalized"][what] = vcall<float> (v, MixSlot::GetNormalized);
		bands.push_back (j);
	}
	json eq = {{"bands", bands}};
	if (void* b = lookupValue (ctl, "eqs:bypass", nullptr))
		eq["bypass"] = switchedOn (b);
	return eq;
}

/** the modules a strip slot offers (its menu); empty for the fixed EQ position */
std::vector<MenuEntry> stripChoices (void* ctl, int slot)
{
	void* et = effectType (ctl, slot, "strips");
	return et ? menuEntries (et) : std::vector<MenuEntry> {};
}

/** what a strip slot is for, from the modules it offers (the user can reorder the slots) */
std::string stripKind (const std::vector<MenuEntry>& choices)
{
	static const std::vector<std::pair<const char*, const char*>> kinds = {
	    {"gate", "gate"}, {"compressor", "compressor"}, {"limiter", "limiter"}, {"maximizer", "limiter"},
	    {"saturation", "saturation"}, {"magneto", "saturation"}, {"deesser", "tools"}, {"envelopeshaper", "tools"}};
	for (auto& c : choices)
		for (auto& k : kinds)
			if (lower (c.name).find (k.first) != std::string::npos)
				return k.second;
	return {};
}

json stripModuleJson (void* ctl, int slot, const std::vector<MenuEntry>& choices, bool withParams)
{
	void* et = effectType (ctl, slot, "strips");
	bool loaded = vcall<int32> (et, MixSlot::GetValue) > 0;
	json j = {{"kind", stripKind (choices)}, {"module", loaded ? json (valueString (et)) : json (nullptr)}};
	json avail = json::array ();
	for (auto& c : choices)
		avail.push_back (c.name);
	j["available"] = avail;
	if (loaded)
	{
		if (void* b = lookupValue (ctl, slotValue ("strips", slot, "bypass"), nullptr))
			j["bypass"] = switchedOn (b);
		if (withParams)
		{
			json ps = json::array ();
			for (auto& p : paramsOf (ctl, slot, "strips"))
				ps.push_back (paramJson (p));
			j["params"] = ps;
		}
	}
	return j;
}

/** strip slot of a module kind ("compressor") or of a module name ("Tube Compressor") */
int stripSlotOf (void* ctl, const std::string& want, std::vector<MenuEntry>& choicesOut)
{
	std::string w = lower (want);
	for (int n = 1; n <= kStripSlots; ++n)
	{
		auto choices = stripChoices (ctl, n);
		if (choices.empty ())
			continue;
		bool hit = stripKind (choices) == w;
		for (auto& c : choices)
			hit = hit || lower (c.name) == w;
		if (hit)
		{
			choicesOut = choices;
			return n;
		}
	}
	throw std::runtime_error ("no channel strip module '" + want +
	                          "': use gate, compressor, tools, saturation, limiter or a module name (see get_channel_strip)");
}

} // namespace

json getChannelStrip (const json& args)
{
	return run ([&] {
		ExactScope exact (args);
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		json mods = json::array ();
		for (int n = 1; n <= kStripSlots; ++n)
		{
			auto choices = stripChoices (ctl, n);
			if (choices.empty ())
				continue;
			json m = stripModuleJson (ctl, n, choices, args.value ("params", true));
			if (!m["module"].is_null ())
				try
				{
					m["sidechain"] = sideChainState (s, {{"track", args.value ("track", json ())}, {"module", m["module"]}});
				}
				catch (const std::exception&) // module without side-chain switch
				{
				}
			mods.push_back (m);
		}
		json out = {{"track", Session::name (t->po)}, {"eq", eqJson (ctl)}, {"modules", mods}};
		if (void* b = lookupValue (ctl, "strips:bypass", nullptr))
			out["modules_bypass"] = switchedOn (b);
		return out;
	});
}

json setChannelEq (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		// check everything first, so a bad band changes nothing
		struct Change { void* v; float normalized; };
		std::vector<Change> todo;
		auto number = [&] (void* v, const json& x, double lo, double hi, const char* what) {
			if (!x.is_number ())
				throw std::runtime_error (std::string (what) + ": a number");
			double d = x.get<double> ();
			if (d < lo || d > hi)
				throw std::runtime_error (std::string (what) + ": " + std::to_string ((int)lo) + ".." + std::to_string ((int)hi));
			std::ostringstream o;
			o << d;
			todo.push_back ({v, parsedNormalized (v, o.str ())});
		};
		for (auto& c : args.value ("bands", json::array ()))
		{
			int b = c.value ("band", 0);
			if (b < 1 || b > kEqBands || !eqValue (ctl, b, "on"))
				throw std::runtime_error ("band: 1.." + std::to_string (kEqBands));
			auto need = [&] (const char* what) {
				void* v = eqValue (ctl, b, what);
				if (!v)
					throw std::runtime_error ("band " + std::to_string (b) + " has no '" + what + "'");
				return v;
			};
			if (c.contains ("type"))
			{
				void* v = need ("type");
				auto names = stepNames (v);
				std::string want = lower (c["type"].get<std::string> ());
				int k = -1;
				for (size_t i = 0; i < names.size (); ++i)
					if (lower (names[i]) == want)
						k = (int)i;
				if (k < 0)
				{
					std::string list;
					for (auto& n : names)
						list += (list.empty () ? "" : ", ") + n;
					throw std::runtime_error ("band " + std::to_string (b) + " type: one of " + list);
				}
				todo.push_back ({v, names.size () > 1 ? (float)k / (float)(names.size () - 1) : 0.0f});
			}
			if (c.contains ("freq_hz"))
				number (need ("freq"), c["freq_hz"], 20, 20000, "freq_hz");
			if (c.contains ("gain_db"))
				number (need ("gain"), c["gain_db"], -24, 24, "gain_db");
			if (c.contains ("q"))
				number (need ("q"), c["q"], 0.5, 12, "q");
			if (c.contains ("inverted"))
				todo.push_back ({need ("inv"), c["inverted"].get<bool> () ? 1.0f : 0.0f});
			if (c.contains ("on"))
				todo.push_back ({need ("on"), c["on"].get<bool> () ? 1.0f : 0.0f});
			// internal (recovery): the exact values read before the change, after the rounded numbers above
			if (c.contains ("_normalized") && c["_normalized"].is_object ())
				for (auto& [what, n] : c["_normalized"].items ())
					if ((what == "freq" || what == "gain" || what == "q") && n.is_number () && n.get<double> () >= 0 && n.get<double> () <= 1)
						todo.push_back ({need (what.c_str ()), n.get<float> ()});
		}
		for (auto& x : todo)
			editValue (x.v, MixSlot::SetNormalized, x.normalized);
		if (args.contains ("bypass"))
		{
			void* b = lookupValue (ctl, "eqs:bypass", nullptr);
			if (!b)
				throw std::runtime_error ("this channel has no EQ bypass");
			setSwitch (b, args["bypass"].get<bool> ());
		}
		std::string id = idOf ("trk_", t->po);
		if (gEqUsers.insert (id).second)
			addEqUser (ctl, +1);
		return json {{"track", Session::name (t->po)}, {"eq", eqJson (ctl)}};
	});
}

void releaseEqUsers ()
{
	run ([&] {
		Session s;
		for (auto& id : gEqUsers)
			try
			{
				if (void* ctl = channelController (s.track (json (id))))
					addEqUser (ctl, -1);
			}
			catch (const std::exception&) // track deleted meanwhile: nothing to release
			{
			}
		gEqUsers.clear ();
		return json ();
	});
}

json setChannelStrip (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		json out = {{"track", Session::name (t->po)}};
		if (!args.contains ("module"))
		{
			if (!args.contains ("bypass"))
				throw std::runtime_error ("give 'module' (and module, bypass or params), or 'bypass' for all modules");
			void* b = lookupValue (ctl, "strips:bypass", nullptr);
			if (!b)
				throw std::runtime_error ("this channel has no channel strip");
			setSwitch (b, args["bypass"].get<bool> ());
			out["modules_bypass"] = switchedOn (b);
			return out;
		}
		std::vector<MenuEntry> choices;
		int slot = stripSlotOf (ctl, args["module"].get<std::string> (), choices);
		void* et = effectType (ctl, slot, "strips");
		// load: the module named in 'module' (if it is a module name) or in 'load'; null unloads
		std::string wantName;
		bool unload = args.contains ("load") && args["load"].is_null ();
		if (args.contains ("load") && args["load"].is_string ())
			wantName = args["load"].get<std::string> ();
		else
			for (auto& c : choices)
				if (lower (c.name) == lower (args["module"].get<std::string> ()))
					wantName = c.name;
		int32 moduleBefore = vcall<int32> (et, MixSlot::GetValue); // put back when the rest of the call is refused (#28)
		if (unload || !wantName.empty ())
		{
			int value = 0;
			if (!unload)
			{
				for (auto& c : choices)
					if (lower (c.name) == lower (wantName))
						value = c.tag;
				if (!value)
				{
					std::string list;
					for (auto& c : choices)
						list += (list.empty () ? "" : ", ") + c.name;
					throw std::runtime_error ("this strip slot offers " + list);
				}
			}
			if (vcall<int32> (et, MixSlot::GetValue) != value)
			{
				if (vcall<int32> (et, MixSlot::GetValue) > 0)
					requireDiscard (args, "the module " + valueString (et));
				vcall<void> (iface (et, "Steinberg::IValue2"), FxSlot::SetInt, (int32)value);
				if (vcall<int32> (et, MixSlot::GetValue) != value)
					throw std::runtime_error ("Cubase did not accept the module");
			}
		}
		bool loaded = vcall<int32> (et, MixSlot::GetValue) > 0;
		json changedParams;
		void* bypass = nullptr;
		try
		{
			if ((args.contains ("bypass") || args.contains ("params")) && !loaded)
				throw std::runtime_error ("no module loaded in this slot: give 'load' (one of the available modules)");
			if (args.contains ("bypass") && !(bypass = lookupValue (ctl, slotValue ("strips", slot, "bypass"), nullptr)))
				throw std::runtime_error ("module has no bypass switch");
			if (args.contains ("params")) // before the bypass: a refused batch leaves the switch as it was (issue #28)
				changedParams = applyParams (paramsOf (ctl, slot, "strips"), args["params"]);
		}
		catch (const std::exception& e)
		{ // the parameters of a module can only be checked once it is loaded: a module this call loaded goes again
			if (vcall<int32> (et, MixSlot::GetValue) != moduleBefore)
			{
				vcall<void> (iface (et, "Steinberg::IValue2"), FxSlot::SetInt, moduleBefore);
				bool back = vcall<int32> (et, MixSlot::GetValue) == moduleBefore;
				throw std::runtime_error (std::string (e.what ()) + (back ? " The module change was taken back too."
				                                                          : " The module could not be put back: check this strip slot."));
			}
			throw;
		}
		if (bypass)
			setSwitch (bypass, args["bypass"].get<bool> ());
		json mod = stripModuleJson (ctl, slot, choices, false);
		if (args.contains ("params"))
			mod["changed"] = changedParams;
		else if (loaded)
		{
			json ps = json::array ();
			for (auto& p : paramsOf (ctl, slot, "strips"))
				ps.push_back (paramJson (p));
			mod["params"] = ps;
		}
		out["module"] = mod;
		return out;
	});
}

//------------------------------------------------------------------------
// Sends
//------------------------------------------------------------------------
namespace {

constexpr int kMaxSends = 8; // Pro; sendSlots () is the running edition's number

std::string sendName (int slot, const char* what) { return "sends:slot" + std::to_string (slot) + ":" + what; }

/** An audio bus in a submenu as Cubase shows it once it is chosen ("Left - Stereo In"); other entries as they are. */
std::string shownName (const MenuEntry& e)
{
	if (e.path.size () <= e.name.size () + 1)
		return e.name;
	std::string up = e.path.substr (0, e.path.size () - e.name.size () - 1);
	return e.name + " - " + up.substr (up.rfind ('/') + 1); // npos + 1 = 0: the whole name
}

/** Route a bus value (send destination, channel output) to the menu entry named 'dest' (null or "": none).
 *  Names match the entry, its menu path, or the part after "Group - " / "FX - "; Cubase offers only routings
 *  without feedback. */
/** the destinations a bus menu offers, by name (the part after "<kind> - " as chooseBus matches it) */
std::vector<std::string> outputChoices (void* bus)
{
	std::vector<std::string> out;
	for (auto& e : menuEntries (bus))
	{
		size_t dash = e.name.find (" - ");
		out.push_back (dash == std::string::npos ? e.name : e.name.substr (dash + 3));
	}
	return out;
}

int busTag (void* bus, const json& dest, const std::string& what)
{
	if (dest.is_null () || dest == "")
		return 0;
	std::string want = lower (dest.get<std::string> ());
	std::vector<MenuEntry> hits;
	std::string offered;
	for (auto& e : menuEntries (bus))
	{
		std::string n = lower (e.name);
		size_t dash = n.find (" - ");
		if (n == want || lower (e.path) == want || lower (shownName (e)) == want || (dash != std::string::npos && n.substr (dash + 3) == want))
			hits.push_back (e);
		offered += (offered.empty () ? "" : ", ") + e.path;
	}
	if (hits.empty ())
		throw std::runtime_error ("no " + what + " '" + dest.get<std::string> () + "'; offered: " + offered);
	if (hits.size () > 1)
		throw std::runtime_error (what + " '" + dest.get<std::string> () + "' is ambiguous");
	return hits[0].tag;
}

void setBus (void* bus, int value, const std::string& what)
{
	vcall<void> (iface (bus, "Steinberg::IValue2"), FxSlot::SetInt, (int32)value);
	if (vcall<int32> (bus, MixSlot::GetValue) != value)
		throw std::runtime_error ("Cubase did not accept the " + what);
}

void chooseBus (void* bus, const json& dest, const std::string& what) { setBus (bus, busTag (bus, dest, what), what); }

json sendJson (void* ctl, int slot, void* bus)
{
	json j = {{"slot", slot}, {"destination", vcall<int32> (bus, MixSlot::GetValue) != 0 ? json (valueString (bus)) : json (nullptr)}};
	if (void* on = lookupValue (ctl, sendName (slot, "on"), nullptr))
		j["on"] = vcall<int32> (on, MixSlot::GetValue) != 0;
	if (void* vol = lookupValue (ctl, sendName (slot, "volume"), "VSTVolumeValue"))
	{
		double db = gainToDb (vcall<float> (vol, MixSlot::GetGain));
		j["volume_db"] = std::isfinite (db) ? json (round1 (db)) : json ("-inf");
	}
	if (void* pp = lookupValue (ctl, sendName (slot, "prePost"), nullptr))
		j["pre_fader"] = vcall<int32> (pp, MixSlot::GetValue) != 0;
	return j;
}

} // namespace

namespace {
json channelDetail (Node* t, int phase = -1)
{
	void* ctl = channelController (*t);
	if (!ctl)
		return json ();
	json sends = json::array ();
	for (int n = 1; (phase < 0 || phase == 1) && n <= sendSlots (); ++n)
	{
		void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue");
		if (!bus)
			break;
		if (vcall<int32> (bus, MixSlot::GetValue) != 0)
			sends.push_back (sendJson (ctl, n, bus));
	}
	// channel strip: loaded modules with bypass and their parameter values as text (meters left out: they move)
	json strip = json::array ();
	for (int n = 1; n <= kStripSlots; ++n)
	{
		if (phase >= 0 && phase != n + 3) continue;
		void* et = effectType (ctl, n, "strips");
		if (!et || vcall<int32> (et, MixSlot::GetValue) <= 0)
			continue;
		if (menuEntries (et).empty ())
			continue; // the fixed EQ position: the channel EQ, reported once under "eq" (its "Show Spectrum" is display only)
		json m = {{"slot", n}, {"module", valueString (et)}};
		if (void* b = lookupValue (ctl, slotValue ("strips", n, "bypass"), nullptr))
			m["bypass"] = switchedOn (b);
		json ps = json::object ();
		for (auto& p : paramsOf (ctl, n, "strips"))
			if (!p.readOnly && !p.title.empty () && !displayOnly (p.title)) // a display switch is no mix change
		ps[p.title] = valueString (p.value);
		m["params"] = ps;
		strip.push_back (m);
	}
	json c = json::object ();
	if (phase < 0) c["track"] = Session::name (t->po);
	if (phase < 0 || phase == 1) c["sends"] = sends;
	if (phase < 0 || phase == 2) c["eq"] = eqJson (ctl);
	if (phase < 0 || phase == 3) c["inserts"] = insertsJson (ctl);
	if (phase < 0 || (phase >= 4 && phase <= 9)) c["strip"] = strip;
	if (phase < 0 || phase == 10)
	if (void* b = lookupValue (ctl, "strips:bypass", nullptr))
		c["strip_bypass"] = switchedOn (b);
    return c;
}
} // namespace
json channelState ()
{
    return run ([&] {
        Session s (Session::Tree::Tracks);
        json out = json::object ();
        for (auto t : s.tracks ()) {
            auto c = channelDetail (t);
            if (!c.is_null ()) out[idOf ("trk_", t->po)] = std::move (c);
        }
        return out;
    });
}
namespace {
// These COM references are used/released only on the host UI thread.
// A notification or tool edit invalidates them BEFORE the next native read. Holding
// references prevents address reuse; the epoch check prevents using a changed collection.
using HostRef = std::shared_ptr<FUnknown>;
HostRef keepHost (FUnknown* p) {
    if (p) p->addRef ();
    return HostRef (p, [] (FUnknown* v) { if (v) v->release (); });
}
static std::atomic<unsigned long long> gCaptureLimits {0};
static std::atomic<size_t> gCaptureItems {0};
struct HostCursor {
    // Never retain an iterator across UI turns. References share one allocation;
    // current-record pointers alias that owner instead of allocating per event.
    std::shared_ptr<std::vector<FUnknown*>> items;
    size_t index = 0;
    bool loaded = false, done = false;
    double retryAfter = 0;
    ReadCursor<HostRef> record;
    FUnknown* peek (FUnknown* parent) {
        if (!loaded) {
            if (BackgroundRead::clockMs () < retryAfter)
                throw std::runtime_error ("background collection exceeds UI capture budget; retry deferred");
            BackgroundRead::checkpoint (true);
            BackgroundRead::Unit unit;
            HostRef iterator (vcall<FUnknown*> (parent, Slot::Children), [] (FUnknown* p) { if (p) p->release (); });
            auto found = std::shared_ptr<std::vector<FUnknown*>> (new std::vector<FUnknown*>, [] (auto* values) {
                for (auto* p : *values) p->release ();
                delete values;
            });
            if (iterator) {
                vcall<void> (iterator.get (), Slot::First);
                const void* receiver = iterator.get ();
#ifdef _WIN32
                const int nextSlot = Abi::windowsDispatch (receiver, Slot::Next);
#else
                const int nextSlot = Abi::slotOf (receiver, Slot::Next);
#endif
                // The exact receiver/method was just validated. No edit or UI turn
                // can interleave until the local iterator has been released.
                auto next = reinterpret_cast<FUnknown* (*) (const void*)> ((*(void* const* const*)receiver)[nextSlot]);
                const double started = BackgroundRead::clockMs ();
                const double limit = BackgroundRead::current ? BackgroundRead::current->limitMs : 16;
                while (auto* item = next (receiver)) {
                    found->push_back (item); item->addRef ();
                    if (found->size () % 64 == 0) {
                        if (BackgroundRead::clockMs () - started >= limit) {
                            retryAfter = BackgroundRead::clockMs () + 30000;
                            ++gCaptureLimits; gCaptureItems = found->size ();
                            throw std::runtime_error ("background collection exceeds UI capture budget; no partial snapshot published");
                        }
                        if (auto* budget = BackgroundRead::current; budget && !budget->allowed ()) {
                            budget->interrupted = true;
                            throw std::runtime_error ("background collection capture cancelled");
                        }
                    }
                }
            }
            items = std::move (found); loaded = true;
        }
        auto* value = record.peek ([&] () -> std::optional<HostRef> {
            return index < items->size () ? std::optional<HostRef> (HostRef (items, (*items)[index])) : std::nullopt;
        });
        done = record.done;
        return value ? value->get () : nullptr;
    }
    void advance () { record.advance (); ++index; }
};

struct WatchTree {
    HostRef root;
    unsigned long long epoch;
    struct Page { HostCursor cursor; json rows = json::array (); };
    std::map<std::string, Page> pages;
    std::map<std::string, HostRef> objects;
    explicit WatchTree (FUnknown* r) : root (keepHost (r)), epoch (Watch::revision ()) {}
};
static std::unique_ptr<WatchTree> gReadTree;
WatchTree& readTree (Session& s) {
    if (!gReadTree || gReadTree->root.get () != s.rootPO || gReadTree->epoch != Watch::revision ())
        gReadTree = std::make_unique<WatchTree> (s.rootPO);
    return *gReadTree;
}
FUnknown* watchObject (Session& s, const std::string& id) {
    auto& tree = readTree (s);
    auto it = tree.objects.find (id);
    if (it == tree.objects.end ()) throw std::runtime_error ("background manifest invalidated");
    return it->second.get ();
}
FUnknown* watchParent (Session& s, const json& path) {
    return path.empty () ? s.rootPO : watchObject (s, path.back ().get<std::string> ());
}
} // namespace
json watchCaptureStatus () {
    return {{"budget_exceeded", gCaptureLimits.load ()}, {"last_limited_collection_items", gCaptureItems.load ()},
        {"retry_delay_seconds", 30}, {"partial_snapshots_published", false}};
}

json watchTracksPage (const json& path, size_t offset)
{
    return run ([&] {
        Session s (Session::Tree::None);
        auto& tree = readTree (s);
        auto& page = tree.pages[path.dump ()];
        auto* parent = watchParent (s, path);
        // Already enumerated prefixes are reused by all readers and mixer phases.
        for (int n = 0; n < 16 && !page.cursor.done && page.rows.size () < offset + 16; ++n) {
            BackgroundRead::checkpoint ();
            auto* child = page.cursor.peek (parent);
            if (!child) break;
            BackgroundRead::Unit unit;
            std::string type;
            auto kind = Session::kindOf (Introspect::className (child), type);
            if (kind == Kind::Track || kind == Kind::Folder) {
                auto id = idOf ("trk_", child);
                tree.objects[id] = keepHost (child);
                page.rows.push_back ({{"project", idOf ("prj_", s.project)}, {"id", id}, {"path", path}, {"folder", kind == Kind::Folder}});
            }
            page.cursor.advance ();
        }
        json rows = json::array ();
        size_t next = offset;
        while (next < page.rows.size () && rows.size () < 16) rows.push_back (page.rows.at (next++));
        return json {{"project", idOf ("prj_", s.project)}, {"tracks", rows}, {"done", page.cursor.done && next == page.rows.size ()}, {"next", next}};
    });
}
json watchChannel (const json& track, int phase)
{
    return run ([&] {
        Session s (Session::Tree::None);
        if (track.at ("project") != idOf ("prj_", s.project))
            throw std::runtime_error ("background project changed");
        Node t;
        t.po = watchObject (s, track.at ("id").get<std::string> ());
        t.cls = Introspect::className (t.po);
        t.kind = Session::kindOf (t.cls, t.type);
        if (phase == 0) {
            Strip st;
            if (!stripOf (t, st)) return json ();
            return stripJson (t, st);
        }
        return channelDetail (&t, phase);
    });
}

json getSends (const json& args)
{
	return run ([&] {
		ExactScope exact (args);
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		json list = json::array ();
		for (int n = 1; n <= sendSlots (); ++n)
		{
			void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue");
			if (!bus)
				break;
			if (vcall<int32> (bus, MixSlot::GetValue) != 0)
				list.push_back (sendJson (ctl, n, bus));
		}
		return json {{"track", Session::name (t->po)}, {"sends", list}};
	});
}

json setSend (const json& args)
{
	return run ([&] {
		Session s;
		Node* t = nullptr;
		void* ctl = insertController (s, args, &t);
		int slot = args.value ("slot", 0);
		if (slot < 1 || slot > kMaxSends)
			throw std::runtime_error ("slot: 1.." + std::to_string (kMaxSends));
		requireSlot ("send", slot);
		void* bus = lookupValue (ctl, sendName (slot, "outputBus"), "VSTBusValue");
		if (!bus)
			throw std::runtime_error ("this channel has no send " + std::to_string (slot));
		if (args.contains ("destination"))
		{
			chooseBus (bus, args["destination"], "destination");
		}
		if (args.contains ("volume_db"))
		{
			void* vol = lookupValue (ctl, sendName (slot, "volume"), "VSTVolumeValue");
			const json& v = args["volume_db"];
			double db = parseDb (v);
			if (db > 6.0)
				throw std::runtime_error ("volume_db: at most +6 dB");
			if (vol)
				editValue (vol, MixSlot::SetGain, (!std::isfinite (db) || db <= -120.0) ? 0.0f : (float)std::pow (10.0, db / 20.0));
		}
		if (args.contains ("on"))
			if (void* on = lookupValue (ctl, sendName (slot, "on"), nullptr))
				editValue (on, MixSlot::SetValue, (int32)(args["on"].get<bool> () ? 1 : 0));
		if (args.contains ("pre_fader"))
			if (void* pp = lookupValue (ctl, sendName (slot, "prePost"), nullptr))
				editValue (pp, MixSlot::SetValue, (int32)(args["pre_fader"].get<bool> () ? 1 : 0));
		return json {{"track", Session::name (t->po)}, {"send", sendJson (ctl, slot, bus)}};
	});
}

//------------------------------------------------------------------------
// Side-chain inputs of insert plug-ins and channel-strip modules
//------------------------------------------------------------------------
namespace {

/** A plug-in that can listen to a side-chain: an insert slot or a channel-strip module of a track. */
struct SideChain
{
	Node* t = nullptr;
	void* ctl = nullptr;
	const char* group = "inserts";
	int slot = 0;
	void* active = nullptr; // "<group>:slot<n>:activateSidechain", the plug-in window's side-chain button
	std::string label;      // "Ins. 1" / "Strip 2", as Cubase names the input in routing menus
};

SideChain sideChainOf (Session& s, const json& args)
{
	SideChain sc;
	sc.ctl = insertController (s, args, &sc.t);
	if (args.contains ("module"))
	{
		std::vector<MenuEntry> choices;
		sc.group = "strips";
		sc.slot = stripSlotOf (sc.ctl, args["module"].get<std::string> (), choices);
		sc.label = "Strip " + std::to_string (sc.slot);
	}
	else
	{
		sc.slot = slotArg (args);
		sc.label = "Ins. " + std::to_string (sc.slot);
	}
	void* et = effectType (sc.ctl, sc.slot, sc.group);
	if (!et || vcall<int32> (et, MixSlot::GetValue) <= 0)
		throw std::runtime_error (std::string (sc.group == std::string ("strips") ? "no module loaded in that strip slot"
		                                                                           : "no plug-in in insert slot ") +
		                          (sc.group == std::string ("strips") ? "" : std::to_string (sc.slot)));
	sc.active = lookupValue (sc.ctl, slotValue (sc.group, sc.slot, "activateSidechain"), nullptr);
	if (!sc.active)
		throw std::runtime_error ("this slot has no side-chain switch");
	return sc;
}

bool sideChainActive (const SideChain& sc) { return vcall<int32> (sc.active, MixSlot::GetValue) != 0; }

/** another channel's send 1 menu: routing menus list side-chain inputs of every channel but their own */
void* viaMenu (Session& s, const SideChain& sc)
{
	for (auto t : s.tracks ())
	{
		if (t == sc.t || t->type == "output" || t->type == "input")
			continue;
		if (void* ctl = channelController (*t))
			if (void* bus = lookupValue (ctl, sendName (1, "outputBus"), "VSTBusValue"))
				return bus;
	}
	return nullptr;
}

/** The input's name in routing menus ("Music: Ins. 1 - Compressor [Mono]"); "" when the menus do not offer it
 *  (side-chain off, or the plug-in has no side-chain input). */
std::string sideChainInput (Session& s, const SideChain& sc, void* menuBus = nullptr)
{
	std::string prefix = lower (Session::name (sc.t->po) + ": " + sc.label + " - ");
	auto find = [&] (void* bus) -> std::string {
		for (auto& e : menuEntries (bus))
		{
			size_t at = lower (e.name).find (prefix);
			if (at != std::string::npos)
				return e.name.substr (at);
		}
		return "";
	};
	if (menuBus)
		return find (menuBus);
	// a channel's menu leaves out what would feed back into it (a group or FX channel the track plays through),
	// so every other channel's menu is asked until one offers the input
	for (auto t : s.tracks ())
	{
		if (t == sc.t || t->type == "output" || t->type == "input")
			continue;
		if (void* ctl = channelController (*t))
			if (void* bus = lookupValue (ctl, sendName (1, "outputBus"), "VSTBusValue"))
			{
				std::string got = find (bus);
				if (!got.empty ())
					return got;
			}
	}
	return "";
}

struct Feed { Node* t; int send; };

/** sends of other channels that go to the input */
std::vector<Feed> sideChainFeeds (Session& s, const SideChain& sc, const std::string& input)
{
	std::vector<Feed> out;
	if (input.empty ())
		return out;
	for (auto t : s.tracks ())
	{
		if (t == sc.t || t->type == "output" || t->type == "input")
			continue;
		void* ctl = channelController (*t);
		for (int n = 1; ctl && n <= sendSlots (); ++n)
			if (void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue"))
				if (vcall<int32> (bus, MixSlot::GetValue) != 0 && lower (valueString (bus)) == lower (input))
					out.push_back ({t, n});
	}
	return out;
}

json sideChainJson (Session& s, const SideChain& sc)
{
	json j = {{"active", sideChainActive (sc)}};
	if (!sideChainActive (sc))
		return j;
	std::string input = sideChainInput (s, sc);
	j["input"] = input.empty () ? json (nullptr) : json (input);
	json src = json::array ();
	for (auto& f : sideChainFeeds (s, sc, input))
	{
		json one = {{"track", Session::name (f.t->po)}, {"track_id", idOf ("trk_", f.t->po)}};
		one.update (sendJson (channelController (*f.t), f.send, lookupValue (channelController (*f.t), sendName (f.send, "outputBus"), "VSTBusValue")));
		one.erase ("destination");
		src.push_back (one);
	}
	j["sources"] = src;
	return j;
}

json sideChainState (Session& s, const json& args) { return sideChainJson (s, sideChainOf (s, args)); }

} // namespace

json setSidechain (const json& args)
{
	return run ([&] {
		Session s;
		SideChain sc = sideChainOf (s, args);
		bool was = sideChainActive (sc);
		bool want = args.contains ("active") ? args["active"].get<bool> () : (args.contains ("sources") ? true : was);
		if (was && !want) // switched off: the sends that fed it are cleared, not left pointing at nothing
		{
			std::string old = sideChainInput (s, sc);
			for (auto& f : sideChainFeeds (s, sc, old))
				chooseBus (lookupValue (channelController (*f.t), sendName (f.send, "outputBus"), "VSTBusValue"), json (nullptr), "destination");
		}
		if (want != was)
			editValue (sc.active, MixSlot::SetValue, (int32)(want ? 1 : 0));
		std::string input;
		if (want)
		{
			input = sideChainInput (s, sc);
			if (input.empty () && viaMenu (s, sc))
			{
				if (!was)
					editValue (sc.active, MixSlot::SetValue, (int32)0);
				throw std::runtime_error ("'" + valueString (effectType (sc.ctl, sc.slot, sc.group)) + "' has no side-chain input");
			}
		}
		if (args.contains ("sources"))
		{
			if (!want)
				throw std::runtime_error ("sources need an active side-chain");
			if (input.empty ())
				throw std::runtime_error ("no other channel to feed the side-chain");
			std::vector<Node*> wantSrc;
			for (auto& id : args["sources"])
			{
				Node& t = s.track (id);
				if (&t == sc.t)
					throw std::runtime_error ("a track cannot feed its own side-chain");
				wantSrc.push_back (&t);
			}
			double db = args.value ("level_db", 0.0);
			if (db > 6.0)
				throw std::runtime_error ("level_db: at most +6 dB");
			auto feeds = sideChainFeeds (s, sc, input);
			// sends that go there but whose track is no longer a source: cleared
			for (auto& f : feeds)
				if (std::find (wantSrc.begin (), wantSrc.end (), f.t) == wantSrc.end ())
					chooseBus (lookupValue (channelController (*f.t), sendName (f.send, "outputBus"), "VSTBusValue"), json (nullptr), "destination");
			for (Node* t : wantSrc)
			{
				void* ctl = channelController (*t);
				if (!ctl)
					throw std::runtime_error ("track '" + Session::name (t->po) + "' has no audio channel to send from");
				int use = 0;
				for (auto& f : feeds)
					if (f.t == t)
						use = f.send;
				for (int n = 1; !use && n <= sendSlots (); ++n)
					if (void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue"))
						if (vcall<int32> (bus, MixSlot::GetValue) == 0)
							use = n;
				if (!use)
					throw std::runtime_error ("track '" + Session::name (t->po) + "' has no free send");
				chooseBus (lookupValue (ctl, sendName (use, "outputBus"), "VSTBusValue"), json (input), "destination");
				if (void* vol = lookupValue (ctl, sendName (use, "volume"), "VSTVolumeValue"))
					editValue (vol, MixSlot::SetGain, db <= -120.0 ? 0.0f : (float)std::pow (10.0, db / 20.0));
				if (void* on = lookupValue (ctl, sendName (use, "on"), nullptr))
					editValue (on, MixSlot::SetValue, (int32)1);
				if (args.contains ("pre_fader"))
					if (void* pp = lookupValue (ctl, sendName (use, "prePost"), nullptr))
						editValue (pp, MixSlot::SetValue, (int32)(args["pre_fader"].get<bool> () ? 1 : 0));
			}
		}
		json out = {{"track", Session::name (sc.t->po)}, {"plugin", valueString (effectType (sc.ctl, sc.slot, sc.group))}};
		if (args.contains ("module"))
			out["module"] = args["module"];
		else
			out["slot"] = sc.slot;
		out["sidechain"] = sideChainJson (s, sc);
		return out;
	});
}

//------------------------------------------------------------------------
// Automation: volume, pan and mute lanes (read and written). Send levels and plug-in parameters are resolved and
// checked as targets; their existing lanes are read (issue #57), but not yet created or written.
//------------------------------------------------------------------------
namespace {

struct AutoTarget
{
	Node* track = nullptr;
	void* automation = nullptr; // IAutomation
	FUnknown* lane = nullptr;   // IProjectObject2 of the MAutomationTrackEvent (nullptr: none yet)
	int kind = 0;               // 0 volume, 1 pan, 2 mute, 3 send level, 4 plug-in parameter
	Strip strip;
	void* readEnable = nullptr; // channel's "readEnable" Binding value: the track's R button
	void* sendVolume = nullptr; // kind 3: the send's VSTVolumeValue
	std::optional<Param> plug;  // kind 4: the parameter
	json desc;                  // kinds 3 and 4: the checked target (describeTarget)
	void* owner = nullptr;      // kinds 3 and 4: the device whose lane it is (ASendSlot, VstCtrlInternalEffect)
	uint32_t tag = 0;           // kinds 3 and 4: the lane's parameter tag
};

/** Automation read state as the track's R button shows it. */
bool readState (const AutoTarget& a)
{
	if (a.readEnable)
		return vcall<int32> (a.readEnable, MixSlot::GetValue) != 0;
	return vcall<int32> (a.automation, AutoSlot::IsRead) != 0;
}

/** Switch automation read like the R button: through the channel's readEnable value with
 *  the edit protocol. Only that connects the lanes to playback; IAutomation::setRead alone
 *  sets the flag but the engine keeps ignoring the curves. */
void setReadState (const AutoTarget& a, bool on)
{
	if (a.readEnable)
		editValue (a.readEnable, MixSlot::SetValue, (int32)(on ? 1 : 0));
	else
		vcall<int32> (a.automation, AutoSlot::SetRead, (int32)(on ? 1 : 0));
}

int kindOf (const std::string& p)
{
	if (p == "volume") return 0;
	if (p == "pan") return 1;
	if (p == "mute") return 2;
	throw std::runtime_error ("param must be volume, pan or mute");
}

/** A send or an insert plug-in parameter of a track as an automation target, checked: the send must be routed, the
 *  slot must hold a plug-in, the parameter must exist once, be writable, and match what the caller expects
 *  (destination, plugin, param_id), so a stale target is refused. */
json describeTarget (Node& t, const json& tg)
{
	void* ctl = channelController (t);
	if (!ctl)
		throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio channel");
	std::string kind = tg.value ("kind", "");
	json d = {{"kind", kind}, {"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}};
	if (kind == "send")
	{
		int slot = 0;
		std::string want = tg.contains ("destination") && tg["destination"].is_string () ? lower (tg["destination"].get<std::string> ()) : "";
		auto destOf = [&] (int n) -> std::string {
			void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue");
			return bus && vcall<int32> (bus, MixSlot::GetValue) != 0 ? valueString (bus) : "";
		};
		auto matches = [&] (const std::string& dest) {
			std::string l = lower (dest);
			size_t dash = l.find (" - ");
			return l == want || (dash != std::string::npos && l.substr (dash + 3) == want);
		};
		if (tg.contains ("slot"))
		{
			if (!tg["slot"].is_number_integer () || tg["slot"].get<int> () < 1 || tg["slot"].get<int> () > kMaxSends)
				throw std::runtime_error ("target.slot: send 1.." + std::to_string (kMaxSends));
			requireSlot ("send", tg["slot"].get<int> ());
			slot = tg["slot"].get<int> ();
			std::string dest = destOf (slot);
			if (dest.empty ())
				throw std::runtime_error ("send " + std::to_string (slot) + " of '" + Session::name (t.po) + "' is not routed (no destination)");
			if (!want.empty () && !matches (dest))
				throw std::runtime_error ("stale target: send " + std::to_string (slot) + " of '" + Session::name (t.po) + "' now goes to '" + dest +
				                          "', not '" + tg["destination"].get<std::string> () + "'. Nothing was changed.");
		}
		else if (!want.empty ())
		{
			std::vector<int> hits;
			for (int n = 1; n <= sendSlots (); ++n)
				if (std::string dest = destOf (n); !dest.empty () && matches (dest))
					hits.push_back (n);
			if (hits.empty ())
				throw std::runtime_error ("no send of '" + Session::name (t.po) + "' goes to '" + tg["destination"].get<std::string> () + "'");
			if (hits.size () > 1)
				throw std::runtime_error ("ambiguous target: sends " + std::to_string (hits[0]) + " and " + std::to_string (hits[1]) + " both go to '" +
				                          tg["destination"].get<std::string> () + "'; give target.slot");
			slot = hits[0];
		}
		else
			throw std::runtime_error ("a send target needs slot or destination");
		void* bus = lookupValue (ctl, sendName (slot, "outputBus"), "VSTBusValue");
		json sj = sendJson (ctl, slot, bus);
		d["slot"] = slot;
		d["destination"] = sj["destination"];
		d["on"] = sj.value ("on", json ());
		d["value"] = sj.value ("volume_db", json ());
		d["unit"] = "dB";
		d["range"] = {"-inf", 6};
		d["label"] = "send " + std::to_string (slot) + " of '" + Session::name (t.po) + "' to '" + sj["destination"].get<std::string> () + "'";
		return d;
	}
	if (kind == "plugin")
	{
		int slot = 0;
		std::string wantPlugin = tg.contains ("plugin") && tg["plugin"].is_string () ? lower (tg["plugin"].get<std::string> ()) : "";
		auto pluginIn = [&] (int n) -> std::string {
			void* et = effectType (ctl, n);
			return et && vcall<int32> (et, MixSlot::GetValue) > 0 ? valueString (et) : "";
		};
		auto pluginMatches = [&] (const std::string& name) { return lower (name) == wantPlugin || lower (name).find (wantPlugin) != std::string::npos; };
		if (tg.contains ("slot"))
		{
			if (!tg["slot"].is_number_integer () || tg["slot"].get<int> () < 1 || tg["slot"].get<int> () > FxSlot::MaxInsertSlots)
				throw std::runtime_error ("target.slot: insert slot 1.." + std::to_string (FxSlot::MaxInsertSlots));
			requireSlot ("insert slot", tg["slot"].get<int> ());
			slot = tg["slot"].get<int> ();
			std::string name = pluginIn (slot);
			if (name.empty ())
				throw std::runtime_error ("insert slot " + std::to_string (slot) + " of '" + Session::name (t.po) + "' is empty");
			if (!wantPlugin.empty () && !pluginMatches (name))
				throw std::runtime_error ("stale target: insert slot " + std::to_string (slot) + " now holds '" + name + "', not '" +
				                          tg["plugin"].get<std::string> () + "'. Nothing was changed.");
		}
		else if (!wantPlugin.empty ())
		{
			std::vector<int> hits;
			for (int n = 1; n <= insertSlots (); ++n)
				if (std::string name = pluginIn (n); !name.empty () && pluginMatches (name))
					hits.push_back (n);
			if (hits.empty ())
				throw std::runtime_error ("no insert of '" + Session::name (t.po) + "' is '" + tg["plugin"].get<std::string> () + "'");
			if (hits.size () > 1)
				throw std::runtime_error ("ambiguous target: insert slots " + std::to_string (hits[0]) + " and " + std::to_string (hits[1]) + " both hold '" +
				                          tg["plugin"].get<std::string> () + "'; give target.slot");
			slot = hits[0];
		}
		else
			throw std::runtime_error ("a plug-in target needs slot or plugin");
		auto params = paramsOf (ctl, slot);
		const Param* p = nullptr;
		if (tg.contains ("param_id"))
		{
			for (auto& x : params)
				if (x.id >= 0 && tg["param_id"].is_number_integer () && x.id == tg["param_id"].get<int64_t> ())
					p = &x;
			if (!p)
				throw std::runtime_error ("stale target: '" + pluginIn (slot) + "' in slot " + std::to_string (slot) + " has no parameter id " + tg["param_id"].dump () +
				                          " (another plug-in or version?). Nothing was changed.");
		}
		else if (tg.contains ("index"))
		{
			for (auto& x : params)
				if (tg["index"].is_number_integer () && x.index == tg["index"].get<int> ())
					p = &x;
			if (!p)
				throw std::runtime_error ("no parameter index " + tg["index"].dump () + " in insert slot " + std::to_string (slot));
		}
		else if (tg.contains ("param") && tg["param"].is_string ())
		{
			std::string n = lower (tg["param"].get<std::string> ());
			std::vector<const Param*> exact, partial;
			for (auto& x : params)
			{
				if (lower (x.title) == n)
					exact.push_back (&x);
				else if (!n.empty () && lower (x.title).find (n) != std::string::npos)
					partial.push_back (&x);
			}
			auto& use = exact.empty () ? partial : exact;
			if (use.empty ())
				throw std::runtime_error ("no parameter '" + tg["param"].get<std::string> () + "' in '" + pluginIn (slot) + "' (get_plugin_params lists them)");
			if (use.size () > 1)
				throw std::runtime_error ("ambiguous target: '" + tg["param"].get<std::string> () + "' matches '" + use[0]->title + "' and '" + use[1]->title +
				                          "'; give target.index or target.param_id");
			p = use[0];
		}
		else
			throw std::runtime_error ("a plug-in target needs param (name), index or param_id");
		if (p->readOnly)
			throw std::runtime_error ("parameter '" + p->title + "' is read-only (a meter or display); it cannot be automated");
		json pj = paramJson (*p);
		d["slot"] = slot;
		d["plugin"] = pluginIn (slot);
		d["index"] = p->index;
		if (p->id >= 0)
			d["param_id"] = p->id;
		d["name"] = p->title;
		d["value"] = pj["value"];
		d["normalized"] = pj["normalized"];
		if (!p->units.empty ())
			d["unit"] = p->units;
		if (p->steps > 0)
			d["steps"] = p->steps;
		d["range"] = {0, 1};
		d["label"] = "'" + p->title + "' of " + d["plugin"].get<std::string> () + " (insert " + std::to_string (slot) + ") on '" + Session::name (t.po) + "'";
		return d;
	}
	throw std::runtime_error ("target.kind must be volume, pan, mute, send or plugin");
}

/** The lane parameter of a call: 'param', or target.kind for volume, pan and mute (send and plug-in targets are
 *  resolved by sendOrPluginTarget). */
std::string laneParam (Session&, const json& args)
{
	if (!args.contains ("target"))
		return args.value ("param", "volume");
	const json& tg = args["target"];
	if (!tg.is_object () || !tg.contains ("kind") || !tg["kind"].is_string ())
		throw std::runtime_error ("target: an object with kind volume, pan, mute, send or plugin");
	std::string k = tg["kind"];
	if (k == "volume" || k == "pan" || k == "mute")
	{
		if (args.contains ("param") && args["param"] != k)
			throw std::runtime_error ("param and target.kind disagree");
		return k;
	}
	throw std::runtime_error ("internal: send and plug-in targets are resolved elsewhere");
}

bool isSendOrPlugin (const json& args)
{
	if (!args.contains ("target") || !args["target"].is_object ())
		return false;
	std::string k = args["target"].value ("kind", "");
	return k == "send" || k == "plugin";
}

AutoTarget sendOrPluginTarget (Session& s, const json& args);

/** The lane a call means: volume, pan or mute ('param' or target.kind), or a send level or plug-in parameter (target,
 *  checked as describeTarget: stale, ambiguous and read-only targets are refused). create: make the lane when there is
 *  none (no undo step in Cubase). */
AutoTarget autoTarget (Session& s, const json& args, bool create)
{
	if (isSendOrPlugin (args))
	{
		AutoTarget a = sendOrPluginTarget (s, args);
		if (create && !a.lane)
			a.lane = createLane (a.automation, a.owner, a.tag);
		return a;
	}
	AutoTarget a;
	a.track = &s.track (args.value ("track", json ()));
	if (!stripOf (*a.track, a.strip))
		throw std::runtime_error ("track '" + Session::name (a.track->po) + "' has no audio channel (MIDI tracks: use write_controllers)");
	a.kind = kindOf (laneParam (s, args));
	if (void* ctl = channelController (*a.track))
		a.readEnable = lookupValue (ctl, "readEnable", nullptr);
	void* itrack = iface (a.track->po, "Steinberg::ITrack");
	a.automation = vcall<void*> (itrack, AutoSlot::Automation);
	if (!a.automation)
		throw std::runtime_error ("internal: track has no automation");
	void* at = vcall<void*> (a.automation, AutoSlot::TrackFor, (int32)a.kind, (int32)(create ? 1 : 0));
	if (at)
		a.lane = (FUnknown*)Introspect::subobject (at, "Steinberg::IProjectObject2");
	if (create && !a.lane)
		throw std::runtime_error ("Cubase could not create the automation lane");
	return a;
}

/** The lane a reading call means, never created. */
AutoTarget readTarget (Session& s, const json& args) { return autoTarget (s, args, false); }

/** A send level or plug-in parameter (target, checked as describeTarget) with its existing lane, found by its device
 *  and tag (nullptr: none yet). */
AutoTarget sendOrPluginTarget (Session& s, const json& args)
{
	const json tg = args.value ("target", json ());
	const std::string k = tg.value ("kind", "");
	AutoTarget a;
	a.track = &s.track (args.value ("track", json ()));
	a.desc = describeTarget (*a.track, tg); // throws for a track without an audio channel, a stale or ambiguous target
	void* ctl = channelController (*a.track);
	stripOf (*a.track, a.strip);
	a.readEnable = lookupValue (ctl, "readEnable", nullptr);
	a.automation = vcall<void*> (iface (a.track->po, "Steinberg::ITrack"), AutoSlot::Automation);
	if (!a.automation)
		throw std::runtime_error ("internal: track has no automation");
	const int slot = a.desc["slot"];
	void* owner = nullptr;
	uint32_t tag = 0;
	if (k == "send")
	{
		a.kind = 3;
		a.sendVolume = lookupValue (ctl, sendName (slot, "volume"), "VSTVolumeValue");
		owner = sendOwner (ctl, slot);
		tag = kSendLevelTag;
	}
	else
	{
		a.kind = 4;
		for (auto& p : paramsOf (ctl, slot))
			if (p.index == a.desc["index"].get<int> ())
				a.plug = p;
		if (!a.plug)
			throw std::runtime_error ("internal: the parameter disappeared");
		owner = pluginOwner (ctl, slot);
		tag = pluginTag (*a.plug);
	}
	if (!owner || (k == "send" && !a.sendVolume))
		throw std::runtime_error ("MCP for Cubase cannot find the device that owns this " + k + "'s automation on this Cubase build; nothing was changed");
	a.owner = owner;
	a.tag = tag;
	a.lane = laneFor (lanesOf (a.automation), owner, tag);
	return a;
}

/** normalized automation value <-> musical value */
json fromNorm (const AutoTarget& a, double n)
{
	if (a.kind == 0)
	{
		float db = vcall<float> (a.strip.volume, AutoSlot::PositionToDb, (float)n); // normalized fader position
		return db <= -254.0f ? json ("-inf") : json (tExact ? (double)db : std::round (db * 10.0) / 10.0);
	}
	if (a.kind == 1)
		return tExact ? (n - 0.5) * 200.0 : std::round ((n - 0.5) * 200.0);
	if (a.kind == 3)
	{
		float db = vcall<float> (a.sendVolume, AutoSlot::PositionToDb, (float)n); // the send level's fader position
		return db <= -254.0f ? json ("-inf") : json (tExact ? (double)db : std::round (db * 10.0) / 10.0);
	}
	if (a.kind == 4)
	{ // the plug-in's own text for that value (VST3 IEditController::getParamStringByValue)
		int32 index = -1;
		Steinberg::Vst::String128 str {};
		ParamController scan;
		if (auto* ec = editControllerOf (a.plug->value, index, scan);
		    ec && a.plug->id >= 0 && ec->getParamStringByValue ((Steinberg::Vst::ParamID)a.plug->id, n, str) == Steinberg::kResultOk)
		{
			size_t len = 0;
			while (len < 128 && str[len])
				++len;
			std::string t = readU16 ((const char16_t*)str, (uint32_t)len);
			bool number = !t.empty () && (std::isdigit ((unsigned char)t[0]) || t[0] == '-' || t[0] == '+' || t[0] == '.');
			return !number || a.plug->units.empty () || t.find (a.plug->units) != std::string::npos ? t : t + " " + a.plug->units; // "Off", not "Off On/Off"
		}
		return std::round (n * 10000.0) / 10000.0;
	}
	return n >= 0.5;
}

double toNorm (const AutoTarget& a, const json& v)
{
	if (a.kind == 0)
	{
		double db = parseDb (v);
		if (db > 6.0)
			throw std::runtime_error ("volume: at most +6 dB");
		if (!std::isfinite (db) || db <= -120.0)
			return 0.0;
		return std::clamp ((double)vcall<float> (a.strip.volume, AutoSlot::DbToPosition, (float)db), 0.0, 1.0);
	}
	if (a.kind == 1)
	{
		if (!v.is_number ())
			throw std::runtime_error ("pan: a number -100..100");
		return std::clamp (0.5 + v.get<double> () / 200.0, 0.0, 1.0);
	}
	if (a.kind == 3)
	{
		double db = parseDb (v);
		if (db > 6.0)
			throw std::runtime_error ("send level: at most +6 dB");
		if (!std::isfinite (db) || db <= -120.0)
			return 0.0;
		return std::clamp ((double)vcall<float> (a.sendVolume, AutoSlot::DbToPosition, (float)db), 0.0, 1.0);
	}
	if (a.kind == 4)
	{ // as set_plugin_params reads a value: On/Off, or the text the plug-in shows ("300 ms", "1.5 kHz")
		std::string t = v.is_string () ? v.get<std::string> () : v.dump ();
		std::string l = lower (t);
		if (v.is_boolean () || l == "on" || l == "off")
			return (v.is_boolean () ? v.get<bool> () : l == "on") ? 1.0 : 0.0;
		if (t.empty ())
			throw std::runtime_error ("a plug-in parameter value: the text the plug-in shows, or 'normalized' 0..1");
		bool understood = false;
		double n = parsedNormalized (a.plug->value, t, &understood);
		if (!understood)
			throw std::runtime_error ("the plug-in parameter cannot take the value '" + t + "' (give the text it shows, or 'normalized' 0..1)");
		return std::clamp (n, 0.0, 1.0);
	}
	if (!v.is_boolean () && !v.is_number ())
		throw std::runtime_error ("mute: true or false");
	return (v.is_boolean () ? v.get<bool> () : v.get<double> () != 0) ? 1.0 : 0.0;
}

/** the channel's current static value, normalized (what the lane would anchor) */
double currentNorm (const AutoTarget& a)
{
	if (a.kind == 0)
	{
		if (vcall<float> (a.strip.volume, MixSlot::GetGain) <= 0.0f)
			return 0.0;
		return std::clamp ((double)vcall<float> (a.strip.volume, AutoSlot::DbToPosition, (float)gainToDb (vcall<float> (a.strip.volume, MixSlot::GetGain))), 0.0, 1.0);
	}
	if (a.kind == 1)
		return a.strip.pan ? (double)vcall<float> (a.strip.pan, MixSlot::GetNormalized) : 0.5;
	if (a.kind == 3)
	{
		float g = vcall<float> (a.sendVolume, MixSlot::GetGain);
		return g <= 0.0f ? 0.0 : std::clamp ((double)vcall<float> (a.sendVolume, AutoSlot::DbToPosition, (float)gainToDb (g)), 0.0, 1.0);
	}
	if (a.kind == 4)
		return (double)vcall<float> (a.plug->value, MixSlot::GetNormalized);
	return a.strip.mute && vcall<int32> (a.strip.mute, MixSlot::GetValue) != 0 ? 1.0 : 0.0;
}

struct AutoPoint { FUnknown* po; double t, norm; };

std::vector<AutoPoint> pointsOf (Session& s, FUnknown* lane)
{
	std::vector<AutoPoint> v;
	if (!lane)
		return v;
	auto ctx = s.context (lane);
	for (auto c : Session::children (lane))
	{
		if (Introspect::className (c).find ("MParamEvent") == std::string::npos)
			continue;
		void* cp = Introspect::subobject (c, "Steinberg::ICurvePoint");
		if (!cp)
			continue;
		v.push_back ({c, Session::start (c, ctx), vcall<double> (cp, AutoSlot::GetValue)});
	}
	std::sort (v.begin (), v.end (), [] (auto& x, auto& y) { return x.t < y.t; });
	return v;
}

std::vector<Automation::Point> curveOf (const std::vector<AutoPoint>& pts)
{
	std::vector<Automation::Point> c;
	for (auto& p : pts)
		c.push_back ({p.t, p.norm});
	return c;
}

const char* paramName (int kind) { return kind == 0 ? "volume" : kind == 1 ? "pan" : kind == 2 ? "mute" : kind == 3 ? "send" : "plugin"; }

json laneInfo (const AutoTarget& a)
{
	if (a.kind == 0)
		return {{"unit", "dB"}, {"range", {"-inf", 6}}};
	if (a.kind == 1)
		return {{"unit", "pan"}, {"range", {-100, 100}}};
	if (a.kind == 3)
		return {{"unit", "dB"}, {"range", {"-inf", 6}}};
	if (a.kind == 4)
	{
		json j = {{"range", {0, 1}}};
		if (!a.plug->units.empty ())
			j["unit"] = a.plug->units;
		return j;
	}
	return {{"unit", "on/off"}};
}

/** one tick (1/480 beat) before / after a time, in seconds: where a guard goes when the shape has a point at the edge */
double tickBefore (const TimeMap& tm, double t) { return t - tm.beatsToSeconds (tm.secondsToBeats (t) - 1.0 / 480.0); }
double tickAfter (const TimeMap& tm, double t) { return tm.beatsToSeconds (tm.secondsToBeats (t) + 1.0 / 480.0) - t; }

} // namespace

json automationTargets (const json& args)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		AutoTarget a;
		a.track = &t;
		void* ctl = channelController (t);
		if (!ctl || !stripOf (t, a.strip))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio channel (MIDI tracks: get_controllers / write_controllers)");
		a.readEnable = lookupValue (ctl, "readEnable", nullptr);
		a.automation = vcall<void*> (iface (t.po, "Steinberg::ITrack"), AutoSlot::Automation);
		if (!a.automation)
			throw std::runtime_error ("internal: track has no automation");
		json lanes = json::array ();
		for (int k = 0; k < 3; ++k)
		{
			a.kind = k;
			void* at = vcall<void*> (a.automation, AutoSlot::TrackFor, (int32)k, (int32)0); // look only, never create
			FUnknown* lane = at ? (FUnknown*)Introspect::subobject (at, "Steinberg::IProjectObject2") : nullptr;
			json l = {{"target", {{"kind", paramName (k)}}}, {"value", fromNorm (a, currentNorm (a))}, {"lane", lane != nullptr}, {"writable", true}};
			l.update (laneInfo (a));
			if (lane)
				l["points"] = pointsOf (s, lane).size ();
			lanes.push_back (l);
		}
		const auto allLanes = lanesOf (a.automation); // send and plug-in lanes (issue #57)
		auto laneJson = [&] (json& j, const void* owner, uint32_t tag) {
			FUnknown* l = owner ? laneFor (allLanes, owner, tag) : nullptr;
			j["lane"] = l != nullptr;
			if (l)
				j["points"] = pointsOf (s, l).size ();
		};
		json sends = json::array ();
		for (int n = 1; n <= sendSlots (); ++n)
		{
			void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue");
			if (!bus)
				break;
			if (vcall<int32> (bus, MixSlot::GetValue) == 0)
				continue;
			json sj = sendJson (ctl, n, bus);
			json e = {{"target", {{"kind", "send"}, {"slot", n}, {"destination", sj["destination"]}}},
			          {"value", sj.value ("volume_db", json ())},
			          {"on", sj.value ("on", json ())},
			          {"unit", "dB"},
			          {"range", {"-inf", 6}}};
			void* owner = sendOwner (ctl, n);
			e["writable"] = owner && !devicePath (a.automation, owner).empty ();
			laneJson (e, owner, kSendLevelTag);
			sends.push_back (e);
		}
		std::string filter = lower (args.value ("filter", ""));
		int limit = std::clamp (args.value ("limit", 24), 1, 512);
		json plugins = json::array ();
		for (auto& ins : insertsJson (ctl))
		{
			int slot = ins["slot"];
			json ps = json::array ();
			int more = 0;
			void* owner = pluginOwner (ctl, slot);
			for (auto& p : paramsOf (ctl, slot))
			{
				if (p.readOnly || p.title.empty () || (!filter.empty () && lower (p.title).find (filter) == std::string::npos))
					continue;
				if ((int)ps.size () >= limit)
				{
					++more;
					continue;
				}
				json j = {{"index", p.index}, {"name", p.title}, {"value", valueString (p.value)}};
				if (p.id >= 0)
					j["param_id"] = p.id;
				if (!p.units.empty ())
					j["unit"] = p.units;
				laneJson (j, owner, pluginTag (p));
				ps.push_back (j);
			}
			json pl = {{"slot", slot}, {"plugin", ins["plugin"]}, {"params", ps}, {"writable", owner && !devicePath (a.automation, owner).empty ()},
			           {"target", {{"kind", "plugin"}, {"slot", slot}, {"plugin", ins["plugin"]}}}};
			if (more)
				pl["more_params"] = more;
			plugins.push_back (pl);
		}
		a.kind = 0;
		return json {{"track", Session::name (t.po)},
		             {"track_id", idOf ("trk_", t.po)},
		             {"read", readState (a)},
		             {"lanes", lanes},
		             {"sends", sends},
		             {"plugins", plugins},
		             {"limits", "writable: true = get_automation / write_automation / automation_gesture can read and write the lane "
		                        "(created on the first write: no undo step of its own, a revert removes it again while it is empty). "
		                        "Sends and plug-in parameters are listed with their identity (slot, destination, plug-in, param_id), "
		                        "current value and whether a lane exists (lane, points); pass that identity as 'target'. Plug-in "
		                        "parameters a plug-in marks read-only (meters) are not listed."}};
	});
}

json getAutomation (const json& args, const TimeMap& tm)
{
	return run ([&] {
		ExactScope exact (args);
		Session s;
		AutoTarget a = readTarget (s, args);
		double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e18;
		double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
		json pts = json::array ();
		for (auto& p : pointsOf (s, a.lane))
			if (p.t >= from && p.t < to)
			{
				json j = {{"id", idOf ("aut_", p.po)}, {"pos", tm.format (p.t)}, {"value", fromNorm (a, p.norm)},
				          {"normalized", tExact ? p.norm : std::round (p.norm * 10000.0) / 10000.0}};
				if (tExact)
					j["t"] = p.t; // seconds, unrounded: what a restore writes back
				pts.push_back (j);
			}
		json out = {{"track", Session::name (a.track->po)}, {"param", paramName (a.kind)}, {"read", readState (a)}, {"points", pts}};
		out.update (laneInfo (a));
		if (a.kind >= 3)
		{
			out["target"] = a.desc;
			out["writable"] = a.lane != nullptr || !devicePath (a.automation, a.owner).empty ();
		}
		if (a.lane)
			out["lane"] = Session::name (a.lane);
		else
			out["static_value"] = fromNorm (a, currentNorm (a)); // without a lane the channel plays this value
		return out;
	});
}

json writeAutomation (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		// the lane is created only once the input is known to be good: a refused call leaves no empty lane behind
		// (Cubase has no undo step for creating one)
		AutoTarget a = autoTarget (s, args, false);
		const std::string param = paramName (a.kind);
		const bool dryRun = args.value ("dry_run", false);
		double base = tm.secondsToBeats (tm.parsePosition (args.value ("start", json (1))));
		auto at = [&] (const json& e) {
			if (e.contains ("pos"))
				return tm.parsePosition (e["pos"]);
			return tm.beatsToSeconds (base + e.value ("start", 0.0));
		};
		std::vector<std::pair<double, double>> pts; // seconds, normalized
		for (auto& e : args.value ("points", json::array ()))
		{
			if (e.contains ("normalized"))
			{
				if (!e["normalized"].is_number () || e["normalized"].get<double> () < 0 || e["normalized"].get<double> () > 1)
					throw std::runtime_error ("'normalized' is a number 0..1");
				pts.push_back ({at (e), e["normalized"].get<double> ()});
				continue;
			}
			if (!e.contains ("value"))
				throw std::runtime_error ("each point needs a 'value' (or 'normalized')");
			pts.push_back ({at (e), toNorm (a, e["value"])});
		}
		for (auto& r : args.value ("ramps", json::array ()))
		{
			if (a.kind == 2)
				throw std::runtime_error ("mute has no ramps");
			double t0 = tm.secondsToBeats (at (r));
			double len = r.value ("length", 4.0), res = r.value ("resolution", 0.25);
			if (!(len > 0) || !(res > 0) || !std::isfinite (len) || !std::isfinite (res))
				throw std::runtime_error ("ramp length and resolution must be > 0");
			if (len / res > 4096)
				throw std::runtime_error ("a ramp has at most 4096 steps: use a coarser resolution");
			double v0 = toNorm (a, r.value ("from_value", json ())), v1 = toNorm (a, r.value ("to_value", json ()));
			std::string curve = r.value ("curve", "linear");
			int n = std::max (1, (int)std::round (len / res));
			for (int i = 0; i <= n; ++i)
			{
				double x = (double)i / n;
				pts.push_back ({tm.beatsToSeconds (t0 + x * len), v0 + (v1 - v0) * Automation::shaped (curve, x)});
			}
		}
		if (args.value ("remove_lane", false))
		{ // the whole lane with its points, one undo step; "_if_empty" (revert) keeps a lane that has points
			if (!pts.empty ())
				throw std::runtime_error ("remove_lane cannot be combined with points or ramps");
			if (dryRun)
				throw std::runtime_error ("remove_lane has no dry run: get_automation shows the lane and its points");
			json out = {{"track", Session::name (a.track->po)}, {"param", param}};
			if (args.contains ("read") && args["read"].is_boolean ())
			{
				out["read_before"] = readState (a);
				setReadState (a, args["read"].get<bool> ());
				out["read"] = readState (a);
			}
			if (!a.lane)
			{
				if (args.value ("_if_empty", false))
					return out;
				throw std::runtime_error ("track '" + Session::name (a.track->po) + "' has no " + param + " automation lane");
			}
			size_t n = pointsOf (s, a.lane).size ();
			out["lane"] = Session::name (a.lane);
			if (n && args.value ("_if_empty", false))
			{
				out["lane_kept"] = "it has " + std::to_string (n) + " points";
				return out;
			}
			Edit e (s);
			e.removeLane (a.lane, a.automation);
			e.commit ("MCP: Automationsspur entfernen");
			out["lane_removed"] = true;
			out["points_removed"] = n;
			return out;
		}
		const bool replace = args.value ("mode", "add") == "replace";
		const bool halfOpen = args.contains ("from") || args.contains ("to");
		const bool clearRange = replace && pts.empty () && args.contains ("from") && args.contains ("to");
		if (pts.empty () && !clearRange && args.contains ("read") && args["read"].is_boolean () && args.value ("mode", "add") == "add")
		{ // only the read switch (R): what a revert uses to put it back
			if (!a.lane)
				throw std::runtime_error ("track '" + Session::name (a.track->po) + "' has no " + param + " automation lane");
			if (dryRun)
				return json {{"track", Session::name (a.track->po)}, {"param", param}, {"read", readState (a)}, {"read_after", args["read"]}, {"dry_run", true}};
			bool was = readState (a);
			setReadState (a, args["read"].get<bool> ());
			return json {{"track", Session::name (a.track->po)}, {"lane", Session::name (a.lane)}, {"added", 0}, {"removed", 0},
			             {"read", readState (a)}, {"read_before", was}};
		}
		if (pts.empty () && !clearRange)
			throw std::runtime_error ("nothing to write: give points or ramps (or only 'read' to switch automation read; mode replace "
			                          "with from and to and no points clears that range)");
		if (pts.size () > 20000)
			throw std::runtime_error ("at most 20000 automation points per call");
		if (clearRange && !a.lane)
			throw std::runtime_error ("track '" + Session::name (a.track->po) + "' has no " + param + " automation lane to clear");
		const bool keepOutside = replace && args.value ("keep_outside", true);
		const double fromArg = args.contains ("from") ? tm.parsePosition (args["from"]) : 0;
		const double toArg = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
		std::sort (pts.begin (), pts.end (), [] (auto& x, auto& y) { return x.first < y.first; });
		auto existing = pointsOf (s, a.lane);
		std::vector<Automation::Point> shape;
		for (auto& p : pts)
			shape.push_back ({p.first, p.second});
		// the interval that is replaced: [first, last] written point, or [from, to) / [from, end)
		double from = shape.empty () ? fromArg : shape.front ().t, to = shape.empty () ? toArg : shape.back ().t;
		if (args.contains ("from"))
			from = fromArg;
		if (halfOpen)
			to = toArg;
		if (replace && to < from)
			throw std::runtime_error ("'to' is before 'from'");
		Automation::Splice sp;
		if (replace && keepOutside)
			sp = Automation::splice (curveOf (existing), shape, from, to, tickBefore (tm, from), to < 1e17 ? tickAfter (tm, to) : 0, a.kind == 2, halfOpen);
		else
		{
			sp.add = shape;
			sp.from = shape.empty () ? from : shape.front ().t;
			sp.to = shape.empty () ? to : shape.back ().t;
			if (replace)
				for (auto& p : existing)
					if (p.t >= from - 1e-9 && (halfOpen ? p.t < to - 1e-9 : p.t <= to + 1e-9))
						sp.remove.push_back ({p.t, p.norm});
		}
		// An empty lane holds its first point's value back to the project start. Anchor the channel's current value
		// at the start so the written shape only changes from its first point on (what Cubase does when you draw
		// into an empty lane).
		json anchor;
		double first = 1e18;
		for (auto& p : sp.add)
			first = std::min (first, p.t);
		if (existing.empty () && !sp.add.empty () && first > 1e-6)
		{
			double n = currentNorm (a);
			sp.add.insert (sp.add.begin (), Automation::Point {0.0, n, true});
			anchor = {{"pos", tm.format (0.0)}, {"value", fromNorm (a, n)}};
		}
		size_t guards = 0;
		for (auto& p : sp.add)
			guards += p.guard;
		guards -= anchor.is_null () ? 0 : 1;
		const bool readBefore = readState (a);
		const bool readAfter = args.contains ("read") ? args.value ("read", true) : true;
		if (dryRun)
		{ // the preview: what would be removed and added, with the values as the lane shows them; nothing changes
			auto list = [&] (const std::vector<Automation::Point>& v, bool marks) {
				json l = json::array ();
				for (auto& p : v)
				{
					if (l.size () >= 64)
						break;
					json j = {{"pos", tm.format (p.t)}, {"value", fromNorm (a, p.v)}};
					if (marks && p.guard)
						j["keeps"] = p.t < 1e-6 && !anchor.is_null () ? "anchor: the current value before the first point" : "the existing curve outside the edited range";
					l.push_back (j);
				}
				return l;
			};
			json out = {{"dry_run", true},
			            {"track", Session::name (a.track->po)},
			            {"param", param},
			            {"lane", a.lane ? json (Session::name (a.lane)) : json (nullptr)},
			            {"interval", {{"from", tm.format (sp.from)}, {"to", sp.to < 1e17 ? json (tm.format (sp.to)) : json ("end")}}},
			            {"remove", list (sp.remove, false)},
			            {"add", list (sp.add, true)},
			            {"removed", sp.remove.size ()},
			            {"added", sp.add.size ()},
			            {"guards", guards},
			            {"read_before", readBefore},
			            {"read_after", readAfter},
			            {"note", "Nothing was changed. The same call without dry_run writes exactly these points in one undo step."}};
			if (!a.lane)
				out["lane_created"] = "would be created (no undo step of its own; a revert removes it again while it is empty)";
			if (a.kind >= 3)
				out["target"] = a.desc;
			if (sp.add.size () > 64 || sp.remove.size () > 64)
				out["truncated"] = "the lists show the first 64 points";
			return out;
		}
		const bool laneCreated = !a.lane;
		if (laneCreated)
			a = autoTarget (s, args, true);
		auto ctx = s.context (a.lane);
		Edit e (s);
		int removed = 0;
		for (auto& p : existing)
			for (auto& r : sp.remove)
				if (std::fabs (r.t - p.t) <= 1e-9 && r.v == p.norm)
				{
					e.remove (ctx, p.po), ++removed;
					break;
				}
		for (auto& p : sp.add)
		{
			FUnknown* obj = s.make (CubaseHost::kParamEventCID);
			FUnknown* po = qiNoRef (obj, CubaseHost::projectObject2);
			void* cp = Introspect::subobject (obj, "Steinberg::ICurvePoint");
			if (!po || !cp)
				throw std::runtime_error ("internal: automation point interfaces missing");
			vcall<int32> (po, Slot::SetStart, ctx, p.t, (FUnknown*)nullptr);
			vcall<void> (cp, AutoSlot::SetValue, p.v);
			e.insert (ctx, obj);
		}
		e.commit ("MCP: Automation");
		if (args.contains ("read") || !readBefore)
			setReadState (a, readAfter);
		// read the lane back: every written point there, every removed one gone, the rest as it was
		auto now = pointsOf (s, a.lane);
		auto expect = Automation::applied (curveOf (existing), sp);
		size_t mismatch = 0;
		if (now.size () != expect.size ())
			mismatch = (size_t)std::abs ((long)now.size () - (long)expect.size ());
		else
			for (size_t i = 0; i < now.size (); ++i)
				if (std::fabs (now[i].t - expect[i].t) > 5e-4 || std::fabs (now[i].norm - expect[i].v) > 1e-4)
					++mismatch;
		json out = {{"track", Session::name (a.track->po)}, {"param", param}, {"lane", Session::name (a.lane)}, {"added", sp.add.size ()}, {"removed", removed},
		            {"read", readState (a)}, {"read_before", readBefore},
		            {"interval", {{"from", tm.format (sp.from)}, {"to", sp.to < 1e17 ? json (tm.format (sp.to)) : json ("end")}}},
		            {"verified", mismatch == 0}};
		if (guards)
			out["guards"] = guards; // points that keep the curve outside the edited range as it was
		if (mismatch)
			out["verify"] = "read back " + std::to_string (now.size ()) + " points where " + std::to_string (expect.size ()) +
			                " were expected (" + std::to_string (mismatch) + " differ): check the lane in Cubase";
		if (!anchor.is_null ())
			out["anchor"] = anchor;
		if (laneCreated)
			out["lane_created"] = true; // Cubase has no undo step for it: a revert removes the lane once empty
		if (a.kind >= 3)
			out["target"] = a.desc;
		return out;
	});
}

//------------------------------------------------------------------------
// Production gestures over musical ranges (issue #58): delay throw, reverb swell, filter rise or fall, level dip
//------------------------------------------------------------------------
namespace {

bool nameHas (const std::string& name, std::initializer_list<const char*> words)
{
	std::string l = lower (name);
	for (auto w : words)
		if (l.find (w) != std::string::npos)
			return true;
	return false;
}

const std::initializer_list<const char*> kDelayWords = {"delay", "echo", "tape", "ping"};
const std::initializer_list<const char*> kReverbWords = {"reverb", "verb", "room", "hall", "plate", "space", "chamber", "revelation"};

/** The FX or group track a send's destination names (the longest track name inside the destination text). */
Node* destinationTrack (Session& s, const std::string& dest)
{
	Node* best = nullptr;
	size_t len = 0;
	std::string l = lower (dest);
	for (auto t : s.tracks ())
	{
		std::string n = Session::name (t->po);
		if (n.size () > len && !n.empty () && l.find (lower (n)) != std::string::npos && channelController (*t))
			best = t, len = n.size ();
	}
	return best;
}

/** The plausible targets of a gesture on a track when the caller names none: sends into a delay (throw) or a reverb
 *  (swell), by the destination's name or the plug-ins on the destination channel; filter cutoff parameters of the
 *  track's inserts (rise, fall). Each with why it was chosen. */
json gestureCandidates (Session& s, Node& t, const std::string& kind)
{
	json out = json::array ();
	void* ctl = channelController (t);
	if (!ctl)
		return out;
	if (kind == "throw" || kind == "swell")
	{
		auto words = kind == "throw" ? kDelayWords : kReverbWords;
		for (int n = 1; n <= sendSlots (); ++n)
		{
			void* bus = lookupValue (ctl, sendName (n, "outputBus"), "VSTBusValue");
			if (!bus)
				break;
			if (vcall<int32> (bus, MixSlot::GetValue) == 0)
				continue;
			std::string dest = valueString (bus);
			std::string why;
			if (nameHas (dest, words))
				why = "the destination's name";
			else if (Node* d = destinationTrack (s, dest))
				if (void* dctl = channelController (*d))
					for (auto& ins : insertsJson (dctl))
						if (nameHas (ins.value ("plugin", ""), words))
						{
							why = "'" + ins["plugin"].get<std::string> () + "' on " + Session::name (d->po);
							break;
						}
			if (!why.empty ())
				out.push_back ({{"target", {{"kind", "send"}, {"slot", n}, {"destination", dest}}}, {"why", why}});
		}
	}
	else if (kind == "rise" || kind == "fall")
	{
		for (auto& ins : insertsJson (ctl))
		{
			int slot = ins["slot"];
			for (auto& p : paramsOf (ctl, slot))
			{
				if (p.readOnly || p.title.empty ())
					continue;
				bool cutoff = nameHas (p.title, {"cutoff", "cut-off", "cut off"}) ||
				              (nameHas (p.title, {"freq"}) && nameHas (ins.value ("plugin", ""), {"filter", "morph", "wah", "dual"}));
				if (!cutoff)
					continue;
				json tg = {{"kind", "plugin"}, {"slot", slot}, {"plugin", ins["plugin"]}, {"index", p.index}};
				if (p.id >= 0)
					tg["param_id"] = p.id;
				out.push_back ({{"target", tg}, {"why", "'" + p.title + "' of " + ins["plugin"].get<std::string> ()}});
			}
		}
	}
	return out;
}

} // namespace

json automationGesture (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		const std::string kind = args.value ("gesture", "");
		if (kind != "throw" && kind != "swell" && kind != "rise" && kind != "fall" && kind != "dip")
			throw std::runtime_error ("gesture must be throw (delay), swell (reverb), rise or fall (filter) or dip (level)");
		if (!channelController (t))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no audio channel");
		// --- the range: positions, or a part or audio event (a selected word, a phrase) -------------------------
		double fromS, toS;
		if (args.contains ("event"))
		{
			auto spans = eventSpans ();
			auto it = spans.find (args["event"].is_string () ? args["event"].get<std::string> () : "");
			if (it == spans.end ())
				throw std::runtime_error ("no part or audio event " + args["event"].dump () + " (get_selection gives the selected ones)");
			fromS = it->second.first, toS = it->second.second;
		}
		else
		{
			if (!args.contains ("from") || !args.contains ("to"))
				throw std::runtime_error ("give the range: from and to (bars, \"bar.beat.sixteenth.tick\", markers), 'section', or 'event'");
			fromS = tm.parsePosition (args["from"]), toS = tm.parsePosition (args["to"]);
		}
		if (!(toS > fromS))
			throw std::runtime_error ("the range is empty: 'to' must be after 'from'");
		// --- the target --------------------------------------------------------------------------------------
		json target = args.value ("target", json ());
		json candidates = json::array ();
		if (target.is_null ())
		{
			if (kind == "dip")
				target = {{"kind", "volume"}};
			else
			{
				candidates = gestureCandidates (s, t, kind);
				const char* what = kind == "throw" ? "a delay" : kind == "swell" ? "a reverb" : "a filter cutoff";
				if (candidates.empty ())
					throw std::runtime_error ("missing effect: '" + Session::name (t.po) + "' has no " +
					                          (kind == "rise" || kind == "fall" ? std::string ("insert with a filter cutoff parameter")
					                                                            : std::string ("send into ") + what) +
					                          ". Add one (set_send to an FX channel with " + what + ", or set_insert), or name the target "
					                          "(list_automation_targets).");
				if (candidates.size () > 1)
				{
					std::string list;
					for (auto& c : candidates)
						list += (list.empty () ? "" : "; ") + c["target"].dump () + " (" + c["why"].get<std::string> () + ")";
					throw std::runtime_error ("several targets are plausible for a " + kind + " on '" + Session::name (t.po) + "': " + list +
					                          ". Pass the one you mean as 'target'.");
				}
				target = candidates[0]["target"];
			}
		}
		if (!target.is_object () || !target.contains ("kind"))
			throw std::runtime_error ("target: an object with kind (see list_automation_targets)");
		const std::string tk = target.value ("kind", "");
		json described;
		Automation::Converter conv;
		std::vector<Automation::Point> under; // beats, normalized
		double baseNorm = 0;
		bool laneTarget = tk == "volume" || tk == "pan";
		std::function<json (double)> show; // normalized -> the value as the target shows it
		AutoTarget a;
		std::vector<AutoPoint> existing;
		if (tk == "mute")
			throw std::runtime_error ("a gesture shapes a continuous value: volume, pan, a send level or a plug-in parameter, not mute");
		if (laneTarget)
		{
			json la = {{"track", args["track"]}, {"param", tk}};
			a = autoTarget (s, la, false);
			existing = pointsOf (s, a.lane);
			for (auto& p : existing)
				under.push_back ({tm.secondsToBeats (p.t), p.norm});
			baseNorm = currentNorm (a);
			described = {{"kind", tk}, {"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}, {"label", tk + " of '" + Session::name (t.po) + "'"}};
			described.update (laneInfo (a));
			show = [&] (double n) { return fromNorm (a, n); };
			if (tk == "volume")
			{
				conv.toValue = [&] (double n) { return n <= 0 ? -INFINITY : (double)vcall<float> (a.strip.volume, AutoSlot::PositionToDb, (float)n); };
				conv.toNorm = [&] (double v) {
					return !std::isfinite (v) || v <= -120 ? 0.0 : std::clamp ((double)vcall<float> (a.strip.volume, AutoSlot::DbToPosition, (float)std::min (v, 6.0)), 0.0, 1.0);
				};
			}
			else
			{
				conv.toValue = [] (double n) { return (n - 0.5) * 200.0; };
				conv.toNorm = [] (double v) { return std::clamp (0.5 + v / 200.0, 0.0, 1.0); };
			}
		}
		else
		{
			described = describeTarget (t, target); // stale, ambiguous and read-only targets are refused here
			a = autoTarget (s, {{"track", args["track"]}, {"target", target}}, false);
			existing = pointsOf (s, a.lane);
			for (auto& p : existing)
				under.push_back ({tm.secondsToBeats (p.t), p.norm});
			described.update (laneInfo (a));
			void* ctl = channelController (t);
			if (tk == "send")
			{
				void* vol = lookupValue (ctl, sendName (described["slot"].get<int> (), "volume"), "VSTVolumeValue");
				if (!vol)
					throw std::runtime_error ("internal: the send has no level value");
				conv.toValue = [vol] (double n) { return n <= 0 ? -INFINITY : (double)vcall<float> (vol, AutoSlot::PositionToDb, (float)n); };
				conv.toNorm = [vol] (double v) {
					return !std::isfinite (v) || v <= -120 ? 0.0 : std::clamp ((double)vcall<float> (vol, AutoSlot::DbToPosition, (float)std::min (v, 6.0)), 0.0, 1.0);
				};
				baseNorm = currentNorm (a);
				show = [conv] (double n) {
					double db = conv.toValue (n);
					return std::isfinite (db) && db > -254 ? json (std::round (db * 10.0) / 10.0) : json ("-inf");
				};
			}
			else
			{
				baseNorm = currentNorm (a);
				conv.toValue = [] (double n) { return n; };
				conv.toNorm = [] (double v) { return std::clamp (v, 0.0, 1.0); };
				show = [&] (double n) { return json {{"normalized", std::round (n * 10000.0) / 10000.0}, {"text", fromNorm (a, n)}}; };
			}
		}
		// --- the shape ---------------------------------------------------------------------------------------
		Automation::Gesture g;
		g.kind = kind;
		g.from = tm.secondsToBeats (fromS);
		g.to = tm.secondsToBeats (toS);
		g.attack = args.value ("attack", -1.0);
		g.release = args.value ("release", -1.0);
		g.curve = args.value ("curve", "");
		g.resolution = args.value ("resolution", 0.25);
		if (args.contains ("hold_until"))
			g.holdUntil = tm.secondsToBeats (tm.parsePosition (args["hold_until"]));
		if (args.contains ("level") == args.contains ("amount"))
			throw std::runtime_error ("give 'level' (the value during the gesture: dB for volume and sends, -100..100 for pan, 0..1 for "
			                          "a plug-in parameter) or 'amount' (an offset from the curve that is there, in the same unit)");
		if (args.contains ("level"))
		{
			const json& lv = args["level"];
			if (tk == "plugin")
			{
				if (!lv.is_number () || lv.get<double> () < 0 || lv.get<double> () > 1)
					throw std::runtime_error ("level of a plug-in parameter: normalized 0..1 (get_plugin_params shows the normalized values)");
				g.targetNorm = lv.get<double> ();
			}
			else if (tk == "pan")
				g.targetNorm = conv.toNorm (lv.get<double> ());
			else
			{
				double db = parseDb (lv);
				if (db > 6.0)
					throw std::runtime_error ("level: at most +6 dB");
				g.targetNorm = conv.toNorm (db);
			}
		}
		else
		{
			if (!args["amount"].is_number ())
				throw std::runtime_error ("amount: a number (dB for volume and sends, pan units, normalized for a plug-in parameter)");
			g.offset = args["amount"].get<double> ();
		}
		auto pts = Automation::gesturePoints (g, under, baseNorm, conv);
		// spliced into the lane: the curve before and after the gesture stays exactly as it was
		std::vector<Automation::Point> underS;
		for (auto& p : existing)
			underS.push_back ({p.t, p.norm});
		std::vector<Automation::Point> shapeS;
		for (auto& p : pts)
			shapeS.push_back ({tm.beatsToSeconds (p.t), p.v});
		double a0 = shapeS.front ().t, b0 = shapeS.back ().t;
		auto sp = Automation::splice (underS, shapeS, a0, b0, tickBefore (tm, a0), tickAfter (tm, b0));
		json points = json::array ();
		for (auto& p : sp.add)
		{
			if (points.size () >= 64)
				break;
			json j = {{"pos", tm.format (p.t)}, {"value", show (p.v)}};
			if (p.guard)
				j["keeps"] = "the existing curve";
			points.push_back (j);
		}
		const double preBars = args.value ("pre_roll_bars", 2.0), tailBars = args.value ("tail_bars", 2.0);
		double lb = tm.secondsToBeats (fromS), rb = tm.secondsToBeats (sp.to);
		double listenFrom = tm.barStartBeats (lb), listenTo = rb;
		for (int i = 0; i < (int)std::ceil (preBars) && listenFrom > 0; ++i)
			listenFrom = std::max (0.0, tm.barStartBeats (listenFrom - 1e-6));
		for (int i = 0; i < (int)std::ceil (tailBars); ++i)
			listenTo = tm.barStartBeats (listenTo + 1e-6) + tm.barLengthBeats (listenTo + 1e-6);
		double afterEnd = tm.beatsToSeconds (tm.secondsToBeats (sp.to) + 1.0 / 480);
		double underAfter = underS.empty () ? baseNorm : *Automation::valueAt (underS, afterEnd);
		json out = {{"gesture", kind},
		            {"target", described},
		            {"range", {{"from", tm.format (fromS)}, {"to", tm.format (toS)}}},
		            {"affects", {{"from", tm.format (sp.from)}, {"to", tm.format (sp.to)}}},
		            {"points", points},
		            {"underlying", !existing.empty () ? json ("the lane's curve (" + std::to_string (existing.size ()) + " points): the gesture rides on it")
		                                                         : json ("the static value " + show (baseNorm).dump ())},
		            {"after_end", {{"pos", tm.format (afterEnd)}, {"value", show (underAfter)}}},
		            {"listen", {{"from", tm.format (tm.beatsToSeconds (listenFrom))},
		                        {"to", tm.format (tm.beatsToSeconds (listenTo))},
		                        {"why", "pre-roll and tail around the gesture, to hear it come in and leave; set them with locators and play"}}}};
		if (sp.add.size () > 64)
			out["truncated"] = std::to_string (sp.add.size ()) + " points, the first 64 shown";
		if (!sp.remove.empty ())
			out["replaces"] = std::to_string (sp.remove.size ()) + " existing points inside the gesture (the curve they drew is followed underneath)";
		if (!candidates.empty ())
			out["chosen_because"] = candidates[0]["why"];
		if (tk == "send")
			if (Node* d = destinationTrack (s, described.value ("destination", std::string ())))
				out["alternative"] = {{"what", "the same gesture on the volume of the return channel '" + Session::name (d->po) +
				                                   "': it changes the effect for every track that sends to it, not only for '" + Session::name (t.po) + "'"},
				                      {"tool", "automation_gesture"},
				                      {"arguments", {{"track", idOf ("trk_", d->po)}, {"gesture", kind}, {"target", {{"kind", "volume"}}}}}};
		out["can_apply"] = true;
		if (!args.value ("apply", false))
		{
			out["note"] = "Nothing was changed. The same call with apply: true writes these points in one undo step.";
			return out;
		}
		// --- apply: one undo step through the write_automation path, then read back ------------------------
		json lane = laneTarget ? json {{"track", args["track"]}, {"param", tk}} : json {{"track", args["track"]}, {"target", target}};
		json w = lane;
		w.update ({{"mode", "replace"}, {"keep_outside", true}});
		json wp = json::array ();
		for (auto& p : shapeS)
		{
			char b[48];
			snprintf (b, sizeof b, "%.9fs", p.t);
			wp.push_back ({{"pos", b}, {"normalized", p.v}});
		}
		w["points"] = wp;
		json written = writeAutomation (w, tm);
		if (written.contains ("error"))
			throw std::runtime_error (written["error"].get<std::string> ());
		Session s2;
		AutoTarget a2 = autoTarget (s2, lane, false);
		auto now = curveOf (pointsOf (s2, a2.lane));
		double got = now.empty () ? currentNorm (a2) : *Automation::valueAt (now, afterEnd);
		out["written"] = written;
		out["after_end"]["read_back"] = fromNorm (a2, got);
		out["after_end"]["verified"] = std::fabs (got - underAfter) <= 1e-4;
		for (const char* k : {"read", "read_before", "lane_created"})
			if (written.contains (k))
				out[k] = written[k];
		return out;
	});
}

//------------------------------------------------------------------------
// Markers (position markers and cycle markers on the marker track)
//------------------------------------------------------------------------
namespace {

constexpr int kMarkerTrackSlot = 12; // IProject4: the marker track used for new markers

bool endsWith (const std::string& s, const char* suf)
{
	size_t n = strlen (suf);
	return s.size () >= n && s.compare (s.size () - n, n, suf) == 0;
}

/** The visible marker track; created (own undo step) when create is set and there is none. */
Node* markerTrack (Session& s, bool create)
{
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MMarkerTrackEvent"))
			return t;
	if (!create)
		return nullptr;
	FUnknown* trk = vcall<FUnknown*> (s.project, Slot::CreateTrack, "marker");
	if (!trk)
		throw std::runtime_error ("Cubase could not create a marker track");
	Edit e (s);
	e.insert (s.context (nullptr), trk);
	e.commit ("MCP: Markerspur anlegen");
	s.root = Node {};
	s.root.po = s.rootPO;
	s.root.cls = "MRoot";
	s.build (s.root, 0);
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MMarkerTrackEvent"))
			return t;
	throw std::runtime_error ("internal: new marker track not found");
}

json markerJson (FUnknown* m, FUnknown* ctx, const TimeMap& tm)
{
	std::string cls = Introspect::className (m);
	bool cycle = endsWith (cls, "MRangeMarkerEvent");
	json j = {{"id", idOf ("mrk_", m)}, {"name", Session::name (m)}, {"type", cycle ? "cycle" : "position"},
	          {"pos", tm.format (Session::start (m, ctx))}};
	if (cycle)
	{
		j["end"] = tm.format (Session::end (m, ctx));
		// bar by bar: the signature may change inside the range (2 bars of 4/4 and 2 of 3/4 are 4 bars)
		double b0 = tm.secondsToBeats (Session::start (m, ctx)), b1 = tm.secondsToBeats (Session::end (m, ctx));
		double bars = 0;
		for (int guard = 0; b0 < b1 - 1e-6 && guard < 100000; ++guard)
		{
			double bar = tm.barStartBeats (b0 + 1e-9), len = tm.barLengthBeats (b0 + 1e-9);
			double end = std::min (b1, bar + len);
			bars += (end - b0) / len;
			b0 = bar + len;
		}
		j["bars"] = std::round (bars * 100.0) / 100.0;
	}
	return j;
}

std::vector<FUnknown*> markersOf (Node& mt)
{
	std::vector<FUnknown*> v;
	for (auto c : Session::children (mt.po))
	{
		std::string cls = Introspect::className (c);
		if (endsWith (cls, "MMarkerEvent") || endsWith (cls, "MRangeMarkerEvent"))
			v.push_back (c);
	}
	return v;
}

} // namespace

json getMarkers (const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node* mt = markerTrack (s, false);
		json list = json::array ();
		if (mt)
		{
			auto ctx = s.context (mt->po);
			std::vector<std::pair<double, json>> rows;
			for (auto m : markersOf (*mt))
				rows.push_back ({Session::start (m, ctx), markerJson (m, ctx, tm)});
			std::sort (rows.begin (), rows.end (), [] (auto& a, auto& b) { return a.first < b.first; });
			for (auto& r : rows)
				list.push_back (r.second);
		}
		json out = {{"markers", list}};
		if (!mt)
			out["note"] = "the project has no marker track yet; write_markers creates one";
		return out;
	});
}

//------------------------------------------------------------------------
// Chord track events (issue #67)
//------------------------------------------------------------------------
namespace {

/** The chord track; created (own undo step) when create is set and there is none. */
Node* chordTrack (Session& s, bool create, bool& created)
{
	created = false;
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MChordTrackEvent"))
			return t;
	if (!create)
		return nullptr;
	FUnknown* trk = vcall<FUnknown*> (s.project, Slot::CreateTrack, "chord");
	if (!trk || Introspect::className (trk) != "Steinberg::MChordTrackEvent")
		throw std::runtime_error ("Cubase could not create a chord track");
	Edit e (s);
	e.insert (s.context (nullptr), trk);
	e.commit ("MCP: Akkordspur anlegen");
	created = true;
	s.root = Node {};
	s.root.po = s.rootPO;
	s.root.cls = "MRoot";
	s.build (s.root, 0);
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MChordTrackEvent"))
			return t;
	throw std::runtime_error ("internal: new chord track not found");
}

struct ChordEv { FUnknown* po; double t; int key, bass, structure; };

std::vector<ChordEv> chordEventsOf (Session& s, Node& ct)
{
	std::vector<ChordEv> v;
	auto ctx = s.context (ct.po);
	for (auto c : Session::children (ct.po))
	{
		if (Introspect::className (c) != "Steinberg::MChordEvent")
			continue;
		void* ce = Introspect::subobject (c, "Steinberg::IChordEvent");
		if (!ce)
			continue;
		v.push_back ({c, Session::start (c, ctx), (int)(int16_t)vcall<int32> (ce, ChordSlot::KeyNote), (int)(int16_t)vcall<int32> (ce, ChordSlot::BassNote),
		              (int)(uint16_t)vcall<int32> (ce, ChordSlot::Structure)});
	}
	std::sort (v.begin (), v.end (), [] (auto& a, auto& b) { return a.t < b.t; });
	return v;
}

json chordJson (const ChordEv& c)
{
	json j = {{"id", idOf ("chd_", c.po)}, {"t", c.t}, {"key", c.key}, {"structure", c.structure}};
	if (c.structure != 0)
		j["bass"] = ((c.bass % 12) + 12) % 12;
	return j;
}

} // namespace

json chordEvents ()
{
	return run ([&] {
		Session s;
		bool created = false;
		Node* ct = chordTrack (s, false, created);
		json ev = json::array ();
		if (ct)
			for (auto& c : chordEventsOf (s, *ct))
				ev.push_back (chordJson (c));
		return json {{"track", ct != nullptr}, {"events", ev}};
	});
}

json writeChords (const json& args)
{
	return run ([&] {
		Session s;
		const json add = args.value ("add", json::array ());
		bool created = false;
		Node* ct = chordTrack (s, !add.empty (), created);
		if (!ct)
			throw std::runtime_error ("the project has no chord track");
		auto now = chordEventsOf (s, *ct);
		// everything is checked before the first change
		std::vector<FUnknown*> remove;
		for (auto& id : args.value ("remove", json::array ()))
		{
			FUnknown* hit = nullptr;
			for (auto& c : now)
				if (idOf ("chd_", c.po) == id.get<std::string> ())
					hit = c.po;
			if (!hit)
				throw std::runtime_error ("no chord event '" + id.get<std::string> () + "' (ids come from get_chords_and_keys); nothing was changed");
			remove.push_back (hit);
		}
		for (auto& a : add)
		{
			double t = a.value ("t", -1.0);
			int key = a.value ("key", -1), bass = a.value ("bass", -1), st = a.value ("structure", 0);
			if (t < 0 || key < 0 || key > 11 || bass < 0 || bass > 11 || st <= 0 || st > 0x7ff)
				throw std::runtime_error ("internal: bad chord " + a.dump ());
			for (auto& c : now)
				if (std::fabs (c.t - t) < 1e-4 && std::find (remove.begin (), remove.end (), c.po) == remove.end ())
					throw std::runtime_error ("a chord event is already at that position (" + idOf ("chd_", c.po) + "); nothing was changed");
		}
		auto ctx = s.context (ct->po);
		Edit e (s);
		for (auto po : remove)
			e.remove (ctx, po);
		std::vector<FUnknown*> added;
		for (auto& a : add)
		{
			FUnknown* obj = s.make (CubaseHost::kChordEventCID);
			FUnknown* po = qiNoRef (obj, CubaseHost::projectObject2);
			void* ce = Introspect::subobject (obj, "Steinberg::IChordEvent");
			if (!po || !ce || Introspect::className (obj) != "Steinberg::MChordEvent")
				throw std::runtime_error ("internal: Cubase's chord event has unexpected interfaces");
			vcall<int32> (po, Slot::SetStart, ctx, a["t"].get<double> (), (FUnknown*)nullptr);
			// key first (the bass follows it), then the bass, then the structure: the other order loses the interval the
			// bass doubles (checked live: Am7 then bass G gave Amin/G)
			vcall<int32> (ce, ChordSlot::SetKeyNote, (int32)a["key"].get<int> ());
			vcall<int32> (ce, ChordSlot::SetBassNote, (int32)a["bass"].get<int> ());
			vcall<int32> (ce, ChordSlot::SetStructure, (int32)a["structure"].get<int> ());
			e.insert (ctx, obj);
			added.push_back (po);
		}
		e.commit ("MCP: Akkorde");
		json out = {{"removed", remove.size ()}, {"created_track", created}, {"undo_steps", (created ? 1 : 0) + ((remove.empty () && add.empty ()) ? 0 : 1)}};
		json got = json::array ();
		for (auto& c : chordEventsOf (s, *ct))
			for (auto& p : added)
				if (c.po == p)
					got.push_back (chordJson (c));
		out["added"] = got;
		return out;
	});
}

//------------------------------------------------------------------------
// Arranger track (issue #69): events are sections; chains play them in another order
//------------------------------------------------------------------------
namespace {

Node* arrangerTrack (Session& s, bool create, bool& created)
{
	created = false;
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MPlayRangeTrackEvent"))
			return t;
	if (!create)
		return nullptr;
	FUnknown* trk = vcall<FUnknown*> (s.project, Slot::CreateTrack, "arranger");
	if (!trk || Introspect::className (trk) != "Steinberg::MPlayRangeTrackEvent")
		throw std::runtime_error ("Cubase could not create an arranger track");
	Edit e (s);
	e.insert (s.context (nullptr), trk);
	e.commit ("MCP: Arrangerspur anlegen");
	created = true;
	s.root = Node {};
	s.root.po = s.rootPO;
	s.root.cls = "MRoot";
	s.build (s.root, 0);
	for (auto t : s.tracks ())
		if (endsWith (t->cls, "MPlayRangeTrackEvent"))
			return t;
	throw std::runtime_error ("internal: new arranger track not found");
}

std::vector<FUnknown*> arrangerEvents (Node& t)
{
	std::vector<FUnknown*> v;
	for (auto c : Session::children (t.po))
		if (Introspect::className (c) == "Steinberg::MPlayRangeEvent")
			if (FUnknown* po = qiNoRef (c, CubaseHost::projectObject2))
				v.push_back (po);
	return v;
}

/* Chains (play orders) of the arranger track. The track (MPlayRangeTrackEvent, most derived object) keeps them in a
 * CmLinkedList of MPlayOrderList; one of them is active. A chain is a CmLinkedList of MPlayRangeListItem: a section
 * (the MPlayRangeEvent) and how often it plays (whole repeats plus a fraction of one more pass). Every edit goes
 * through the function the arranger editor calls, and each of those registers one undo step of its own. */
struct ChainEntry
{
	void* item = nullptr;
	void* event = nullptr; // MPlayRangeEvent (most derived)
	int repeats = 1;
	double fraction = 0;
	double total () const { return repeats + fraction; }
};

struct Chain
{
	void* list = nullptr; // MPlayOrderList
	std::string name;
	std::vector<ChainEntry> entries;
};

template <typename T>
T fieldOf (const void* obj, const char* id)
{
	T v {};
	if (!obj || !Introspect::readSafe ((const char*)obj + Abi::field (id), &v, sizeof (T)))
		throw std::runtime_error (std::string ("internal: unreadable ") + id);
	return v;
}

std::vector<void*> listElements (void* list)
{
	std::vector<void*> v;
	for (int32 i = 0; i < 100000; ++i)
	{
		void* e = vcall<void*> (list, ListSlot::At, i);
		if (!e)
			break;
		v.push_back (e);
	}
	return v;
}

std::string chainName (void* list)
{
	using Name = const char16_t* (*) (void*);
	const char16_t* n = ((Name)Abi::function ("MPlayOrderList::name")) (list);
	return n ? utf8 (n) : std::string ();
}

Chain readChain (void* list)
{
	Chain c;
	c.list = list;
	c.name = chainName (list);
	for (void* item : listElements (list))
	{
		ChainEntry e;
		e.item = item;
		e.event = fieldOf<void*> (item, "MPlayRangeListItem::event");
		e.repeats = fieldOf<int32> (item, "MPlayRangeListItem::repeats");
		e.fraction = fieldOf<double> (item, "MPlayRangeListItem::fraction");
		c.entries.push_back (e);
	}
	return c;
}

std::vector<Chain> readChains (void* track, void** active)
{
	std::vector<Chain> out;
	void* list = (char*)track + Abi::field ("MPlayRangeTrackEvent::chains");
	for (void* c : listElements (list))
		out.push_back (readChain (c));
	if (active)
		*active = fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain");
	return out;
}

/** IValue2 of the arranger track's "playorderactivate" value: arranger mode (the play order is followed). The value
 *  belongs to the track's controller, which Cubase attaches on a later pass of its user interface: right after the
 *  arranger track was created there is none yet (null). */
void* arrangerModeValueOrNull (void* track)
{
	using Controller = void* (*) (void*);
	void* ctl = ((Controller)Abi::function ("MEvent::controller")) (track);
	void* ictl = ctl ? Introspect::subobject (ctl, "Steinberg::IController") : nullptr;
	void* v = ictl ? vcall<void*> (ictl, MixSlot::Lookup, "playorderactivate") : nullptr;
	return v ? Introspect::subobject (v, "Steinberg::IValue2") : nullptr;
}

/** The arranger editor's own chain operations; each is one undo step (counted) */
struct PlayOrderOps
{
	void* track;
	int steps = 0;

	void step () { ++steps, ++gUndoSteps; }
	void newChain ()
	{
		((void (*) (void*))Abi::function ("PlayOrder::newChain")) (track);
		step ();
	}
	void duplicateActive ()
	{
		((void (*) (void*))Abi::function ("PlayOrder::duplicateChain")) (track);
		step ();
	}
	void removeActive ()
	{
		((void (*) (void*))Abi::function ("PlayOrder::removeActiveChain")) (track);
		step ();
	}
	void renameActive (const std::string& name)
	{
		auto u = utf16 (name);
		((void (*) (void*, const char16_t*))Abi::function ("PlayOrder::renameActiveChain")) (track, u.c_str ());
		step ();
	}
	void append (void* event)
	{
		((void (*) (void*, void*))Abi::function ("PlayOrder::appendSection")) (track, event);
		step ();
	}
	void setRepeats (void* chain, void* item, double total)
	{
		int whole = (int)std::floor (total);
		((void (*) (void*, void*, void*, int32, double))Abi::function ("PlayOrder::setRepeats")) (track, chain, item, whole, total - whole);
		step ();
	}
	void removeEntry (void* chain, void* item)
	{
		((void (*) (void*, void*, void*))Abi::function ("PlayOrder::removeEntry")) (track, chain, item);
		step ();
	}
	/** MPlayOrderChangeActiveListCommand, registered (and so executed) as one undo step */
	void setActive (void* chain)
	{
		using ProjectOf = void* (*) (void*);
		using Register = uint64_t (*) (void*, const char16_t*, void*);
		auto projectOf = (ProjectOf)Abi::function ("projectOf(MTrackEvent)");
		auto reg = (Register)Abi::function ("CommandManager::registerExecuted");
		void* project = projectOf (track);
#ifdef _WIN32
		void* cmd = Abi::activeChainCommand (track, chain);
#else
		using Ctor = void* (*) (void*, void*, void*);
		auto ctor = (Ctor)Abi::function ("MPlayOrderChangeActiveListCommand::MPlayOrderChangeActiveListCommand");
		void* cmd = allocateHost (Abi::field ("MPlayOrderChangeActiveListCommand::size"));
		ctor (cmd, track, chain);
#endif
		reg (cmd, u"Arranger-Kette wechseln (MCP)", project);
		step ();
		((FUnknown*)cmd)->release ();
	}
};

} // namespace

json arrangerSections ()
{
	return run ([&] {
		Session s;
		bool created = false;
		Node* t = arrangerTrack (s, false, created);
		json ev = json::array ();
		if (t)
		{
			auto ctx = s.context (t->po);
			for (auto po : arrangerEvents (*t))
				ev.push_back ({{"id", idOf ("arr_", po)}, {"name", Session::name (po)}, {"start", Session::start (po, ctx)}, {"end", Session::end (po, ctx)}});
			std::sort (ev.begin (), ev.end (), [] (const json& a, const json& b) { return a["start"].get<double> () < b["start"].get<double> (); });
		}
		json out = {{"track", t != nullptr}, {"sections", ev}};
		if (t)
			try
		{
			void* track = objectTop (t->po);
			std::map<void*, json> sec; // event -> {id, name}
			for (auto po : arrangerEvents (*t))
				sec[objectTop (po)] = {{"id", idOf ("arr_", po)}, {"name", Session::name (po)}};
			void* active = nullptr;
			json chains = json::array ();
			for (auto& c : readChains (track, &active))
			{
				json entries = json::array ();
				for (auto& e : c.entries)
				{
					auto it = sec.find (e.event);
					json j = it != sec.end () ? it->second : json {{"id", nullptr}, {"name", nullptr}};
					entries.push_back ({{"section", j["id"]}, {"name", j["name"]}, {"repeats", e.total ()}});
				}
				chains.push_back ({{"name", c.name}, {"active", c.list == active}, {"entries", entries}});
				if (c.list == active)
					out["active_chain"] = c.name;
			}
			out["chains"] = chains;
			void* mode = arrangerModeValueOrNull (track);
			out["arranger_mode"] = mode ? json (vcall<int32> (mode, FxSlot::GetInt) != 0) : json ();
		}
		catch (const std::exception& e)
		{ // the sections stay readable when this Cubase build hides the chains
			out["chains_error"] = e.what ();
		}
		return out;
	});
}

json writeArrangerChain (const json& args)
{
	return run ([&] {
		Session s;
		bool created = false;
		Node* t = arrangerTrack (s, false, created);
		if (!t)
			throw std::runtime_error ("the project has no arranger track (write_arranger adds sections and creates it)");
		void* track = objectTop (t->po);
		PlayOrderOps ops {track};
		void* active = nullptr;
		auto chains = readChains (track, &active);
		auto find = [&] (const std::string& name) -> void* {
			for (auto& c : chains)
				if (c.name == name)
					return c.list;
			return nullptr;
		};
		const std::string name = args.value ("chain", "");
		void* target = name.empty () ? active : find (name);
		void* mode = arrangerModeValueOrNull (track);
		if (args.contains ("arranger_mode") && !mode)
			throw std::runtime_error ("arranger mode is not reachable yet: Cubase attaches it to a new arranger track on its next "
			                          "user interface pass; try again; nothing was changed");
		void* const previousActive = active;
		json out;

		// sections by event: the caller resolved names to ids
		std::map<std::string, void*> eventOf;
		for (auto po : arrangerEvents (*t))
			eventOf[idOf ("arr_", po)] = objectTop (po);
		struct Want { void* event; double repeats; };
		std::vector<Want> want;
		for (auto& e : args.value ("entries", json::array ()))
		{
			auto it = eventOf.find (e["section"].get<std::string> ());
			if (it == eventOf.end ())
				throw std::runtime_error ("no arranger section " + e["section"].dump () + "; nothing was changed");
			want.push_back ({it->second, e["repeats"].get<double> ()});
		}

		if (args.value ("delete", false))
		{
			if (!target)
				throw std::runtime_error ("no chain '" + name + "'; nothing was changed");
			if (chains.size () < 2)
				throw std::runtime_error ("the only chain cannot be deleted; nothing was changed");
			if (target == active)
			{ // undoing "Remove Chain" does not make the chain active again: these two commands, undone, do
				for (auto& c : chains)
					if (c.list != target)
					{
						ops.setActive (c.list);
						break;
					}
			}
			ops.setActive (target);
			ops.removeActive ();
			out["deleted"] = name;
		}
		else
		{
			if (!target)
			{
				// Undoing "Create Chain" (or a copy) leaves the first chain active, set directly, not by a command. So the
				// first chain is made active by a command before: undoing that command then brings back the chain that
				// was active (the command swaps back to what it replaced).
				void* first = chains.empty () ? nullptr : chains.front ().list;
				if (first && fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain") != first)
					ops.setActive (first);
				if (const std::string from = args.value ("copy_from", ""); !from.empty ())
				{
					void* src = find (from);
					if (!src)
						throw std::runtime_error ("no chain '" + from + "' to copy; nothing was changed");
					if (src != fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain"))
						ops.setActive (src);
					ops.duplicateActive ();
				}
				else
					ops.newChain ();
				target = fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain");
				ops.renameActive (name);
				out["created"] = true;
			}
			if (args.contains ("entries"))
			{
				Chain c = readChain (target);
				size_t keep = 0; // entries that already are what is wanted stay
				while (keep < c.entries.size () && keep < want.size () && c.entries[keep].event == want[keep].event &&
				       std::fabs (c.entries[keep].total () - want[keep].repeats) < 1e-9)
					++keep;
				// removing from the end never puts two entries of one section next to each other (Cubase would merge them)
				for (size_t i = c.entries.size (); i-- > keep;)
					ops.removeEntry (target, c.entries[i].item);
				if (keep < want.size () && target != fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain"))
					ops.setActive (target); // Cubase appends to the active chain only
				for (size_t i = keep; i < want.size (); ++i)
				{
					ops.append (want[i].event);
					auto now = readChain (target).entries;
					if (now.size () != i + 1 || now.back ().event != want[i].event)
						throw std::runtime_error ("internal: Cubase did not append the section as entry " + std::to_string (i + 1) +
						                          " (undo_steps so far: " + std::to_string (ops.steps) + ")");
					if (std::fabs (now.back ().total () - want[i].repeats) > 1e-9)
						ops.setRepeats (target, now.back ().item, want[i].repeats);
				}
			}
			if (args.contains ("rename"))
			{
				if (target != fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain"))
					ops.setActive (target);
				ops.renameActive (args["rename"].get<std::string> ());
			}
		}
		// the chain that plays: as asked, else as it was (when it still exists)
		void* nowActive = fieldOf<void*> (track, "MPlayRangeTrackEvent::activeChain");
		void* wantActive = args.value ("activate", false) && !args.value ("delete", false) ? target : previousActive;
		bool exists = false;
		for (void* c : listElements ((char*)track + Abi::field ("MPlayRangeTrackEvent::chains")))
			exists = exists || c == wantActive;
		if (exists && wantActive != nowActive)
			ops.setActive (wantActive);

		if (mode)
		{
			bool modeBefore = vcall<int32> (mode, FxSlot::GetInt) != 0;
			out["previous_arranger_mode"] = modeBefore;
			if (args.contains ("arranger_mode") && args["arranger_mode"].get<bool> () != modeBefore)
				vcall<void> (mode, FxSlot::SetInt, (int32)(args["arranger_mode"].get<bool> () ? 1 : 0));
		}
		out["undo_steps"] = ops.steps;
		return out;
	});
}

json writeArrangerSections (const json& args)
{
	return run ([&] {
		using Factory = FUnknown* (*) ();
		auto factory = (Factory)Abi::function ("MPlayRangeEvent::create");
		Session s;
		const json add = args.value ("add", json::array ());
		bool created = false;
		Node* t = arrangerTrack (s, !add.empty (), created);
		if (!t)
			throw std::runtime_error ("the project has no arranger track");
		auto ctx = s.context (t->po);
		std::vector<FUnknown*> remove;
		for (auto& id : args.value ("remove", json::array ()))
		{
			FUnknown* hit = nullptr;
			for (auto po : arrangerEvents (*t))
				if (idOf ("arr_", po) == id.get<std::string> ())
					hit = po;
			if (!hit)
				throw std::runtime_error ("no arranger section '" + id.get<std::string> () + "'; nothing was changed");
			remove.push_back (hit);
		}
		Edit e (s);
		for (auto po : remove)
			e.remove (ctx, po);
		std::vector<FUnknown*> added;
		for (auto& a : add)
		{
			FUnknown* obj = factory ();
			if (!obj || Introspect::className (obj) != "Steinberg::MPlayRangeEvent")
				throw std::runtime_error ("internal: Cubase's arranger event factory returned something else");
			s.fresh.insert (Session::identity (obj));
			FUnknown* po = qiNoRef (obj, CubaseHost::projectObject2);
			if (!po)
				throw std::runtime_error ("internal: arranger event has no IProjectObject2");
			double st = a["start"].get<double> (), en = a["end"].get<double> ();
			vcall<int32> (po, Slot::SetStart, ctx, st, (FUnknown*)nullptr);
			vcall<int32> (po, Slot::SetEnd, ctx, en, (FUnknown*)nullptr);
			auto u = utf16 (a["name"].get<std::string> ());
			vcall<int32> (po, Slot::SetName, ctx, u.c_str (), (FUnknown*)nullptr);
			e.insert (ctx, obj);
			added.push_back (po);
		}
		e.commit ("MCP: Arranger");
		json got = json::array ();
		for (auto po : added)
			got.push_back ({{"id", idOf ("arr_", po)}, {"name", Session::name (po)}, {"start", Session::start (po, ctx)}, {"end", Session::end (po, ctx)}});
		return json {{"added", got}, {"removed", remove.size ()}, {"created_track", created},
		             {"undo_steps", (created ? 1 : 0) + ((remove.empty () && add.empty ()) ? 0 : 1)}};
	});
}

json writeMarkers (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node* mt = markerTrack (s, args.contains ("add") && !args["add"].empty ());
		if (!mt)
			throw std::runtime_error ("the project has no marker track");
		auto ctx = s.context (mt->po);
		auto byId = [&] (const std::string& id) -> FUnknown* {
			for (auto m : markersOf (*mt))
				if (idOf ("mrk_", m) == id)
					return m;
			throw std::runtime_error ("no marker '" + id + "' (ids come from get_markers)");
		};
		Edit e (s);
		json added = json::array ();
		int updated = 0, deleted = 0;
		OnceEach once;
		for (auto& d : args.value ("delete", json::array ()))
			once (d, "marker"), e.remove (ctx, byId (d.get<std::string> ())), ++deleted;
		for (auto& u : args.value ("update", json::array ()))
		{
			once (u.value ("id", json ()), "marker");
			FUnknown* m = byId (u.value ("id", ""));
			bool cycle = endsWith (Introspect::className (m), "MRangeMarkerEvent");
			if (u.contains ("end") && !cycle)
				throw std::runtime_error ("'end' only applies to cycle markers");
			const double oldStart = Session::start (m, ctx);
			double ns = u.contains ("pos") ? tm.parsePosition (u["pos"]) : oldStart;
			if (u.contains ("pos"))
				e.setStart (m, ctx, ns); // moves the whole marker (a cycle marker keeps its length)
			if (u.contains ("end"))
			{
				double ne = tm.parsePosition (u["end"]);
				if (ne <= ns)
					throw std::runtime_error ("'end' must be after the marker start");
				// inside one edit Cubase takes the end against the start the marker had before the edit, and the move
				// keeps that length: the end is given as the old start plus the new length (pos 5, end 13 of a marker
				// at 9-17 became 5-9)
				e.setEnd (m, ctx, oldStart + (ne - ns));
			}
			if (u.contains ("name"))
				e.setName (m, ctx, u["name"].get<std::string> ());
			++updated;
		}
		for (auto& a : args.value ("add", json::array ()))
		{
			bool cycle = a.contains ("end");
			double st = tm.parsePosition (a.value ("pos", json ()));
			FUnknown* obj = s.make (cycle ? CubaseHost::kRangeMarkerCID : CubaseHost::kMarkerCID);
			FUnknown* po = qiNoRef (obj, CubaseHost::projectObject2);
			if (!po)
				throw std::runtime_error ("internal: marker has no project object interface");
			vcall<int32> (po, Slot::SetStart, ctx, st, (FUnknown*)nullptr); // start first: setStart moves the whole range
			if (cycle)
			{
				double en = tm.parsePosition (a["end"]);
				if (en <= st)
					throw std::runtime_error ("cycle marker: 'end' must be after 'pos'");
				vcall<int32> (po, Slot::SetEnd, ctx, en, (FUnknown*)nullptr);
			}
			if (a.contains ("name"))
			{
				auto u = utf16 (a["name"].get<std::string> ());
				vcall<int32> (po, Slot::SetName, ctx, u.c_str (), (FUnknown*)nullptr);
			}
			e.insert (ctx, obj);
			added.push_back (markerJson (po, ctx, tm));
		}
		e.commit ("MCP: Marker");
		return json {{"added", added}, {"updated", updated}, {"deleted", deleted}};
	});
}

/** Start/end (seconds) of a marker by name: cycle markers give a range, position markers a point. */
bool findMarker (const std::string& name, double& start, double& end)
{
	bool found = false;
	std::string err;
	Introspect::runGuarded ([&] {
		Session s;
		Node* mt = markerTrack (s, false);
		if (!mt)
			return;
		auto ctx = s.context (mt->po);
		using CubaseMcp::Text::lower;
		for (auto m : markersOf (*mt))
			if (lower (Session::name (m)) == lower (name))
			{
				start = Session::start (m, ctx);
				end = endsWith (Introspect::className (m), "MRangeMarkerEvent") ? Session::end (m, ctx) : start;
				found = true;
				return;
			}
	}, err);
	return found;
}

//========================================================================
// Tempo and time signature
//========================================================================
namespace {
struct MusicalTrack { FUnknown* track; FUnknown* po; FUnknown* ctx; };

MusicalTrack musicalTrack (Session& s, const Abi::Method& m)
{
	auto t = vcall<FUnknown*> (s.project, m);
	auto po = t ? qiNoRef (t, CubaseHost::projectObject2) : nullptr;
	if (!po)
		throw std::runtime_error ("internal: the project has no tempo / signature track");
	return {t, po, s.context (po)};
}

bool tempoTrackOff (FUnknown* tempoTrack) { return (vcall<int32> (tempoTrack, MusicSlot::IsFixed) & 0xff) != 0; }

struct TempoEv { FUnknown* po; FUnknown* to; double t; double bpm; };

std::vector<TempoEv> tempoEvents (const MusicalTrack& mt)
{
	std::vector<TempoEv> v;
	for (auto c : Session::children (mt.po))
		if (auto to = qiNoRef (c, CubaseHost::kTempoEventCID))
		{
			double at = Session::start (c, mt.ctx), bpm = vcall<float> (to, MusicSlot::Bpm);
			if (!std::isfinite (at) || !std::isfinite (bpm) || bpm <= 0)
				throw std::runtime_error ("Cannot read project timing: invalid native tempo event");
			v.push_back ({c, to, at, bpm});
		}
	if (v.empty ()) throw std::runtime_error ("Cannot read project timing: native tempo track is empty or unreadable");
	std::sort (v.begin (), v.end (), [] (auto& a, auto& b) { return a.t < b.t; });
	if (v.front ().t > 1e-9) throw std::runtime_error ("Cannot read project timing: native initial tempo is unknown");
	return v;
}

/** a new tempo event, not inserted yet: position and value set directly (they take effect with the insert) */
FUnknown* newTempoEvent (Session& s, const MusicalTrack& mt, double t, double bpm)
{
	auto to = s.make (CubaseHost::kTempoEventCID);
	auto po = qiNoRef (to, CubaseHost::projectObject2);
	if (!po)
		throw std::runtime_error ("internal: tempo event without IProjectObject2");
	vcall<int32> (to, MusicSlot::SetBpm, mt.ctx, (float)bpm, (FUnknown*)nullptr);
	vcall<int32> (po, Slot::SetStart, mt.ctx, t, (FUnknown*)nullptr);
	return po;
}
} // namespace

std::vector<double> tempoRampTimes ()
{
	std::vector<double> out;
	auto result = run ([&] {
		Session s (Session::Tree::None);
		auto mt = musicalTrack (s, MusicSlot::TempoTrack);
		for (auto& e : tempoEvents (mt))
			if ((vcall<int32> (e.to, MusicSlot::Type) & 0xff) == 1)
				out.push_back (e.t);
		return json ();
	});
	if (result.is_object () && result.contains ("error"))
		throw std::runtime_error ("Cannot read project timing: " + result.at ("error").get<std::string> ());
	return out;
}

std::optional<double> fixedTempo ()
{
	std::optional<double> r;
	auto result = run ([&] {
		Session s (Session::Tree::None);
		auto t = vcall<FUnknown*> (s.project, MusicSlot::TempoTrack);
		if (!t) throw std::runtime_error ("project has no tempo track");
		if (tempoTrackOff (t))
			r = vcall<float> (t, MusicSlot::FixedTempo);
		return json ();
	});
	if (result.is_object () && result.contains ("error"))
		throw std::runtime_error ("Cannot read project timing: " + result.at ("error").get<std::string> ());
	return r;
}

std::optional<TimeMap> constantTiming ()
{
	// A note batch needs timing both for placement and for the undo fingerprint.
	// Query the live interfaces each time. No cached timing survives a user edit.
	std::optional<TimeMap> timing;
	run ([&] {
		Session s (Session::Tree::None);
		auto tempo = musicalTrack (s, MusicSlot::TempoTrack);
		double bpm;
		if (tempoTrackOff (tempo.track))
			bpm = vcall<float> (tempo.track, MusicSlot::FixedTempo);
		else
		{
			auto items = Session::children (tempo.po);
			if (items.size () != 1 || Session::start (items.front (), tempo.ctx) != 0)
				return json ();
			auto event = qiNoRef (items.front (), CubaseHost::kTempoEventCID);
			if (!event) return json ();
			bpm = vcall<float> (event, MusicSlot::Bpm);
		}
		auto meter = musicalTrack (s, MusicSlot::SignatureTrack);
		auto items = Session::children (meter.po);
		if (items.size () != 1 || Session::start (items.front (), meter.ctx) != 0)
			return json ();
		auto sig = qiNoRef (items.front (), CubaseHost::kSignatureEventCID);
		if (!sig) return json ();
		const int n = vcall<int16> (sig, MusicSlot::Numerator);
		const int d = vcall<int16> (sig, MusicSlot::Denominator);
		if (n < 1 || d < 1 || (d & (d - 1)) || !std::isfinite (bpm) || bpm <= 0)
			return json ();
		auto track = [] (json event) {
			return json {{"response", {{"track", {{{"events", {event}}}}}}}};
		};
		timing = TimeMap::fromCubase (track ({{"start_time", 0}, {"tempo", bpm}}),
		                              track ({{"start_time", 0}, {"numerator", n}, {"denominator", d}}));
		return json ();
	});
	return timing;
}

json setTempo (const json& a, const TimeMap& tm)
{
	if (!a.contains ("bpm") || !a["bpm"].is_number ())
		throw std::runtime_error ("'bpm' is required");
	double bpm = a["bpm"].get<double> ();
	if (bpm < 30 || bpm > 300)
		throw std::runtime_error ("bpm must be within 30..300 (Cubase's range)");
	double at = a.contains ("at") ? tm.parsePosition (a["at"]) : 0.0;
	bool hasUntil = a.contains ("until") && !a["until"].is_null ();
	double until = hasUntil ? tm.parsePosition (a["until"]) : 0.0;
	if (at < 0 || (hasUntil && until <= at + 1e-9))
		throw std::runtime_error ("'until' must come after 'at'");
	const bool ramp = a.value ("ramp", false) == true;
	if (ramp && at <= 1e-9)
		throw std::runtime_error ("a ramp leads from the tempo change before 'at' to 'at': give an 'at' after the song start");
	return run ([&] {
		Session s;
		auto mt = musicalTrack (s, MusicSlot::TempoTrack);
		if (tempoTrackOff (mt.track))
		{
			// the project plays one fixed tempo; Cubase keeps it outside the undo history
			if (at > 1e-9 || hasUntil || ramp)
				throw std::runtime_error ("the tempo track is switched off in this project (fixed tempo): only the tempo of "
				                          "the whole song can be set (leave out 'at' and 'until'), or switch the tempo "
				                          "track on in Cubase");
			float previous = vcall<float> (mt.track, MusicSlot::FixedTempo);
			vcall<void> (mt.track, MusicSlot::SetFixedTempo, (float)bpm, (float)0);
			return json {{"fixed_tempo", vcall<float> (mt.track, MusicSlot::FixedTempo)}, {"previous_fixed_tempo", previous}, {"undo_steps", 0},
			             {"note", "fixed tempo (tempo track off): Cubase cannot undo this change; set the old value again"}};
		}
		auto ev = tempoEvents (mt);
		// Cubase stores the interpolation mode on the right endpoint.
		auto isRamp = [] (const TempoEv& x) { return (vcall<int32> (x.to, MusicSlot::Type) & 0xff) == 1; };
		auto tempoAt = [&] (double t) {
			const TempoEv* prev = nullptr;
			for (auto& x : ev)
			{
				if (x.t <= t + 1e-6)
					prev = &x;
				else
				{
					if (prev && isRamp (x))
					{
						double left = tm.secondsToBeats (prev->t);
						double fraction = (tm.secondsToBeats (t) - left) / (tm.secondsToBeats (x.t) - left);
						return prev->bpm + fraction * (x.bpm - prev->bpm);
					}
					break;
				}
			}
			if (!prev)
				throw std::runtime_error ("Cannot edit project timing: previous tempo is unknown");
			return prev->bpm;
		};
		auto eventAt = [&] (double t) -> TempoEv* {
			for (auto& e : ev)
				if (std::fabs (e.t - t) < 1e-6)
					return &e;
			return nullptr;
		};
		// every position is set before any tempo changes (the edit applies at commit), so bars stay where they were
		double restore = hasUntil ? tempoAt (until) : 0;
		int removed = 0;
		Edit e (s);
		for (auto& x : ev)
			if (x.t > at + 1e-6 && (!hasUntil || x.t < until - 1e-6))
			{
				e.remove (mt.ctx, x.po);
				++removed;
			}
		// Keep the incoming slope to within one Cubase tick of a step.
		if (!ramp && at > 0)
			for (auto& x : ev)
				if (x.t >= at - 1e-6)
				{
					double beat = tm.secondsToBeats (at) - 1.0 / MidiFile::kWritePpq;
					double guard = tm.beatsToSeconds (beat);
					if (isRamp (x) && beat > 0 && !eventAt (guard))
					{
						auto po = newTempoEvent (s, mt, guard, tempoAt (guard));
						vcall<int32> (qiNoRef (po, CubaseHost::kTempoEventCID), MusicSlot::SetType, mt.ctx, 1, (FUnknown*)nullptr);
						e.insert (mt.ctx, po);
					}
					break;
				}
		if (hasUntil)
		{
			if (auto end = eventAt (until))
			{
				if (isRamp (*end))
					e.setTempoType (end->to, mt.ctx, 0);
			}
			else
				e.insert (mt.ctx, newTempoEvent (s, mt, until, restore));
		}
		// type 1: a ramp from the event before to this one (Cubase checks the later event's type, 0x1008e6254)
		const int32 type = ramp ? 1 : 0;
		if (auto x = eventAt (at))
		{
			e.setBpm (x->to, mt.ctx, bpm);
			if ((vcall<int32> (x->to, MusicSlot::Type) & 0xff) != type)
				e.setTempoType (x->to, mt.ctx, type);
		}
		else
		{
			FUnknown* po = newTempoEvent (s, mt, at, bpm);
			if (ramp) // set directly before the insert, like position and bpm
				vcall<int32> (qiNoRef (po, CubaseHost::kTempoEventCID), MusicSlot::SetType, mt.ctx, type, (FUnknown*)nullptr);
			e.insert (mt.ctx, po);
		}
		e.commit ("MCP: Tempo");
		json r = {{"undo_steps", 1}};
		if (removed)
			r["removed_tempo_changes"] = removed;
		return r;
	});
}

json setTempoMap (const std::vector<MidiFile::Tempo>& points, double endBeat, const TimeMap& tm)
{
	return run ([&] {
		if (points.empty ())
			return json {{"undo_steps", 0}};
		Session s;
		auto mt = musicalTrack (s, MusicSlot::TempoTrack);
		if (tempoTrackOff (mt.track))
			throw std::runtime_error ("the tempo track is switched off in this project (fixed tempo)");
		auto ev = tempoEvents (mt);
		// every position is taken from the old tempo map: the edit applies at commit, so bars stay where they were
		const double from = tm.beatsToSeconds (points.front ().beat), to = tm.beatsToSeconds (endBeat);
		const TempoEv* first = nullptr;
		int removed = 0;
		Edit e (s);
		for (auto& x : ev)
			if (std::fabs (x.t - from) < 1e-6)
				first = &x;
			else if (x.t > from && x.t < to - 1e-6)
			{
				e.remove (mt.ctx, x.po);
				++removed;
			}
		for (size_t i = 0; i < points.size (); ++i)
			if (i == 0 && first)
			{
				e.setBpm (first->to, mt.ctx, points[0].bpm);
				if ((vcall<int32> (first->to, MusicSlot::Type) & 0xff) != 0)
					e.setTempoType (first->to, mt.ctx, 0);
			}
			else
				e.insert (mt.ctx, newTempoEvent (s, mt, tm.beatsToSeconds (points[i].beat), points[i].bpm));
		e.commit ("MCP: Tempo");
		return json {{"undo_steps", 1}, {"removed_tempo_changes", removed}};
	});
}

json setTimeSignature (const json& a, const TimeMap& tm)
{
	double sec = a.contains ("at") ? tm.parsePosition (a["at"]) : 0.0;
	double beats = tm.secondsToBeats (sec);
	if (std::fabs (tm.barStartBeats (beats) - beats) > 1e-6)
		throw std::runtime_error ("a time signature starts at the beginning of a bar ('at' is " + tm.format (sec) + ")");
	bool remove = a.value ("remove", false);
	int num = 0, den = 0;
	if (!remove)
	{
		num = (int)a.value ("numerator", 0);
		den = (int)a.value ("denominator", 0);
		if (num < 1 || num > 32 || (den != 1 && den != 2 && den != 4 && den != 8 && den != 16 && den != 32))
			throw std::runtime_error ("numerator 1..32 and denominator 1, 2, 4, 8, 16 or 32 are required");
	}
	return run ([&] {
		Session s;
		auto mt = musicalTrack (s, MusicSlot::SignatureTrack);
		FUnknown *po = nullptr, *so = nullptr;
		for (auto c : Session::children (mt.po))
			if (auto x = qiNoRef (c, CubaseHost::kSignatureEventCID); x && std::fabs (Session::start (c, mt.ctx) - sec) < 1e-6)
				po = c, so = x;
		Edit e (s);
		if (remove)
		{
			if (!po)
				throw std::runtime_error ("there is no time signature change at " + tm.format (sec));
			if (sec < 1e-9)
				throw std::runtime_error ("the time signature at the start of the song cannot be removed; set another one");
			e.remove (mt.ctx, po);
		}
		else if (po)
			e.setSignature (so, mt.ctx, num, den);
		else
		{
			auto nso = s.make (CubaseHost::kSignatureEventCID);
			auto npo = qiNoRef (nso, CubaseHost::projectObject2);
			if (!npo)
				throw std::runtime_error ("internal: signature event without IProjectObject2");
			vcall<int32> (nso, MusicSlot::SetSignature, mt.ctx, (int32)num, (int32)den, (FUnknown*)nullptr);
			vcall<int32> (npo, Slot::SetStart, mt.ctx, sec, (FUnknown*)nullptr);
			e.insert (mt.ctx, npo);
		}
		e.commit ("MCP: Taktart");
		return json {{"undo_steps", 1}};
	});
}

//========================================================================
// Project identity and content fingerprint (change sets, issue #9/#10)
//========================================================================
static std::string runString (const std::function<json ()>& fn)
{
	json r = run (fn);
	if (r.is_object () && r.contains ("error"))
		throw std::runtime_error (r["error"].get<std::string> ());
	return r.get<std::string> ();
}

std::string trackId (const json& selector)
{
	return runString ([&] {
		Session s;
		return idOf ("trk_", s.track (selector).po);
	});
}

// Resolve the complete request in one track-only session, before any edits.
json trackRows (const json& selectors)
{
	return run ([&] {
		Session s (Session::Tree::Tracks);
		auto all = s.tracks ();
		json rows = json::array ();
		auto add = [&] (Node* t, int index) {
			json row = {{"id", idOf ("trk_", t->po)}, {"name", Session::name (t->po)}, {"type", trackType (*t)}, {"index", index}};
			if (t->parent && t->parent != &s.root) row["folder"] = Session::name (t->parent->po);
			rows.push_back (std::move (row));
		};
		if (selectors.is_null ())
		{
			int index = 0;
			for (auto* t : all) add (t, ++index);
		}
		else for (auto& ref : selectors)
		{
			auto* t = &s.track (ref);
			add (t, 1 + (int)(std::find (all.begin (), all.end (), t) - all.begin ()));
		}
		return rows;
	});
}

json trackIds ()
{
	return run ([&] {
		Session s (Session::Tree::Tracks);
		json ids = json::array ();
		for (auto t : s.tracks ())
			ids.push_back (idOf ("trk_", t->po));
		return ids;
	});
}

json projectBrief (bool includeProjectCount)
{
	int32 count = -1;
	json r = run ([&] {
		Session s (Session::Tree::None, includeProjectCount ? &count : nullptr);
		std::string name = Session::name (s.rootPO);
		json brief = {{"open", true}, {"id", idOf ("prj_", s.project)}, {"name", name}};
		// Track counts belong to the completed watcher snapshot, never the status heartbeat.
		try
		{
			double rate = vcall<float> (s.project, Slot::ProjectRate);
			if (rate >= 8000 && rate <= 384000 && std::abs (rate - std::round (rate)) < 0.01)
				brief["sample_rate"] = (int)std::round (rate);
		}
		catch (const std::exception&) {} // unavailable on an unrecognized host, never infer it from a render
		return brief;
	});
	if (r.contains ("error"))
	{
		std::string e = r["error"];
		if (e.find ("no active project") == std::string::npos)
			return {{"open", nullptr}, {"error", e}};
		r = {{"open", false}};
	}
	if (count >= 0) r["count"] = count;
	return r;
}

std::string projectId ()
{
	return runString ([&] {
		Session s (Session::Tree::None);
		return json (idOf ("prj_", s.project));
	});
}

/** A hash of what Cubase's undo history covers that MCP for Cubase can read: tracks (order, names, folders), parts and
 *  audio events (position, length, mute, name), notes (pitch, position, length, velocity, channel), markers, tempo
 *  and time signatures. Equal before and after = nothing of that changed in between. */
std::string fingerprint (const TimeMap& tm, bool stable, RecoverySnapshot::Notes* expected)
{
	return runString ([&] {
		Session s;
		if (expected && (stable || expected->project != idOf ("prj_", s.project)))
            throw std::runtime_error ("project changed during undo capture");
        uint64_t h = 1469598103934665603ull;
		auto mix = [&] (const void* p, size_t n) {
			auto b = (const unsigned char*)p;
			for (size_t i = 0; i < n; ++i)
				h = (h ^ b[i]) * 1099511628211ull;
		};
		auto num = [&] (double v) {
			long long q = std::llround (v * 100000.0); // 10 us: below what an edit moves
			mix (&q, sizeof (q));
		};
		auto str = [&] (const std::string& v) { mix (v.data (), v.size ()); mix ("|", 1); };
		for (auto t : s.tracks ())
		{
			if (!stable)
			{
				str (idOf ("", t->po));
				// A later manual color edit must invalidate a pending undo too.
				uint32 color = 0;
				try
				{
					if (vcall<int32> (t->po, Slot::Color, s.context (nullptr), &color) == kResultOk)
						mix (&color, sizeof color);
				}
				catch (const std::exception&) {}
			}
			str (Session::name (t->po));
			str (t->type);
			str (t->parent ? (stable ? Session::name (t->parent->po) : idOf ("", t->parent->po)) : "");
			if (t->kind != Kind::Track)
				continue;
			auto tctx = s.context (t->po);
			for (auto& p : t->children ())
			{
				if (p.kind != Kind::MidiPart && p.kind != Kind::AudioPart)
					continue;
				if (!stable)
					str (idOf ("", p.po));
				const auto start = Session::start (p.po, tctx), end = Session::end (p.po, tctx);
                num (start);
                num (end);
				num ((double)(vcall<int32> (p.po, Slot::IsMuted) & 1));
				str (Session::name (p.po));
				if (p.kind == Kind::MidiPart)
				{
					RecoverySnapshot::Notes::Fields* fields = nullptr;
                    if (expected)
                    {
                        auto entry = expected->parts.try_emplace (RecoverySnapshot::Notes::Key {
                            idOf ("trk_", t->po), idOf ("prt_", p.po), start, end});
                        fields = &entry.first->second;
                        if (!entry.second)
                        {
                            mix (fields->data (), fields->size () * sizeof (long long));
                            continue;
                        }
                    }
                    auto field = [&] (double v) {
                        if (fields) fields->push_back (std::llround (v * 100000.0));
                        num (v);
                    };
                    auto pctx = partCtx (s, p.po);
                    for (auto n : notesOf (p.po))
                    {
                        auto d = readNote (n, pctx);
                        field (d.pitch);
                        field (d.start);
                        field (d.end);
                        field (d.velocity);
                        field (d.channel);
                    }
				}
			}
		}
		if (Node* mt = markerTrack (s, false))
		{
			auto ctx = s.context (mt->po);
			for (auto m : markersOf (*mt))
			{
				str (Session::name (m));
				num (Session::start (m, ctx));
				num (Session::end (m, ctx));
			}
		}
		str (tm.describe ().dump ());
		char buf[24];
		snprintf (buf, sizeof (buf), "%016llx", (unsigned long long)h);
		return json (std::string (buf));
	});
}

/** Like fingerprint, per track: which tracks, markers or the tempo map changed between two digests. */
static json digestOf (Session& s, const TimeMap& tm)
{
		auto fnv = [] (uint64_t& h, const void* p, size_t n) {
			auto b = (const unsigned char*)p;
			for (size_t i = 0; i < n; ++i)
				h = (h ^ b[i]) * 1099511628211ull;
		};
		auto num = [&] (uint64_t& h, double v) {
			long long q = std::llround (v * 100000.0);
			fnv (h, &q, sizeof (q));
		};
		auto hexOf = [] (uint64_t h) {
			char buf[24];
			snprintf (buf, sizeof (buf), "%016llx", (unsigned long long)h);
			return std::string (buf);
		};
		json tracks = json::array ();
		int index = 0;
		for (auto t : s.tracks ())
		{
			++index;
			uint64_t h = 1469598103934665603ull;
			std::string parent = t->parent ? idOf ("trk_", t->parent->po) : "";
			fnv (h, parent.data (), parent.size ());
			int parts = 0, notes = 0;
			if (t->kind == Kind::Track)
			{
				auto tctx = s.context (t->po);
				for (auto& p : t->children ())
				{
					if (p.kind != Kind::MidiPart && p.kind != Kind::AudioPart)
						continue;
					++parts;
					std::string pid = idOf ("", p.po), pname = Session::name (p.po);
					fnv (h, pid.data (), pid.size ());
					fnv (h, pname.data (), pname.size ());
					num (h, Session::start (p.po, tctx));
					num (h, Session::end (p.po, tctx));
					num (h, (double)(vcall<int32> (p.po, Slot::IsMuted) & 1));
					if (p.kind == Kind::MidiPart)
					{
						auto pctx = partCtx (s, p.po);
						for (auto n : notesOf (p.po))
						{
							auto d = readNote (n, pctx);
							++notes;
							num (h, d.pitch);
							num (h, d.start);
							num (h, d.end);
							num (h, d.velocity);
							num (h, d.channel);
						}
					}
				}
			}
			tracks.push_back ({{"id", idOf ("trk_", t->po)}, {"name", Session::name (t->po)}, {"type", trackType (*t)}, {"index", index},
			                   {"parts", parts}, {"notes", notes}, {"h", hexOf (h)}});
		}
		uint64_t mh = 1469598103934665603ull;
		int markers = 0;
		if (Node* mt = markerTrack (s, false))
		{
			auto ctx = s.context (mt->po);
			for (auto m : markersOf (*mt))
			{
				++markers;
				std::string n = Session::name (m);
				fnv (mh, n.data (), n.size ());
				num (mh, Session::start (m, ctx));
				num (mh, Session::end (m, ctx));
			}
		}
		uint64_t th = 1469598103934665603ull;
		std::string tempo = tm.describe ().dump ();
		fnv (th, tempo.data (), tempo.size ());
		return json {{"project", idOf ("prj_", s.project)}, {"name", Session::name (s.rootPO)}, {"tracks", tracks},
		             {"markers", hexOf (mh)}, {"marker_count", markers}, {"tempo", hexOf (th)}};
}

json digest (const TimeMap& tm)
{
    json r = run ([&] { Session s; return digestOf (s, tm); });
	if (r.is_object () && r.contains ("error"))
		throw std::runtime_error (r["error"].get<std::string> ());
	return r;
}

namespace {
struct SnapshotRead {
    HostRef track;
    unsigned long long epoch;
    std::string id, name, type;
    Kind kind;
    HostCursor parts, notes;
    bool partActive = false, midi = false;
    uint64_t hash = 1469598103934665603ull, markersHash = 1469598103934665603ull;
    int partCount = 0, noteCount = 0, markerCount = 0;
    json selectedParts = json::array (), selectedNotes = json::array ();
    static void mix (uint64_t& h, const void* p, size_t n) {
        auto bytes = static_cast<const unsigned char*> (p);
        for (size_t i = 0; i < n; ++i) h = (h ^ bytes[i]) * 1099511628211ull;
    }
    static void text (uint64_t& h, const std::string& str) { mix (h, str.data (), str.size ()); }
    static void number (uint64_t& h, double v) { long long q = std::llround (v * 100000.0); mix (h, &q, sizeof q); }
    static std::string hex (uint64_t h) { char b[24]; snprintf (b, sizeof b, "%016llx", (unsigned long long)h); return b; }
    SnapshotRead (Session& s, const json& key) : epoch (Watch::revision ()), id (key.at ("id")) {
        BackgroundRead::Unit unit;
        track = keepHost (watchObject (s, id)); name = Session::name (track.get ());
        kind = Session::kindOf (Introspect::className (track.get ()), type);
        if (type == "device") type = Session::deviceType (track.get ());
        text (hash, idOf ("trk_", watchParent (s, key.at ("path"))));
    }
    bool read (Session& s, const TimeMap& tm, bool selection) {
        if (kind != Kind::Track) return true;
        // The cooperative UI budget is checked before each record. Do not
        // force another polling interval after each 256 cheap notes.
        PartCtx ctxForPart;
        for (;;) {
            BackgroundRead::checkpoint ();
            auto* p = parts.peek (track.get ());
            if (!p) return true;
            if (!partActive) {
                BackgroundRead::Unit unit;
                const auto cls = Introspect::className (p);
                std::string pt; const auto pk = Session::kindOf (cls, pt);
                if (!selection && type == "marker" && (endsWith (cls, "MMarkerEvent") || endsWith (cls, "MRangeMarkerEvent"))) {
                    auto ctx = s.context (track.get ());
                    const auto name = Session::name (p); const auto a = Session::start (p, ctx), b = Session::end (p, ctx);
                    text (markersHash, name); number (markersHash, a); number (markersHash, b); ++markerCount;
                    parts.advance (); continue;
                }
                if (pk != Kind::MidiPart && pk != Kind::AudioPart) { parts.advance (); continue; }
                midi = pk == Kind::MidiPart;
                auto ctx = s.context (track.get ());
                const auto pname = Session::name (p);
                const auto a = Session::start (p, ctx), b = Session::end (p, ctx);
                if (selection) {
                    if (vcall<int32> (p, Slot::IsSelected) & 1) {
                        json brief = {{"id", idOf ("prt_", p)}, {"type", midi ? "midi" : "audio"}, {"track", id}, {"track_name", name},
                                      {"start", tm.format (a)}, {"end", tm.format (b)}};
                        if (!pname.empty ()) brief["name"] = pname;
                        selectedParts.push_back (std::move (brief));
                    }
                } else {
                    auto mute = vcall<int32> (p, Slot::IsMuted) & 1;
                    text (hash, idOf ("", p)); text (hash, pname);
                    number (hash, a); number (hash, b); number (hash, mute);
                }
                ++partCount; partActive = true;
            }
            if (midi) {
                auto* n = notes.peek (p);
                if (n) {
                    BackgroundRead::Unit unit;
                    if (evType (n) == Ev::Note && (!selection || (vcall<int32> (n, Slot::IsSelected) & 1))) {
                        if (!selection || noteCount < 2000) {
                            if (!ctxForPart.ctx) ctxForPart = partCtx (s, p);
                            const auto d = readNote (n, ctxForPart);
                            if (selection) {
                                auto j = noteJson (s, n, d, tm, 0); j.erase ("start");
                                j["track"] = id; j["track_name"] = name; j["part"] = idOf ("prt_", p);
                                selectedNotes.push_back (std::move (j));
                            } else {
                                number (hash, d.pitch); number (hash, d.start); number (hash, d.end); number (hash, d.velocity); number (hash, d.channel);
                            }
                        }
                        ++noteCount;
                    }
                    notes.advance (); continue;
                }
            }
            notes = HostCursor {}; parts.advance (); partActive = false;
            ctxForPart = {};
        }
    }
};
static std::unique_ptr<SnapshotRead> gSnapshotReads[2];
} // namespace
// Retained records are discarded on every revision change; no native iterator survives a UI turn.
// A completed note/part is committed once. Budget exhaustion never restarts its track.
json watchSnapshot (const json& track, const TimeMap& tm, bool selection)
{
    return run ([&] {
        Session s (Session::Tree::None);
        auto& pending = gSnapshotReads[selection ? 1 : 0];
        if (track.is_null ()) {
            pending.reset ();
            auto header = selection ? selectionOf (s, {{"max_notes", 2000}}, tm) : digestOf (s, tm);
            header["project"] = idOf ("prj_", s.project); return header;
        }
        if (track.at ("project") != idOf ("prj_", s.project)) throw std::runtime_error ("background project changed");
        if (!pending || pending->epoch != Watch::revision () || pending->id != track.at ("id"))
            pending = std::make_unique<SnapshotRead> (s, track);
        if (!pending->read (s, tm, selection)) return json ();
        auto& state = *pending;
        json result;
        if (selection) result = {{"parts", state.selectedParts}, {"notes", state.selectedNotes}, {"note_count", state.noteCount}};
        else result = {{"tracks", json::array ({ {{"id", state.id}, {"name", state.name}, {"type", state.type}, {"index", 0},
                         {"parts", state.partCount}, {"notes", state.noteCount}, {"h", SnapshotRead::hex (state.hash)}} })},
                       {"markers", SnapshotRead::hex (state.markersHash)}, {"marker_count", state.markerCount}};
        result["project"] = idOf ("prj_", s.project);
        pending.reset (); return result;
    });
}
void clearWatchReads () {
    run ([] { gSnapshotReads[0].reset (); gSnapshotReads[1].reset (); gReadTree.reset (); return json (); });
}

namespace {
/** Cubase's transport device (a singleton: like the project information, it is Cubase's own and is not released) */
FUnknown* transportDevice ()
{

	auto ctx = Introspect::lookup ("context");
	CubaseHost::IHostClasses* hc = nullptr;
	if (!ctx || ctx->queryInterface (CubaseHost::hostClasses, (void**)&hc) != kResultOk || !hc)
		return nullptr;
	FUnknown* td = nullptr;
	bool ok = hc->createInstance (CubaseHost::kTransportDeviceCID, &td) == kResultOk;
	hc->release ();
	return ok ? td : nullptr;
}
} // namespace

int transportRunning ()
{
	int out = -1;
	json r = run ([&] {
		if (FUnknown* td = transportDevice ())
			out = (vcall<uint8> (td, TransportSlot::IsRunning) & 1) ? 1 : 0;
		return json (true);
	});
	if (r.is_object () && r.contains ("error"))
		return -1;
	return out;
}

//------------------------------------------------------------------------
// Recording setup: record enable, monitor and input of tracks, metronome and count-in (docs/internals.md)
//------------------------------------------------------------------------
namespace {

/** The values of a track that Cubase can record on; armed is null for any other track. */
struct RecordValues
{
	void* armed = nullptr;
	void* monitor = nullptr;
	void* input = nullptr; // VSTBusValue (audio) or a proxy of a PPortValue (MIDI input of MIDI and instrument tracks)
};

RecordValues recordValues (Node& t)
{
	RecordValues v;
	if (t.kind != Kind::Track || (t.type != "audio" && t.type != "midi" && t.type != "instrument"))
		return v;
	void* ch = trackChannel (t);
	void* ctl = ch ? Introspect::subobject (ch, "Steinberg::IController") : nullptr;
	if (!ctl)
		return v;
	v.armed = lookupValue (ctl, "recordEnable", nullptr);
	v.monitor = lookupValue (ctl, "monitor", nullptr);
	v.input = lookupValue (ctl, t.type == "audio" ? "inputBus" : "input", nullptr);
	if (v.input)
	{
		std::string cls = Introspect::className (proxied (v.input));
		if (cls.find (t.type == "audio" ? "VSTBusValue" : "PPortValue") == std::string::npos)
			v.input = nullptr;
	}
	return v;
}

bool isOn (void* v) { return vcall<int32> (v, MixSlot::GetValue) != 0; }

/** The transport device's and a metronome controller's values. The controller is what Cubase's Metronome Setup works
    with: made for this call, it reads the settings, and a change of its values is stored and applied by itself. */
struct ClickValues
{
	FUnknown* held = nullptr; // the metronome controller, ours to release
	void* on = nullptr;
	void* countIn = nullptr;
	void* bars = nullptr;
	void* whileRecording = nullptr;
	void* whilePlaying = nullptr;

	ClickValues ()
	{
		void* transport = Introspect::subobject (transportDevice (), "Steinberg::IController");
		if (!transport)
			throw std::runtime_error ("internal: Cubase's transport was not found");
		using Make = void* (*)();
		void* metro = ((Make)Abi::dataRef ("TMetronomeController::create")) ();
		void* ctl = metro ? Introspect::subobject (metro, "Steinberg::IController") : nullptr;
		if (!ctl)
			throw std::runtime_error ("internal: Cubase's metronome settings were not found");
		held = (FUnknown*)ctl;
		on = lookupValue (transport, "metronomeOn", nullptr);
		countIn = lookupValue (transport, "precountOn", nullptr);
		bars = lookupValue (ctl, "precountBars", nullptr);
		whileRecording = lookupValue (ctl, "inRecord", nullptr);
		whilePlaying = lookupValue (ctl, "inPlay", nullptr);
	}
	~ClickValues ()
	{
		if (held)
			held->release ();
	}
	ClickValues (const ClickValues&) = delete;
	ClickValues& operator= (const ClickValues&) = delete;

	json read () const
	{
		json j = json::object ();
		if (on)
			j["on"] = isOn (on);
		if (whileRecording)
			j["while_recording"] = isOn (whileRecording);
		if (whilePlaying)
			j["while_playing"] = isOn (whilePlaying);
		if (countIn)
			j["count_in"] = isOn (countIn);
		if (bars)
			j["count_in_bars"] = vcall<int32> (bars, MixSlot::GetValue);
		return j;
	}
};

json recordingJson (Session& s, Node* only)
{
	json tracks = json::array ();
	for (auto t : s.tracks ())
	{
		if (only && t != only)
			continue;
		RecordValues v = recordValues (*t);
		if (!v.armed)
		{
			if (only)
				throw std::runtime_error ("'" + Session::name (t->po) + "' is a " + trackType (*t) + " track: Cubase records on audio, MIDI and instrument tracks");
			continue;
		}
		json j = {{"track", Session::name (t->po)}, {"id", idOf ("trk_", t->po)}, {"type", t->type}, {"armed", isOn (v.armed)}};
		if (v.monitor)
			j["monitor"] = isOn (v.monitor);
		if (v.input)
		{
			void* in = proxied (v.input);
			j["input"] = vcall<int32> (in, MixSlot::GetValue) != 0 ? json (valueString (in)) : json (nullptr);
			if (only)
			{
				json choices = json::array ();
				for (auto& e : menuEntries (v.input))
					choices.push_back (t->type == "audio" ? shownName (e) : e.name); // a MIDI port is shown without its device
				j["input_choices"] = choices;
			}
		}
		tracks.push_back (j);
	}
	json out = {{"tracks", tracks}, {"metronome", ClickValues ().read ()}};
	out["notes"] = RecordingSetup::notes (out);
	return out;
}

} // namespace

json getRecordingSetup (const json& args)
{
	return run ([&] {
		Session s;
		json out = recordingJson (s, args.contains ("track") ? &s.track (args["track"]) : nullptr);
		if (args.contains ("track")) // what the other tracks are armed for is not known here
			out.erase ("notes");
		return out;
	});
}

json setRecordingSetup (const json& args)
{
	return run ([&] {
		const RecordingSetup::Plan plan = RecordingSetup::parse (args);
		Session s;
		// everything is looked up and checked first: a wrong name changes nothing
		struct Step { std::string name; RecordValues v; const RecordingSetup::Track* want; int input; };
		std::vector<Step> steps;
		std::set<Node*> named;
		for (auto& w : plan.tracks)
		{
			Node& t = s.track (w.track);
			Step st {Session::name (t.po), recordValues (t), &w, 0};
			if (!named.insert (&t).second)
				throw std::runtime_error ("'" + st.name + "' is in 'tracks' twice. Nothing was changed");
			if (!st.v.armed)
				throw std::runtime_error ("'" + st.name + "' is a " + trackType (t) + " track: Cubase records on audio, MIDI and instrument tracks. Nothing was changed");
			if (w.monitor && !st.v.monitor)
				throw std::runtime_error ("'" + st.name + "' has no monitor switch. Nothing was changed");
			if (w.input)
			{
				if (!st.v.input)
					throw std::runtime_error ("'" + st.name + "' has no input to choose. Nothing was changed");
				st.input = busTag (st.v.input, *w.input, "input");
			}
			steps.push_back (st);
		}
		ClickValues click;
		auto need = [&] (bool asked, void* v, const char* what) {
			if (asked && !v)
				throw std::runtime_error (std::string ("this Cubase has no setting for ") + what + ". Nothing was changed");
		};
		need (plan.metronome.has_value (), click.on, "the metronome");
		need (plan.countIn.has_value (), click.countIn, "the count-in");
		need (plan.countInBars.has_value (), click.bars, "the length of the count-in");
		need (plan.duringRecording.has_value (), click.whileRecording, "the click while recording");
		need (plan.duringPlayback.has_value (), click.whilePlaying, "the click while playing");

		// these switches are no undo steps in Cubase: a call that fails half-way sets back what it changed itself
		struct Done { std::function<void ()> back; std::string what; };
		std::vector<Done> done;
		auto set = [&] (void* v, int value, const std::string& what) {
			const int32 old = vcall<int32> (v, MixSlot::GetValue);
			if (old == value)
				return;
			done.push_back ({[v, old] { editValue (v, MixSlot::SetValue, old); }, what});
			editValue (v, MixSlot::SetValue, (int32)value);
			if (vcall<int32> (v, MixSlot::GetValue) != value)
				throw std::runtime_error ("Cubase did not accept " + what);
		};
		try
		{
		if (plan.onlyThese)
			for (auto t : s.tracks ())
				if (!named.count (t))
					if (RecordValues v = recordValues (*t); v.armed)
						set (v.armed, 0, "disarming '" + Session::name (t->po) + "'");
		for (auto& st : steps)
		{
			if (st.want->input)
				if (const int32 old = vcall<int32> (proxied (st.v.input), MixSlot::GetValue); old != st.input)
				{
					void* in = st.v.input;
					const std::string what = "input of '" + st.name + "'";
					done.push_back ({[in, old, what] { setBus (in, old, what); }, what});
					setBus (in, st.input, what);
				}
			if (st.want->armed)
				set (st.v.armed, *st.want->armed, "the record switch of '" + st.name + "'");
			if (st.want->monitor) // after arming: Cubase may switch monitoring along with it
				set (st.v.monitor, *st.want->monitor, "the monitor switch of '" + st.name + "'");
		}
		if (plan.countInBars)
			set (click.bars, *plan.countInBars, "the length of the count-in");
		if (plan.duringRecording)
			set (click.whileRecording, *plan.duringRecording, "the click while recording");
		if (plan.duringPlayback)
			set (click.whilePlaying, *plan.duringPlayback, "the click while playing");
		if (plan.countIn)
			set (click.countIn, *plan.countIn, "the count-in");
		if (plan.metronome)
			set (click.on, *plan.metronome, "the metronome");
		}
		catch (const std::exception& e)
		{
			std::string failed;
			for (auto it = done.rbegin (); it != done.rend (); ++it)
				try
				{
					it->back ();
				}
				catch (const std::exception&)
				{
					failed += (failed.empty () ? "" : ", ") + it->what;
				}
			throw std::runtime_error (std::string (e.what ()) + (done.empty () ? ". Nothing was changed"
			                                                    : failed.empty () ? ". What this call had already changed was set back"
			                                                                      : ". Could not set back: " + failed));
		}
		return recordingJson (s, nullptr);
	});
}

FUnknown* projectIdentity (std::string* id, bool retain)
{
	FUnknown* out = nullptr;
	json r = run ([&] {
		Session s (Session::Tree::None);
		FUnknown* ident = nullptr;
		if (s.project->queryInterface (FUnknown::iid, (void**)&ident) == kResultOk && ident)
		{
			if (!retain)
				ident->release (); // owned by Cubase while the project is open
		}
		else if (retain)
		{
			ident = s.project;
			ident->addRef ();
		}
		out = ident ? ident : s.project;
		if (id)
			*id = idOf ("prj_", s.project);
		return json (true);
	});
	if (r.is_object () && r.contains ("error")) {
		if (BackgroundRead::current && r["error"].get<std::string> ().find ("no active project") == std::string::npos)
			throw std::runtime_error (r["error"].get<std::string> ());
		return nullptr;
	}
	return out;
}

uint32_t releaseIdentity (FUnknown* ident)
{
	BackgroundRead::Scope cleanup (nullptr);
	uint32_t left = 0;
	run ([&] {
		left = ident->release ();
		return json (true);
	});
	return left;
}

//------------------------------------------------------------------------
// Saving (docs/research/save-project.md)
//------------------------------------------------------------------------
namespace {

struct Document
{
	void* app = nullptr; // GApplication
	void* doc = nullptr; // PArrangement of the active project
	void* project = nullptr; // MProject
};

Document activeDocument (Session& s)
{
	using ProjectOf = void* (*) (void*);
	Document d;
	if (!Introspect::readSafe (Abi::dataRef ("GApplication::instance"), &d.app, sizeof (void*)) || !Abi::plausibleObject (d.app, 59))
		throw std::runtime_error ("internal: Cubase's application object was not found");
	d.doc = vcall<void*> (d.app, DocSlot::ActiveDocument);
	if (!d.doc)
		throw std::runtime_error ("no active project");
	if (!Abi::plausibleObject (d.doc, 38) || Introspect::className (d.doc) != "Steinberg::PArrangement")
		throw std::runtime_error ("Cubase's active document is not a project");
	d.project = fieldOf<void*> (d.doc, "PArrangement::project");
	// the project every other tool works on must be the one that is saved
	auto tracks = s.tracks ();
	if (tracks.empty ())
	{ // nothing to identify an empty project by: it is the one when no other project is open
		if (!d.project || vcall<int32> (s.create (CubaseHost::projectInfo), Slot::ProjectCount) != 1)
			throw std::runtime_error ("the project has no tracks to tell it from the other open projects: close the others, or add a track");
		return d;
	}
	if (!d.project || ((ProjectOf)Abi::function ("projectOf(MTrackEvent)")) (objectTop (tracks.front ()->po)) != d.project)
		throw std::runtime_error ("another project window is in front than the active project: bring the project you mean to the front in Cubase");
	return d;
}

// Native project editor read, following activeDocument and EditorAccessor. See docs/research/range-selection.md.
json editorRange (Session& s, const TimeMap& tm)
{
	constexpr Abi::Method next {"UWindow::nextDocument", 151};
	constexpr Abi::Method viewer {"PArrangeController::viewer", 49};
	constexpr Abi::Method selection {"MTimeView::selection", 124};
	constexpr Abi::Method empty {"PRangeSelection::isEmpty", 28};
	using First = void* (*) (void*, int32);
	const auto document = activeDocument (s);
	void* desktop = nullptr;
	if (!Introspect::readSafe (Abi::dataRef ("UDesktop::instance"), &desktop, sizeof desktop) ||
	    !Introspect::subobject (desktop, "Steinberg::UDesktop"))
		throw std::runtime_error ("window desktop unavailable");
	auto first = reinterpret_cast<First> (Abi::function ("UDesktop::firstDocument"));
	std::set<void*> seen;
	for (void* w = first (desktop, 0); w; w = vcall<void*> (w, next))
	{
		if (seen.size () >= 256 || !seen.insert (w).second || Introspect::subobject (w, "Steinberg::UWindow") != w)
			throw std::runtime_error ("invalid Cubase document window list");
		auto* controller = fieldOf<void*> (w, "UWindow::controller");
		auto* edit = Introspect::subobject (controller, "Steinberg::GEditController");
		if (!edit) continue;
		auto* editor = fieldOf<void*> (edit, "GEditController::editor");
		auto* arrange = Introspect::subobject (editor, "Steinberg::PArrangeController");
		if (!arrange || fieldOf<void*> (arrange, "PArrangeController::document") != document.doc) continue;
		auto* view = vcall<void*> (arrange, viewer);
		if (!view || Introspect::subobject (view, "Steinberg::MTimeView") != view)
			throw std::runtime_error ("project time view unavailable");
		auto* selected = vcall<void*> (view, selection);
		return ProjectSafety::editorRange (selected, [] (void* value) {
			if (!Abi::plausibleObject (value, 9)) throw std::runtime_error ("invalid selection object");
			return Introspect::subobject (value, "Steinberg::PRangeSelection") == value;
		}, [&] (void* value) { return vcall<uint8_t> (value, empty) != 0; }, [&] (void* value) {
#ifdef _WIN32
			const auto bounds = Abi::windowsRangeSeconds (value);
#else
			// Apple arm64 returns this homogeneous aggregate in d0/d1.
			using Range = Abi::TimeRange (*) (void*);
			const auto bounds = reinterpret_cast<Range> (Abi::function ("EditorAccessor::rangeSeconds")) (value);
#endif
			return tm.selectionRange (bounds.start, bounds.end);
		});
	}
	throw std::runtime_error ("no project editor for the active document");
}

/** the text of an FNPath ("" for null) */
std::string pathText (void* path)
{
	if (!path)
		return "";
	auto text = [&] (const char* field) {
		std::u16string t;
		const char* p = fieldOf<const char*> (path, field);
		for (char16_t c = 0; p && t.size () < 4096 && Introspect::readSafe (p + 2 * t.size (), &c, 2) && c;)
			t.push_back (c);
		return utf8 (t.c_str ());
	};
	std::string folder = SavePlan::nativePath (text ("FNPath::folder")), name = text ("FNPath::name");
	while (folder.size () > 1 && folder.back () == SavePlan::separator && SavePlan::folderOf (folder) != folder)
		folder.pop_back ();
	return name.empty () ? folder : SavePlan::join (folder, name);
}

bool modifiedSinceSave (void* doc)
{
	using IsModified = uint32_t (*) (void*, uint32_t sinceAutomaticCopy);
	return (((IsModified)Abi::function ("PArrangement::isModified")) (doc, 0) & 1) != 0;
}

/** whether a modal dialog is open in Cubase: its own File > Save is off then */
bool dialogOpen ()
{
	void* desktop = nullptr;
	if (!Introspect::readSafe (Abi::dataRef ("UDesktop::instance"), &desktop, sizeof (void*)) || !Abi::plausibleObject (desktop, 121))
		throw std::runtime_error ("internal: Cubase's window desktop was not found");
	return (vcall<uint32_t> (desktop, DocSlot::DesktopIsModal) & 1) != 0;
}

/** the document's FNPath, or null; owned by the document */
void* documentPath (void* doc) { return fieldOf<void*> (doc, "GDocument::path"); }

// What a copy changes for the duration of Cubase's save. A fault inside the save jumps past every destructor, so it is
// put back from here, also by the call after it.
struct CopyMode
{
	uint32_t* flags = nullptr;
	uint32_t before = 0;
	void** version = nullptr;
	void* versionBefore = nullptr;

	void end ()
	{
		if (flags)
			*flags = (*flags & ~2u) | (before & 2u);
		if (version && !*version)
			*version = versionBefore;
		*this = {};
	}
} gCopyMode; // main thread only

} // namespace

// Render synchronously on the host main thread. Only the extension supplies target.
json nativeExport (const std::string& project, int rate, double start, double duration, const std::string& target)
{
	return run ([&] () -> json {
		Session s;
		if (project != idOf ("prj_", s.project) || rate <= 0 || vcall<float> (s.project, Slot::ProjectRate) != rate)
			throw std::runtime_error ("project or sample rate changed before export");
		void* output = nullptr;
		for (auto t : s.tracks ())
		{
			std::string cls;
			void* ch = trackChannel (*t, &cls);
			if (!ch || cls != "steinberg::vstoutputchannel")
				continue;
			if (output)
				throw std::runtime_error ("native export requires one unambiguous output bus");
			output = Introspect::subobject (ch, "Steinberg::FObject");
			if (!output)
				throw std::runtime_error ("cannot resolve the export channel object");
		}
		if (!output)
			throw std::runtime_error ("native export needs a VST output channel");
		auto exporter = owned (s.create (CubaseHost::kAudioExportCID));
		auto* audio = Introspect::subobject (exporter.get (), "Steinberg::IAudioExport");
		if (!audio)
			throw std::runtime_error ("host has no IAudioExport");
		using PathCtor = void* (*) (void*, const char16_t*, int64_t);
		auto ctor = (PathCtor)Abi::function ("FNPath::FNPath");
		const auto nativeTarget = SavePlan::nativePath (target);
		auto wide = utf16 (nativeTarget);
		void* path = allocateHost (Abi::field ("FNPath::size"));
		ctor (path, wide.c_str (), 0);
		struct Guard { void* path; ~Guard () { releaseObject (path); } } guard {path};
		auto* iface = Introspect::subobject (path, "Steinberg::IPath");
		Slot::WaveType wav;
		if (!iface) throw std::runtime_error ("native export path has no IPath interface");
		if (vcall<tresult> (iface, Slot::SetPathType, &wav) != kResultOk)
			throw std::runtime_error ("IPath rejected the WAV file type");
		if (pathText (path) != nativeTarget)
			throw std::runtime_error ("native export path differs after host normalization: " + pathText (path));
		if (std::filesystem::exists (std::filesystem::u8path (nativeTarget)))
			throw std::runtime_error ("native export target already exists");
		if (vcall<tresult> (audio, Slot::ConfigureExport, &wav, (double)rate, Slot::kFloat32) != kResultOk)
			throw std::runtime_error ("IAudioExport rejected float32 at the project rate");
		if (vcall<tresult> (audio, Slot::RenderExport, iface, output, start, duration) != kResultOk)
			throw std::runtime_error ("IAudioExport did not finish the mixdown");
		return {{"file_path", nativeTarget}, {"file_type", "WAV"}};
	});
}

json projectFile ()
{
	json r = run ([&] {
		using Folder = void* (*) (void*);
		using Text = void* (*) (void*);
		using Same = uint32_t (*) (void*, void*, void*);
		Session s;
		Document d = activeDocument (s);
		std::string path = pathText (documentPath (d.doc)), folder = pathText (((Folder)Abi::function ("MProject::folder")) (d.project));
		void* version = fieldOf<void*> (d.doc, "PArrangement::fileVersion");
		bool other = false, dialog = dialogOpen ();
		if (version)
		{
			void* name = ((Text)Abi::function ("PAppVersion::programName")) (d.app);
			void* number = ((Text)Abi::function ("PAppVersion::programVersion")) (d.app);
			other = (((Same)Abi::function ("PAppVersion::isSame")) (version, name, number) & 1) == 0;
		}
		return json {{"path", path.empty () ? json (nullptr) : json (path)}, {"folder", folder}, {"modified", modifiedSinceSave (d.doc)},
		             {"other_version", other}, {"dialog_open", dialog}, {"name", Session::name (s.rootPO)}};
	});
	if (r.contains ("error"))
		throw std::runtime_error (r["error"].get<std::string> ());
	return r;
}

json saveProject (const std::string& target, bool copy)
{
	void* pathSetOn = nullptr; // the document whose path this call set, until its save is done
	json r = run ([&] {
		using PathCtor = void* (*) (void* self, const char16_t* path, int64_t flag);
		gCopyMode.end ();
		Session s;
		Document d = activeDocument (s);
		if (dialogOpen ())
			throw std::runtime_error ("a dialog is open in Cubase. Nothing was changed");
		// every lookup before the first change
		Abi::slotOf (d.app, DocSlot::SaveDocument);
		void* path = nullptr;
		if (!target.empty ())
		{
			Abi::slotOf (d.doc, DocSlot::SetPath);
			auto ctor = (PathCtor)Abi::function ("FNPath::FNPath");
			auto wide = utf16 (target);
			path = allocateHost (Abi::field ("FNPath::size"));
			ctor (path, wide.c_str (), 0);
			if (std::string t = pathText (path); t != target)
			{
				releaseObject (path);
				throw std::runtime_error ("internal: Cubase reads the path as '" + t + "'. Nothing was changed");
			}
		}
		if (std::error_code ec; path && std::filesystem::exists (std::filesystem::symlink_status (std::filesystem::u8path (target), ec)))
		{ // checked again right before Cubase writes: a file that appeared since the plan is not replaced
			releaseObject (path);
			throw std::runtime_error ("there is already a file " + target + ": choose another name. Nothing was changed");
		}
		bool ok = false;
		if (copy)
		{
			auto* flags = (uint32_t*)Abi::dataRef ("SaveMode::flags");
			auto** version = (void**)((char*)d.doc + Abi::field ("PArrangement::fileVersion"));
			if (*flags & 3u)
			{
				releaseObject (path);
				throw std::runtime_error ("Cubase is saving right now: try again in a moment. Nothing was changed");
			}
			// as Cubase's automatic backup does it; the mark "written by another version" is kept for the next real save
			gCopyMode = {flags, *flags, version, *version};
			*flags |= 2u;
			*version = nullptr;
			ok = (vcall<uint32_t> (d.app, DocSlot::SaveDocument, d.doc, path) & 1) != 0;
			gCopyMode.end ();
		}
		else
		{
			if (path)
				vcall<void> (d.doc, DocSlot::SetPath, path), pathSetOn = d.doc;
			ok = (vcall<uint32_t> (d.app, DocSlot::SaveDocument, d.doc, (void*)nullptr) & 1) != 0;
			if (!ok && path)
				vcall<void> (d.doc, DocSlot::SetPath, (void*)nullptr); // the project has no file, as before
			pathSetOn = nullptr;
		}
		if (path)
			releaseObject (path); // the document holds its own reference
		return json {{"saved", ok}};
	});
	if (r.contains ("error"))
	{
		run ([&] {
			gCopyMode.end ();
			// a first save that stopped inside Cubase: the project gets back its "no file", unless the file was written
			if (pathSetOn)
			{
				Session s;
				Document d = activeDocument (s);
				std::error_code ec;
				if (d.doc == pathSetOn && pathText (documentPath (d.doc)) == target && !std::filesystem::exists (std::filesystem::u8path (target), ec))
					vcall<void> (d.doc, DocSlot::SetPath, (void*)nullptr);
				pathSetOn = nullptr;
			}
			return json (true);
		});
		throw std::runtime_error (r["error"].get<std::string> ());
	}
	return r;
}

//------------------------------------------------------------------------
// Follow Chord Track (issue #67)
//------------------------------------------------------------------------
namespace {

/** A track's Follow Chord Track setting, read without creating anything: Cubase makes the parameters on first use */
struct Follow
{
	int mode = 0; // 0 off, Cubase's numbers 1..6
	int voice = 0;
};

Follow followOf (void* trackTop)
{
	Follow f;
#ifdef _WIN32
	trackTop = Introspect::subobject (trackTop, "Steinberg::IChordTrackFollower");
	if (!trackTop) return f;
#endif
	void* p = fieldOf<void*> (trackTop, "MTrackEvent::chordTrackParam");
#ifdef _WIN32
	if (p && Introspect::className (p) != "Steinberg::PChordTrackParam")
		throw std::runtime_error ("Unexpected chord follower parameters");
#endif
	if (!p)
		return f;
	if (fieldOf<uint16> (p, "PChordTrackParam::flags") & 4)
	{
		f.mode = fieldOf<int16> (p, "PChordTrackParam::mode");
		f.voice = fieldOf<int16> (p, "PChordTrackParam::voice");
	}
	return f;
}

/** Cubase's undo history: the node of the newest step that is done (it moves back on undo) */
void* undoCurrent (void* trackTop)
{
	using ProjectOf = void* (*) (void*);
	using UndoManager = void* (*) (void*);
	void* project = ((ProjectOf)Abi::function ("projectOf(MTrackEvent)")) (trackTop);
	void* mgr = project ? ((UndoManager)Abi::function ("MProject::undoManager")) (project) : nullptr;
	if (!mgr)
		throw std::runtime_error ("internal: the project's undo history was not found");
#ifdef _WIN32
	if (Introspect::className (mgr) != "Steinberg::GUndoManager")
		throw std::runtime_error ("Unexpected Cubase undo manager");
#endif
	return fieldOf<void*> (mgr, "GUndoManager::current");
}

/** steps Cubase added to the history since 'before' (walked back from the current node; -1 if it is not found) */
int undoStepsSince (void* trackTop, void* before)
{
	void* n = undoCurrent (trackTop);
	for (int k = 0; k <= 64; ++k)
	{
		if (n == before)
			return k;
		if (!n)
			break;
		n = fieldOf<void*> (n, "GActionNode::previous");
	}
	return -1;
}

} // namespace


// The unit for all editing and verification below is one project sample.
// Keep the original media and native lane objects in place.
namespace {
struct TakeInventory
{
	Session& s;
	json data, events = json::array ();
	std::map<std::string, Node*> sources;
	Node* lead = nullptr;
	int rate;

	TakeInventory (Session& session, const json& args) : s (session)
	{
		auto& tracks = args.at ("tracks");
		if (!tracks.is_array () || tracks.empty () || tracks.size () > 32)
			throw std::runtime_error ("give 1 to 32 audio track IDs, destination first");
		double hz = vcall<float> (s.project, Slot::ProjectRate);
		if (!(hz >= 8000 && hz <= 384000) || std::abs (hz - std::round (hz)) > 0.01)
			throw std::runtime_error ("project sample rate unavailable");
		rate = int (std::round (hz));
		std::set<std::string> seen;
		for (auto& ref : tracks)
		{
			Node& t = s.track (ref);
			auto tid = idOf ("trk_", t.po);
			if (ref != tid || !seen.insert (tid).second || t.kind != Kind::Track || t.type != "audio")
				throw std::runtime_error ("give distinct audio track IDs from find_tracks");
			if (!lead) lead = &t;
			auto ctx = s.context (t.po);
			for (auto& p : t.children ())
			{
				if (p.kind != Kind::AudioPart) continue;
				auto ae = qiNoRef (p.po, CubaseHost::kAudioEvent2IID);
				if (!ae) throw std::runtime_error ("nested audio parts are unsupported");
				if (events.size () >= 1024) throw std::runtime_error ("more than 1024 events, narrow the track set");
				auto id = idOf ("prt_", p.po);
				if (!sources.emplace (id, &p).second) throw std::runtime_error ("ambiguous event ID");
				auto at = [&] (double sec) { return Comp::sample (sec, rate); };
				auto start = at (Session::start (p.po, ctx)), end = at (Session::end (p.po, ctx));
				auto lane = vcall<int32> (p.po, Slot::Vertical);
				json pitch = nullptr, stretch = nullptr;
				try
				{
					auto [semi, cents] = pitchOf (ae);
					pitch = semi * 100 + cents;
					stretch = stretchOf (ae);
				}
				catch (const std::exception&) {} // Inventory remains useful without transform accessors.
				auto offset = at (vcall<double> (p.po, Slot::Offset, ctx));
				if (start < 0 || end <= start || offset < 0) throw std::runtime_error ("invalid source bounds");
				events.push_back ({{"id", id}, {"track_id", tid}, {"lane", lane}, {"take_id", tid + "/" + std::to_string (lane)},
				                   {"name", Session::name (p.po)}, {"priority", vcall<int32> (p.po, Slot::Priority)},
				                   {"muted", bool (vcall<int32> (p.po, Slot::IsMuted) & 1)},
				                   {"start", start}, {"end", end}, {"offset", offset},
				                   {"fade_in", at (vcall<double> (ae, AudioSlot::FadeIn, ctx))},
				                   {"fade_out", at (vcall<double> (ae, AudioSlot::FadeOut, ctx))},
				                   {"gain", vcall<float> (ae, AudioSlot::Volume)}, {"stretch", stretch},
				                   {"pitch_cents", pitch}});
			}
		}
		data = {{"tracks", tracks}, {"events", events}, {"sample_rate", rate}, {"project_id", idOf ("prj_", s.project)}};
		data["revision"] = Comp::revision (data);
	}

	void* mark () const { return undoCurrent (topOf (lead->po)); }
};

// Select only the new events for the built-in Audio/Crossfade command, even
// when all source events have identical clip names. Restore selection by ID.
std::set<std::string> compSelection (Session& s, const std::set<std::string>* desired = nullptr)
{
	std::set<std::string> result;
	for (auto t : s.tracks ())
	{
		if (t->kind != Kind::Track) continue;
		for (auto& p : t->children ())
		{
			if (p.kind != Kind::MidiPart && p.kind != Kind::AudioPart) continue;
			auto id = idOf ("prt_", p.po);
			bool selected = (vcall<int32> (p.po, Slot::IsSelected) & 1) != 0;
			if (desired && selected != (desired->count (id) > 0))
			{
				if (vcall<int32> (p.po, Slot::SetSelected, s.context (t->po), int32 (!selected)) != kResultOk)
					throw std::runtime_error ("Cubase refused event selection");
				selected = !selected;
			}
			if (selected) result.insert (id);
		}
	}
	return result;
}

void verifyComp (const TakeInventory& current, json& plan, bool fades)
{
	json actual = json::array ();
	std::map<std::string, const json*> events;
	for (auto& ev : current.events) events.emplace (ev.at ("id").get<std::string> (), &ev);
	if (plan.contains ("replace"))
		for (auto& id : plan.at ("replace"))
			if (events.count (id.get<std::string> ())) throw std::runtime_error ("source event still present");
	for (auto& slice : plan.at ("slices"))
	{
		auto it = events.at (slice.at ("created").get<std::string> ());
		auto& destination = slice.contains ("track_id") ? slice.at ("track_id") : plan.at ("destination");
		if (it->at ("track_id") != destination || it->at ("muted") != slice.value ("muted", false) ||
		    (slice.contains ("gain") && std::abs (it->at ("gain").get<float> () - slice.at ("gain").get<float> ()) > 1e-6f) ||
		    (plan.at ("promote") == true && it->at ("priority") != plan.at ("priority")))
			throw std::runtime_error ("comp event playback state did not verify");
		for (auto key : {"start", "end", "offset", "fade_in", "fade_out"})
		{
			if (!fades && (key[0] == 'f')) continue;
			if (it->at (key) != slice.at (key))
				throw std::runtime_error ("comp readback mismatch for " + std::string (key) + ": expected " +
				                          slice.at (key).dump () + ", got " + it->at (key).dump ());
		}
		actual.push_back (*it);
	}
	for (auto& id : plan.at ("mute_sources"))
		if (!(vcall<int32> (current.sources.at (id.get<std::string> ())->po, Slot::IsMuted) & 1))
			throw std::runtime_error ("source event still audible");
	plan["actual"] = std::move (actual);
	plan["after_revision"] = current.data.at ("revision");
}
} // namespace

json audioTakes (const json& args)
{
	auto out = run ([&] {
		Session s;
		return TakeInventory (s, args).data;
	});
	if (!out.contains ("error")) out["intervals"] = Comp::intervals (out.at ("events"));
	return out;
}

json audioComp (const json& args, AudioOperation op, const std::atomic<bool>* cancelled)
{
	const bool regions = op == AudioOperation::Regions;
	const bool clip = op == AudioOperation::Clip;
	const bool audition = clip || op == AudioOperation::Audition;
	const bool write = audition || args.value ("apply", false);
	std::set<std::string> selected, created, tracks, lead;
	void* mark = nullptr;
	auto out = run ([&] {
		Session s;
		TakeInventory inv (s, args);
		if (clip)
		{
			// Only the temporary copy loses event fades and gain. Validate the
			// revision against the unmodified inventory before normalizing it.
			Comp::checkRevision (inv.data, args);
			for (auto& ev : inv.data["events"]) ev["fade_in"] = ev["fade_out"] = 0;
		}
		auto plan = regions ? Comp::regionPlan (inv.data, args) : Comp::plan (inv.data, args, audition);
		if (plan.value ("unchanged", false)) return plan;
		auto& slices = plan.at ("slices");
		// Muted events can still occlude lower-priority lanes in Cubase.
		// Never substitute muting for a missing priority setter, even for
		// a full-length pass. Validate every source before opening an edit.
		const bool promote = !regions && std::any_of (inv.events.begin (), inv.events.end (), [&] (const json& ev) {
			return ev.at ("track_id") == plan.at ("destination") && ev.at ("start") < slices.back ().at ("end") &&
			       ev.at ("end") > slices.front ().at ("start");
		});
		if (promote)
			for (auto& slice : slices)
				Abi::slotOf (inv.sources.at (slice.at ("event").get<std::string> ())->po, Slot::SetPriority);
		plan["promote"] = promote;
		plan["applied"] = false;
		if (!write) return plan;
		auto top = topOf (inv.lead->po);
		if (regions || audition || plan.at ("crossfade_samples") != 0)
			mark = undoCurrent (top);
		if (plan.at ("crossfade_samples") != 0)
		{
			selected = compSelection (s);
			tracks = trackSet (selectedTrackRows (s));
			if (regions)
			{
				for (auto& id : args.at ("tracks")) lead.insert (id.get<std::string> ());
				for (auto& id : args.at ("sources")) selected.erase (id.get<std::string> ());
			}
			else lead.insert (plan.at ("destination").get<std::string> ());
		}
		Edit e (s);
		if (regions)
			for (auto& id : plan.at ("replace"))
			{
				auto src = inv.sources.at (id.get<std::string> ());
				e.remove (s.context (src->parent->po), src->po);
			}
		for (auto& id : plan.at ("mute_sources"))
		{
			auto src = inv.sources.at (id.get<std::string> ());
			e.setMuted (src->po, s.context (src->parent->po), true);
		}
		for (auto& slice : slices)
		{
			auto src = inv.sources.at (slice.at ("event").get<std::string> ());
			if (cancelled && cancelled->load ()) throw std::runtime_error ("cancelled while preparing audio regions");
			auto ctx = s.context (regions ? src->parent->po : inv.lead->po);
			auto po = cloneAudioEvent (src->po);
			auto ae = qiNoRef (po, CubaseHost::kAudioEvent2IID);
			auto sec = [&] (const char* key) { return slice.at (key).get<double> () / inv.rate; };
			auto none = (FUnknown*)nullptr;
			e.check (vcall<int32> (po, Slot::SetStart, ctx, sec ("start"), none), "comp start");
			e.check (vcall<int32> (po, Slot::SetEnd, ctx, sec ("end"), none), "comp end");
			e.check (vcall<int32> (po, Slot::SetOffset, ctx, sec ("offset"), none), "comp offset");
			bool mute = slice.value ("muted", false);
			if (bool (vcall<int32> (po, Slot::IsMuted) & 1) != mute)
				e.check (vcall<int32> (po, Slot::SetMuted, ctx, int32 (mute), none), "event mute");
			if (clip) slice["gain"] = 1.0;
			if (slice.contains ("gain"))
				e.check (vcall<int32> (ae, AudioSlot::SetVolume, ctx, slice.at ("gain").get<float> (), none), "event gain");
			if (promote)
				e.check (vcall<int32> (po, Slot::SetPriority, ctx, plan.at ("priority").get<int32> (), none), "comp priority");
			// Keep the native curve at untouched outer edges. Crossfade builds
			// linked pairs itself and needs bare interior edges on insertion.
			const bool individual = regions && plan.at ("crossfade_samples") == 0;
			if (!slice.value ("keep_in", &slice == &slices.front () && sec ("fade_in") > 0))
				e.check (vcall<int32> (ae, AudioSlot::SetFadeIn, ctx, individual ? sec ("fade_in") : 0.0, none), "event fade-in");
			if (!slice.value ("keep_out", &slice == &slices.back () && sec ("fade_out") > 0))
				e.check (vcall<int32> (ae, AudioSlot::SetFadeOut, ctx, individual ? sec ("fade_out") : 0.0, none), "event fade-out");
			e.insert (ctx, po);
			slice["created"] = idOf ("prt_", po);
			created.insert (idOf ("prt_", po));
		}
		if (cancelled && cancelled->load ()) throw std::runtime_error ("cancelled before audio commit");
		e.commit (regions ? "MCP: Audio regions" : audition ? "MCP: Audition take" : "MCP: Audio comp");
		plan["applied"] = true;
		return plan;
	});
	if (!write || out.contains ("error") || out.value ("unchanged", false)) return out;
	bool crossfade = out.at ("crossfade_samples") != 0;
	auto finish = run ([&] {
		Session s;
		TakeInventory after (s, args);
		if (after.data.at ("project_id") != args.at ("project_id")) throw std::runtime_error ("active project changed");

		if (regions || audition || crossfade)
		{
			if (undoStepsSince (topOf (after.lead->po), mark) != 1)
				throw std::runtime_error ("comp no longer owns the latest undo step");
			out["_mark"] = idOf ("", after.mark ());
		}
		out["after_revision"] = after.data.at ("revision");
		verifyComp (after, out, !crossfade);
		if (crossfade)
		{
			if (tracks != lead) selectOnly (s, lead);
			compSelection (s, &created);
		}
		return json (true);
	});
	auto recover = [&] (json error) {
		if (out.contains ("_mark") && out.contains ("after_revision"))
		{
			auto restored = restoreAudition (args, out);
			if (restored == true) error["restored"] = true;
			else error["recovery_error"] = restored;
		}
		return error;
	};
	if (finish.contains ("error")) return recover (finish);
	if (crossfade)
	{
		// Selection changes reach Cubase's command targets on the next UI turns.
		// Recheck ownership on dispatch. Never retry a mutating command.
		auto ready = [&] () -> std::string {
			try
			{
				Session s;
				TakeInventory live (s, args);
				if (cancelled && cancelled->load ()) return "cancelled before native crossfade";
				if (live.data.at ("revision") != out.at ("after_revision") || idOf ("", live.mark ()) != out.at ("_mark") ||
				    compSelection (s) != created || trackSet (selectedTrackRows (s)) != lead)
					return "comp or selection changed before crossfade";
				return {};
			}
			catch (const std::exception& e) { return e.what (); }
		};
		json command;
		for (int i = 0; i < 10; ++i)
		{
			command = Introspect::command ("Audio", "Crossfade", true, ready);
			if (command.contains ("error")) break;
			if (command.value ("enabled", false))
			{
				command = Introspect::command ("Audio", "Crossfade", false, ready);
				break;
			}
			std::this_thread::sleep_for (std::chrono::milliseconds (25));
		}
		auto check = run ([&] {
			Session s;
			if (idOf ("prj_", s.project) != args.at ("project_id")) throw std::runtime_error ("active project changed");
			if (trackSet (selectedTrackRows (s)) == lead && tracks != lead) selectOnly (s, tracks);
			if (compSelection (s) == created) compSelection (s, &selected);
			TakeInventory live (s, args);
			auto steps = undoStepsSince (topOf (live.lead->po), mark);
			if (steps == 2) countUndoSteps (1);
			if (!command.value ("executed", false) || steps != 2)
				throw std::runtime_error ("native crossfade failed: " + command.dump ());
			verifyComp (live, out, true);
			if (compSelection (s) != selected) throw std::runtime_error ("event selection changed during crossfade");
			return json (true);
		});
		if (check.contains ("error")) return recover (check);
	}
	if (!audition) out.erase ("_mark");
	out["verified"] = true;
	return out;
}

json restoreAudition (const json& args, const json& temporary)
{
	auto result = Introspect::command ("Edit", "Undo", false, [&] () -> std::string {
		try
		{
			Session s;
			TakeInventory current (s, args);
			if (current.data.at ("revision") != temporary.at ("after_revision") ||
			    idOf ("", current.mark ()) != temporary.at ("_mark")) return "comp changed, refusing to undo another edit";
			return {};
		}
		catch (const std::exception& e) { return e.what (); }
	});
	if (!result.value ("executed", false)) return {{"error", "audition could not be restored: " + result.dump ()}};
	uncountUndoStep ();
	auto check = audioTakes (args);
	if (!check.contains ("revision") || check.at ("revision") != args.at ("revision"))
		return {{"error", "audition restoration could not be verified"}};
	return json (true);
}

json chordFollowers ()
{
	return run ([&] {
		Session s;
		json out = json::array ();
		for (auto t : s.tracks ())
		{
			if (t->type != "midi" && t->type != "instrument")
				continue;
			Follow f = followOf (objectTop (t->po));
			if (f.mode)
				out.push_back ({{"track", Session::name (t->po)}, {"track_id", idOf ("trk_", t->po)}, {"mode", f.mode}, {"voice", f.voice}});
		}
		return json {{"followers", out}};
	});
}

json chordFollow (const json& track)
{
	return run ([&] {
		Session s;
		Node& t = s.track (track);
		requireMidiTrack (t);
		Follow f = followOf (objectTop (t.po));
		return json {{"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}, {"mode", f.mode}, {"voice", f.voice}};
	});
}

json undoStepsSinceMark (const json& track, const std::string& mark)
{
	return run ([&] {
		Session s;
		Node& t = s.track (track);
		void* before = (void*)(uintptr_t)std::stoull (mark, nullptr, 16); // compared, never followed
		return json {{"steps", undoStepsSince (objectTop (t.po), before)}};
	});
}

void countUndoSteps (int n)
{
	if (n > 0)
		gUndoSteps += n;
}

void uncountUndoStep ()
{
	--gUndoSteps;
}

json setChordFollow (const json& args)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		requireMidiTrack (t);
		const int mode = args.value ("mode", -1), voice = args.value ("voice", 0);
		if (mode < 0 || mode > 6 || voice < 0 || voice > 3)
			throw std::runtime_error ("internal: follow mode 0..6, voice 0..3");
		void* top = objectTop (t.po);
		if (!Introspect::subobject (top, "Steinberg::IChordTrackFollower"))
			throw std::runtime_error ("track '" + Session::name (t.po) + "' cannot follow the chord track");
		Follow before = followOf (top);

		// the track's Inspector setting, as Cubase's chord pads reach it: controller -> "chordtracksettings"
		using Create = void* (*) (void*);
		auto ctl = (FUnknown*)((Create)Abi::function ("MEvent::controllerCreate")) (top);
		if (!ctl)
			throw std::runtime_error ("internal: the track has no controller");
		struct Release
		{
			FUnknown* o;
			~Release () { o->release (); }
		} keep {ctl};
#ifdef _WIN32
		// MIDI and audio controllers store this child at different offsets.
		// Use the same named subcontroller lookup as Cubase's chord pads.
		void* parent = Introspect::subobject (ctl, "Steinberg::IController");
		void* child = parent ? vcall<void*> (parent, Abi::Method {"IController::subController", 6}, "chordtracksettings") : nullptr;
		void* settings = child ? Introspect::subobject (child, "Steinberg::PChordTrackAtrributesController") : nullptr;
#else
		void* settings = fieldOf<void*> (ctl, "PTrackController::chordTrackSettings");
#endif
		if (!settings || Introspect::className (settings).find ("PChordTrackAtrributesController") == std::string::npos)
			throw std::runtime_error ("internal: the track's chord track settings were not found");
		void* follower = fieldOf<void*> (settings, "PChordTrackAtrributesController::follower");
		if (follower != Introspect::subobject (top, "Steinberg::IChordTrackFollower"))
			throw std::runtime_error ("internal: the chord track settings belong to another track");

		void* history = undoCurrent (top);
		using SetFollow = void (*) (void*, int16, int16, int32);
		auto setFollow = (SetFollow)Abi::function ("PChordTrackAtrributesController::setFollow");
		// Voicings and single voice keep state of their own: switching to or from them while the track follows is not
		// undone exactly by switching back. Stopping first makes Cubase start again from the current notes, which is an
		// undo step: undo gives exactly these notes, and the previous mode then leaves them as they are.
		const bool restart = before.mode && mode && (before.mode >= 5 || mode >= 5);
		if (args.value ("_preflight", false))
			return json {{"mode", before.mode}, {"voice", before.voice}};
		if (restart)
			setFollow (settings, 0, 0, 0);
		setFollow (settings, (int16)mode, (int16)voice, 0);
		Follow f = followOf (top);
		return json {{"track", Session::name (t.po)},
		             {"track_id", idOf ("trk_", t.po)},
		             {"previous", {{"mode", before.mode}, {"voice", before.voice}}},
		             {"mode", f.mode},
		             {"voice", f.voice},
		             {"restarted", restart},
		             {"undo_mark", idOf ("", history)}};
	});
}

//------------------------------------------------------------------------
// Expression maps and articulations (issue #68)
//------------------------------------------------------------------------
namespace {

constexpr uint32 kPoolAttribute = 0x494D706C;        // "IMpl" in memory order (code: movk 0x494d, 0x706c): the expression map pool, on the MRoot
constexpr uint32 kArticulationAttribute = 0x53634172; // 'ScAr': the articulations of a note or score event

/** an attribute a CmObject stores under a four-character id, or null (nothing is created) */
void* findAttribute (void* obj, uint32 id)
{
	using Find = void* (*) (void* attributes, uint32 id, void* type);
	return obj ? ((Find)Abi::function ("CmAttributes::find")) ((char*)obj + Abi::field ("CmObject::attributes"), id, nullptr) : nullptr;
}

/** Steinberg::String (VST SDK base library: vtable, buffer, 30-bit length, wide flag) */
std::string sdkString (const void* str)
{
	void* buf = nullptr;
	uint32 bits = 0;
	if (!Introspect::readSafe ((const char*)str + 8, &buf, sizeof (buf)) || !Introspect::readSafe ((const char*)str + 16, &bits, sizeof (bits)) || !buf)
		return {};
	uint32 len = std::min<uint32> (bits & 0x3FFFFFFF, 512);
	if (bits & 0x40000000)
	{
		std::u16string u (len, u'\0');
		if (!Introspect::readSafe (buf, u.data (), 2 * len))
			return {};
		return utf8 (u.c_str ());
	}
	std::string a (len, '\0');
	return Introspect::readSafe (buf, a.data (), len) ? a : std::string ();
}

/** the elements of a CmArray (count, items) */
std::vector<void*> cmArray (const void* arr)
{
	std::vector<void*> v;
	int32 n = fieldOf<int32> (arr, "CmArray::count");
	void** items = fieldOf<void**> (arr, "CmArray::items");
	for (int32 i = 0; items && i < std::min<int32> (n, 4096); ++i)
	{
		void* e = nullptr;
		if (Introspect::readSafe (items + i, &e, sizeof (e)) && e)
			v.push_back (e);
	}
	return v;
}

/** the MMidiTrack (or MInstrumentTrack) behind a MIDI or instrument track */
void* midiTrackOf (Node& t)
{
	requireMidiTrack (t);
	void* mt = fieldOf<void*> (objectTop (t.po), "MTrackEvent::track");
	std::string c = mt ? Introspect::className (mt) : "";
	if (c.find ("MidiTrack") == std::string::npos && c.find ("InstrumentTrack") == std::string::npos)
		throw std::runtime_error ("internal: track '" + Session::name (t.po) + "' has no MIDI track object");
	return mt;
}

void* deviceOf (void* mt) { return fieldOf<void*> (mt, "MMidiTrack::expressionDevice"); }
void* mapOf (void* mt)
{
	void* d = deviceOf (mt);
	return d ? fieldOf<void*> (d, "PExpressionMapDevice::map") : nullptr;
}
std::string mapName (void* map) { return sdkString ((char*)map + Abi::field ("ExpressionMap::name")); }

/** the project's expression maps (the pool), owned by MRoot even without MIDI tracks; empty when there is no pool yet */
std::vector<void*> poolMaps (Session& s)
{
	std::vector<void*> v;
	void* pool = findAttribute (objectTop (s.rootPO), kPoolAttribute);
	if (!pool)
		return v;
	if (Introspect::className (pool).find ("ExpressionMapPool") == std::string::npos)
		throw std::runtime_error ("internal: the expression map pool is not where it was expected");
	int32 n = fieldOf<int32> (pool, "ExpressionMapPool::count");
	void** maps = fieldOf<void**> (pool, "ExpressionMapPool::maps");
	for (int32 i = 0; maps && i < std::min<int32> (n, 4096); ++i)
	{
		void* m = nullptr;
		if (Introspect::readSafe (maps + i, &m, sizeof (m)) && m)
			v.push_back (m);
	}
	return v;
}

struct Artic
{
	int index = 0;
	void* visual = nullptr;
	std::string name, text;
	bool direction = false;
	int group = 0;
};

std::vector<Artic> articulationsOf (void* map)
{
	std::vector<Artic> v;
	if (!map)
		return v;
	using At = void* (*) (void* arr, int32 index);
	auto at = (At)Abi::function ("ExpressionMap::articulationAt");
	void* arr = (char*)map + Abi::field ("ExpressionMap::articulations");
	int32 n = std::min<int32> (fieldOf<int32> (arr, "CmArray::count"), 4096);
	for (int32 i = 0; i < n; ++i)
	{
		void* vis = at (arr, i);
		if (!vis)
			continue;
		Artic a;
		a.index = i;
		a.visual = vis;
		a.text = sdkString ((char*)vis + Abi::field ("USlotVisuals::text"));
		a.name = sdkString ((char*)vis + Abi::field ("USlotVisuals::description"));
		if (a.name.empty ())
			a.name = a.text;
		a.direction = fieldOf<uint16> (vis, "USlotVisuals::kind") == 1;
		a.group = fieldOf<int16> (vis, "USlotVisuals::group");
		v.push_back (a);
	}
	return v;
}

json articJson (const Artic& a)
{
	json j = {{"name", a.name}, {"kind", a.direction ? "direction" : "attribute"}, {"group", a.group + 1}};
	if (!a.text.empty () && a.text != a.name)
		j["short"] = a.text;
	return j;
}

/** the score attributes ('ScAr') an event carries */
std::vector<void*> attributesOf (void* eventTop)
{
	void* coll = findAttribute (eventTop, kArticulationAttribute);
	return coll ? cmArray (coll) : std::vector<void*> {};
}

size_t scoreAttributeCount (FUnknown* note) { return attributesOf (objectTop (note)).size (); }

// A replacement is a fresh MMidiNote. Keep the original score symbols
// in the same edit, using the same reference-owning command as setArticulations.
void copyNoteAttributes (Edit& e, FUnknown* part, FUnknown* oldNote, FUnknown* replacement)
{
	auto attrs = attributesOf (objectTop (oldNote));
	if (attrs.empty ())
		return;
	void* node = vcall<void*> (topOf (part), NodeSlot::PartNode);
	if (!node)
		throw std::runtime_error ("cannot preserve note attributes without a MIDI part node");
	using Cmd = void* (*) (void*, void*, void*, void*);
	using Add = void (*) (void*, void*);
	auto data = (Cmd)Abi::function ("MAddData::MAddData");
	auto add = (Add)Abi::function ("ProjectEdit::addCommand");
	for (auto* attr : attrs)
	{
		auto* cmd = allocateHost (Abi::field ("MAddData::size"));
		data (cmd, objectTop (replacement), node, attr);
		add (objectTop (e.e), cmd);
		++e.changes;
	}
}

/** which of the map's articulations a stored attribute is (as playback decides it), or -1 */
const Artic* matchOf (const std::vector<Artic>& arts, void* attribute, bool onNote)
{
	using Matches = bool (*) (void* visual, void* attribute, bool onNote, bool any);
	auto matches = (Matches)Abi::function ("USlotVisuals::matches");
	for (auto& a : arts)
		if (a.direction != onNote && matches (a.visual, attribute, onNote, true))
			return &a;
	return nullptr;
}

/** an articulation by name (its description or its short text, case does not matter) */
const Artic& articByName (const std::vector<Artic>& arts, const std::string& want, const std::string& map)
{
	using CubaseMcp::Text::lower;
	const Artic* hit = nullptr;
	for (auto& a : arts)
		if (lower (a.name) == lower (want) || (!a.text.empty () && lower (a.text) == lower (want)))
		{
			if (hit && hit != &a)
				throw std::runtime_error ("articulation '" + want + "' is ambiguous in the expression map '" + map + "'");
			hit = &a;
		}
	if (!hit)
	{
		std::string names;
		for (auto& a : arts)
			names += (names.empty () ? "" : ", ") + a.name;
		throw std::runtime_error ("the expression map '" + map + "' has no articulation '" + want + "' (it has: " + names + ")");
	}
	return *hit;
}

bool isScoreEvent (FUnknown* po)
{
	std::string c = Introspect::className (po);
	return c.size () >= 11 && c.compare (c.size () - 11, 11, "MScoreEvent") == 0;
}

/** the lyric attribute of an event, or null. A lyric is an MScoreEvent of its own at the note's position, with a
 *  ScLyricAttrib in its 'ScAr' collection (docs/research/lyrics.md) */
void* lyricAttribute (FUnknown* po)
{
	if (!isScoreEvent (po))
		return nullptr;
	for (void* a : attributesOf (objectTop (po)))
	{
		std::string c = Introspect::className (a);
		if (c.size () >= 13 && c.compare (c.size () - 13, 13, "ScLyricAttrib") == 0)
			return a;
	}
	return nullptr;
}

/** false when the event is no lyric, also in a Cubase whose lyrics cannot be read (notes stay readable) */
bool readLyric (FUnknown* po, Lyric& out)
{
	if (!isScoreEvent (po))
		return false;
	try
	{
		const char* a = (const char*)lyricAttribute (po);
		if (!a)
			return false;
		out.text = *(const std::string*)(a + Abi::field ("ScLyricAttrib::text"));
		out.language = *(const std::string*)(a + Abi::field ("ScLyricAttrib::language"));
		out.position = fieldOf<int32> (a + Abi::field ("ScLyricAttrib::tail"), "ScLyricAttrib::tailPosition");
		return true;
	}
	catch (const std::exception&)
	{
		return false;
	}
}

FUnknown* makeLyric (Session& s, const PartCtx& c, double start, const Lyric& l)
{
	using MakeEvent = void (*) (void* self, int type);
#ifdef _WIN32
	// The MSVC constructor copies all three trailing arguments as 32-bit values.
	using MakeAttribute = void* (*) (void* self, const std::string& text, int position, int, int, int);
#else
	using MakeAttribute = void* (*) (void* self, const std::string& text, int position, bool, int, bool);
#endif
	using AddAttribute = int64_t (*) (void* event, void* attribute, int index);
	auto makeEvent = (MakeEvent)Abi::function ("MScoreEvent::MScoreEvent");
	auto makeAttribute = (MakeAttribute)Abi::function ("ScLyricAttrib::ScLyricAttrib");
	auto addAttribute = (AddAttribute)Abi::function ("MScoreEvent::addAttribute");
	const size_t eventSize = Abi::field ("MScoreEvent::size"), attributeSize = Abi::field ("ScLyricAttrib::size");
	const size_t language = Abi::field ("ScLyricAttrib::language");
	constexpr int kLyricEvent = 0x3e;

	void* ev = allocateHost (eventSize);
	makeEvent (ev, kLyricEvent);
	s.fresh.insert ((FUnknown*)ev);
	void* attr = allocateHost (attributeSize);
	makeAttribute (attr, l.text, l.position, true, 0, false);
	*(std::string*)((char*)attr + language) = l.language;
	addAttribute (ev, attr, -1); // takes its own reference
	((FUnknown*)attr)->release ();
	FUnknown* po = qiNoRef ((FUnknown*)ev, CubaseHost::projectObject2);
	if (!po || !isScoreEvent (po))
		throw std::runtime_error ("internal: Cubase made no lyric event");
	vcall<int32> (po, Slot::SetStart, c.ctx, start, (FUnknown*)nullptr);
	return (FUnknown*)ev;
}

/** The 'lyric' of each note given (empty: none), as Cubase stores it: "ne-" and "ver" are one word. In the order the
 *  notes are given, which is the order they are sung in. */
std::vector<Lyric> lyricsOf (const json& notes, const std::string& language)
{
	if (language != "en" && language != "ja")
		throw std::runtime_error ("lyric_language must be 'en' or 'ja'; nothing was changed");
	std::vector<Lyric> v;
	bool joined = false;
	for (auto& n : notes)
	{
		Lyric l;
		l.language = language;
		std::string text = n.contains ("lyric") && n["lyric"].is_string () ? n["lyric"].get<std::string> () : "";
		if (text == "-")
			text.clear (); // the syllable before goes on: Cubase has no event for it
		if (!text.empty ())
		{
			bool more = text.back () == '-';
			if (more)
				text.pop_back ();
			if (text.find_first_not_of ('-') == std::string::npos || text.size () > 200 || text.find_first_of (" \t\r\n") != std::string::npos)
				throw std::runtime_error ("lyric: one syllable per note (\"ne-\", \"ver\"); nothing was changed");
			l.text = text;
			l.position = joined ? (more ? 2 : 3) : (more ? 1 : 0);
			joined = more;
		}
		v.push_back (l);
	}
	if (std::any_of (v.begin (), v.end (), [] (const Lyric& l) { return !l.text.empty (); }))
	{ // a Cubase whose lyrics are not known is refused here, before a part is made
		try
		{
			for (const char* id : {"MScoreEvent::MScoreEvent", "ScLyricAttrib::ScLyricAttrib", "MScoreEvent::addAttribute", "CmAttributes::find"})
				Abi::function (id);
			for (const char* id : {"MScoreEvent::size", "ScLyricAttrib::size", "ScLyricAttrib::language"})
				Abi::field (id);
		}
		catch (const std::exception& e)
		{
			throw std::runtime_error (std::string ("lyrics cannot be written in this Cubase build; nothing was changed. "
			                                       "Write the notes without lyric. (") + e.what () + ")");
		}
	}
	return v;
}

json trackMapJson (Session&, Node& t)
{
	void* map = mapOf (midiTrackOf (t));
	json j = {{"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}, {"map", map ? json (mapName (map)) : json ()}};
	if (map)
	{
		json arts = json::array ();
		for (auto& a : articulationsOf (map))
			arts.push_back (articJson (a));
		j["articulations"] = arts;
	}
	return j;
}

} // namespace

json expressionMaps ()
{
	return run ([&] {
		Session s;
		json tracks = json::array (), maps = json::array ();
		for (auto t : s.tracks ())
		{
			if (t->type != "midi" && t->type != "instrument")
				continue;
			void* mt = midiTrackOf (*t);
			void* map = mapOf (mt);
			tracks.push_back ({{"track", Session::name (t->po)}, {"track_id", idOf ("trk_", t->po)}, {"map", map ? json (mapName (map)) : json ()}});
		}
		for (void* m : poolMaps (s))
		{
			json arts = json::array ();
			for (auto& a : articulationsOf (m))
				arts.push_back (articJson (a));
			maps.push_back ({{"name", mapName (m)}, {"articulations", arts}});
		}
		return json {{"maps", maps}, {"tracks", tracks}};
	});
}

json trackExpressionMap (const json& track)
{
	return run ([&] {
		Session s;
		Node& t = s.track (track);
		return trackMapJson (s, t);
	});
}

// One track tree per bounded batch. No global recording scan, port menus or click settings.
json recoveryChannels (const std::map<std::string, bool>& targets)
{
    return run ([&] {
        if (targets.size () > RecoverySnapshot::channelBatch)
            throw std::runtime_error ("oversized channel capture");
        Session s;
        const json args = {{"_exact", true}};
        ExactScope exact (args);
        json result = json::object ();
        for (auto t : s.tracks ())
        {
            const auto id = idOf ("trk_", t->po);
            auto it = targets.find (id);
            if (it == targets.end ()) continue;
            try
            {
                Strip st;
                if (!stripOf (*t, st)) continue;
                json row = {{"mixer", stripJson (*t, st)}};
                auto v = recordValues (*t);
                if (t->type == "audio" || t->type == "instrument")
                {
                    if (!v.armed) continue;
                    auto& rec = row["recording"];
                    rec["armed"] = isOn (v.armed);
                    if (v.monitor) rec["monitor"] = isOn (v.monitor);
                    if (v.input)
                    {
                        void* in = proxied (v.input);
                        rec["input"] = vcall<int32> (in, MixSlot::GetValue) ? json (valueString (in)) : json ();
                    }
                }
                if (it->second) row["expression_map"] = trackMapJson (s, *t).at ("map");
                result[id] = std::move (row);
            }
            catch (const std::exception&) {} // absent entry prevents destructive rollback
        }
        return result;
    });
}

json setExpressionMap (const json& args)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		void* mt = midiTrackOf (t);
		void* before = mapOf (mt);
		if (args.contains ("_project") && (args["_project"] != idOf ("prj_", s.project) ||
		    args["_previous"] != idOf ("map_", before)))
			throw std::runtime_error ("project or expression map changed while waiting for the program");
		void* want = nullptr;
		json m = args.value ("map", json ());
		std::string created;
		if (args.value ("from_instrument", false))
		{ // as the Inspector's "create from instrument": a new map with the articulations the instrument offers
			if (!m.is_null () && (!m.is_string () || m.get<std::string> ().empty ()))
				throw std::runtime_error ("map: with from_instrument, the name of the new map (default: the track's)");
			std::string name = m.is_string () ? m.get<std::string> () : std::string ();
			using Get = void* (*) (void* root);
			using Create = void* (*) (void* pool, void* track, const std::string* name);
			void* pool = ((Get)Abi::function ("ExpressionMapPool::get")) (fieldOf<void*> (mt, "MTrack::root"));
			if (!pool || Introspect::className (pool).find ("ExpressionMapPool") == std::string::npos)
				throw std::runtime_error ("internal: the expression map pool is not where it was expected");
			want = ((Create)Abi::function ("ExpressionMapPool::createFromTrack")) (pool, mt, &name);
			if (!want)
				return json {{"waiting_for_articulations", true}, {"previous_id", idOf ("map_", before)}, {"track_id", idOf ("trk_", t.po)},
				             {"project_id", idOf ("prj_", s.project)}, {"name", Session::name (t.po)}};
			created = mapName (want); // the pool makes the name unique ("Strings 2")
		}
		else if (!m.is_null ())
		{
			if (!m.is_string () || m.get<std::string> ().empty ())
				throw std::runtime_error ("map: the name of an expression map of the project, or null for none");
			using CubaseMcp::Text::lower;
			std::string names;
			for (void* p : poolMaps (s))
			{
				std::string n = mapName (p);
				names += (names.empty () ? "" : ", ") + n;
				if (lower (n) == lower (m.get<std::string> ()))
				{
					if (want)
						throw std::runtime_error ("two expression maps are called '" + n + "'");
					want = p;
				}
			}
			if (!want)
				throw std::runtime_error ("the project has no expression map '" + m.get<std::string> () + "'" +
				                          (names.empty () ? std::string (" (it has none)") : " (it has: " + names + ")"));
		}
		using Set = void (*) (void* track, void* map);
		if (want != before)
			((Set)Abi::function ("MMidiTrack::setExpressionMap")) (mt, want);
		if (mapOf (mt) != want)
		{ // Cubase did not keep it (Cubase Artist and Elements have no Expression Maps): undo what was done
			if (mapOf (mt) != before)
				((Set)Abi::function ("MMidiTrack::setExpressionMap")) (mt, before);
			if (!created.empty ())
			{
				using Get = void* (*) (void* root);
				using Remove = void (*) (void* pool, void* map);
				void* pool = ((Get)Abi::function ("ExpressionMapPool::get")) (fieldOf<void*> (mt, "MTrack::root"));
				((Remove)Abi::function ("ExpressionMapPool::remove")) (pool, want);
			}
			throw std::runtime_error ("Cubase did not keep the expression map on track '" + Session::name (t.po) +
			                          "' (Expression Maps need Cubase Pro); nothing was changed");
		}
		json j = trackMapJson (s, t);
		j["previous"] = before ? json (mapName (before)) : json ();
		j["changed"] = want != before;
		j["verified"] = true;
		if (!created.empty ())
			j["created"] = created;
		return j;
	});
}

json deleteExpressionMap (const json& args)
{
	return run ([&] {
		Session s;
		json m = args.value ("map", json ());
		if (!m.is_string () || m.get<std::string> ().empty ())
			throw std::runtime_error ("map: the name of an expression map of the project");
		using CubaseMcp::Text::lower;
		std::map<void*, std::vector<std::string>> users;
		for (auto t : s.tracks ())
			if (t->type == "midi" || t->type == "instrument")
			{
				void* mt = midiTrackOf (*t);
				if (void* used = mapOf (mt))
					users[used].push_back (Session::name (t->po));
			}
		void* hit = nullptr;
		std::string names;
		for (void* p : poolMaps (s))
		{
			std::string n = mapName (p);
			names += (names.empty () ? "" : ", ") + n;
			if (lower (n) == lower (m.get<std::string> ()))
			{
				if (hit)
					throw std::runtime_error ("two expression maps are called '" + n + "'");
				hit = p;
			}
		}
		if (!hit)
			throw std::runtime_error ("the project has no expression map '" + m.get<std::string> () + "'" +
			                          (names.empty () ? std::string (" (it has none)") : " (it has: " + names + ")"));
		if (users.count (hit))
		{
			std::string list;
			for (auto& n : users[hit])
				list += (list.empty () ? "'" : ", '") + n + "'";
			throw std::runtime_error ("the expression map '" + mapName (hit) + "' is in use by " + list +
			                          " (set_expression_map gives those tracks another map or none first); nothing was changed");
		}
		json out = {{"deleted", mapName (hit)}, {"articulations", (int)articulationsOf (hit).size ()}};
		using Get = void* (*) (void* root);
		using Remove = void (*) (void* pool, void* map);
		void* pool = ((Get)Abi::function ("ExpressionMapPool::get")) (objectTop (s.rootPO));
		((Remove)Abi::function ("ExpressionMapPool::remove")) (pool, hit); // drops the pool's reference: hit is gone
		bool still = false;
		for (void* p : poolMaps (s))
			still = still || p == hit;
		if (still)
			throw std::runtime_error ("Cubase did not remove the expression map from the project");
		out["verified"] = true;
		return out;
	});
}

json getArticulations (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		void* map = mapOf (midiTrackOf (t));
		if (!map)
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no expression map (set_expression_map assigns one)");
		auto arts = articulationsOf (map);
		double from = args.contains ("from") ? tm.parsePosition (args["from"]) : -1e18;
		double to = args.contains ("to") ? tm.parsePosition (args["to"]) : 1e18;
		json notes = json::array (), directions = json::array ();
		int other = 0;
		for (auto p : midiParts (t))
		{
			auto pctx = partCtx (s, p->po);
			for (auto c : Session::children (p->po))
			{
				bool note = evType (c) == Ev::Note;
				if (!note && !isScoreEvent (c))
					continue;
				double st = Session::start (c, pctx.ctx);
				if (st < from - 1e-9 || st >= to - 1e-9)
					continue;
				json names = json::array ();
				for (void* a : attributesOf (objectTop (c)))
				{
					const Artic* hit = matchOf (arts, a, note);
					if (hit)
						names.push_back (hit->name);
					else
						++other;
				}
				if (names.empty ())
					continue;
				if (note)
				{
					auto d = readNote (c, pctx);
					notes.push_back ({{"note", idOf ("note_", c)}, {"pitch", d.pitch}, {"name", noteName (d.pitch)}, {"pos", tm.format (d.start)}, {"articulations", names}});
				}
				else
					for (auto& n : names)
						directions.push_back ({{"id", idOf ("art_", c)}, {"pos", tm.format (st)}, {"articulation", n}});
			}
		}
		json j = {{"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}, {"map", mapName (map)}, {"notes", notes}, {"directions", directions}};
		if (other)
			j["other_symbols"] = other;
		return j;
	});
}

json setArticulations (const json& args, const TimeMap& tm)
{
	return run ([&] {
		Session s;
		Node& t = s.track (args.value ("track", json ()));
		void* mt = midiTrackOf (t);
		void* map = mapOf (mt);
		if (!map)
			throw std::runtime_error ("track '" + Session::name (t.po) + "' has no expression map (set_expression_map assigns one)");
		const std::string mname = mapName (map);
		auto arts = articulationsOf (map);

		// every note and direction of the track, by id
		struct Ev2 { FUnknown* po; FUnknown* part; };
		std::map<std::string, Ev2> notes, dirs;
		for (auto p : midiParts (t))
			for (auto c : Session::children (p->po))
			{
				if (evType (c) == Ev::Note)
					notes[idOf ("note_", c)] = {c, p->po};
				else if (isScoreEvent (c))
					dirs[idOf ("art_", c)] = {c, p->po};
			}

		// everything is checked before Cubase changes anything
		struct NoteWant { Ev2 ev; std::vector<const Artic*> want; };
		std::vector<NoteWant> noteWants;
		std::set<std::string> seen;
		for (auto& n : args.value ("notes", json::array ()))
		{
			std::string id = n.value ("note", "");
			if (!notes.count (id))
				throw std::runtime_error ("note '" + id + "' is not on track '" + Session::name (t.po) + "' (read get_notes or get_articulations again); nothing was changed");
			if (!seen.insert (id).second)
				throw std::runtime_error ("note '" + id + "' is given twice; nothing was changed");
			if (!n.contains ("articulations") || !n["articulations"].is_array ())
				throw std::runtime_error ("note '" + id + "': articulations is a list of names ([] removes them)");
			NoteWant w {notes[id], {}};
			std::set<int> groups;
			for (auto& a : n["articulations"])
			{
				const Artic& art = articByName (arts, a.is_string () ? a.get<std::string> () : a.dump (), mname);
				if (art.direction)
					throw std::runtime_error ("'" + art.name + "' is a direction in the map '" + mname + "': it applies from a position on, so place it with 'directions' (not on a note); nothing was changed");
				if (!groups.insert (art.group).second)
					throw std::runtime_error ("note '" + id + "': two articulations of group " + std::to_string (art.group + 1) + " (a note takes one per group); nothing was changed");
				w.want.push_back (&art);
			}
			noteWants.push_back (w);
		}
		struct DirAdd { const Artic* art; double pos; FUnknown* part; };
		std::vector<DirAdd> dirAdds;
		auto tctx = s.context (t.po);
		for (auto& d : args.value ("directions", json::array ()))
		{
			const Artic& art = articByName (arts, d.value ("articulation", ""), mname);
			if (!art.direction)
				throw std::runtime_error ("'" + art.name + "' is an attribute in the map '" + mname + "': it belongs to single notes, so give it with 'notes'; nothing was changed");
			if (!d.contains ("pos"))
				throw std::runtime_error ("directions: every entry needs pos and articulation");
			double pos = tm.parsePosition (d["pos"]);
			FUnknown* part = nullptr;
			for (auto p : midiParts (t))
				if (Session::start (p->po, tctx) <= pos + 1e-9 && pos < Session::end (p->po, tctx) - 1e-9)
					part = p->po;
			if (!part)
				throw std::runtime_error ("a direction at " + tm.format (pos) + " is in no part of track '" + Session::name (t.po) + "'; nothing was changed");
			dirAdds.push_back ({&art, pos, part});
		}
		std::vector<Ev2> dirRemoves;
		for (auto& id : args.value ("remove_directions", json::array ()))
		{
			std::string k = id.is_string () ? id.get<std::string> () : id.dump ();
			if (!dirs.count (k))
				throw std::runtime_error ("direction '" + k + "' is not on track '" + Session::name (t.po) + "' (read get_articulations again); nothing was changed");
			dirRemoves.push_back (dirs[k]);
		}
		if (noteWants.empty () && dirAdds.empty () && dirRemoves.empty ())
			throw std::runtime_error ("give notes, directions or remove_directions");

		using Make = void* (*) (void* visual);
		using Cmd = void* (*) (void* self, void* event, void* part, void* attribute);
		using Add = void (*) (void* edit, void* command);
		using Direction = void* (*) (void* device, int32 index);
		auto make = (Make)Abi::function ("USlotVisuals::makeAttribute");
		auto addData = (Cmd)Abi::function ("MAddData::MAddData");
		auto removeData = (Cmd)Abi::function ("MRemoveData::MRemoveData");
		auto addCommand = (Add)Abi::function ("ProjectEdit::addCommand");
		auto direction = (Direction)Abi::function ("PExpressionMapDevice::directionEvent");
		const size_t addSize = Abi::field ("MAddData::size"), removeSize = Abi::field ("MRemoveData::size");

		Edit e (s);
		void* edit = objectTop (e.e);
		int added = 0, removed = 0;
		for (auto& w : noteWants)
		{
			void* note = objectTop (w.ev.po);
			void* partNode = vcall<void*> (topOf (w.ev.part), NodeSlot::PartNode);
			if (!partNode)
				throw std::runtime_error ("internal: MIDI part without content node");
			std::set<int> have;
			for (void* a : attributesOf (note))
			{
				const Artic* hit = matchOf (arts, a, true);
				if (!hit)
					continue; // a symbol that is not one of the map's articulations stays
				bool keep = std::find (w.want.begin (), w.want.end (), hit) != w.want.end () && !have.count (hit->index);
				if (keep)
				{
					have.insert (hit->index);
					continue;
				}
				void* cmd = allocateHost (removeSize);
				removeData (cmd, note, partNode, a);
				addCommand (edit, cmd);
				++e.changes;
				++removed;
			}
			for (auto* art : w.want)
			{
				if (have.count (art->index))
					continue;
				auto attr = (FUnknown*)make (art->visual);
				if (!attr)
					throw std::runtime_error ("internal: Cubase made no symbol for '" + art->name + "'");
				void* cmd = allocateHost (addSize);
				addData (cmd, note, partNode, attr); // takes its own reference
				attr->release ();
				addCommand (edit, cmd);
				++e.changes;
				++added;
			}
		}
		for (auto& r : dirRemoves)
		{
			e.remove (partCtx (s, r.part).ctx, r.po);
			++removed;
		}
		json newDirs = json::array ();
		for (auto& d : dirAdds)
		{
			auto ev = (FUnknown*)direction (deviceOf (mt), d.art->index);
			if (!ev || !isScoreEvent (ev))
				throw std::runtime_error ("internal: Cubase made no direction event for '" + d.art->name + "'");
			s.fresh.insert (ev);
			FUnknown* po = qiNoRef (ev, CubaseHost::projectObject2);
			if (!po)
				throw std::runtime_error ("internal: direction event without IProjectObject2");
			auto pctx = partCtx (s, d.part);
			vcall<int32> (po, Slot::SetStart, pctx.ctx, d.pos, (FUnknown*)nullptr);
			e.insert (pctx.ctx, ev);
			newDirs.push_back ({{"id", idOf ("art_", po)}, {"pos", tm.format (d.pos)}, {"articulation", d.art->name}});
			++added;
		}
		e.commit ("MCP: Articulations");
		return json {{"track", Session::name (t.po)}, {"track_id", idOf ("trk_", t.po)}, {"map", mname}, {"added", added}, {"removed", removed}, {"new_directions", newDirs},
		             {"undo_steps", added + removed > 0 ? 1 : 0}};
	});
}

} // namespace CubaseMcp::ProjectApi
