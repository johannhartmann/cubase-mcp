// SPDX-License-Identifier: Apache-2.0
#include "windows_ui.h"
#include "introspect.h"
#include "macui.h"
#include "window_choice.h"
#include <windows.h>
#include <commctrl.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <memory>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>

namespace CubaseMcp::Windows {
namespace {
constexpr UINT wake = WM_APP + 0x346;
std::mutex queueMutex;
std::deque<std::function<void ()>> jobs;
HWND window = nullptr;
std::atomic<DWORD> threadId {0};
void (*heartbeat) () = nullptr;

// One job at a time, as on the macOS main queue: a job that enters a message loop of Cubase's (an export, a dialog)
// sees the wakeups of later jobs, which wait until it is done instead of running inside it. UI thread only.
bool running = false;
int deferred = 0;

void runNext ()
{
	if (running)
	{
		++deferred;
		return;
	}
	std::function<void ()> job;
	{
		std::lock_guard<std::mutex> lock (queueMutex);
		if (jobs.empty ()) return;
		job = std::move (jobs.front ());
		jobs.pop_front ();
	}
	running = true;
	try { job (); } catch (...) {} // the jobs report their own errors; this one must not stop the queue
	running = false;
	for (; deferred > 0; --deferred)
	{
		std::lock_guard<std::mutex> lock (queueMutex);
		if (!window || !PostMessageW (window, wake, 0, 0)) break;
	}
}

bool queueEmpty ()
{
	std::lock_guard<std::mutex> lock (queueMutex);
	return jobs.empty ();
}

LRESULT CALLBACK dispatch (HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR)
{
	// A posted message is only a wakeup. Never accept addresses from the sender.
	if (m == wake) { runNext (); return 0; }
	if (m == WM_TIMER && heartbeat) { heartbeat (); return 0; }
	return DefSubclassProc (h, m, w, l);
}
}

bool onUIThread () { return GetCurrentThreadId () == threadId; }

void setHeartbeat (void (*tick) ())
{
	HWND old = nullptr;
	{
		std::lock_guard<std::mutex> lock (queueMutex);
		heartbeat = tick;
		if (tick)
		{
			threadId = GetCurrentThreadId ();
			window = CreateWindowExW (0, L"Static", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
			if (window && !SetWindowSubclass (window, dispatch, 1, 0))
			{
				DestroyWindow (window);
				window = nullptr;
			}
			if (window) SetTimer (window, 1, 250, nullptr);
			return;
		}
		old = window;
		window = nullptr;
	}
	if (old)
	{
		KillTimer (old, 1);
		RemoveWindowSubclass (old, dispatch, 1);
		DestroyWindow (old);
	}
	// the window is gone, so no wakeup is coming: what is still queued runs now (a caller is waiting for it)
	deferred = 0;
	while (!running && !queueEmpty ()) runNext ();
	threadId = 0;
}

bool post (std::function<void ()> fn)
{
	std::lock_guard<std::mutex> lock (queueMutex);
	if (!window) return false;
	jobs.push_back (std::move (fn));
	if (PostMessageW (window, wake, 0, 0)) return true;
	jobs.pop_back ();
	return false;
}

void pump ()
{
	MSG m;
	if (onUIThread () && window && PeekMessageW (&m, window, 0, 0, PM_REMOVE)) DispatchMessageW (&m);
	else Sleep (10);
}

bool sync (std::function<void ()> fn, int timeoutMs)
{
	if (onUIThread ()) { fn (); return true; }
	struct Task
	{
		std::mutex mutex;
		std::condition_variable cv;
		bool cancelled = false, done = false;
		std::exception_ptr error;
	};
	auto t = std::make_shared<Task> ();
	if (!post ([t, fn = std::move (fn)] {
		std::lock_guard<std::mutex> lock (t->mutex);
		if (t->cancelled) return;
		try { fn (); } catch (...) { t->error = std::current_exception (); }
		t->done = true;
		t->cv.notify_all ();
	})) return false;
	// Once started, wait for the UI thread to release all references to the caller's stack.
	std::unique_lock<std::mutex> lock (t->mutex);
	if (!t->cv.wait_for (lock, std::chrono::milliseconds (timeoutMs), [&] { return t->done; }))
	{
		t->cancelled = true;
		return false;
	}
	if (t->error) std::rethrow_exception (t->error);
	return true;
}
}

namespace {
/** a fault of the processor (a bad address, as a freed object or a wrong offset gives): handled; C++ exceptions and
 *  everything else go on to their own handlers */
int faultFilter (DWORD code)
{
	switch (code)
	{
		case EXCEPTION_ACCESS_VIOLATION:
		case EXCEPTION_IN_PAGE_ERROR:
		case EXCEPTION_ILLEGAL_INSTRUCTION:
		case EXCEPTION_PRIV_INSTRUCTION:
		case EXCEPTION_DATATYPE_MISALIGNMENT:
		case EXCEPTION_INT_DIVIDE_BY_ZERO:
			return EXCEPTION_EXECUTE_HANDLER;
		default:
			return EXCEPTION_CONTINUE_SEARCH;
	}
}

/** fn under a structured exception handler, as runGuarded's signal handler on macOS: no objects of its own to unwind */
int captureFault (EXCEPTION_POINTERS* info, DWORD* code, uintptr_t* address)
{
	*code = info->ExceptionRecord->ExceptionCode;
	*address = reinterpret_cast<uintptr_t> (info->ExceptionRecord->ExceptionAddress);
	return faultFilter (*code);
}
bool runFaultGuarded (const std::function<void ()>* fn, DWORD* code, uintptr_t* address)
{
	__try
	{
		(*fn) ();
		return true;
	}
	__except (captureFault (GetExceptionInformation (), code, address))
	{
		*code = GetExceptionCode ();
		return false;
	}
}
}

namespace CubaseMcp::Introspect {
bool onMain (void (*fn) (void*), void* ctx)
{
	return Windows::sync ([=] { fn (ctx); }, int (kMainStalledMs));
}
bool runGuarded (const std::function<void ()>& fn, std::string& error)
{
	try
	{
		DWORD fault = 0;
		uintptr_t address = 0;
		auto guarded = [&fn, &fault, &address] {
			if (!runFaultGuarded (&fn, &fault, &address) && !fault) fault = 1;
		};
		if (Windows::sync (guarded, int (kMainStalledMs)))
		{
			if (!fault) return true;
			char code[16];
			snprintf (code, sizeof code, "0x%08lX", (unsigned long)fault);
			error = std::string ("Cubase raised exception ") + code + " inside the operation (recovered)";
			HMODULE module = nullptr;
			if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			                       reinterpret_cast<LPCSTR> (address), &module))
			{
				char path[MAX_PATH] = {}, location[64];
				GetModuleFileNameA (module, path, MAX_PATH);
				const char* name = strrchr (path, '\\');
				snprintf (location, sizeof location, "+0x%llX",
				          static_cast<unsigned long long> (address - reinterpret_cast<uintptr_t> (module)));
				error += std::string (" in ") + (name ? name + 1 : path) + location;
			}
			return false;
		}
		error = "Cubase UI thread unavailable";
	}
	catch (const std::exception& e) { error = e.what (); }
	catch (...) { error = "Windows host exception during Cubase operation"; }
	return false;
}
}

namespace CubaseMcp::MacUI {
bool runOnMainAnyMode (const std::function<void ()>& fn, int timeoutMs) { return Windows::sync (fn, timeoutMs); }

static std::string text (HWND h, bool cls = false)
{
	wchar_t buf[2048] {};
	int n = cls ? GetClassNameW (h, buf, 2048) : GetWindowTextW (h, buf, 2048);
	if (!n) return {};
	std::string s (4 * n, 0);
	s.resize (WideCharToMultiByte (CP_UTF8, 0, buf, n, s.data (), (int)s.size (), nullptr, nullptr));
	return s;
}

std::vector<Window> windows ()
{
	std::vector<Window> result;
	EnumThreadWindows (GetCurrentThreadId (), [] (HWND h, LPARAM p) -> BOOL {
		RECT r {};
		if (!IsWindowVisible (h) || !GetWindowRect (h, &r)) return TRUE;
		auto& list = *reinterpret_cast<std::vector<Window>*> (p);
		list.push_back ({HandleToLong (h), text (h), text (h, true), GetActiveWindow () == h,
		                 GetWindow (h, GW_OWNER) == nullptr, true, double (r.right - r.left), double (r.bottom - r.top)});
		return TRUE;
	}, reinterpret_cast<LPARAM> (&result));
	return result;
}
long projectWindow (const std::string& name, std::string* why)
{
	std::vector<WindowChoice::Candidate> c;
	for (auto& w : windows ())
	{
		HWND h = (HWND)LongToHandle (w.number);
		bool document = w.main && IsWindowEnabled (h) && !(GetWindowLongPtrW (h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW);
		c.push_back ({w.number, w.title, document, w.visible});
	}
	return WindowChoice::projectWindow (c, name, why);
}
bool makeKey (long number)
{
	HWND h = (HWND)LongToHandle (number);
	if (!h || GetWindowThreadProcessId (h, nullptr) != GetCurrentThreadId () || !IsWindowVisible (h)) return false;
	SetActiveWindow (h);
	return GetActiveWindow () == h;
}
long keyWindowNumber () { return HandleToLong (GetActiveWindow ()); }
long focusWindowNumber () { return keyWindowNumber (); }
long focusFrontWindow () { return keyWindowNumber (); }
std::string keyWindowTitle () { return text (GetActiveWindow ()); }
std::string focusWindowTitle () { return keyWindowTitle (); }
std::vector<std::string> appMenuTitles () { return {}; }
std::vector<long> visibleWindows ()
{
	std::vector<long> numbers;
	for (auto& w : windows ()) numbers.push_back (w.number);
	return numbers;
}
bool pressSoleButtonOfNewWindow (const std::vector<long>& before)
{
	HWND dialog = nullptr;
	bool exportProgress = false;
	for (auto& w : windows ())
	{
		if (std::find (before.begin (), before.end (), w.number) != before.end ()) continue;
		if (dialog) return false;
		dialog = (HWND)LongToHandle (w.number);
		// Cubase draws its own Cancel control in the export progress window.
		// Never send a keystroke to the desktop or to the project window.
		exportProgress = w.title == "Audio-Export durchführen" || w.title == "Export Audio Mixdown";
		if (!exportProgress && w.cls != "#32770") return false;
	}
	if (!dialog || !IsWindowEnabled (dialog)) return false;
	if (exportProgress)
	{
		if (dialog != GetActiveWindow ()) return false;
		return PostMessageW (dialog, WM_KEYDOWN, VK_ESCAPE, 0x00010001) &&
		       PostMessageW (dialog, WM_KEYUP, VK_ESCAPE, 0xc0010001);
	}
	HWND button = GetDlgItem (dialog, IDCANCEL);
	if (!button || text (button, true) != "Button" || !IsWindowEnabled (button)) return false;
	SendMessageW (button, BM_CLICK, 0, 0);
	return true;
}
}
