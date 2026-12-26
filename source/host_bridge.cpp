// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "background_read.h"
#include "async_log.h"
#include "host_bridge.h"
#include "introspect.h"

#ifdef _WIN32
#include "windows_ui.h"
#include <process.h>
#else
#include <dispatch/dispatch.h>
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#ifndef _WIN32
#include <unistd.h>
#endif

using namespace Steinberg;

namespace CubaseMcp {

//------------------------------------------------------------------------
namespace {
void writeLogBatch (const std::vector<std::string>& lines) {
#ifdef _WIN32
	const wchar_t* temp = _wgetenv (L"TEMP");
	if (!temp || !*temp) return;
	const std::wstring path = std::wstring (temp) + L"\\CubaseMCP.log";
	FILE* f = _wfopen (path.c_str (), L"a");
	if (!f)
		return;
	if (fseek (f, 0, SEEK_END) == 0 && ftell (f) > (10 << 20))
	{
		fclose (f);
		_wremove ((path + L".1").c_str ());
		_wrename (path.c_str (), (path + L".1").c_str ());
		f = _wfopen (path.c_str (), L"a");
		if (!f)
			return;
	}
#else
	std::string path = std::string (getenv ("HOME") ? getenv ("HOME") : "/tmp") + "/Library/Logs/CubaseMCP.log";
	FILE* f = fopen (path.c_str (), "a");
	if (!f)
		return;
	if (fseek (f, 0, SEEK_END) == 0 && ftell (f) > (10 << 20))
	{ // at most two files of 10 MB: the log must not fill the disk over months of sessions
		fclose (f);
		rename (path.c_str (), (path + ".1").c_str ());
		f = fopen (path.c_str (), "a");
		if (!f)
			return;
	}
#endif
    for (const auto& line : lines) fprintf (f, "%s\n", line.c_str ());
    fclose (f);
}
AsyncLog& logger () { static AsyncLog value (writeLogBatch); return value; }
unsigned logUsers = 0; // plugin initialization/termination are on the host's UI thread
}
void startLogging () { if (logUsers++ == 0) logger ().start (); }
void stopLogging () { if (logUsers && --logUsers == 0) logger ().stop (); }
void log (const char* fmt, ...) {
    char message[2048];
    va_list ap; va_start (ap, fmt); vsnprintf (message, sizeof message, fmt, ap); va_end (ap);
    const auto now = time (nullptr);
    tm local {};
#ifdef _WIN32
    localtime_s (&local, &now);
#else
    localtime_r (&now, &local);
#endif
    char stamp[32]; strftime (stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &local);
    logger ().push (std::string (stamp) + " [" + std::to_string (getpid ()) + "] " + message);
}

//------------------------------------------------------------------------
/** One pending request; also the callback object handed to Cubase. */
class PendingRequest : public IProjectPluginRequestCallback
{
public:
	std::mutex m;
	std::condition_variable cv;
	bool done = false;
	bool ok = false;
	bool started = false;   // the main thread has handed the request to Cubase
	bool abandoned = false; // the caller gave up before that: the request must not run any more
	std::string json;
	uint64 id = 0;

	void PLUGIN_API requestStarted (uint64 requestId) override { log ("request %llu started", requestId); }
	void PLUGIN_API requestFinished (uint64 requestId, const char* const& response) override
	{
		std::lock_guard<std::mutex> lock (m);
		json = response ? response : "";
		ok = true;
		done = true;
		log ("request %llu finished: %.300s", requestId, json.c_str ());
		cv.notify_all ();
	}
	void PLUGIN_API requestFailed (uint64 requestId) override
	{
		std::lock_guard<std::mutex> lock (m);
		ok = false;
		done = true;
		log ("request %llu failed", requestId);
		cv.notify_all ();
	}

	// FUnknown – real COM refcounting. Cubase releases the callback some time after the request
	// finished (crash 2026-12-13 when it was freed earlier), so the object deletes itself at 0.
	tresult PLUGIN_API queryInterface (const TUID _iid, void** obj) override
	{
		if (FUnknownPrivate::iidEqual (_iid, FUnknown::iid))
		{
			*obj = this;
			addRef ();
			return kResultOk;
		}
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef () override { return ++refs; }
	uint32 PLUGIN_API release () override
	{
		uint32 r = --refs;
		if (r == 0)
			delete this;
		return r;
	}
	std::atomic<uint32> refs {1};
};

//------------------------------------------------------------------------
struct HostBridge::Impl
{
	std::mutex m;
	IProjectPluginHost* host = nullptr;
};

HostBridge& HostBridge::instance ()
{
	static HostBridge b;
	return b;
}

HostBridge::Impl* HostBridge::impl ()
{
	static Impl i;
	return &i;
}

void HostBridge::setHost (IProjectPluginHost* host)
{
	std::lock_guard<std::mutex> lock (impl ()->m);
	if (host)
		host->addRef ();
	if (impl ()->host)
		impl ()->host->release ();
	impl ()->host = host;
}

bool HostBridge::hasHost () const
{
	auto* i = const_cast<HostBridge*> (this)->impl ();
	std::lock_guard<std::mutex> lock (i->m);
	return i->host != nullptr;
}

RequestResult HostBridge::request (const std::string& json, double timeoutSeconds)
{
	RequestResult r;
	IProjectPluginHost* host = nullptr;
	{
		std::lock_guard<std::mutex> lock (impl ()->m);
		host = impl ()->host;
		if (host)
			host->addRef ();
	}
	if (!host)
	{
		r.error = "Cubase project plugin host not available (is the Cubase MCP extension active?)";
		return r;
	}

	// refs: 1 for this function, 1 for the dispatch context, 1 handed to Cubase (which releases the
	// callback when it is done; if Cubase also addRefs itself, the object leaks a few bytes instead
	// of being freed while Cubase still holds it)
	auto* pending = new PendingRequest ();
	pending->addRef (); // Ctx
	pending->addRef (); // Cubase
	struct Ctx
	{
		IProjectPluginHost* host;
		PendingRequest* pending;
		std::string json;
		tresult result = kResultFalse;
		std::function<bool ()> allowed;
	};
	auto* ctx = new Ctx {host, pending, json};
	if (BackgroundRead::current) ctx->allowed = BackgroundRead::current->allowed;

	log ("request -> %.500s", json.c_str ());
	// Cubase's object model is single-threaded: issue the request on the main thread.
	auto issue = [] (void* p) {
		auto* c = static_cast<Ctx*> (p);
		{
			std::lock_guard<std::mutex> lock (c->pending->m);
			c->pending->started = !c->pending->abandoned && (!c->allowed || c->allowed ());
			if (!c->pending->started) { c->pending->done = true; c->pending->cv.notify_all (); }
		}
		if (!c->pending->started)
		{ // the caller timed out while the main thread was busy: a request reported as failed must not happen later
			log ("request dropped: the caller gave up before the main thread got to it");
			c->pending->release (); // Cubase never took the callback
			c->pending->release ();
			c->host->release ();
			delete c;
			return;
		}
		const char* s = c->json.c_str ();
		uint64 id = 0;
		Introspect::ownOperation (true); // an export blocks the main thread: our own operation, not a stalled Cubase
		c->result = c->host->request (s, c->pending, id);
		Introspect::ownOperation (false);
		c->pending->id = id;
		log ("host->request returned %d, id %llu", c->result, id);
		if (c->result != kResultOk)
		{
			std::lock_guard<std::mutex> lock (c->pending->m);
			if (!c->pending->done)
			{
				c->pending->done = true;
				c->pending->ok = false;
				c->pending->cv.notify_all ();
			}
			c->pending->release (); // Cubase never took the callback
		}
		c->pending->release ();
		c->host->release ();
		delete c;
	};
#ifdef _WIN32
	if (!Windows::post ([ctx, issue] { issue (ctx); }))
	{
		host->release ();
		delete ctx;
		pending->release ();
		pending->release ();
		pending->release ();
		r.error = "Cubase UI thread unavailable";
		return r;
	}
#else
	dispatch_async_f (dispatch_get_main_queue (), ctx, issue);
#endif

	std::unique_lock<std::mutex> lock (pending->m);
	bool finished = pending->cv.wait_for (lock, std::chrono::duration<double> (timeoutSeconds),
	                                      [&] { return pending->done; });
	if (!finished)
	{
		r.timedOut = true;
		if (!pending->started)
		{
			pending->abandoned = true;
			r.error = "timeout: Cubase's main thread was busy, the request was not sent";
		}
		else
			r.error = "timeout waiting for Cubase";
		lock.unlock ();
		pending->release ();
		return r;
	}
	r.ok = pending->ok;
	r.json = pending->json;
	lock.unlock ();
	pending->release ();
	if (!r.ok)
		r.error = "Cubase reported the request as failed";
	return r;
}

} // namespace CubaseMcp
