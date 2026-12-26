// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "macui.h"
#include "window_choice.h"
#include "host_bridge.h"
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <memory>
#include <thread>

namespace CubaseMcp::MacUI {

//------------------------------------------------------------------------
bool runOnMainAnyMode (const std::function<void ()>& fn, int timeoutMs)
{
	struct Job
	{
		std::function<void ()> fn;
		std::atomic<int> state {0}; // 0 waiting, 1 running/ran, 2 given up
		std::atomic<bool> done {false};
	};
	// shared between this thread and the timer; the timer's copy is released when the timer is
	auto job = new std::shared_ptr<Job> (std::make_shared<Job> ());
	(*job)->fn = fn;
	auto fire = [] (CFRunLoopTimerRef, void* info) {
		auto& j = *static_cast<std::shared_ptr<Job>*> (info);
		int expected = 0;
		if (j->state.compare_exchange_strong (expected, 1))
		{
			try
			{ // an exception must not unwind through CoreFoundation on Cubase's main thread
				j->fn ();
			}
			catch (const std::exception& e)
			{
				log ("main-thread job failed: %s", e.what ());
			}
			catch (...)
			{
				log ("main-thread job failed");
			}
			j->done = true;
		}
	};
	auto release = [] (const void* info) { delete static_cast<const std::shared_ptr<Job>*> (info); };
	std::shared_ptr<Job> mine = *job;
	CFRunLoopTimerContext ctx = {0, job, nullptr, release, nullptr};
	CFRunLoopTimerRef timer = CFRunLoopTimerCreate (nullptr, CFAbsoluteTimeGetCurrent (), 0, 0, 0, fire, &ctx);
	CFRunLoopRef rl = CFRunLoopGetMain ();
	CFRunLoopAddTimer (rl, timer, kCFRunLoopCommonModes);
	CFRunLoopWakeUp (rl);
	auto until = std::chrono::steady_clock::now () + std::chrono::milliseconds (timeoutMs);
	while (!mine->done && std::chrono::steady_clock::now () < until)
		std::this_thread::sleep_for (std::chrono::milliseconds (10));
	int expected = 0;
	bool ran = !mine->state.compare_exchange_strong (expected, 2); // not started: it never will
	if (ran)
		while (!mine->done) // started: wait for it to finish
			std::this_thread::sleep_for (std::chrono::milliseconds (5));
	CFRunLoopTimerInvalidate (timer);
	CFRelease (timer);
	return ran;
}

//------------------------------------------------------------------------
// Objective-C through the runtime (no .mm file: the plug-in and the test host build as C++)
//------------------------------------------------------------------------
using Id = void*;

template <typename R = Id, typename... A>
static R send (Id obj, const char* sel, A... a)
{
	return reinterpret_cast<R (*) (Id, SEL, A...)> (objc_msgSend) (obj, sel_registerName (sel), a...);
}

static bool responds (Id obj, const char* sel)
{
	return obj && send<bool> (obj, "respondsToSelector:", sel_registerName (sel));
}

static Id app ()
{
	Class c = objc_getClass ("NSApplication");
	return c ? send ((Id)c, "sharedApplication") : nullptr;
}

static std::vector<Id> arrayItems (Id array)
{
	std::vector<Id> v;
	if (!array)
		return v;
	unsigned long n = send<unsigned long> (array, "count");
	for (unsigned long i = 0; i < n && i < 10000; ++i)
		v.push_back (send (array, "objectAtIndex:", i));
	return v;
}

std::vector<long> visibleWindows ()
{
	std::vector<long> out;
	Id a = app ();
	if (!a)
		return out;
	for (Id w : arrayItems (send (a, "windows")))
		if (send<bool> (w, "isVisible"))
			out.push_back (send<long> (w, "windowNumber"));
	return out;
}

static void collectButtons (Id el, int depth, std::vector<Id>& out)
{
	if (!el || depth > 8 || out.size () > 4)
		return;
	if (responds (el, "accessibilityRole"))
		if (Id role = send (el, "accessibilityRole"))
			if (const char* s = send<const char*> (role, "UTF8String"); s && strcmp (s, "AXButton") == 0)
				out.push_back (el);
	if (responds (el, "accessibilityChildren"))
		for (Id c : arrayItems (send (el, "accessibilityChildren")))
			collectButtons (c, depth + 1, out);
}

static std::string utf8 (Id str)
{
	if (!str)
		return {};
	const char* s = send<const char*> (str, "UTF8String");
	return s ? s : "";
}

struct Rect
{
	double x, y, w, h;
};

std::vector<Window> windows ()
{
	std::vector<Window> out;
	Id a = app ();
	if (!a)
		return out;
	Id key = send (a, "keyWindow"), main = send (a, "mainWindow");
	for (Id w : arrayItems (send (a, "orderedWindows")))
	{
		Window x;
		x.number = send<long> (w, "windowNumber");
		x.title = utf8 (send (w, "title"));
		x.cls = object_getClassName ((id)w);
		x.key = w == key;
		x.main = w == main;
		x.visible = send<bool> (w, "isVisible");
		Rect r = send<Rect> (w, "frame");
		x.width = r.w;
		x.height = r.h;
		out.push_back (x);
	}
	return out;
}

// While Cubase is not the active application no window is key, and Cubase sends commands to the window that last
// became key. makeKey then tells that window it became key, as AppKit does on activation; this is the window it
// told last (0: none since Cubase was last active).
static long backgroundFocus = 0;

static bool appActive ()
{
	Id a = app ();
	return a && send<bool> (a, "isActive");
}

bool makeKey (long number)
{
	Id a = app ();
	if (!a)
		return false;
	for (Id w : arrayItems (send (a, "windows")))
		if (send<long> (w, "windowNumber") == number)
		{
			if (!send<bool> (w, "canBecomeKeyWindow"))
				return false;
			send<void> (w, "makeKeyAndOrderFront:", (Id) nullptr);
			if (!appActive ())
			{ // AppKit only remembers it for the next activation; Cubase follows becomeKeyWindow
				send<void> (w, "becomeKeyWindow");
				backgroundFocus = number;
			}
			else
				backgroundFocus = 0;
			return true;
		}
	return false;
}

long focusFrontWindow ()
{
	if (appActive ())
		return keyWindowNumber ();
	Id a = app ();
	if (!a)
		return 0;
	for (Id w : arrayItems (send (a, "orderedWindows")))
		if (send<bool> (w, "isVisible") && send<bool> (w, "canBecomeKeyWindow"))
		{
			long n = send<long> (w, "windowNumber");
			return makeKey (n) ? n : 0;
		}
	return 0;
}

long focusWindowNumber ()
{
	if (appActive ())
		return keyWindowNumber ();
	for (auto& w : windows ())
		if (w.number == backgroundFocus)
			return w.number;
	return 0;
}

std::string focusWindowTitle ()
{
	long n = focusWindowNumber ();
	for (auto& w : windows ())
		if (w.number == n)
			return w.title;
	return {};
}

long projectWindow (const std::string& projectName, std::string* why)
{
	std::vector<WindowChoice::Candidate> c;
	for (auto& w : windows ())
		c.push_back ({w.number, w.title, w.cls.find ("DocumentWindow") != std::string::npos, w.visible});
	return WindowChoice::projectWindow (c, projectName, why);
}

long keyWindowNumber ()
{
	for (auto& w : windows ())
		if (w.key)
			return w.number;
	return 0;
}

std::vector<std::string> appMenuTitles ()
{
	std::vector<std::string> out;
	Id a = app ();
	Id bar = a ? send (a, "mainMenu") : nullptr;
	if (!bar)
		return out;
	long n = send<long> (bar, "numberOfItems");
	for (long i = 0; i < n && i < 2; ++i) // the application menu is the first (an Apple menu may come before it)
	{
		Id top = send (bar, "itemAtIndex:", i);
		if (!top)
			continue;
		out.push_back (utf8 (send (top, "title")));
		if (Id sub = send (top, "submenu"))
		{
			out.push_back (utf8 (send (sub, "title")));
			for (Id item : arrayItems (send (sub, "itemArray")))
				if (item)
					out.push_back (utf8 (send (item, "title")));
		}
	}
	return out;
}

std::string keyWindowTitle ()
{
	for (auto& w : windows ())
		if (w.key)
			return w.title;
	return {};
}

bool pressSoleButtonOfNewWindow (const std::vector<long>& before)
{
	Id a = app ();
	if (!a)
		return false;
	std::vector<Id> fresh;
	for (Id w : arrayItems (send (a, "windows")))
		if (send<bool> (w, "isVisible") &&
		    std::find (before.begin (), before.end (), send<long> (w, "windowNumber")) == before.end ())
			fresh.push_back (w);
	if (fresh.size () != 1)
		return false;
	std::vector<Id> buttons;
	collectButtons (fresh[0], 0, buttons);
	if (buttons.size () != 1 || !responds (buttons[0], "accessibilityPerformPress"))
		return false;
	return send<bool> (buttons[0], "accessibilityPerformPress");
}

bool answerNewWindow (const std::vector<long>&, bool) { return false; } // not checked in a Cubase on macOS yet

} // namespace CubaseMcp::MacUI
