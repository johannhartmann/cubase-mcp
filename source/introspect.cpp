// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "introspect.h"
#include "windows_env.h"
#include "cubase_abi.h"
#include "compat.h"
#include "host_bridge.h"

#ifdef _WIN32
#include "windows_ui.h"
#else
#include <cxxabi.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <sys/ucontext.h>
#include <mach/mach.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <typeinfo>
#endif

#include <cstdio>
#include <functional>
#include <cstring>
#include <map>
#include <set>
#include <mutex>
#include <vector>
#include <deque>
#include <fstream>
#include <sstream>
#ifndef _WIN32
#include <mach-o/dyld.h>
#endif
#include <chrono>
#include <atomic>

using json = nlohmann::json;
using namespace Steinberg;

namespace CubaseMcp::Introspect {

//------------------------------------------------------------------------
// Handle registry
//------------------------------------------------------------------------
static std::mutex gMutex;
static std::map<std::string, FUnknown*> gObjects;
static std::set<std::string> gOwned; // "#N" handles that hold a reference (released when forgotten)
static int gNext = 1;
static constexpr size_t kMaxHandles = 1000;

static bool numbered (const std::string& h) { return !h.empty () && h[0] == '#'; }

void registerRoot (const std::string& name, FUnknown* obj)
{
	if (!obj)
		return;
	std::lock_guard<std::mutex> l (gMutex);
	obj->addRef ();
	auto it = gObjects.find (name);
	if (it != gObjects.end () && it->second)
		it->second->release ();
	gObjects[name] = obj;
}

void unregisterRoot (const std::string& name)
{
	std::lock_guard<std::mutex> l (gMutex);
	auto it = gObjects.find (name);
	if (it == gObjects.end ())
		return;
	if (it->second)
		it->second->release ();
	gObjects.erase (it);
}

FUnknown* lookup (const std::string& handle)
{
	std::lock_guard<std::mutex> l (gMutex);
	auto it = gObjects.find (handle);
	return it == gObjects.end () ? nullptr : it->second;
}

std::string store (FUnknown* obj, Ref how)
{
	// Cubase's release() runs after the lock is given up: a fault inside it jumps back to the guard (siglongjmp),
	// past the lock's destructor, and our lock would stay taken for good
	std::vector<FUnknown*> toRelease;
	struct ReleaseAfter
	{
		std::vector<FUnknown*>& v;
		~ReleaseAfter ()
		{
			for (auto* o : v)
				o->release ();
		}
	} after {toRelease};
	std::lock_guard<std::mutex> l (gMutex);
	for (auto& kv : gObjects)
		if (kv.second == obj)
		{
			if (how == Ref::Adopt && obj)
			{
				if (numbered (kv.first) && !gOwned.count (kv.first))
					gOwned.insert (kv.first); // a borrowed handle now holds the caller's reference
				else
					toRelease.push_back (obj); // already held: the caller's reference is not needed
			}
			return kv.first;
		}
	if (how == Ref::AddRef && obj)
		obj->addRef (); // a plain counter increment in every Cubase object seen; kept under the lock so the handle is never stored unheld
	// bounded: the oldest numbered handles go first
	size_t n = 0;
	for (auto& kv : gObjects)
		n += numbered (kv.first);
	while (n >= kMaxHandles)
	{
		auto oldest = gObjects.end ();
		long best = 0;
		for (auto it = gObjects.begin (); it != gObjects.end (); ++it)
			if (numbered (it->first))
			{
				long k = atol (it->first.c_str () + 1);
				if (oldest == gObjects.end () || k < best)
					oldest = it, best = k;
			}
		if (gOwned.erase (oldest->first) && oldest->second)
			toRelease.push_back (oldest->second);
		gObjects.erase (oldest);
		--n;
	}
	std::string h = "#" + std::to_string (gNext++);
	gObjects[h] = obj;
	if (how != Ref::Borrow && obj)
		gOwned.insert (h);
	return h;
}

void forgetHandles ()
{
	std::lock_guard<std::mutex> l (gMutex);
	for (auto it = gObjects.begin (); it != gObjects.end ();)
		if (numbered (it->first))
		{
			if (gOwned.erase (it->first) && it->second)
				it->second->release ();
			it = gObjects.erase (it);
		}
		else
			++it;
}

//------------------------------------------------------------------------
// Main thread
//------------------------------------------------------------------------
// A heartbeat on the main queue: a timer stamps the time whenever the main thread is free to run it. A stamp that is
// old means the main thread is busy or blocked (a long export, a plug-in waiting for itself), and a call that would
// queue behind it is refused instead of hanging the client.
static std::atomic<int64_t> gMainSeenMs {0};
static std::atomic<int64_t> gOwnJobSinceMs {0};
#ifndef _WIN32
static std::mutex gHeartbeatMutex;
static dispatch_source_t gHeartbeat = nullptr;
static bool gHeartbeatAllowed = true; // off after the last plug-in instance: no timer may point into this code
#endif

static int64_t monoMs ()
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}

/** started on first use; false while it is switched off */
#ifdef _WIN32
static bool startHeartbeat () { return gMainSeenMs != 0; }
void heartbeat (bool on)
{
	if (on)
	{
		gMainSeenMs = monoMs ();
		Windows::setHeartbeat ([] { gMainSeenMs = monoMs (); });
	}
	else
	{
		Windows::setHeartbeat (nullptr);
		gMainSeenMs = 0;
	}
}
#else
static bool startHeartbeat ()
{
	std::lock_guard<std::mutex> l (gHeartbeatMutex);
	if (!gHeartbeatAllowed)
		return false;
	if (!gHeartbeat)
	{
		gMainSeenMs = monoMs ();
		gHeartbeat = dispatch_source_create (DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue ());
		dispatch_source_set_timer (gHeartbeat, dispatch_time (DISPATCH_TIME_NOW, 0), 250 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
		dispatch_source_set_event_handler_f (gHeartbeat, [] (void*) { gMainSeenMs = monoMs (); });
		dispatch_resume (gHeartbeat);
	}
	return true;
}

void heartbeat (bool on)
{
	std::lock_guard<std::mutex> l (gHeartbeatMutex);
	gHeartbeatAllowed = on;
	if (!on && gHeartbeat)
	{ // cancelled on the main queue's terms: a handler already running finishes, none starts after this
		dispatch_source_cancel (gHeartbeat);
		dispatch_release (gHeartbeat);
		gHeartbeat = nullptr;
		gMainSeenMs = 0;
	}
}

#endif
static int gOwnDepth = 0; // main thread only
void ownOperation (bool begin)
{
	if (begin)
	{
		if (gOwnDepth++ == 0)
			gOwnJobSinceMs = monoMs ();
	}
	else if (gOwnDepth > 0 && --gOwnDepth == 0)
		gOwnJobSinceMs = 0;
}

MainThreadState mainThreadState ()
{
	MainThreadState s;
	if (!startHeartbeat ())
		return s; // switched off: nothing to tell
	const int64_t now = monoMs (), seen = gMainSeenMs.load (), own = gOwnJobSinceMs.load ();
	s.silentMs = seen && now - seen > 500 ? now - seen : 0;
	s.ownOperationMs = own ? now - own : 0;
	return s;
}

std::string mainThreadRefusal ()
{
	auto s = mainThreadState ();
	if (s.silentMs < kMainStalledMs)
		return "";
	std::string secs = std::to_string (s.silentMs / 1000);
	if (s.ownOperationMs > 0)
		return "Cubase is still busy with an earlier operation of cubase-mcp (" + std::to_string (s.ownOperationMs / 1000) +
		       " s so far, an export runs as long as the audio): try again when it is done. Nothing was changed.";
	return "Cubase's main thread has not answered for " + secs + " s (busy or blocked, e.g. a plug-in still computing): "
	       "nothing was sent to it and nothing was changed. cubase_status shows when it answers again.";
}

#ifdef _WIN32
static void mainSync (const std::function<void ()>& fn)
{
	std::string error;
	if (!runGuarded (fn, error)) throw std::runtime_error (error);
}
#else
bool onMain (void (*fn) (void*), void* ctx)
{
	if (pthread_main_np ())
	{
		fn (ctx);
		return true;
	}
	if (!mainThreadRefusal ().empty ())
		return false;
	dispatch_sync_f (dispatch_get_main_queue (), ctx, fn);
	return true;
}

//------------------------------------------------------------------------
// Safe memory access
//------------------------------------------------------------------------
static bool safeRead (const void* addr, void* out, size_t n)
{
	vm_size_t got = 0;
	return vm_read_overwrite (mach_task_self (), (vm_address_t)addr, n, (vm_address_t)out, &got) == KERN_SUCCESS &&
	       got == n;
}

template <typename T>
static bool safeLoad (const void* addr, T& out)
{
	return safeRead (addr, &out, sizeof (T));
}

static std::string hex (uint64_t v)
{
	char b[24];
	snprintf (b, sizeof (b), "0x%llx", (unsigned long long)v);
	return b;
}

static json codeAddress (const void* p)
{
	json j;
	j["addr"] = hex ((uint64_t)p);
	Dl_info info {};
	if (p && dladdr (p, &info) && info.dli_fbase)
	{
		const char* base = strrchr (info.dli_fname, '/');
		j["image"] = base ? base + 1 : info.dli_fname;
		// static address as seen in a disassembler (images are linked at 0x100000000 or 0)
		uint64_t rva = (uint64_t)p - (uint64_t)info.dli_fbase;
		j["rva"] = hex (rva);
		if (info.dli_sname)
			j["symbol"] = info.dli_sname;
	}
	return j;
}

static std::string demangle (const char* n)
{
	int st = 0;
	char* d = abi::__cxa_demangle (n, nullptr, nullptr, &st);
	std::string r = (st == 0 && d) ? d : n;
	free (d);
	return r;
}

// Itanium C++ ABI type_info layouts (libc++abi does not expose them in cxxabi.h).
struct TI { void* vptr; const char* name; };
struct SITI { TI base; const TI* baseType; };
struct BaseInfo { const TI* type; long offsetFlags; };
struct VMITI { TI base; unsigned flags; unsigned baseCount; BaseInfo info[1]; };

static void* tiVtable (const char* sym)
{
	void* v = dlsym (RTLD_DEFAULT, sym);
	return v ? (char*)v + 2 * sizeof (void*) : nullptr;
}

static std::string tiName (const TI* ti)
{
	const char* n = nullptr;
	if (!safeLoad (&ti->name, n) || !n)
		return "?";
	Dl_info info {};
	if (!dladdr (n, &info)) // a real type_info names a string in a loaded image
		return "?";
	char buf[512] = {0};
	for (size_t i = 0; i + 1 < sizeof (buf); ++i) // byte by byte: never past the end of a mapping
		if (!safeRead (n + i, buf + i, 1) || !buf[i])
			break;
	return demangle (buf);
}

// Collect bases (non-virtual) with their offsets inside the most-derived object.
static void collectBases (const TI* ti, long offset, json& out, int depth)
{
	static void* siV = tiVtable ("_ZTVN10__cxxabiv120__si_class_type_infoE");
	static void* vmiV = tiVtable ("_ZTVN10__cxxabiv121__vmi_class_type_infoE");
	void* v = nullptr;
	if (!ti || depth > 12 || !safeLoad (&ti->vptr, v))
		return;
	if (v == siV)
	{
		const TI* b = nullptr;
		if (!safeLoad (&((const SITI*)ti)->baseType, b) || !b)
			return;
		out.push_back ({{"name", tiName (b)}, {"offset", offset}});
		collectBases (b, offset, out, depth + 1);
	}
	else if (v == vmiV)
	{
		unsigned count = 0;
		if (!safeLoad (&((const VMITI*)ti)->baseCount, count) || count > 64)
			return;
		for (unsigned i = 0; i < count; ++i)
		{
			BaseInfo bi {};
			if (!safeLoad (&((const VMITI*)ti)->info[i], bi) || !bi.type)
				break;
			bool isVirtual = bi.offsetFlags & 1;
			long off = bi.offsetFlags >> 8;
			if (isVirtual)
			{
				out.push_back ({{"name", tiName (bi.type)}, {"offset", -1}, {"virtual", true}});
				continue;
			}
			out.push_back ({{"name", tiName (bi.type)}, {"offset", offset + off}});
			collectBases (bi.type, offset + off, out, depth + 1);
		}
	}
}

static json describePtr (FUnknown* obj)
{
	json j;
	j["ptr"] = hex ((uint64_t)obj);
	void** vptr = nullptr;
	if (!safeLoad (obj, vptr) || !vptr)
	{
		j["error"] = "unreadable object";
		return j;
	}
	j["vtable"] = codeAddress (vptr);
	intptr_t offsetToTop = 0;
	const TI* ti = nullptr;
	if (!safeLoad (vptr - 2, offsetToTop) || !safeLoad (vptr - 1, ti))
		return j;
	j["offset_to_top"] = (long)offsetToTop;
	Dl_info info {};
	if (!ti || !dladdr (ti, &info))
	{
		j["rtti"] = false;
		return j;
	}
	j["class"] = tiName (ti);
	json bases = json::array ();
	collectBases (ti, 0, bases, 0);
	long sub = -offsetToTop;
	json here = json::array ();
	for (auto& b : bases)
		if (b["offset"].get<long> () == sub)
			here.push_back (b["name"]);
	j["subobject_offset"] = sub;
	j["interfaces_at_this_offset"] = here;
	j["bases"] = bases;
	return j;
}

//------------------------------------------------------------------------
// Signal guard for calls into host code
//------------------------------------------------------------------------
// Guarded calls run on the main thread only. A signal handler belongs to the whole process, so a fault on any other
// thread (audio engine, another plug-in) while a guard is open goes to whatever handled it before, never to the jump.
static sigjmp_buf gJmp;
static volatile sig_atomic_t gGuardActive = 0;
static int gGuardDepth = 0; // nested guards (main thread only)
static struct sigaction gOldSegv {}, gOldBus {};
static void* gFaultAddr = nullptr; // the last recovered fault: the address read and the instruction (for the log)
static void* gFaultPc = nullptr;
static void guardHandler (int sig, siginfo_t* info, void* uc)
{
	if (gGuardActive && pthread_main_np ())
	{
		gFaultAddr = info ? info->si_addr : nullptr;
		gFaultPc = uc ? (void*)((ucontext_t*)uc)->uc_mcontext->__ss.__pc : nullptr;
		siglongjmp (gJmp, sig);
	}
	const struct sigaction& old = sig == SIGBUS ? gOldBus : gOldSegv;
	if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction)
	{
		old.sa_sigaction (sig, info, uc);
		return;
	}
	if (!(old.sa_flags & SA_SIGINFO) && old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN && old.sa_handler)
	{
		old.sa_handler (sig);
		return;
	}
	// nobody handled it before: the default action, at the faulting instruction (returning re-runs it)
	signal (sig, SIG_DFL);
}

/** Installs the handler (outermost guard only) and keeps the enclosing guard's jump target, restored at the end. */
struct GuardScope
{
	sigjmp_buf saved;
	sig_atomic_t savedActive;
	GuardScope ()
	{
		memcpy (saved, gJmp, sizeof (sigjmp_buf));
		savedActive = gGuardActive;
		gGuardActive = 0;
		if (gGuardDepth++ == 0)
		{
			struct sigaction sa {};
			sa.sa_sigaction = guardHandler;
			sa.sa_flags = SA_SIGINFO;
			sigemptyset (&sa.sa_mask);
			sigaction (SIGSEGV, &sa, &gOldSegv);
			sigaction (SIGBUS, &sa, &gOldBus);
		}
	}
	~GuardScope ()
	{
		gGuardActive = 0;
		if (--gGuardDepth == 0)
		{
			sigaction (SIGSEGV, &gOldSegv, nullptr);
			sigaction (SIGBUS, &gOldBus, nullptr);
		}
		memcpy (gJmp, saved, sizeof (sigjmp_buf));
		gGuardActive = savedActive;
	}
};

//------------------------------------------------------------------------
// Public API (each wraps its work in onMain)
//------------------------------------------------------------------------
struct Job
{
	std::function<void ()> fn;
};
static void runJob (void* p)
{
	ownOperation (true);
	static_cast<Job*> (p)->fn ();
	ownOperation (false);
}
/** on the main thread, unguarded: only for the guard itself. "" or why it did not run (a stalled main thread). */
static std::string mainSyncRaw (std::function<void ()> fn)
{
	Job j {std::move (fn)};
	if (!onMain (runJob, &j))
	{
		std::string why = mainThreadRefusal ();
		return why.empty () ? "Cubase's main thread did not answer: nothing was changed" : why;
	}
	return "";
}
static void mainSync (const std::function<void ()>& fn);

static bool parseTUID (const std::string& s, TUID out)
{
	std::string h;
	for (char c : s)
		if (isxdigit ((unsigned char)c))
			h += c;
	if (h.size () != 32)
		return false;
	for (int i = 0; i < 16; ++i)
		out[i] = (char)strtoul (h.substr (i * 2, 2).c_str (), nullptr, 16);
	return true;
}

json describe (const std::string& handle)
{
	json r;
	mainSync ([&] {
		auto obj = lookup (handle);
		r = obj ? describePtr (obj) : json {{"error", "unknown handle"}};
	});
	r["handle"] = handle;
	return r;
}

json queryInterfaces (const std::string& handle, const json& iids)
{
	json r = json::array ();
	mainSync ([&] {
		auto obj = lookup (handle);
		if (!obj)
		{
			r = json {{"error", "unknown handle"}};
			return;
		}
		for (auto& v : iids)
		{
			TUID t;
			std::string s = v.is_string () ? v.get<std::string> () : "";
			if (!parseTUID (s, t))
				continue;
			void* out = nullptr;
			tresult res = obj->queryInterface (t, &out);
			if (res == kResultOk && out)
			{
				auto u = static_cast<FUnknown*> (out);
				std::string h = store (u, Ref::Adopt); // keeps the reference from queryInterface
				json d = describePtr (u);
				r.push_back ({{"iid", s},
				              {"handle", h},
				              {"class", d.value ("class", "")},
				              {"interfaces_at_this_offset", d.value ("interfaces_at_this_offset", json::array ())},
				              {"subobject_offset", d.value ("subobject_offset", 0)}});
			}
		}
	});
	return r;
}

json vtable (const std::string& handle, int first, int count)
{
	json r;
	mainSync ([&] {
		auto obj = lookup (handle);
		void** vptr = nullptr;
		if (!obj || !safeLoad (obj, vptr) || !vptr)
		{
			r = json {{"error", "unknown handle or unreadable"}};
			return;
		}
		json slots = json::array ();
		for (int i = first; i < first + count && i < 512; ++i)
		{
			void* fn = nullptr;
			if (!safeLoad (vptr + i, fn))
				break;
			json a = codeAddress (fn);
			a["slot"] = i;
			slots.push_back (a);
		}
		r = {{"vtable", codeAddress (vptr)}, {"slots", slots}};
	});
	return r;
}

json adopt (const std::string& address)
{
	json r;
	mainSync ([&] {
		auto p = (FUnknown*)strtoull (address.c_str (), nullptr, 0);
		void** vptr = nullptr;
		Dl_info info {};
		if (!p || !safeLoad (p, vptr) || !vptr || !dladdr (vptr, &info))
		{
			r = json {{"error", "no object with a vtable at this address"}};
			return;
		}
		std::string h = store (p, Ref::Borrow);
		r = describePtr (p);
		r["handle"] = h;
	});
	return r;
}

json readMemory (const std::string& address, int size)
{
	size = std::max (1, std::min (size, 4096));
	std::vector<unsigned char> buf (size);
	auto p = (const void*)strtoull (address.c_str (), nullptr, 0);
	if (!safeRead (p, buf.data (), buf.size ()))
		return {{"error", "unreadable"}};
	std::string h;
	char b[4];
	for (auto c : buf)
	{
		snprintf (b, sizeof (b), "%02x", c);
		h += b;
	}
	json q = json::array ();
	for (int i = 0; i + 8 <= size; i += 8)
	{
		uint64_t v;
		memcpy (&v, buf.data () + i, 8);
		q.push_back (hex (v));
	}
	return {{"hex", h}, {"qwords", q}};
}

/* args: list of
     integer (number)          -> passed as is
     "handle:#N" / "#N"        -> object pointer
     "str:text"                -> const char* to UTF-8 text
     "str16:text"              -> const char16_t* (UTF-16) text
     "buf:N"                   -> pointer to N zeroed bytes (dumped after the call)
     "f:1.5"                   -> double (passed in a floating-point register)
     "f32:1.5"                 -> float (same register, single precision)
   ret: "u64" (default), "i32", "double", "float", "obj" (x0 is an FUnknown*, stored as handle), "void" */
json call (const std::string& handle, int slot, const json& args, const std::string& ret, const std::string& function, bool force)
{
	json r;
	mainSync ([&] {
		FUnknown* obj = (handle.empty () || handle == "none") ? nullptr : lookup (handle);
		void** vptr = nullptr;
		void* fn = nullptr;
		if (!function.empty ())
		{
			// static (unslid) address inside the host executable, e.g. "0x102c1a840"
			fn = (void*)(strtoull (function.c_str (), nullptr, 0) + (uint64_t)_dyld_get_image_vmaddr_slide (0));
			if (!handle.empty () && handle != "none" && !obj)
			{
				r = json {{"error", "unknown handle"}};
				return;
			}
		}
		else if (!obj || !safeLoad (obj, vptr) || !vptr || !safeLoad (vptr + slot, fn) || !fn)
		{
			r = json {{"error", "unknown handle / unreadable vtable slot"}};
			return;
		}
		if (function.empty () && !force)
		{
			// Primary vtables of Steinberg objects: 2 = release, 4/5 = destructors -> never call by accident.
			int64_t offsetToTop = 1;
			safeLoad (vptr - 2, offsetToTop);
			if (offsetToTop == 0 && (slot == 2 || slot == 4 || slot == 5))
			{
				r = json {{"error", "refused: slot 2/4/5 of a primary vtable is release/destructor (pass force:true)"}};
				return;
			}
			if (slot == 2)
			{
				r = json {{"error", "refused: slot 2 is release (pass force:true)"}};
				return;
			}
		}
		Dl_info info {};
		if (!dladdr (fn, &info))
		{
			r = json {{"error", "vtable slot does not point into a loaded image"}};
			return;
		}
		uint64_t x[7] = {0};
		double d[4] = {0};
		int nx = 0, nd = 0;
		// deques: push_back never moves existing elements, so c_str()/data() pointers stay valid
		std::deque<std::vector<unsigned char>> bufs;
		std::deque<std::string> strs;
		std::deque<std::u16string> strs16;
		std::vector<int> bufIndex;
		for (auto& a : args)
		{
			if (nx >= 7)
				break;
			if (a.is_number_float () && nd < 4)
			{
				d[nd++] = a.get<double> ();
				continue;
			}
			if (a.is_number ())
			{
				x[nx++] = a.is_number_unsigned () ? a.get<uint64_t> () : (uint64_t)a.get<int64_t> ();
				continue;
			}
			if (a.is_boolean ())
			{
				x[nx++] = a.get<bool> () ? 1 : 0;
				continue;
			}
			std::string s = a.is_string () ? a.get<std::string> () : "";
			if (s.rfind ("f:", 0) == 0 && nd < 4)
				d[nd++] = atof (s.c_str () + 2);
			else if (s.rfind ("f32:", 0) == 0 && nd < 4)
			{
				// a float argument: its bits in the low half of the d register (s<n>)
				float f = (float)atof (s.c_str () + 4);
				uint64_t bits = 0;
				memcpy (&bits, &f, sizeof (f));
				memcpy (&d[nd++], &bits, sizeof (bits));
			}
			else if (s.rfind ("str16:", 0) == 0)
			{
				std::u16string u;
				for (unsigned char c : s.substr (6))
					u += (char16_t)c; // ASCII only
				strs16.push_back (u);
				x[nx++] = (uint64_t)strs16.back ().c_str ();
			}
			else if (s.rfind ("str:", 0) == 0)
			{
				strs.push_back (s.substr (4));
				x[nx++] = (uint64_t)strs.back ().c_str ();
			}
			else if (s.rfind ("uid:", 0) == 0 || s.rfind ("hex:", 0) == 0)
			{
				std::vector<unsigned char> bytes;
				if (s[0] == 'u')
				{
					TUID t;
					if (!parseTUID (s.substr (4), t))
					{
						r = json {{"error", "bad uid: " + s}};
						return;
					}
					bytes.assign ((unsigned char*)t, (unsigned char*)t + 16);
				}
				else
				{
					std::string h = s.substr (4);
					for (size_t i = 0; i + 1 < h.size (); i += 2)
						bytes.push_back ((unsigned char)strtoul (h.substr (i, 2).c_str (), nullptr, 16));
				}
				bytes.resize (std::max<size_t> (bytes.size (), 8), 0);
				bufs.emplace_back (std::move (bytes));
				bufIndex.push_back (nx);
				x[nx++] = (uint64_t)bufs.back ().data ();
			}
			else if (s.rfind ("buf:", 0) == 0)
			{
				int n = std::max (8, std::min (atoi (s.c_str () + 4), 65536));
				bufs.emplace_back (n, 0);
				bufIndex.push_back (nx);
				x[nx++] = (uint64_t)bufs.back ().data ();
			}
			else
			{
				std::string h = s.rfind ("handle:", 0) == 0 ? s.substr (7) : s;
				auto o = lookup (h);
				x[nx++] = (uint64_t)o;
			}
		}
		// vectors of buffers may reallocate: fix pointers after all pushes
		for (size_t i = 0; i < bufs.size (); ++i)
			x[bufIndex[i]] = (uint64_t)bufs[i].data ();

		using FnU = uint64_t (*) (void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double,
		                          double, double, double);
		using FnD = double (*) (void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double,
		                        double, double, double);

		uint64_t rx = 0;
		double rd = 0;
		std::optional<GuardScope> guard (std::in_place);
		int sig = sigsetjmp (gJmp, 1);
		if (sig == 0)
		{
			gGuardActive = 1;
			if (ret == "double" || ret == "float")
				rd = ((FnD)fn) (obj, x[0], x[1], x[2], x[3], x[4], x[5], x[6], d[0], d[1], d[2], d[3]);
			else
				rx = ((FnU)fn) (obj, x[0], x[1], x[2], x[3], x[4], x[5], x[6], d[0], d[1], d[2], d[3]);
		}
		guard.reset ();
		r["function"] = codeAddress (fn);
		if (sig != 0)
		{
			r["error"] = std::string ("crashed with signal ") + std::to_string (sig) + " (recovered)";
			log ("introspect call %s[%d] crashed with signal %d", handle.c_str (), slot, sig);
			return;
		}
		if (ret == "double")
			r["result"] = rd;
		else if (ret == "float")
		{
			float f;
			memcpy (&f, &rd, sizeof (f)); // s0 is the low half of d0
			r["result"] = f;
		}
		else if (ret == "i32")
			r["result"] = (int32_t)rx;
		else if (ret == "obj")
		{
			r["result"] = hex (rx);
			if (rx)
			{
				auto o = (FUnknown*)rx;
				void** v = nullptr;
				Dl_info i2 {};
				if (safeLoad (o, v) && v && dladdr (v, &i2))
				{
					r["handle"] = store (o, Ref::Borrow);
					r["object"] = describePtr (o);
				}
			}
		}
		else if (ret != "void")
		{
			r["result"] = hex (rx);
			r["result_i32"] = (int32_t)rx;
		}
		json outBufs = json::array ();
		for (auto& b : bufs)
		{
			json q = json::array ();
			for (size_t i = 0; i + 8 <= b.size () && i < 512; i += 8)
			{
				uint64_t v;
				memcpy (&v, b.data () + i, 8);
				q.push_back (hex (v));
			}
			// also as UTF-16 text (String128 etc.)
			std::string t16;
			for (size_t i = 0; i + 1 < b.size () && i < 1024; i += 2)
			{
				char16_t c = b[i] | (b[i + 1] << 8);
				if (!c)
					break;
				t16 += c < 128 ? (char)c : '?';
			}
			outBufs.push_back ({{"qwords", q}, {"utf16", t16}});
		}
		if (!outBufs.empty ())
			r["buffers"] = outBufs;
	});
	return r;
}

//------------------------------------------------------------------------
// Helpers for other modules
//------------------------------------------------------------------------
bool readSafe (const void* addr, void* out, size_t n) { return safeRead (addr, out, n); }

std::string className (const void* iface)
{
	void** vptr = nullptr;
	Dl_info info {};
	if (!iface || !safeLoad (iface, vptr) || !vptr || !dladdr (vptr, &info)) // a vtable lives in a loaded image
		return {};
	const TI* ti = nullptr;
	if (!safeLoad (vptr - 1, ti) || !ti || !dladdr (ti, &info))
		return {};
	return tiName (ti);
}

void* subobject (const void* iface, const std::string& baseName)
{
	void** vptr = nullptr;
	if (!iface || !safeLoad (iface, vptr) || !vptr)
		return nullptr;
	intptr_t offsetToTop = 0;
	const TI* ti = nullptr;
	Dl_info info {};
	if (!safeLoad (vptr - 2, offsetToTop) || !safeLoad (vptr - 1, ti) || !ti || !dladdr (ti, &info))
		return nullptr;
	char* top = (char*)iface + offsetToTop;
	if (tiName (ti) == baseName)
		return top;
	json bases = json::array ();
	collectBases (ti, 0, bases, 0);
	for (auto& b : bases)
		if (b["name"] == baseName && b["offset"].get<long> () >= 0)
			return top + b["offset"].get<long> ();
	return nullptr;
}

bool runGuarded (const std::function<void ()>& fn, std::string& error)
{
	bool ok = true;
	std::string refused = mainSyncRaw ([&] {
		std::optional<GuardScope> guard (std::in_place);
		int sig = sigsetjmp (gJmp, 1);
		if (sig == 0)
		{
			gGuardActive = 1;
			try
			{
				fn ();
			}
			catch (const std::exception& e)
			{
				ok = false;
				error = e.what ();
			}
			catch (...)
			{ // nothing may unwind through dispatch_sync into Cubase
				ok = false;
				error = "unknown exception";
			}
		}
		guard.reset ();
		if (sig != 0)
		{
			ok = false;
			error = "Cubase raised signal " + std::to_string (sig) + " inside the operation (recovered)";
			Dl_info di {};
			const bool known = gFaultPc && dladdr (gFaultPc, &di) && di.dli_fname;
			const char* img = known ? strrchr (di.dli_fname, '/') : nullptr;
			log ("project api: signal %d recovered (address %p, at %s+0x%llx)", sig, gFaultAddr,
			     known ? (img ? img + 1 : di.dli_fname) : "?", known ? (unsigned long long)((char*)gFaultPc - (char*)di.dli_fbase) : 0ULL);
		}
	});
	if (!refused.empty ())
	{
		error = refused;
		return false;
	}
	return ok;
}

/** every debug probe runs guarded: a fault or an exception becomes an error of the call, not the end of Cubase */
static void mainSync (const std::function<void ()>& fn)
{
	std::string error;
	if (!runGuarded (fn, error))
		throw std::runtime_error (error);
}

//------------------------------------------------------------------------
// Convenience for reverse engineering: host classes, the active project, child objects
//------------------------------------------------------------------------
static const TUID kHostClassesIID2 = INLINE_UID (0xEEC89683, 0x80DB4336, 0x9177273E, 0x138A763B);
static const TUID kProjectObject2IID = INLINE_UID (0x744BD8D2, 0x50424DB1, 0xB182EE91, 0x03928774);

struct IHostClassesRaw2 : FUnknown
{
	virtual tresult PLUGIN_API createInstance (const TUID cid, FUnknown** obj) = 0;
};

json create (const std::string& cid)
{
	json r;
	mainSync ([&] {
		TUID t;
		if (!parseTUID (cid, t))
		{
			r = json {{"error", "bad cid"}};
			return;
		}
		auto ctx = lookup ("context");
		IHostClassesRaw2* hc = nullptr;
		if (!ctx || ctx->queryInterface (kHostClassesIID2, (void**)&hc) != kResultOk || !hc)
		{
			r = json {{"error", "IHostClasses not available"}};
			return;
		}
		FUnknown* o = nullptr;
		tresult cr = hc->createInstance (t, &o);
		hc->release ();
		if (cr != kResultOk || !o)
		{
			r = json {{"error", "createInstance failed"}, {"result", cr}};
			return;
		}
		r = describePtr (o);
		r["handle"] = store (o, Ref::Adopt); // keeps the reference createInstance returned
	});
	return r;
}

json project ()
{
	auto info = create ("3D7C2813-8ABF-4AAE-A23A-11BF37214C36"); // MProject -> IProjectInformation
	if (info.contains ("error"))
		return info;
	json r;
	mainSync ([&] {
		auto i = lookup (info["handle"]);
		void** vt = nullptr;
		if (!i || !safeLoad (i, vt) || !vt)
		{
			r = json {{"error", "IProjectInformation not available"}};
			return;
		}
		// slot 5 of the SDK-declared IProjectInformation interface (a public interface layout, not an internal vtable)
		auto active = ((FUnknown * (*)(void*)) vt[5]) (i);
		if (!active)
		{
			r = json {{"error", "no active project"}};
			return;
		}
		FUnknown* po = nullptr;
		if (active->queryInterface (kProjectObject2IID, (void**)&po) == kResultOk && po)
			po->release (); // owned by the project
		r = {{"info", info["handle"]}, {"project", store (active, Ref::Borrow)}, {"project_object", po ? json (store (po, Ref::Borrow)) : json (nullptr)}};
	});
	return r;
}

json children (const std::string& handle, int limit)
{
	json r = json::array ();
	mainSync ([&] {
		auto obj = lookup (handle);
		FUnknown* po = nullptr;
		if (!obj || obj->queryInterface (kProjectObject2IID, (void**)&po) != kResultOk || !po)
		{
			r = json {{"error", "not an IProjectObject"}};
			return;
		}
		po->release ();
		void** vt = nullptr;
		if (!safeLoad (po, vt) || !vt)
			return;
		// slots of the declared IProjectObject / IProjectIterator interfaces
		auto it = ((FUnknown * (*)(void*)) vt[28]) (po); // getChildren -> IProjectIterator
		if (!it)
			return;
		void** ivt = *(void***)it;
		((void (*) (void*)) ivt[5]) (it); // first
		for (int n = 0; n < limit; ++n)
		{
			auto c = ((FUnknown * (*)(void*)) ivt[3]) (it); // next
			if (!c)
				break;
			json d = describePtr (c);
			d["handle"] = store (c, Ref::Borrow);
			r.push_back (d);
		}
		it->release ();
	});
	return r;
}

//------------------------------------------------------------------------
// Change notifications (RE probe): an IDependent registered through the host's IUpdateHandler
//------------------------------------------------------------------------
static const TUID kUpdateHandlerIID = INLINE_UID (0xF5246D56, 0x86544D60, 0xB026AFB5, 0x7B697B37);
static const TUID kDependentIID = INLINE_UID (0xF52B7AAE, 0xDE72416D, 0x8AF18ACE, 0x9DD7BD5E);

struct IUpdateHandlerRaw : FUnknown
{
	virtual tresult PLUGIN_API addDependent (FUnknown* object, FUnknown* dependent) = 0;
	virtual tresult PLUGIN_API removeDependent (FUnknown* object, FUnknown* dependent) = 0;
};

static std::mutex gEventsMutex;
static std::deque<json> gEvents;
static uint64_t gEventSeq = 0;
static std::map<FUnknown*, std::string> gWatched;
static std::chrono::steady_clock::time_point gEventsStart = std::chrono::steady_clock::now ();

/** update (changedUnknown, message): vtable slot 3 after FUnknown; static, never released */
struct Probe : FUnknown
{
	virtual void PLUGIN_API update (FUnknown* changed, int32 message)
	{
		std::string cls = changed ? className (changed) : "";
		double t = std::chrono::duration<double> (std::chrono::steady_clock::now () - gEventsStart).count ();
		std::lock_guard<std::mutex> l (gEventsMutex);
		std::string handle;
		auto it = gWatched.find (changed);
		if (it != gWatched.end ())
			handle = it->second;
		gEvents.push_back ({{"seq", ++gEventSeq}, {"t", t}, {"object", hex ((uint64_t)changed)}, {"handle", handle},
		                    {"class", cls}, {"message", message}, {"main_thread", pthread_main_np () != 0}});
		if (gEvents.size () > 2000)
			gEvents.pop_front ();
	}
	tresult PLUGIN_API queryInterface (const TUID iid, void** obj) override
	{
		if (FUnknownPrivate::iidEqual (iid, kDependentIID) || FUnknownPrivate::iidEqual (iid, FUnknown::iid))
		{
			*obj = this;
			return kResultOk;
		}
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef () override { return 1; }
	uint32 PLUGIN_API release () override { return 1; }
};
static Probe gProbe;

json watch (const std::string& handle, bool on)
{
	json r;
	mainSync ([&] {
		FUnknown* o = lookup (handle);
		if (!o)
		{
			r = {{"error", "unknown handle"}};
			return;
		}
		auto ctx = lookup ("context");
		IHostClassesRaw2* hc = nullptr;
		if (!ctx || ctx->queryInterface (kHostClassesIID2, (void**)&hc) != kResultOk || !hc)
		{
			r = {{"error", "IHostClasses not available"}};
			return;
		}
		FUnknown* uh = nullptr;
		tresult cr = hc->createInstance (kUpdateHandlerIID, &uh);
		hc->release ();
		IUpdateHandlerRaw* u = nullptr;
		if (cr != kResultOk || !uh || uh->queryInterface (kUpdateHandlerIID, (void**)&u) != kResultOk || !u)
		{
			if (uh)
				uh->release ();
			r = {{"error", "IUpdateHandler not available"}};
			return;
		}
		uh->release ();
		// FObject dependencies are keyed by the object's FUnknown identity
		FUnknown* id = nullptr;
		o->queryInterface (FUnknown::iid, (void**)&id);
		if (id)
			id->release ();
		FUnknown* key = id ? id : o;
		tresult res = on ? u->addDependent (key, &gProbe) : u->removeDependent (key, &gProbe);
		u->release ();
		{ // a watched object is held, so the dependent can always be removed from a valid object (forgetWatches).
		  // addRef and release run outside the lock: a fault in them must not leave it taken (siglongjmp)
			bool add = false, drop = false;
			{
				std::lock_guard<std::mutex> l (gEventsMutex);
				bool had = gWatched.count (key) != 0;
				if (on && res == kResultOk && !had)
					gWatched[key] = handle, add = true;
				else if (!on && had)
					gWatched.erase (key), drop = true;
			}
			if (add)
				key->addRef ();
			if (drop)
				key->release ();
		}
		size_t watching;
		{
			std::lock_guard<std::mutex> l (gEventsMutex);
			watching = gWatched.size ();
		}
		r = {{"result", res}, {"object", hex ((uint64_t)key)}, {"class", className (key)}, {"watching", watching}};
	});
	return r;
}

void forgetWatches ()
{
	std::map<FUnknown*, std::string> watched;
	{
		std::lock_guard<std::mutex> l (gEventsMutex);
		watched.swap (gWatched);
	}
	if (watched.empty ())
		return;
	std::string error;
	runGuarded (
	    [&] {
		    auto ctx = lookup ("context");
		    IHostClassesRaw2* hc = nullptr;
		    IUpdateHandlerRaw* u = nullptr;
		    FUnknown* uh = nullptr;
		    if (ctx && ctx->queryInterface (kHostClassesIID2, (void**)&hc) == kResultOk && hc)
		    {
			    if (hc->createInstance (kUpdateHandlerIID, &uh) == kResultOk && uh)
				    uh->queryInterface (kUpdateHandlerIID, (void**)&u);
			    hc->release ();
		    }
		    for (auto& [key, handle] : watched)
		    {
			    if (u)
				    u->removeDependent (key, &gProbe);
			    key->release ();
		    }
		    if (u)
			    u->release ();
		    if (uh)
			    uh->release ();
	    },
	    error);
}

json events (int limit)
{
	std::lock_guard<std::mutex> l (gEventsMutex);
	json out = json::array ();
	while (!gEvents.empty () && (int)out.size () < limit)
	{
		out.push_back (gEvents.front ());
		gEvents.pop_front ();
	}
	return {{"events", out}, {"left", gEvents.size ()}};
}

json writeMemory (const std::string& address, const std::string& hexBytes)
{
	std::vector<unsigned char> b;
	for (size_t i = 0; i + 1 < hexBytes.size (); i += 2)
		b.push_back ((unsigned char)strtoul (hexBytes.substr (i, 2).c_str (), nullptr, 16));
	auto p = (unsigned char*)strtoull (address.c_str (), nullptr, 0);
	std::vector<unsigned char> old (b.size ());
	if (b.empty () || !safeRead (p, old.data (), old.size ()))
		return {{"error", "unreadable address"}};
	json r;
	mainSync ([&] { memcpy (p, b.data (), b.size ()); });
	return {{"written", b.size ()}};
}
#endif

//------------------------------------------------------------------------
// Cubase commands (Key Commands) via the application's GCommandManager singleton
//------------------------------------------------------------------------
static const TUID kHostClassesIID = INLINE_UID (0xEEC89683, 0x80DB4336, 0x9177273E, 0x138A763B);
static const TUID kCommandManagerCID = INLINE_UID (0x762F3F61, 0x11D14115, 0x92F97AC6, 0xF239460F);

struct IHostClassesRaw : FUnknown
{
	virtual tresult PLUGIN_API createInstance (const TUID cid, FUnknown** obj) = 0;
};

json command (const std::string& category, const std::string& name, bool checkOnly, const std::function<std::string ()>& precondition)
{
	json r;
	mainSync ([&] {
		if (precondition)
			if (std::string why = precondition (); !why.empty ())
			{
				r = json {{"error", why}, {"not_run", true}};
				return;
			}
		auto ctx = lookup ("context");
		if (!ctx)
		{
			r = json {{"error", "no host context (extension not initialized)"}};
			return;
		}
		IHostClassesRaw* hc = nullptr;
		if (ctx->queryInterface (kHostClassesIID, (void**)&hc) != kResultOk || !hc)
		{
			r = json {{"error", "IHostClasses not available"}};
			return;
		}
		FUnknown* am = nullptr; // IActionManager2 sub-object of GCommandManager
		tresult cr = hc->createInstance (kCommandManagerCID, &am);
		hc->release ();
		if (cr != kResultOk || !am)
		{
			r = json {{"error", "command manager not available"}};
			return;
		}
		using Fn = int32_t (*) (void*, const char*, const char*);
		void** vt = *(void***)am;
		int32_t res = 0;
		try
		{
			// located by code like every Cubase internal (cubase_abi.h, ActionSlot)
			auto fn = (Fn)vt[Abi::slotOf (am, checkOnly ? CubaseAbi::ActionSlot::IsDisabled : CubaseAbi::ActionSlot::Dispatch)];
			res = fn (am, category.c_str (), name.c_str ());
		}
		catch (const std::exception& e)
		{
			am->release ();
			r = json {{"error", e.what ()}};
			return;
		}
		am->release ();
		if (checkOnly)
			r = json {{"category", category}, {"name", name}, {"enabled", res == 0}};
		else
			r = json {{"category", category}, {"name", name}, {"executed", res == 0}, {"code", res}};
	});
	return r;
}

json listCommands (const std::string& filter, int limit)
{
#ifdef _WIN32
	// the preferences of the running Cubase ("Cubase 16_64", "Cubase 17_64" ...), not a fixed version
	std::string major = Compat::build ().version.substr (0, Compat::build ().version.find ('.'));
	std::string path = envUtf8 ("APPDATA") + "/Steinberg/Cubase " + (major.empty () ? "16" : major) + "_64/Key Commands.xml";
#else
	const char* home = getenv ("HOME");
	// preferences folder of the running Cubase ("Cubase 16", "Cubase 17" ...), not a fixed version
	std::string major = Compat::build ().version.substr (0, Compat::build ().version.find ('.'));
	std::string path = std::string (home ? home : "") + "/Library/Preferences/Cubase " + (major.empty () ? "16" : major) +
	                   "/Key Commands.xml";
#endif
	std::ifstream f (std::filesystem::u8path (path));
	if (!f)
		return {{"error", "cannot read " + path}};
	std::stringstream ss;
	ss << f.rdbuf ();
	std::string x = ss.str ();
	auto lower = [] (std::string s) {
		for (auto& c : s)
			c = (char)tolower ((unsigned char)c);
		return s;
	};
	auto unesc = [] (std::string s) {
		const std::pair<const char*, const char*> m[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
		for (auto& [a, b] : m)
			for (size_t p; (p = s.find (a)) != std::string::npos;)
				s.replace (p, strlen (a), b);
		return s;
	};
	std::string flt = lower (filter);
	json out = json::array ();
	int total = 0;
	// structure: <list name="Categories"> <item> <string name="Name" value="CAT"/> <list name="Commands"> <item>
	//              <string name="Name" value="CMD"/> ... ; scanned with a stack of open <list> names
	std::vector<std::string> stack;
	std::string cat;
	for (size_t pos = x.find ('<'); pos != std::string::npos; pos = x.find ('<', pos + 1))
	{
		size_t end = x.find ('>', pos);
		if (end == std::string::npos)
			break;
		std::string tag = x.substr (pos, end - pos + 1);
		auto attr = [&] (const char* n) {
			std::string k = std::string (n) + "=\"";
			size_t p0 = tag.find (k);
			if (p0 == std::string::npos)
				return std::string ();
			p0 += k.size ();
			return unesc (tag.substr (p0, tag.find ('"', p0) - p0));
		};
		bool selfClosing = tag.size () > 2 && tag[tag.size () - 2] == '/';
		if (tag.rfind ("<list", 0) == 0 && !selfClosing)
			stack.push_back (attr ("name"));
		else if (tag.rfind ("</list", 0) == 0)
		{
			if (!stack.empty ())
				stack.pop_back ();
		}
		else if (tag.rfind ("<string", 0) == 0 && attr ("name") == "Name" && !stack.empty ())
		{
			if (stack.size () == 1 && stack[0] == "Categories")
				cat = attr ("value");
			else if (stack.size () == 2 && stack[0] == "Categories" && stack[1] == "Commands" && cat != "Preferences")
			{
				std::string val = attr ("value");
				if (!flt.empty () && lower (cat + " " + val).find (flt) == std::string::npos)
					continue;
				++total;
				if ((int)out.size () < limit)
					out.push_back ({{"category", cat}, {"name", val}});
			}
		}
	}
	return {{"total", total}, {"commands", out}};
}

} // namespace CubaseMcp::Introspect
