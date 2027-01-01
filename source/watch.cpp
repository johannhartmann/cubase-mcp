// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Watches Cubase for what clients did not do themselves and records it in the event journal (events.h):
// - edits in the project's undo history: Cubase's update handler (IUpdateHandler, the VST3 Base dependency
//   mechanism Cubase hands out through IHostClasses) notifies a dependent on the active project's root on every
//   such edit, made in Cubase or by a tool. A change that arrives while no tool changes anything is the user's;
//   a digest per track tells which tracks, markers or the tempo changed.
// - the active project (opened, closed, switched): compared once a second; Cubase sends no notification for it.
// - the selection: read twice a second while somebody listens (a stream, a wait, a recent poll); Cubase sends
//   no notification for it either.
// - the mixer: incremental sweeps while somebody listens; tool edits invalidate its baseline.
// All automatic reads suspend without an event audience, on pause or host deactivation.
// The shared cooperative UI budget yields between native calls; snapshots resume by stable IDs.
// - the transport (playing or not): ITransportDevice3::isRunning, four times a second.
// Renders switch solo buttons and may run the engine: mixer and transport are left alone while one runs.
// All Cubase access runs through ProjectApi (on Cubase's main thread); update() itself only sets a flag.
#include "host_classes.h"
#include "sdk_dependency.h"
#include "watch.h"
#include "background_read.h"
#include "background_snapshot.h"
#include <optional>
#include "events.h"
#include "host_bridge.h"
#include "introspect.h"
#include "project_api.h"
#include "tools.h"

#include "pluginterfaces/base/funknown.h"

#ifdef _WIN32
#include "windows_ui.h"
#else
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <atomic>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <thread>
#ifndef _WIN32
#include <pthread.h>
#endif

using json = nlohmann::json;
using namespace Steinberg;

namespace CubaseMcp::Watch {

namespace P = ProjectApi;

static std::atomic<bool> gDirty {false}, gContentComplete {false};
static std::atomic<long long> gLastUpdateMs {0};
static std::atomic<unsigned long long> gNotifications {0}, gReadRevision {0};
static std::atomic<unsigned long long> gExternalNotifications {0};
static std::atomic<long long> gClientUntilMs {0};
static std::atomic<bool> gClientActive {false};
unsigned long long revision () { return gReadRevision.load (); }

static long long steadyMs ()
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}

/** IDependent: lives as long as the process (Cubase keeps no reference count on dependents) */
struct Dependent final : CubaseMcp::StaticDependent
{
	void PLUGIN_API update (FUnknown*, int32 message) override
	{
		if (message == IDependent::kChanged)
		{
			++gNotifications; ++gReadRevision;
			const auto received = steadyMs ();
            if (externalEdit (received, gClientUntilMs.load (), Tools::rendering (1500), gClientActive.load ()))
                ++gExternalNotifications;
            gLastUpdateMs = received;
			gDirty = true;
			gContentComplete = false;
		}
	}
};
static Dependent gDependent;

//------------------------------------------------------------------------
static std::timed_mutex gStateMutex; // the watcher's state below
static std::string gProjectId, gProjectName;
static int gProjectTracks = 0;
static FUnknown* gWatched = nullptr; // project root we are a dependent of; we hold a reference on it, so it stays a
                                     // valid object (and its address unique) until the dependent is removed
static json gBaseline;               // digest of the project as the clients left it
static unsigned long long gHandEdits = 0; // change notifications taken as the user's (under gStateMutex)
static bool gClientBaselinePending = false;
static unsigned long long gAccountedNotifications = 0;
static bool gClientChanged = false;  // a tool changed the project since the baseline
static long long gNextContent = 0;
static long long gClientChangedMs = 0; // when (the late notifications Cubase sends for it come within a second)
static std::string gSelection;       // selection digest last reported
static std::string gSelectionPending;
static int gSelectionStable = 0;
static bool gSelectionKnown = false;
static json gMixer;                  // channel id -> values, as the clients left them
static json gMixerPending;           // a different state seen once, reported when it is seen again
static int gTransport = -1;          // 1 running, 0 stopped, -1 not known yet
static bool gTransportWarned = false;

static std::atomic<bool> gRunning {false};
static std::atomic<bool> gLoopDone {true};
static std::thread gThread;
static std::atomic<bool> gEnabled {false};
static std::atomic<unsigned long long> gGeneration {0}, gPasses {0}, gJobs {0}, gDeferred {0}, gMixerSweeps {0};
static std::atomic<unsigned long long> gObservedGeneration {~0ULL};
static std::atomic<double> gMaxUiMs {0};
static std::atomic<size_t> gSnapshotTracks {0}, gSnapshotNotes {0};
static std::atomic<unsigned long long> gContentSweeps {0};
static std::atomic<const char*> gStage {"idle"};
static json gMixerIds, gMixerBuilding;
static size_t gMixerCursor = 0, gTreePage = 0;
static json gTreePaths, gMixerChannel;
static size_t gTreeOffset = 0;
static int gMixerPhase = 0;
static bool gTreeComplete = false;
static std::atomic<size_t> gMixerRemaining {0};
static bool allowed () { return gRunning && gEnabled && !Tools::backgroundPaused (); }
void setEnabled (bool enabled) {
    if (gEnabled.exchange (enabled) != enabled) { ++gGeneration; ++gReadRevision; }
}
json status () {
    return {{"stage", gStage.load ()}, {"enabled", gEnabled.load ()}, {"paused", Tools::backgroundPaused ()}, {"running", gRunning.load ()},
            {"collection_capture", P::watchCaptureStatus ()}, {"passes", gPasses.load ()}, {"ui_jobs", gJobs.load ()}, {"deferred", gDeferred.load ()},
            {"content_sweeps", gContentSweeps.load ()}, {"snapshot_tracks", gSnapshotTracks.load ()}, {"snapshot_notes", gSnapshotNotes.load ()},
            {"notifications", gNotifications.load ()}, {"content_snapshot_complete", gContentComplete.load ()}, {"mixer_sweeps", gMixerSweeps.load ()}, {"mixer_remaining", gMixerRemaining.load ()}, {"max_ui_job_ms", gMaxUiMs.load ()}, {"ui_budget_ms", 16}};
}
static void resetMixerScan () {
    gMixerIds = nullptr; gMixerBuilding = nullptr; gMixerChannel = nullptr;
    gMixerCursor = gMixerRemaining = gTreePage = gTreeOffset = 0;
    gMixerPhase = 0; gTreeComplete = false; gTreePaths = nullptr;
}
static json checkedRead (json value) {
    if (value.is_object () && value.contains ("error")) throw std::runtime_error (value["error"].get<std::string> ());
    if (auto* b = BackgroundRead::current; b && (b->interrupted || !b->allowed ()))
        throw std::runtime_error ("background read interrupted");
    return value;
}

// This worker manifest holds IDs only; the UI owns a revision-scoped index of retained objects.
static void advanceTracks (json& ids, json& paths, size_t& pageIndex, size_t& offset, bool& complete)
{
    auto page = checkedRead (P::watchTracksPage (paths.at (pageIndex), offset));
    if (page.at ("project") != gProjectId) throw std::runtime_error ("background project changed");
    for (auto& t : page.at ("tracks")) {
        ids.push_back (t);
        if (t.at ("folder").get<bool> () && t.at ("path").size () < 7) {
            auto path = t.at ("path"); path.push_back (t.at ("id")); paths.push_back (path);
        }
    }
    offset = page.at ("next").get<size_t> ();
    if (page.at ("done").get<bool> ()) { ++pageIndex; offset = 0; }
    complete = pageIndex == paths.size ();
}
struct SnapshotScan {
    json ids, paths, result;
    size_t page = 0, offset = 0, cursor = 0;
    bool complete = false;
    unsigned long long revision = 0;
    std::optional<P::TimeMap> timing;
    bool active () const { return !ids.is_null (); }
    void reset () { ids = paths = result = nullptr; page = offset = cursor = 0; complete = false; timing.reset (); }
    json read (bool selection) {
        if (active () && revision != gNotifications.load ()) reset ();
        if (!active ()) {
            revision = gNotifications.load ();
            ids = json::array (); paths = json::array ({json::array ()});
        }
        if (!timing) { gStage = "timing"; timing = Tools::watchTimeMap (); }
        for (int n = 0; n < 64; ++n) {
            BackgroundRead::checkpoint ();
            if (!complete) { gStage = "snapshot tracks"; advanceTracks (ids, paths, page, offset, complete); continue; }
            if (result.is_null ()) {
                result = checkedRead (P::watchSnapshot (nullptr, *timing, selection));
                if (result.at ("project") != gProjectId) throw std::runtime_error ("background project changed");
            }
            if (cursor == ids.size ()) {
                if (selection) {
                    result["empty"] = result["parts"].empty () && result.value ("note_count", 0) == 0;
                    if (result.value ("note_count", 0) > result["notes"].size ()) result["notes_truncated"] = true;
                }
                auto out = std::move (result); reset (); return out;
            }
            gStage = "snapshot track content";
            auto part = checkedRead (P::watchSnapshot (ids.at (cursor), *timing, selection));
            if (part.is_null ()) return json ();
            if (selection) {
                for (auto& p : part.at ("parts")) result["parts"].push_back (p);
                for (auto& p : part.at ("notes")) if (result["notes"].size () < 2000) result["notes"].push_back (p);
                result["note_count"] = result.value ("note_count", 0) + part.value ("note_count", 0);
            } else {
                for (auto& t : part.at ("tracks")) {
                    t["index"] = cursor + 1; result["tracks"].push_back (t);
                    if (t.value ("type", "") == "marker") {
                        result["markers"] = part["markers"]; result["marker_count"] = part["marker_count"];
                    }
                }
            }
            ++cursor;
        }
        return json ();
    }
};
static SnapshotScan gContentScan, gSelectionScan;

/** addDependent / removeDependent through Cubase's update handler (main thread) */
static bool dependency (FUnknown* object, bool on)
{
	BackgroundRead::Scope cleanup (on ? BackgroundRead::current : nullptr);
	bool ok = false;
	std::string err;
	Introspect::runGuarded (
	    [&] {
		    auto ctx = Introspect::lookup ("context");
		    CubaseHost::IHostClasses* hc = nullptr;
		    if (!ctx || ctx->queryInterface (CubaseHost::hostClasses, (void**)&hc) != kResultOk || !hc)
			    return;
		    FUnknown* uh = nullptr;
		    tresult cr = hc->createInstance (IUpdateHandler::iid, &uh);
		    hc->release ();
		    IUpdateHandler* u = nullptr;
		    if (cr == kResultOk && uh && uh->queryInterface (IUpdateHandler::iid, (void**)&u) == kResultOk && u)
		    {
			    ok = (on ? u->addDependent (object, &gDependent) : u->removeDependent (object, &gDependent)) == kResultOk;
			    u->release ();
		    }
		    if (uh)
			    uh->release ();
	    },
	    err);
	return ok;
}

static json projectRef () { json r = {{"id", gProjectId}, {"name", gProjectName}}; if (gProjectTracks >= 0) r["tracks"] = gProjectTracks; return r; }

static std::string label (const std::string& name) { return name.empty () ? "the project" : "\"" + name + "\""; }

/** Compare the project with the baseline; an edit nobody's tool made is the user's. Caller holds gStateMutex. */
static void checkContent (bool clientsChange)
{
	if (BackgroundRead::current && !gContentScan.active () && steadyMs () < gNextContent) { gDirty = true; return; }

	json now;
	try
	{
        now = gContentScan.read (false);
        if (now.is_null ()) { gDirty = true; return; }
        gNextContent = steadyMs () + 2000;
	}
	catch (const std::exception& e)
	{
        if (!BackgroundRead::interrupted ()) log ("watch content: %s", e.what ());
        if (BackgroundRead::interrupted ()) { gDirty = true; return; }
        gContentScan.reset ();
		if (!clientsChange)
			++gHandEdits;
		return; // no project (the project check handles that)
	}
	gContentComplete = true;
    gSnapshotTracks = now.value ("tracks", json::array ()).size ();
    size_t notes = 0;
    for (const auto& t : now.value ("tracks", json::array ())) notes += t.value ("notes", 0);
    gSnapshotNotes = notes; ++gContentSweeps;
    if (clientsChange) gClientBaselinePending = false;
	// a notification nobody's tool caused is counted even if the content is as before (mixer, automation, plug-in
	// values are not in the digest), except while a render runs: an export marks the project changed by itself
	// Notifications are accounted when observed, including while a baseline is incomplete.
	if (clientsChange || gBaseline.is_null () || now.value ("project", "") != gBaseline.value ("project", ""))
	{
		gBaseline = now;
		return;
	}
	std::map<std::string, json> before, after;
	for (auto& t : gBaseline["tracks"])
		before[t["id"]] = t;
	for (auto& t : now["tracks"])
		after[t["id"]] = t;
	json tracks = json::array ();
	std::vector<std::string> ids, names;
	for (auto& [id, t] : after)
	{
		auto b = before.find (id);
		json c = {{"id", id}, {"name", t["name"]}};
		if (b == before.end ())
			c["change"] = "added";
		else if (b->second["name"] != t["name"])
			c["change"] = "renamed", c["was"] = b->second["name"];
		else if (b->second["h"] != t["h"])
			c["change"] = "changed";
		else
			continue;
		tracks.push_back (c);
		ids.push_back (id);
		names.push_back (t["name"]);
		if (b != before.end () && b->second["name"] != t["name"])
			names.push_back (b->second["name"]);
	}
	for (auto& [id, t] : before)
		if (!after.count (id))
		{
			tracks.push_back ({{"id", id}, {"name", t["name"]}, {"change", "removed"}});
			ids.push_back (id);
			names.push_back (t["name"]);
		}
	bool markers = now["markers"] != gBaseline["markers"], tempo = now["tempo"] != gBaseline["tempo"];
	gBaseline = now;
	if (tracks.empty () && !markers && !tempo)
		return; // nothing MCP for Cubase reads (automation, controllers, mixer): no event
	std::string summary = "The user edited " + label (now.value ("name", "")) + " in Cubase:";
	std::string sep = " ";
	for (auto& t : tracks)
	{
		std::string c = t["change"], n = t["name"];
		summary += sep + (c == "changed" ? n : c == "renamed" ? "renamed " + t.value ("was", "") + " to " + n : c + " track " + n);
		sep = ", ";
	}
	if (markers)
		summary += sep + "markers", sep = ", ";
	if (tempo)
		summary += sep + "tempo or time signature";
	json ev = {{"by", "user"}, {"project", {{"id", now["project"]}, {"name", now["name"]}}}, {"tracks", tracks}, {"markers_changed", markers}, {"tempo_changed", tempo}};
	json conflicts = Tools::mayConflict (ids, names, now.value ("project", ""));
	if (!conflicts.empty ())
	{
		ev["may_conflict_with"] = conflicts;
		summary += " (touches change set " + conflicts[0].get<std::string> () + (conflicts.size () > 1 ? " and others" : "") + ")";
	}
	ev["summary"] = summary;
	Events::emit ("project.edited", ev, "user");
}

static json mixerChannel (const json& c)
{
    auto rounded = [] (const json& v, double step) { return v.is_number () ? std::round (v.get<double> () / step) * step : 0.0; };
    json out = {{"track", c.value ("track", "")},
                {"volume_db", c.contains ("volume_db") && c["volume_db"].is_string () ? c["volume_db"] : json (rounded (c.value ("volume_db", json (0.0)), 0.1))},
                {"pan", rounded (c.value ("pan", json (0.0)), 0.01)}, {"mute", c.value ("mute", false)},
                {"solo", c.value ("solo", false)}, {"follows_automation", c.value ("follows_automation", json::array ())}};
    for (const char* k : {"inserts", "sends", "eq", "strip", "strip_bypass"}) out[k] = c.value (k, json ());
    return out;
}
static json mixerNow ()
{
    if (BackgroundRead::current) {
        if (gMixerIds.is_null ()) {
            gMixerIds = json::array (); gMixerBuilding = json::object ();
            gTreePaths = json::array ({json::array ()});
        }
        for (int n = 0; n < 64; ++n) {
            BackgroundRead::checkpoint ();
            if (!gTreeComplete) {
                gStage = "mixer tracks";
                advanceTracks (gMixerIds, gTreePaths, gTreePage, gTreeOffset, gTreeComplete);
                gMixerRemaining = gMixerIds.size ();
                continue;
            }
            if (gMixerCursor == gMixerIds.size ()) {
                gProjectTracks = int (gMixerIds.size ());
                auto out = std::move (gMixerBuilding);
                resetMixerScan (); ++gMixerSweeps;
                return out;
            }
            const auto& track = gMixerIds.at (gMixerCursor);
            gStage = "mixer channel";
            auto c = checkedRead (P::watchChannel (track, gMixerPhase));
            if (gMixerPhase == 0 && c.is_null ()) { ++gMixerCursor; continue; }
            if (gMixerPhase == 0) gMixerChannel = c;
            else {
                if (c.contains ("strip")) {
                    if (!gMixerChannel.contains ("strip")) gMixerChannel["strip"] = json::array ();
                    for (auto& module : c["strip"]) gMixerChannel["strip"].push_back (module);
                    c.erase ("strip");
                }
                gMixerChannel.update (c);
            }
            if (++gMixerPhase > 10) {
                gMixerBuilding[track.at ("id").get<std::string> ()] = mixerChannel (gMixerChannel);
                gMixerPhase = 0; ++gMixerCursor;
            }
            gMixerRemaining = gMixerIds.size () - gMixerCursor;
        }
        return json ();
    }
    throw std::logic_error ("mixer snapshot requires the background read budget");
}

/** What changed in a list of slots (inserts, sends) or EQ bands, as {slot|band, what, from, to}. */
static json listChanges (const json& before, const json& after, const char* key)
{
	std::map<int, json> b, a;
	for (auto& x : before.is_array () ? before : json::array ())
		b[x.value (key, 0)] = x;
	for (auto& x : after.is_array () ? after : json::array ())
		a[x.value (key, 0)] = x;
	json out = json::array ();
	std::set<int> slots;
	for (auto& [k, _] : b)
		slots.insert (k);
	for (auto& [k, _] : a)
		slots.insert (k);
	for (int k : slots)
	{
		auto ib = b.find (k), ia = a.find (k);
		if (ib == b.end ())
			out.push_back ({{key, k}, {"what", "added"}, {"to", ia->second}});
		else if (ia == a.end ())
			out.push_back ({{key, k}, {"what", "removed"}, {"from", ib->second}});
		else
			for (auto& [f, v] : ia->second.items ())
				if (f != key && ib->second.value (f, json ()) != v)
					out.push_back ({{key, k}, {"what", f}, {"from", ib->second.value (f, json ())}, {"to", v}});
	}
	return out;
}

static std::string brief (const json& v);

/** "switched off", "bypassed", "gain_db 3" */
static std::string changeText (const std::string& what, const json& to)
{
	if (what == "on" && to.is_boolean ())
		return to.get<bool> () ? "switched on" : "switched off";
	if (what == "bypass" && to.is_boolean ())
		return to.get<bool> () ? "bypassed" : "bypass off";
	if (what == "pre_fader" && to.is_boolean ())
		return to.get<bool> () ? "pre-fader" : "post-fader";
	if (what == "inverted" && to.is_boolean ())
		return to.get<bool> () ? "inverted" : "not inverted";
	return what + " " + brief (to);
}

static std::string brief (const json& v)
{
	if (v.is_string ())
		return v.get<std::string> ();
	if (v.is_boolean ())
		return v.get<bool> () ? "on" : "off";
	if (v.is_number ())
	{
		char b[32];
		snprintf (b, sizeof (b), "%g", v.get<double> ());
		return b;
	}
	return v.dump ();
}

/** The mixer against the clients' state. rebase: take it as the new state (a tool changed it). immediate: report a
 *  difference now instead of waiting until it is seen twice. Caller holds gStateMutex. */
static void checkMixer (bool rebase, bool immediate)
{
	if (gProjectId.empty ())
		return;
	json now;
	try
	{
		now = mixerNow ();
	}
	catch (const std::exception&)
	{
		if (!BackgroundRead::interrupted ()) resetMixerScan ();
		return;
	}
	if (now.is_null ()) return; // incremental sweep is not a complete snapshot yet
	if (rebase || gMixer.is_null ())
	{
		gMixer = now;
		gMixerPending = nullptr;
		return;
	}
	if (now == gMixer)
	{
		gMixerPending = nullptr;
		return;
	}
	if (!immediate && now != gMixerPending)
	{ // still moving, or seen for the first time
		gMixerPending = now;
		return;
	}
	json channels = json::array ();
	std::vector<std::string> ids, names;
	std::string summary = "The user changed the mixer in Cubase:";
	std::string sep = " ";
	for (auto& [id, v] : now.items ())
	{
		if (!gMixer.contains (id))
			continue; // a new channel: its track's edit is reported by project.edited
		json changes = json::object ();
		std::string what;
		const json follows = v.value ("follows_automation", json::array ()); // a copy
		auto byLane = [&, channel = id] (const char* k) {
			std::string n = std::string (k) == "volume_db" ? "volume" : k;
			for (auto& f : follows)
				if (f == n)
					return true;
			for (auto& f : gMixer[channel].value ("follows_automation", json::array ()))
				if (f == n)
					return true;
			return false;
		};
		for (const char* k : {"volume_db", "pan", "mute", "solo"})
			if (gMixer[id][k] != v[k] && !byLane (k)) // a value its lane moves during playback is not a hand change
			{
				changes[k] = {{"from", gMixer[id][k]}, {"to", v[k]}};
				char b[64];
				if (v[k].is_boolean ())
					snprintf (b, sizeof (b), "%s %s", k, v[k].get<bool> () ? "on" : "off");
				else if (std::string (k) == "volume_db")
				{
					if (v[k].is_number ())
						snprintf (b, sizeof (b), "volume %.1f dB", v[k].get<double> ());
					else
						snprintf (b, sizeof (b), "volume -inf dB");
				}
				else
					snprintf (b, sizeof (b), "pan %.2f", v[k].get<double> ());
				what += (what.empty () ? "" : ", ") + std::string (b);
			}
		// inserts (plug-in, bypass), sends (destination, level, on, pre/post), channel EQ (bands, bypass)
		json ins = listChanges (gMixer[id].value ("inserts", json ()), v.value ("inserts", json ()), "slot");
		for (auto& c : ins)
		{
			std::string w = c["what"];
			std::string pl = c.contains ("to") && c["to"].is_object () ? c["to"].value ("plugin", "") : c.contains ("from") && c["from"].is_object () ? c["from"].value ("plugin", "") : "";
			what += (what.empty () ? "" : ", ") + std::string ("insert ") + std::to_string (c.value ("slot", 0)) + " " +
			        (w == "added" ? "loaded " + pl : w == "removed" ? "removed " + pl : w == "plugin" ? "now " + brief (c["to"]) : changeText (w, c["to"]));
		}
		json sends = listChanges (gMixer[id].value ("sends", json ()), v.value ("sends", json ()), "slot");
		for (auto& c : sends)
		{
			std::string w = c["what"];
			what += (what.empty () ? "" : ", ") + std::string ("send ") + std::to_string (c.value ("slot", 0)) + " " +
			        (w == "added" ? "to " + (c["to"].is_object () ? brief (c["to"].value ("destination", json ())) : std::string ()) : w == "removed" ? "removed" : w == "destination" ? "now to " + brief (c["to"]) : changeText (w, c["to"]));
		}
		const json eb = gMixer[id].value ("eq", json::object ()), ea = v.value ("eq", json::object ());
		json eq = listChanges (eb.value ("bands", json ()), ea.value ("bands", json ()), "band");
		if (eb.value ("bypass", json ()) != ea.value ("bypass", json ()))
			eq.push_back ({{"what", "bypass"}, {"from", eb.value ("bypass", json ())}, {"to", ea.value ("bypass", json ())}});
		for (auto& c : eq)
			what += (what.empty () ? "" : ", ") + std::string ("EQ ") + (c.contains ("band") ? "band " + std::to_string (c.value ("band", 0)) + " " : std::string ()) +
			        changeText (c.value ("what", ""), c.value ("to", json ()));
		// channel strip modules: loaded, removed, replaced, bypassed, and each parameter as {slot, what: "param", name}
		json strip = json::array ();
		{
			std::map<int, json> b, a;
			for (auto& x : gMixer[id].value ("strip", json::array ()))
				b[x.value ("slot", 0)] = x;
			for (auto& x : v.value ("strip", json::array ()))
				a[x.value ("slot", 0)] = x;
			std::set<int> slots;
			for (auto& [k, _] : b)
				slots.insert (k);
			for (auto& [k, _] : a)
				slots.insert (k);
			for (int k : slots)
			{
				auto ib = b.find (k), ia = a.find (k);
				if (ib == b.end ())
					strip.push_back ({{"slot", k}, {"what", "added"}, {"to", ia->second.value ("module", "")}});
				else if (ia == a.end ())
					strip.push_back ({{"slot", k}, {"what", "removed"}, {"from", ib->second.value ("module", "")}});
				else if (ib->second.value ("module", "") != ia->second.value ("module", ""))
					strip.push_back ({{"slot", k}, {"what", "module"}, {"from", ib->second.value ("module", "")}, {"to", ia->second.value ("module", "")}});
				else
				{
					if (ib->second.value ("bypass", json ()) != ia->second.value ("bypass", json ()))
						strip.push_back ({{"slot", k}, {"module", ia->second.value ("module", "")}, {"what", "bypass"},
						                  {"from", ib->second.value ("bypass", json ())}, {"to", ia->second.value ("bypass", json ())}});
					const json pb = ib->second.value ("params", json::object ());
					const json pa = ia->second.value ("params", json::object ()); // a copy: items() of a temporary dangles
					for (auto& [name, val] : pa.items ())
						if (pb.value (name, json ()) != val && name != "Bypass") // the module's bypass, reported as such above
							strip.push_back ({{"slot", k}, {"module", ia->second.value ("module", "")}, {"what", "param"}, {"name", name},
							                  {"from", pb.value (name, json ())}, {"to", val}});
				}
			}
			// the strip's own bypass follows a module's bypass: reported only when no module was bypassed with it
			bool moduleBypass = std::any_of (strip.begin (), strip.end (), [] (const json& c) { return c.value ("what", "") == "bypass"; });
			if (!moduleBypass && gMixer[id].value ("strip_bypass", json ()) != v.value ("strip_bypass", json ()))
				strip.push_back ({{"what", "bypass"}, {"from", gMixer[id].value ("strip_bypass", json ())}, {"to", v.value ("strip_bypass", json ())}});
		}
		int shownParams = 0;
		for (auto& c : strip)
		{
			std::string w = c.value ("what", ""), mod = c.value ("module", "");
			std::string text = w == "added" ? "strip " + brief (c["to"]) + " loaded"
			                 : w == "removed" ? "strip " + brief (c["from"]) + " removed"
			                 : w == "module" ? "strip " + brief (c["from"]) + " now " + brief (c["to"])
			                 : w == "param" ? mod + " " + c.value ("name", "") + " " + brief (c["to"])
			                 : (mod.empty () ? "strip modules " : mod + " ") + changeText ("bypass", c["to"]);
			if (w == "param" && ++shownParams > 4)
				continue; // the summary stays short; every change is in `changes`
			what += (what.empty () ? "" : ", ") + text;
		}
		if (shownParams > 4)
			what += " (" + std::to_string (shownParams) + " parameters)";
		if (!strip.empty ())
			changes["strip"] = strip;
		if (!ins.empty ())
			changes["inserts"] = ins;
		if (!sends.empty ())
			changes["sends"] = sends;
		if (!eq.empty ())
			changes["eq"] = eq;
		if (changes.empty ())
			continue;
		std::string track = v.value ("track", "");
		channels.push_back ({{"id", id}, {"track", track}, {"changes", changes}});
		ids.push_back (id);
		names.push_back (track);
		summary += sep + track + " " + what;
		sep = "; ";
	}
	gMixer = now;
	gMixerPending = nullptr;
	if (channels.empty ())
		return;
	json ev = {{"by", "user"}, {"project", {{"id", gProjectId}, {"name", gProjectName}}}, {"channels", channels}};
	json conflicts = Tools::mayConflict (ids, names, gProjectId);
	if (!conflicts.empty ())
	{
		ev["may_conflict_with"] = conflicts;
		summary += " (touches change set " + conflicts[0].get<std::string> () + (conflicts.size () > 1 ? " and others" : "") + ")";
	}
	ev["summary"] = summary;
	Events::emit ("mixer.changed", ev, "user");
}

static long long gTransportReadMs = -1; // when the transport state was last read (Tools::steadyMs)

/** Playing or not. Caller holds gStateMutex. */
static void checkTransport ()
{
	if (steadyMs () - gTransportReadMs < 250) return;
	const long long previousRead = gTransportReadMs;
	gTransportReadMs = Tools::steadyMs ();
	if (Tools::rendering (1500))
	{
		gTransport = -1; // what the render did is not the user's: read it fresh afterwards
		return;
	}
	int r = P::transportRunning ();
	if (r < 0)
	{
		if (!gTransportWarned)
			log ("watch: the transport state cannot be read on this build; no transport events");
		gTransportWarned = true;
		return;
	}
	if (gTransport < 0 || r == gTransport)
	{
		gTransport = r;
		return;
	}
	gTransport = r;
	const auto [client, clientConnection] = Tools::takeTransportClaim (r != 0, {2000, previousRead});
	std::string who = client.empty () ? "The user" : client;
	json ev = {{"by", client.empty () ? "user" : "client"}, {"summary", who + (r ? " started playback" : " stopped playback")}};
	if (!client.empty ())
		ev["client"] = client;
	Events::emit (r ? "transport.started" : "transport.stopped", ev, client.empty () ? "user" : client, clientConnection);
}

/** removes the dependent from the watched project and drops our reference on it. Caller holds gStateMutex. */
static void unwatch ()
{
	P::clearWatchReads ();
	if (!gWatched)
		return;
	if (!dependency (gWatched, false))
		log ("watch: could not remove the dependent");
	uint32_t left = P::releaseIdentity (gWatched);
	log ("watch: released the previous project (%u references left)", left);
	gWatched = nullptr;
}

/** Registers for the change notifications of the active project. ident holds a reference, which goes to the watcher.
 *  A project registered again may have been edited unseen in between: that counts like an edit by hand, so an undo
 *  of what was changed before is no longer taken for safe. */
static bool observe (const std::string& id, FUnknown* ident)
{
	static std::set<std::string> seen;
	if (!dependency (ident, true))
		return false;
	gWatched = ident;
	if (!seen.insert (id).second)
		++gHandEdits;
	return true;
}

/** Takes the active project (null: none is open) for the watched one: opened, closed, switched. ident holds a
 *  reference. Caller holds gStateMutex. */
static void adoptProject (const std::string& id, FUnknown* ident)
{
	if (id == gProjectId)
	{
		if (ident && !gWatched && observe (id, ident)) return;
		if (ident) P::releaseIdentity (ident);
		return;
	}
	json brief;
	try { if (ident) brief = checkedRead (P::projectBrief ()); }
	catch (...) { if (ident) P::releaseIdentity (ident); throw; }
	if (!gProjectId.empty ())
		Events::emit ("project.closed", {{"project", projectRef ()}, {"summary", label (gProjectName) + " was closed"}}, "user");
	// Closed, or another project in front (the old one may stay open): our reference kept the old root alive, so the
	// dependent can be removed from it in either case, then the reference goes
	unwatch ();
	Introspect::forgetHandles (); // debug handles that borrowed objects of the old project
	gContentScan.reset (); gSelectionScan.reset ();
	gProjectId = id;
	gBaseline = nullptr;
    gClientBaselinePending = false;
	gMixer = nullptr;
	gMixerPending = nullptr;
	resetMixerScan ();
	gSelectionKnown = false;
	if (!ident)
	{
		gProjectName.clear ();
		gProjectTracks = 0;
		return;
	}
	gProjectName = brief.value ("name", "");
	gProjectTracks = brief.value ("tracks", -1);
	if (!observe (id, ident))
	{
		log ("watch: cannot register for change notifications of %s", id.c_str ());
		P::releaseIdentity (ident);
	}
	// Baselines are read on demand in later bounded passes.
	gDirty = true;
	Events::emit ("project.opened", {{"project", projectRef ()}, {"summary", label (gProjectName) + " is now the open project"}}, "user");
}

/** The active project, read by the watcher. Caller holds gStateMutex. */
static void checkProject ()
{
	std::string id;
	FUnknown* ident = P::projectIdentity (&id, true);
	adoptProject (id, ident);
}

/** The selection, while somebody listens; reported once it stayed the same for two reads. Caller holds gStateMutex. */
static void checkSelection ()
{
	if (gProjectId.empty () || !Events::interested ())
	{
		gSelectionKnown = false;
		return;
	}
	json sel;
	try
	{
		sel = gSelectionScan.read (true);
	}
	catch (const std::exception& e)
	{
        if (!BackgroundRead::interrupted ()) { log ("watch selection: %s", e.what ()); gSelectionScan.reset (); }
		return;
	}
	if (sel.is_null () || sel.contains ("error"))
		return;
	std::string key;
	for (auto& p : sel.value ("parts", json::array ()))
		key += p.value ("id", "") + ",";
	key += "|";
	for (auto& n : sel.value ("notes", json::array ()))
		key += n.value ("id", "") + ",";
	if (!gSelectionKnown)
	{ // first read after somebody started listening: that is the state, not a change
		gSelection = gSelectionPending = key;
		gSelectionKnown = true;
		return;
	}
	if (key == gSelection)
	{
		gSelectionPending = key;
		return;
	}
	if (key != gSelectionPending)
	{
		gSelectionPending = key;
		gSelectionStable = 0;
		return;
	}
	if (++gSelectionStable < 1)
		return;
	gSelection = key;
	json parts = json::array ();
	for (auto& p : sel.value ("parts", json::array ()))
		if (parts.size () < 20)
			parts.push_back (p);
	int notes = sel.value ("note_count", 0);
	bool empty = sel.value ("empty", parts.empty () && notes == 0);
	std::string summary;
	if (empty)
		summary = "The user cleared the selection";
	else
	{
		summary = "The user selected ";
		if (!parts.empty ())
			summary += std::to_string (sel.value ("parts", json::array ()).size ()) + " part(s)";
		if (notes > 0)
			summary += (parts.empty () ? "" : " and ") + std::to_string (notes) + " note(s)";
		std::set<std::string> tracks;
		for (auto& p : sel.value ("parts", json::array ()))
			tracks.insert (p.value ("track_name", ""));
		for (auto& n : sel.value ("notes", json::array ()))
			tracks.insert (n.value ("track_name", ""));
		tracks.erase ("");
		if (!tracks.empty ())
		{
			summary += " on ";
			int i = 0;
			for (auto& t : tracks)
				summary += (i++ ? ", " : "") + t;
		}
		summary += " (get_selection has the ids)";
	}
	Events::emit ("selection.changed", {{"empty", empty}, {"parts", parts}, {"note_count", notes}, {"summary", summary}}, "user");
}

// Root notifications count immediately, independently of completion of a potentially
// dense snapshot. Never silently absorb a hand edit into an asynchronous client baseline.
static void accountNotifications () {
    const auto seen = gExternalNotifications.load ();
    if (seen == gAccountedNotifications) return;
    gHandEdits += seen - gAccountedNotifications;
    if (gClientBaselinePending && !gProjectId.empty ()) {
        auto conflicts = Tools::mayConflict ({}, {}, gProjectId);
        // A root notification has no author. Automation recording can continue
        // after the initiating tool returned. Without a completed baseline we
        // cannot distinguish that from a manual edit; keep undo protection,
        // but do not claim a user action (or silently attribute it to a client).
        Events::emit ("project.edited", {{"by", "unknown"}, {"project", projectRef ()},
            {"observation_gap", true}, {"attribution", "unknown"}, {"may_conflict_with", conflicts},
            {"summary", "The project changed while its baseline was being rebuilt; the source of the change is unknown."}}, "unknown");
    }
    gAccountedNotifications = seen;
}

static void step (long long now, long long& lastProject, long long& lastSelection, long long& nextMixer);

static void loop ()
{
    struct Done { ~Done () { gLoopDone = true; } } done;
    long long lastProject = 0, lastSelection = 0, nextMixer = 0;
    unsigned long long generation = gGeneration.load ();
    bool suspended = true, scanning = false;
    while (gRunning) try {
        std::this_thread::sleep_for (std::chrono::milliseconds (pollDelayMs (scanning)));
        scanning = false;
        if (!allowed () || !Events::interested ()) { suspended = true; gObservedGeneration = ~0ULL; gStage = "suspended"; continue; }
        const auto now = steadyMs ();
        if (Tools::rendering (0) || Introspect::mainThreadState ().silentMs > 1000) continue;
        std::unique_lock<std::timed_mutex> change (Tools::changeMutex (), std::try_to_lock);
        if (!change.owns_lock ()) continue;
        std::unique_lock<std::timed_mutex> l (gStateMutex);
        if (!allowed ()) continue;
        accountNotifications ();
        if (suspended || generation != gGeneration.load ()) {
            const auto currentGeneration = gGeneration.load ();
            if (!gProjectId.empty () && lostObservation (generation != currentGeneration, gWatched != nullptr))
                ++gHandEdits;
            generation = currentGeneration;
            gObservedGeneration = currentGeneration;
            suspended = false;
            gBaseline = gMixer = gMixerPending = nullptr;
            gContentScan.reset (); gSelectionScan.reset ();
            gSelectionKnown = false; gTransport = -1;
            resetMixerScan ();
            gDirty = true; gContentComplete = false;
            lastProject = lastSelection = nextMixer = 0;
        }
        BackgroundRead::Budget budget;
        budget.allowed = [generation] { return allowed () && generation == gGeneration.load () && Events::interested (); };
        BackgroundRead::Scope scope (&budget);
        ++gPasses;
        try { step (now, lastProject, lastSelection, nextMixer); }
        catch (const std::exception& e) { if (!budget.interrupted) log ("watch: %s", e.what ()); }
        catch (...) { log ("watch: unknown exception"); }
        scanning = gContentScan.active ();
        gJobs += budget.jobs;
        if (budget.interrupted) ++gDeferred;
        if (budget.maxJobMs > gMaxUiMs.load ()) gMaxUiMs = budget.maxJobMs;
        l.unlock (); change.unlock ();
        if (budget.prepare && budget.allowed ()) {
            BackgroundRead::Scope metadataOnly (nullptr);
            try { budget.prepare (); }
            catch (const std::exception& e) { log ("watch: dependency discovery: %s", e.what ()); }
        }
    }
    catch (...) {
        log ("watch: failed to read project or settings, retrying");
        scanning = false;
        suspended = true;
        gObservedGeneration = ~0ULL;
        std::this_thread::sleep_for (std::chrono::milliseconds (500));
    }
}

/** one pass of the watcher; caller holds the change lock and gStateMutex */
static void step (long long now, long long& lastProject, long long& lastSelection, long long& nextMixer)
{
	static unsigned nextKind = 0;
	const unsigned first = nextKind++ % 3;
	{
		if (now - lastProject >= 1000)
		{
			lastProject = now;
			checkProject ();
		}
		if (!gProjectId.empty ()) checkTransport ();
		for (unsigned n = 0; n < 3; ++n) {
		BackgroundRead::checkpoint ();
		switch ((first + n) % 3) {
		case 0:
        accountNotifications ();
        if (gClientChanged && now - gClientChangedMs >= 1000) gClientChanged = false;
        if ((gDirty || gClientBaselinePending) && !gProjectId.empty () &&
            (gClientBaselinePending || now - gLastUpdateMs >= 400)) {
            gDirty = false;
            checkContent (gClientBaselinePending || gClientChanged);
        }
		break;
		case 1:
		if (gSelectionScan.active () || now - lastSelection >= 500)
		{
			lastSelection = now;
			checkSelection ();
		}
		break;
		case 2:
		if (now >= nextMixer && !Tools::rendering (1500))
		{
			checkMixer (false, false);
			nextMixer = BackgroundRead::nextPoll (steadyMs (), gMixerIds.is_null () ? 1000 : 0);
		}
		break;
		}
		}
	}
}

/** The state lock for a tool's thread: waits while the watcher works, but not without end when the watcher waits
 *  for a blocked main thread. False: Cubase is blocked (the reason in 'why'). */
static bool lockStateForTool (std::unique_lock<std::timed_mutex>& l, std::string* why = nullptr)
{
	while (!l.try_lock_for (std::chrono::milliseconds (200)))
		if (std::string w = Introspect::mainThreadRefusal (); !w.empty ())
		{
			if (why)
				*why = w;
			return false;
		}
	return true;
}

static bool onMainThread ()
{
#ifdef _WIN32
	return Windows::onUIThread ();
#else
	return pthread_main_np () != 0;
#endif
}

void observeProject ()
{
	if (!gRunning || onMainThread ())
		return;
	std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
	if (!lockStateForTool (l))
		return; // Cubase is blocked: the change itself reports it
	std::string id;
	if (FUnknown* ident = P::projectIdentity (&id, true)) // no project, or not readable now: the watcher finds out
		adoptProject (id, ident);
}

std::unique_lock<std::timed_mutex> lockObservedProject (const std::string& project, const std::function<void ()>& checkCancelled)
{
    if (onMainThread ()) throw std::runtime_error ("arming a review must not wait on Cubase's UI thread");
    BackgroundRead::ReviewActivation activation;
    bool observed = false;
    const auto until = std::chrono::steady_clock::now () + std::chrono::seconds (20);
    while (std::chrono::steady_clock::now () < until)
    {
        checkCancelled ();
        if (!activation.ready (gRunning, Tools::backgroundPaused (), gEnabled, BackgroundRead::clockMs ())) {
            std::this_thread::sleep_for (std::chrono::milliseconds (25));
            continue;
        }
        if (!Events::interested ()) throw std::runtime_error ("review not armed: no event listener");
        if (auto why = Introspect::mainThreadRefusal (); !why.empty ()) throw std::runtime_error (why);
        if (!observed) {
            observeProject ();
            observed = true;
        }
        std::unique_lock<std::timed_mutex> change (Tools::changeMutex (), std::defer_lock);
        if (change.try_lock_for (std::chrono::milliseconds (50)))
        {
            std::unique_lock<std::timed_mutex> state (gStateMutex, std::try_to_lock);
            if (state.owns_lock () && allowed () && gObservedGeneration == gGeneration.load ())
            {
                if (gProjectId != project) throw std::runtime_error ("review not armed: the active project changed");
                if (!gWatched) throw std::runtime_error ("review not armed: project change notifications unavailable");
                if (gContentComplete && !gBaseline.is_null () && !gDirty && !gClientBaselinePending &&
                    !gClientActive && steadyMs () >= gClientUntilMs.load ())
                    return change;
            }
        }
        // The watcher takes the same locks in bounded passes; never hold them while waiting.
        if (change.owns_lock ()) change.unlock ();
        std::this_thread::sleep_for (std::chrono::milliseconds (25));
    }
    throw std::runtime_error ("review not armed: timed out waiting for the observer's complete project baseline; retry when Cubase is idle");
}

void settleClientChange ()
{
	if (onMainThread ())
		return;
	long long wait = 0;
	{
		std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
		if (!lockStateForTool (l))
			return; // Cubase is blocked: its late notifications will not come before it answers anyway
		if (gClientChanged)
			wait = 1000 - (steadyMs () - gClientChangedMs);
	}
	if (wait > 0)
		std::this_thread::sleep_for (std::chrono::milliseconds (std::min (wait + 50, 1100LL)));
}

unsigned long long handEdits (bool withPending)
{
	std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
	if (std::string why; !lockStateForTool (l, &why))
		throw std::runtime_error (why);
    bool pending = withPending && !gProjectId.empty () &&
                   gExternalNotifications.load () != gAccountedNotifications;
	return gHandEdits + (pending ? 1 : 0);
}

static int gRefs = 0; // plug-in instances (start and stop run on the main thread)

void start ()
{
	if (gRefs++ > 0 || gRunning.exchange (true))
		return;
    Events::setHooks (
        [] {
            // Notifications during a long operation belong to that operation even
            // when the previous change's settling window has already expired.
            gClientActive = true;
            std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
            if (!lockStateForTool (l)) return;
            accountNotifications ();
            ++gReadRevision;
            // No host calls here. Multiple edits coalesce into one bounded background rebase.
            gContentScan.reset (); gSelectionScan.reset (); resetMixerScan ();
        },
        [] {
            const auto completed = steadyMs ();
            gClientUntilMs = completed + 1000;
            gClientActive = false; // clear even if the state lock is unavailable
            std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
            if (!lockStateForTool (l)) return;
            ++gReadRevision;
            gClientChangedMs = completed;
            gBaseline = gMixer = gMixerPending = nullptr;
            gContentScan.reset (); gSelectionScan.reset (); resetMixerScan ();
            gClientChanged = gClientBaselinePending = true;
            gContentComplete = false; gDirty = true; gNextContent = 0;
        });
	gLoopDone = false;
	gThread = std::thread (loop);
	log ("watch: started");
}

void stop ()
{
	if (gRefs > 0 && --gRefs > 0)
		return; // another instance still uses the watcher
	if (!gRunning.exchange (false))
		return;
	// stop() runs on Cubase's main thread (terminate); the watcher may be waiting for that thread right now (every
	// Cubase read runs there), so keep its queue running until the watcher has left its loop. Measured in time, not
	// in passes (a pass that handles a job does not sleep); longer than a usual wait, as code left running after the
	// plug-in is unloaded is worse than a slow quit
	auto pumpUntil = [] (const std::function<bool ()>& done, int ms) {
		const auto end = std::chrono::steady_clock::now () + std::chrono::milliseconds (ms);
		while (!done () && std::chrono::steady_clock::now () < end)
#ifdef _WIN32
			Windows::pump ();
#else
			CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, true);
#endif
		return done ();
	};
	while (!pumpUntil ([] { return gLoopDone.load (); }, 30000))
		log ("watch: waiting for watcher before unloading");
	if (gThread.joinable ()) gThread.join ();
	Events::setHooks (nullptr, nullptr);
	// a tool call's before-change hook may hold the state lock while it waits for this thread: keep the main queue
	// running while taking the lock
	std::unique_lock<std::timed_mutex> l (gStateMutex, std::defer_lock);
	pumpUntil ([&l] { return l.owns_lock () || l.try_lock (); }, 30000);
	if (!l.owns_lock ())
	{
		log ("watch: the state stayed locked for 30 s; the dependent is left registered");
		return;
	}
	unwatch (); // the dependent goes before the code does (the reference kept the object valid, open or not)
	log ("watch: stopped");
}

} // namespace CubaseMcp::Watch
