// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Host-independent logic of the server, with known answers: no Cubase, no VST3 SDK, no Apple frameworks.
// Built by tests/portable/CMakeLists.txt (any C++17 compiler) and by the main build on macOS.
#include "tool_contract.h"
#include "project_safety.h"
#include "strict_number.h"
#include "atomic_file.h"
#include "host_safety.h"
#include "tool_arguments.h"
#include "expiring_cache.h"
#include "resolution_state.h"
#include "change_scope.h"
#include "strip_state.h"
#include "audio_analysis.h"
#include "audio_import.h"
#include "automation_shapes.h"
#include "delivery.h"
#include "listening.h"
#include "midi_file.h"
#include "save_plan.h"
#include "recording_setup.h"
#include "mix_review.h"
#include "mix_setup.h"
#include "note_selection.h"
#include "project_workflows.h"
#include "track_layout.h"
#include "audio_regions.h"
#include "review.h"
#include "revert_plan.h"
#include "recovery_snapshot.h"
#include "watch.h"
#include "events.h"
#include "revoice.h"
#include "takes.h"
#include "time_batch.h"
#include "tune_search.h"
#include "variations.h"
#include "vocal.h"
#include "verified_builds.h"
#include "window_choice.h"
#include "edition.h"
#include "host_code.h"
#include "host_image.h"
#include "job_lane.h"
#include "own_question.h"
#include "transport_claims.h"
#include "plugin_inventory.h"

#include <cmath>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <functional>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <string>
#include <vector>

using namespace CubaseMcp;
using json = nlohmann::json;

static std::string temporaryPath (const std::string& suffix)
{
	return (std::filesystem::temp_directory_path () /
	        ("cubase-mcp-unit-" + std::to_string (Listening::processId ()) + suffix)).string ();
}

static int failures = 0;
static void check (const char* name, bool ok, const std::string& detail = "")
{
	failures += !ok;
	printf ("%s %s%s%s\n", ok ? "ok  " : "FAIL", name, detail.empty () ? "" : ": ", detail.c_str ());
}
static std::string thrown (const std::function<void ()>& f)
{
	try
	{
		f ();
	}
	catch (const std::exception& e)
	{
		return e.what ();
	}
	return {};
}

static void hostImage ()
{
	using namespace HostImage;
	check ("host selector: future major is an identity", majorSelector ("99") == 99 && majorFromName (L"Cubase 99.exe") == 99);
	check ("status: host major follows the actual build", majorFromVersion ("99.4.0.93") == 99 && majorFromVersion ("unknown") == 0);
	check ("host selector: malformed and overflowing selectors rejected", majorSelector ("16junk") == 0 && majorSelector ("-1") == 0 && majorSelector ("99999999999999") == 0);

	check ("host name: Cubase versions are not allowlisted", isCubaseExecutable (L"Cubase15.exe") &&
	       isCubaseExecutable (L"Cubase 16.exe") && isCubaseExecutable (L"Cubase 17.exe") &&
	       isCubaseExecutable (L"CUBASE 99.EXE") && isCubaseExecutable (L"Cubase.exe"));
	check ("host name: unrelated applications are rejected", !isCubaseExecutable (L"Cubase MCP.exe") &&
	       !isCubaseExecutable (L"Cubase 16.exe.bak") && !isCubaseExecutable (L"Cubase .exe") &&
	       !isCubaseExecutable (L"Nuendo 16.exe") && !isCubaseExecutable (L""));
	check ("host image: x64", archOf (0x8664, false) == Arch::X64 && archName (Arch::X64) == "x86_64" && platformName (Arch::X64) == "windows-x64");
	check ("host image: Arm64EC has the x64 machine type and hybrid metadata",
	       archOf (0x8664, true) == Arch::Arm64EC && archName (Arch::Arm64EC) == "arm64ec" && platformName (Arch::Arm64EC) == "windows-arm64ec");
	check ("host image: Arm64, with or without hybrid metadata", archOf (0xAA64, false) == Arch::Arm64 && archOf (0xAA64, true) == Arch::Arm64);
	check ("host image: anything else is unknown", archOf (0x14C, false) == Arch::Unknown && archName (Arch::Unknown) == "other");
}

static void jobLanes ()
{
	std::mutex mutex;
	JobLane calls (mutex), anyMode (mutex);
	std::string order;
	calls.push ([&] {
		order += "export(";
		check ("job lane: a later call waits for the running one", calls.runNext () == 0 && order == "export(");
		anyMode.push ([&] {
			order += "cancel";
			anyMode.push ([&] { order += "+look"; });
			anyMode.runNext (); // a job that enters a message loop itself: the next one of its lane waits too
		});
		check ("job lane: the other lane runs inside it and asks for the wakeup it put off", anyMode.runNext () == 1);
		anyMode.runNext ();
		order += ")";
	});
	calls.push ([&] { order += " next"; });
	check ("job lane: the wakeup that came too early is sent again", calls.runNext () == 1);
	check ("job lane: a cancel runs while an export does, a call after it", order == "export(cancel+look)" && !calls.empty ());
	calls.runNext ();
	check ("job lane: in order", order == "export(cancel+look) next" && calls.empty () && calls.runNext () == 0);

	calls.push ([] { throw std::runtime_error ("x"); });
	calls.push ([&] { order = "drained"; });
	calls.push ([&] { order = "dropped"; });
	calls.dropLast ();
	calls.drain ();
	check ("job lane: a failed job does not stop the lane, and draining runs what is queued", order == "drained" && calls.empty () && !calls.running ());
}

static void answerPlan ()
{
	using Step = AnswerPlan::Step;
	AnswerPlan plan;
	std::vector<Step> steps;
	check ("answer plan: the first answer is due at once", plan.due (0));
	plan.answered (5000);
	check ("answer plan: the next one a second later", !plan.due (5000) && !plan.due (5999) && plan.due (6000));
	plan = {};
	for (int i = 0; i < 7; ++i, plan.answered (0))
		steps.push_back (plan.next ());
	check ("answer plan: confirms, then refuses, then leaves the question to the user",
	       steps == std::vector<Step> {Step::Confirm, Step::Confirm, Step::Confirm, Step::Refuse, Step::Refuse, Step::Refuse, Step::Leave});
}

static void transportClaims ()
{
	const TransportClaims::Owner a {"A", "a1"}, b {"B", "b1"};
	const TransportClaims::Window window {2000, -1};
	{
		TransportClaims c;
		check ("transport claims: without a call it was the user", c.take (true, 100, window).client.empty ());
		auto id = c.begin (true, a);
		auto owner = c.take (true, 100, window);
		check ("transport claims: a change seen while the call runs is the client's", owner.client == "A" && owner.connection == "a1");
		c.end (id, true, 200, 0);
		check ("transport claims: one call answers for one change", c.take (true, 300, window).client.empty ());
	}
	{
		TransportClaims c;
		c.end (c.begin (false, a), true, 1000, 0);
		check ("transport claims: a stop never answers for a start", c.take (true, 1100, window).client.empty ());
		check ("transport claims: a change right after the call", c.take (false, 3000, window).client == "A");
	}
	{
		TransportClaims c;
		c.end (c.begin (true, a), true, 1000, 0);
		check ("transport claims: a late change is the user's", c.take (true, 3001, window).client.empty ());
		check ("transport claims: unless the watcher had not looked since", c.take (true, 9000, {2000, 900}).client == "A");
	}
	{
		TransportClaims c;
		c.end (c.begin (true, a), true, 1000, 4000);
		check ("transport claims: a recording starts after its count-in", c.take (true, 6900, window).client == "A");
	}
	{
		TransportClaims c;
		c.end (c.begin (true, a), false, 1000, 0);
		check ("transport claims: a failed call claims nothing", c.take (true, 1100, window).client.empty ());
	}
	{ // play and stop in a row, the watcher sees the start while the stop runs
		TransportClaims c;
		c.end (c.begin (true, a), true, 1000, 0);
		auto stop = c.begin (false, b);
		check ("transport claims: play then stop, the start", c.take (true, 1010, window).client == "A");
		c.end (stop, true, 1050, 0);
		check ("transport claims: play then stop, the stop", c.take (false, 1100, window).client == "B");
	}
	{ // an older call that ends late does not end a newer one's claim
		TransportClaims c;
		auto old = c.begin (true, a);
		c.begin (true, b);
		c.end (old, false, 1000, 0);
		check ("transport claims: the newer call keeps its claim", c.take (true, 1100, window).client == "B");
	}
}

static void hostCode ()
{
	using namespace HostCode;
	const auto arm = Arch::Arm64EC, x64 = Arch::X64;
	// the bytes are those of Cubase Pro 16.0.10.208
	const uint8_t x64Value[8] {0x48, 0x8B, 0x41, 0x58, 0xC3}, x64Address[8] {0x48, 0x8D, 0x41, 0x38, 0xC3};
	const uint8_t x64Forward[8] {0x48, 0x83, 0xC1, 0x38, 0xE9}, x64Jump[8] {0xE9, 0xFB, 0xFF, 0xFF, 0xFF};
	const uint8_t armValue[8] {0x00, 0x2C, 0x40, 0xF9, 0xC0, 0x03, 0x5F, 0xD6}, armAddress[8] {0x00, 0xE0, 0x00, 0x91, 0xC0, 0x03, 0x5F, 0xD6};
	const uint8_t armForward[8] {0x00, 0xE0, 0x00, 0x91, 0xB9, 0x51, 0x12, 0x14}, armJump[8] {0x86, 0x7A, 0x1B, 0x14};
	const uint8_t armCall[8] {0x0C, 0x00, 0x00, 0x94}, armBack[8] {0xFF, 0xFF, 0xFF, 0x17};
	check ("host code: x64 accessors", isAccessor (x64, x64Value, Accessor::Value, 0x58) && isAccessor (x64, x64Address, Accessor::Address, 0x38) &&
	                                       isAccessor (x64, x64Forward, Accessor::Forward, 0x38));
	check ("host code: Arm64EC accessors", isAccessor (arm, armValue, Accessor::Value, 0x58) && isAccessor (arm, armAddress, Accessor::Address, 0x38) &&
	                                           isAccessor (arm, armForward, Accessor::Forward, 0x38));
	check ("host code: another offset or another kind is refused", !isAccessor (arm, armValue, Accessor::Value, 0x50) &&
	                                                                  !isAccessor (arm, armAddress, Accessor::Forward, 0x38) &&
	                                                                  !isAccessor (x64, x64Value, Accessor::Address, 0x58));
	check ("host code: code of the other architecture is refused", !isAccessor (arm, x64Value, Accessor::Value, 0x58) &&
	                                                                  !isAccessor (x64, armValue, Accessor::Value, 0x58) && !branch (arm, x64Jump) &&
	                                                                  !branch (x64, armJump) && !branch (Arch::Unknown, x64Jump));
	check ("host code: branch targets, forwards and backwards", branch (x64, x64Jump) == 0 && branch (arm, armJump) == 0xF98790 - 0x8B9D78 &&
	                                                               branch (arm, armCall) == 0x30 && branch (arm, armBack) == -4);
	check ("host code: a getter is no branch", !branch (arm, armValue) && !branch (x64, x64Value));
}

static void editionFromTitles ()
{
	using CubaseMcp::Edition::fromTitles;
	std::string why;
	check ("edition: Pro from the German application menu", fromTitles ({"Cubase", "Über Cubase Pro", "Cubase Pro ausblenden", "Cubase Pro beenden"}) == "pro");
	check ("edition: Artist from the English menu", fromTitles ({"Cubase", "About Cubase Artist", "Quit Cubase Artist"}) == "artist");
	check ("edition: Elements from a project window", fromTitles ({"Cubase Elements-Projekt - Song", "MixConsole - Song"}) == "elements");
	check ("edition: AI and LE", fromTitles ({"Quit Cubase AI"}) == "ai" && fromTitles ({"Quit Cubase LE"}) == "le");
	check ("edition: 'Cubase Project' is not Pro", fromTitles ({"Cubase Project - Song"}, &why) == "unknown" && !why.empty (), why);
	why.clear ();
	check ("edition: two editions named is unknown", fromTitles ({"Quit Cubase Pro", "About Cubase Artist"}, &why) == "unknown" &&
	                                                     why.find ("more than one") != std::string::npos, why);
	check ("edition: no titles is unknown", fromTitles ({}) == "unknown");
	using CubaseMcp::Edition::fromMenuAndWindows;
	check ("edition: the menu decides, a song named 'Cubase LE demo' does not count",
	       fromMenuAndWindows ({"Quit Cubase Pro"}, {"Cubase Pro-Projekt - Cubase LE demo"}) == "pro");
	check ("edition: without a menu, only the product part of a window title counts",
	       fromMenuAndWindows ({}, {"Cubase Artist Project - Cubase LE demo", "Pool - Cubase LE demo"}) == "artist");
	using CubaseMcp::Edition::lacks;
	check ("edition: Pro and an unknown edition lack nothing", lacks ("pro").empty () && lacks ("unknown").empty () && lacks ("").empty ());
	for (const char* e : {"artist", "elements", "ai", "le"})
		check ((std::string ("edition: ") + e + " lacks Expression Maps, named in the reason").c_str (),
		       lacks (e).size () == 1 && lacks (e)[0].feature == "articulations" &&
		           lacks (e)[0].reason.find ("Cubase " + CubaseMcp::Edition::displayName (e)) != std::string::npos);

	using namespace CubaseMcp::Edition;
	check ("edition limits: Pro and unknown have 16 inserts, 8 sends, no track limit",
	       limits ("pro").inserts == 16 && limits ("").sends == 8 && limits ("unknown").audio == -1 && limits ("pro").group == -1);
	check ("edition limits: Elements 8 inserts, 48 audio, 64 MIDI, 24 instrument, 16 group tracks",
	       limits ("elements").inserts == 8 && limits ("elements").sends == 8 && limits ("elements").audio == 48 &&
	           limits ("elements").midi == 64 && limits ("elements").instrument == 24 && limits ("elements").group == 16);
	check ("edition limits: AI and LE have 4 inserts and 4 sends", limits ("ai").inserts == 4 && limits ("le").sends == 4);
	check ("edition limits: a slot inside the limit is not refused",
	       slotRefusal ("elements", "insert slot", 8).empty () && slotRefusal ("ai", "send", 4).empty ());
	check ("edition limits: no slot is refused for Pro or an unknown edition",
	       slotRefusal ("pro", "insert slot", 16).empty () && slotRefusal ("unknown", "insert slot", 99).empty () &&
	           slotRefusal ("", "send", 99).empty ());
	{
		std::string why = slotRefusal ("elements", "insert slot", 9);
		check ("edition limits: Elements refuses insert slot 9, naming the edition and the count",
		       why.find ("Cubase Elements has 8 insert slots") != std::string::npos && why.find ("Nothing was changed") != std::string::npos);
		why = slotRefusal ("le", "send", 5);
		check ("edition limits: LE refuses send 5", why.find ("Cubase LE has 4 sends") != std::string::npos);
	}
	check ("edition limits: a track below the limit may be added", trackLimitRefusal ("elements", "audio", 47).empty ());
	check ("edition limits: no track limit for FX channels, folders or Pro",
	       trackLimitRefusal ("elements", "fx", 500).empty () && trackLimitRefusal ("elements", "folder", 500).empty () &&
	           trackLimitRefusal ("pro", "audio", 5000).empty () && trackLimitRefusal ("", "midi", 5000).empty ());
	{
		std::string why = trackLimitRefusal ("elements", "instrument", 24);
		check ("edition limits: the 25th instrument track in Elements is refused",
		       why.find ("Cubase Elements allows 24 instrument tracks") != std::string::npos && why.find ("has 24") != std::string::npos);
		check ("edition limits: group tracks are named as group channel tracks",
		       trackLimitRefusal ("artist", "group", 32).find ("32 group channel tracks") != std::string::npos);
	}
}

static void windowChoice ()
{
	using WindowChoice::Candidate;
	constexpr bool doc = true;
	std::vector<Candidate> w = {
	    {12, "Pool - Song", doc, true},
	    {10, "Cubase Pro-Projekt - Song Alt", doc, true},
	    {11, "Cubase Pro-Projekt - Song", doc, true},
	    {13, "MixConsole - Song", doc, true},
	};
	std::string why;
	check ("window: the project window, not the Pool or the mixer", WindowChoice::projectWindow (w, "Song", &why) == 11, why);
	check ("window: 'Song' does not match 'Song Alt'", WindowChoice::projectWindow (w, "Song Alt", &why) == 10, why);
	why.clear ();
	check ("window: a project without a window", WindowChoice::projectWindow (w, "Other", &why) == 0 && why.find ("not found") != std::string::npos, why);
	auto twice = w;
	twice.push_back ({14, "Cubase Pro-Projekt - Song", doc, true});
	why.clear ();
	check ("window: two projects of the same name are ambiguous", WindowChoice::projectWindow (twice, "Song", &why) == 0 && why.find ("two open windows") != std::string::npos, why);
	auto hidden = w;
	hidden[2].visible = false;
	why.clear ();
	check ("window: a hidden project window is not taken, and neither is the Pool or the mixer in its place",
	       WindowChoice::projectWindow (hidden, "Song", &why) == 0 && why.find ("not shown") != std::string::npos, why);
	std::vector<Candidate> poolFirst = {{3, "Pool - Song", doc, true}, {4, "MixConsole - Song", doc, true}, {9, "Cubase Pro Project - Song", doc, true}};
	check ("window: the Pool opened before the project window is still not taken", WindowChoice::projectWindow (poolFirst, "Song") == 9);
	// Synthetic localized title prefixes and nonmonotone native handles. Only
	// the product prefix and complete document name identify the project.
	const std::string song = u8"Pr\u00fcfung - \u6771\u4eac";
	for (const std::string label : {"Project", "Projekt", "Projet", "Proyecto", "Progetto", "Projeto",
	                                u8"\u30d7\u30ed\u30b8\u30a7\u30af\u30c8", u8"\u9879\u76ee", u8"\u041f\u0440\u043e\u0435\u043a\u0442"})
	{
		const std::string title = "Cubase " + label + " - " + song;
		std::vector<Candidate> localized {{377, title, false, true}, {95, title, doc, true},
		                                  {3, "Pool - " + song, doc, true}, {4, title + " A", doc, true}};
		check ("window: localized project title with a compound name", WindowChoice::projectWindow (localized, song) == 95);
		localized.emplace_back (Candidate {36, title, doc, true});
		check ("window: ambiguous localized documents", WindowChoice::projectWindow (localized, song) == 0);
	}
	std::vector<Candidate> panel = {{5, "Cubase Pro-Projekt - Song", false, true}};
	check ("window: only document windows", WindowChoice::projectWindow (panel, "Song") == 0);
	check ("window: no project", WindowChoice::projectWindow (w, "", &why) == 0 && why == "no project is open");

	using WindowChoice::ModalWindow;
	const std::vector<long> before {11, 42};
	std::vector<ModalWindow> modal {{11, false, false}, {42, false, false}, {97, true, true}};
	auto chosen = [&] { return WindowChoice::newModalWindow (modal, before); };
	check ("modal: one active question with project and editor disabled", chosen () == 97);
	modal[2].active = false;
	AnswerPlan unanswered;
	for (int ms = 0; ms < 8000; ms += 150)
		if (chosen () && unanswered.due (ms)) unanswered.answered (ms);
	check ("modal: late activation does not exhaust the answer plan", chosen () == 0 && unanswered.next () == AnswerPlan::Step::Confirm);
	modal[2].active = true;
	check ("modal: the question becomes answerable after activation", chosen () == 97 && unanswered.due (8000));
	modal[2].enabled = false;
	check ("modal: a disabled question is not answered", chosen () == 0);
	modal[2].enabled = true;
	modal[1].enabled = true;
	check ("modal: another enabled window prevents an answer", chosen () == 0);
	modal[1].enabled = false;
	modal.push_back ({98, true, false});
	check ("modal: two new windows are ambiguous", chosen () == 0);
	modal.pop_back ();
	check ("modal: an existing dialog is never answered", WindowChoice::newModalWindow (modal, {11, 42, 97}) == 0);
	check ("modal: no disabled pre-existing window means no modality evidence", WindowChoice::newModalWindow ({{97, true, true}}, {}) == 0);

}

static void noteSelection ()
{
	using NoteSelection::Filter;
	std::vector<NoteSelection::Note> eight;
	for (int i = 0; i < 8; ++i)
		eight.push_back ({"note_" + std::to_string (i), i * 0.5 + 0.04, 40});
	auto ids = [&] (const NoteSelection::Result& r) {
		std::string s;
		for (size_t i : r.selected)
			s += eight[i].id + " ";
		return s;
	};
	auto all = NoteSelection::select (eight, Filter (), -1e18, 1e18, {});
	check ("notes: no filter = all eight", all.selected.size () == 8);
	std::string e = thrown ([&] { NoteSelection::select (eight, Filter {true, {}}, -1e18, 1e18, {}); });
	check ("notes: [] selects nothing and is refused, never the whole track", e.find ("selects no notes") != std::string::npos, e);
	Filter four {true, {"note_1", "note_3", "note_5", "note_7"}};
	auto r4 = NoteSelection::select (eight, four, -1e18, 1e18, {});
	check ("notes: four of eight", r4.selected.size () == 4 && ids (r4) == "note_1 note_3 note_5 note_7 ", ids (r4));
	Filter stale {true, {"note_1", "note_99"}};
	e = thrown ([&] { NoteSelection::select (eight, stale, -1e18, 1e18, {}); });
	check ("notes: a stale id refuses the whole call", e.find ("1 of the 2 given notes") != std::string::npos && e.find ("note_99") != std::string::npos, e);
	e = thrown ([&] { NoteSelection::select (eight, four, 0, 2, {}); });
	check ("notes: a selected note outside [from, to) is reported, not dropped", e.find ("2 of the 4") != std::string::npos, e);
	auto range = NoteSelection::select (eight, Filter (), 1.0, 2.0, {});
	check ("notes: range [1, 2) without a filter", range.selected.size () == 2, ids (range));
	check ("notes: a pitch filter", NoteSelection::select (eight, Filter (), -1e18, 1e18, {36}).selected.empty ());
}

static void regionTests ()
{
	using namespace CubaseMcp;
	json a = {{"id", "a"}, {"track_id", "x"}, {"start", 221}, {"end", 600000}, {"offset", 901}, {"gain", .5},
	          {"muted", false}, {"fade_in", 100}, {"fade_out", 101}, {"pitch_cents", 0}, {"stretch", 1.0}};
	auto b = a;
	b.update ({{"id", "b"}, {"track_id", "y"}, {"offset", 1071}, {"gain", .25}});
	json inv = {{"project_id", "p"}, {"tracks", {"x", "y"}}, {"events", {a, b}}, {"sample_rate", 48000}};
	inv["revision"] = Comp::revision (inv);
	json args = {{"project_id", "p"}, {"revision", inv.at ("revision")}, {"sources", {"a", "b"}},
	             {"regions", json::array ()}, {"curve", "cubase_default"}, {"crossfade_samples", 241}};
	check ("no new gaps leave event identities alone", Comp::regionPlan (inv, args)["unchanged"] == true);
	for (int i = 0; i < 100; ++i)
		args["regions"].push_back ({{"start", 1247 + i * 5000}, {"end", 3104 + i * 5000}, {"gain_db", -18}});
	auto slices = Comp::regionPlan (inv, args).at ("slices");
	check ("linked cleanup covers 100 gaps", slices.size () == 402);
	check ("preserve untouched outside fades", slices[0]["fade_in"] == 100 && slices.back ()["fade_out"] == 101);
	check ("sub-ms cuts and odd native overlap", slices[0]["end"] == 1368 && slices[1]["start"] == 1127);
	check ("relative gain on existing levels", std::abs (slices[1]["gain"].get<float> () - .06294627) < 1e-6);
	bool aligned = true;
	for (size_t i = 0; i < 201; ++i)
	{
		auto& x = slices[i];
		auto& y = slices[i + 201];
		if (x["start"] != y["start"] || x["end"] != y["end"] ||
		    y["offset"].get<int> () - x["offset"].get<int> () != 170) aligned = false;
	}
	check ("linked boundaries retain per-channel offsets", aligned);
	auto rejected = [&] (const json& q) { return !thrown ([&] { Comp::regionPlan (inv, q); }).empty (); };
	auto bad = args;
	bad["sources"][1] = "gone";
	check ("last mic gone before commit", rejected (bad));
	bad = args;
	bad["project_id"] = "other";
	check ("switched project", rejected (bad));
	bad = args;
	bad["regions"][0]["start"] = 248;
	check ("insufficient linked fade handles", rejected (bad));
	bad = args;
	bad["regions"][1]["start"] = 2000;
	check ("overlapping cleanup windows", rejected (bad));
	bad = args;
	bad["curve"] = "unknown";
	check ("no guessed crossfade curve", rejected (bad));
	bad = args;
	bad["trim_start"] = 222;
	check ("cannot move an existing fade", rejected (bad));
	bad = args;
	bad["crossfade_samples"] = 0;
	bad["regions"] = json::array ({{{"start", 600}, {"end", 4000}, {"mute", true}},
	                               {{"start", 5500}, {"end", 9000}, {"fade_in", 10}, {"fade_out", 20}}});
	auto parts = Comp::regionPlan (inv, bad).at ("slices");
	check ("mute and independent fades", parts[1]["muted"] == true && parts[3]["fade_out"] == 20);
	inv["events"][1]["fade_in"] = 99;
	inv["revision"] = Comp::revision (inv);
	check ("fade-only change invalidates complete batch", rejected (args));
	args["revision"] = inv["revision"];
	inv["events"][1]["stretch"] = 1.1;
	check ("reject nonlinear mapping", rejected (args));
}

static void compTests ()
{
	using namespace CubaseMcp;
	auto source = [] (const char* id, const char* track, int priority) {
		return json {{"id", id}, {"track_id", track}, {"start", 0}, {"end", 48000}, {"offset", 101},
		             {"priority", priority}, {"fade_in", 0}, {"fade_out", 0}, {"muted", false},
		             {"stretch", 1.0}, {"pitch_cents", 0}};
	};
	json events = json::array ({source ("a", "t", -1), source ("b", "t", -1)});
	check ("tied priorities stay unresolved", Comp::intervals (events)[0]["active"].is_null ());
	events[1]["priority"] = 3;
	events[1]["start"] = 12000;
	check ("unique winning overlap", Comp::intervals (events)[1]["active"] == "b");
	events[1]["muted"] = true;
	check ("muted takes excluded", Comp::intervals (events).size () == 1);
	events[1]["muted"] = false;
	json inv = {{"tracks", {"t"}}, {"project_id", "p"}, {"sample_rate", 48000}, {"events", events}};
	inv["revision"] = Comp::revision (inv);
	json args = {{"project_id", "p"}, {"revision", inv["revision"]}, {"crossfade_samples", 241},
	             {"segments", json::array ({{{"event", "a"}, {"start", 0}, {"end", 24000}},
	                                       {{"event", "b"}, {"start", 24000}, {"end", 48000}}})}};
	auto map = Comp::plan (inv, args);
	check ("offset and odd centered overlap", map["slices"][1]["offset"] == 11981 && map["slices"][0]["end"] == 24121);
	check ("native priorities exceed every candidate", map["priority"] == 4 && map["mute_sources"].empty ());
	auto refused = [&] (json a) { return !thrown ([&] { Comp::plan (inv, a); }).empty (); };
	auto bad = args;
	bad["project_id"] = "elsewhere";
	check ("reject switched project", refused (bad));
	bad = args;
	bad["revision"] = "old";
	check ("reject stale audio revision", refused (bad));
	bad = args;
	bad["segments"][1]["start"] = 24001;
	check ("reject gaps", refused (bad));
	bad["segments"][1]["start"] = 12000;
	bad["segments"][0]["end"] = 12000;
	check ("reject unavailable handles", refused (bad));
	inv["tracks"] = {"empty", "t"};
	check ("separate sources switch reversibly", Comp::plan (inv, args)["mute_sources"].size () == 2);
	args["segments"][0]["start"] = 100;
	check ("never silence outside a separate comp", refused (args));
	check ("sample round trip", Comp::sample (1234567.0 / 44100, 44100) == 1234567);
}

static void organizerTests ()
{
	using namespace CubaseMcp;
	auto be = [] (uint32_t n) {
		std::string s;
		for (int b = 24; b >= 0; b -= 8) s += char ((n >> b) & 255);
		return s;
	};
	const std::string suffix ("\0\xef\xbb\xbf", 4);
	auto list = be (1) + be (8) + "Kick" + suffix + be (0xff123456);
	auto record = be (16) + "Event Colors" + suffix + list + list + std::string (2, '\0');
	auto file = be (0) + be (uint32_t (record.size ())) + record;
	auto palette = Layout::savedPalette (file);
	check ("read custom saved palette", palette.size () == 1 && palette[0]["name"] == "Kick" && palette[0]["color"] == 0xff123456);
	check ("refuse ambiguous palette", Layout::savedPalette (file + file).is_null ());
	check ("refuse truncated palette", Layout::savedPalette (file.substr (0, file.size () - 1)).is_null ());
	file[file.size () - 3] ^= 1;
	check ("refuse disagreeing palettes", Layout::savedPalette (file).is_null ());
	auto row = [] (const char* id, int pos) {
		return json {{"id", id}, {"name", "Vocals"}, {"type", "folder"}, {"parent_id", nullptr},
		             {"group_channel", false}, {"color", 4293000000u}, {"position", pos}, {"active", nullptr}};
	};
	json rows = json::array ({row ("a", 1), row ("b", 2), row ("c", 3)});
	rows[2]["type"] = "audio";
	rows[2]["active"] = false;
	json args = {{"project_id", "p"}, {"layout", json::array ({{{"id", "c"}, {"parent_id", "a"}, {"name", "Lead"}}})}};
	auto preview = Layout::plan ("p", rows, args);
	check ("plan by ID with duplicate names", preview["steps"][0]["after"]["position"] == 1);
	args["revision"] = preview["revision"];
	check ("validate preview revision", Layout::plan ("p", rows, args) == preview);
	auto refuse = [&] (const json& q) { return !thrown ([&] { Layout::plan ("p", rows, q); }).empty (); };
	rows[1]["color"] = 2;
	check ("manual color invalidates preview", refuse (args));
	args.erase ("revision");
	rows[0]["group_channel"] = true;
	check ("group routing protected", refuse (args));
	rows[0]["group_channel"] = nullptr;
	check ("unknown folder routing protected", refuse (args));
	rows[0]["group_channel"] = false;
	args["project_id"] = "other";
	check ("reject project switch", refuse (args));
	args["project_id"] = "p";
	args["layout"] = json::array ({{{"id", "a"}, {"parent_id", "b"}}, {{"id", "b"}, {"parent_id", "a"}}});
	check ("reject cycle across two changes", refuse (args));
	args["layout"] = json::array ({{{"id", "b"}, {"position", 1}}, {{"id", "a"}, {"position", 1}}});
	check ("reject duplicate position", refuse (args));
	args["layout"][1]["position"] = 2;
	check ("swap siblings", Layout::plan ("p", rows, args)["steps"].size () == 2);
	args["layout"] = json::array ({{{"id", "a"}, {"position", 3}}, {{"id", "b"}, {"position", 2}}});
	check ("keep pinned sibling while moving another", Layout::plan ("p", rows, args)["steps"].size () == 2);
	args["layout"] = json::array ({{{"id", "c"}, {"position", 3}, {"name", "Vocals"}}});
	check ("same layout has no steps", Layout::plan ("p", rows, args)["steps"].empty ());
	json state = {{"active", false}, {"tracks", {"c"}}};
	check ("already inactive", Layout::activation (rows, state).empty ());
	state["active"] = true;
	check ("only change mismatched state", Layout::activation (rows, state) == state["tracks"]);
	rows[2]["active"] = nullptr;
	check ("unknown activation is no toggle", !thrown ([&] { Layout::activation (rows, state); }).empty ());
}

static void projectWorkflows ()
{
	using namespace Workflows;
	check ("only the track toggle uses selection eligibility",
	       actions.at ("toggle_disabled").trackToggle &&
	           std::count_if (actions.begin (), actions.end (), [] (const auto& entry) { return entry.second.trackToggle; }) == 1);
	json targets = json::array ();
	check ("toggle refuses empty selection", !trackToggleRefusal (targets).empty ());
	for (const char* type : {"audio", "midi", "instrument"}) targets.push_back ({{"type", type}});
	check ("toggle accepts recordable tracks together", trackToggleRefusal (targets).empty ());
	for (const char* type : {"folder", "output", "unknown"})
	{
		targets.push_back ({{"type", type}});
		check ("toggle refuses the entire mixed selection", !trackToggleRefusal (targets).empty ());
		targets.erase (targets.end () - 1);
	}
	json tracks = {{{"id", "a"}, {"name", "Bass"}}, {{"id", "b"}, {"name", "Guitar"}}};
	json channels = {{{"id", "a"}, {"track", "Bass"}, {"volume_db", -5}, {"output", "Bus"}, {"mute", true}},
	                 {{"id", "b"}, {"track", "Bus"}, {"volume_db", -1}, {"output", nullptr}}};
	auto steps = plan ("set_mixer", {{"volume_delta_db", 2}}, tracks, channels);
	check ("offset preserves levels", steps[0]["volume_db"] == -3 && steps[1]["volume_db"] == 1 && !steps[0].contains ("volume_delta_db"));
	check ("offset rejects clipping before writes", !thrown ([&] { plan ("set_mixer", {{"volume_delta_db", 8}}, tracks, channels); }).empty ());
	check ("prefix keeps individual names", plan ("update_track", {{"prefix", "A "}}, tracks, {})[1]["name"] == "A Guitar");
	check ("trace follows output", trace (channels, "a")["issues"].size () == 2);
	channels[1]["output"] = "Bass";
	check ("trace breaks cycles", trace (channels, "a")["end"] == "cycle");
	channels.push_back ({{"id", "c"}, {"track", "Bus"}});
	check ("trace refuses ambiguous bus", trace (channels, "a")["end"] == "ambiguous output");
	channels[0]["output"] = "missing";
	check ("trace reports unavailable bus", trace (channels, "a")["end"] == "unresolved output");
	channels[1]["volume_db"] = "-inf";
	check ("offset rejects silence", !thrown ([&] { plan ("set_mixer", {{"volume_delta_db", 1}}, tracks, channels); }).empty ());
	tracks[1]["id"] = "a";
	check ("duplicate target rejected", !thrown ([&] { plan ("update_track", {{"prefix", "A "}}, tracks, {}); }).empty ());
	auto xml = selectionXml ({"A&B", "\"><macro>"});
	check ("selection quotes literal names", xml.find ("A&amp;B") != std::string::npos && xml.find ("&quot;&gt;&lt;macro&gt;") != std::string::npos);
	check ("folder selection avoids track-only predicate", selectionXml ({"Group"}, SelectionKind::UniqueNames).find ("leContainerTypeTarget") == std::string::npos);
	check ("parts and events use a grouped predicate", selectionXml ({"Part"}, SelectionKind::Parts).find ("value=\"3\"") != std::string::npos);
	check ("selection never matches everything", !thrown ([] { selectionXml ({}); }).empty ());
}

static void trackRefs ()
{
	std::vector<std::string> ids = {"trk_a", "trk_b", "trk_c"}, names = {"Bass", "Drums", "Bass"};
	std::vector<long> idx = {1, 2, 3};
	auto byString = [&] (const std::string& s) { return NoteSelection::track (ids, names, idx, s, true, 0, false, "\"" + s + "\""); };
	check ("track: by id", byString ("trk_c") == 2);
	check ("track: a unique name", byString ("Drums") == 1);
	check ("track: by index", NoteSelection::track (ids, names, idx, "", false, 3, true, "3") == 2);
	std::string e = thrown ([&] { byString ("Bass"); });
	check ("track: a shared name is refused with both ids", e.find ("2 tracks are named") != std::string::npos && e.find ("trk_a, trk_c") != std::string::npos, e);
	e = thrown ([&] { byString ("Keys"); });
	check ("track: unknown", e.find ("unknown track") != std::string::npos, e);
}

static void verifiedBuilds ()
{
	const Compat::Verified& v = *std::prev (std::end (Compat::kVerified)); // the latest row: the one named for other versions
	check ("verified: the checked pair", Compat::verifiedFor (true, v.uuid, v.edition, v.extension, v.source) == &v &&
	                                     Compat::verifiedWithOtherVersion (true, v.uuid, v.edition, v.extension, v.source) == nullptr);
	check ("verified: the same Cubase build with a newer extension is not verified", Compat::verifiedFor (true, v.uuid, v.edition, "99.0.0", v.source) == nullptr);
	check ("verified: ... but says which version was", Compat::verifiedWithOtherVersion (true, v.uuid, v.edition, "99.0.0", v.source) == &v);
	check ("verified: the same version number from changed sources is not verified (#43)",
	       Compat::verifiedFor (true, v.uuid, v.edition, v.extension, "000000000000") == nullptr &&
	           Compat::verifiedWithOtherVersion (true, v.uuid, v.edition, v.extension, "000000000000") == &v);
	check ("verified: another Cubase build", Compat::verifiedFor (true, "00000000-0000-0000-0000-000000000000", v.edition, v.extension, v.source) == nullptr &&
	                                         Compat::verifiedWithOtherVersion (true, "00000000-0000-0000-0000-000000000000", v.edition, v.extension, v.source) == nullptr);
	check ("verified: never outside Cubase", Compat::verifiedFor (false, v.uuid, v.edition, v.extension, v.source) == nullptr);
	const char* other = std::string (v.edition) == "artist" ? "elements" : "artist";
	check ("verified: a run in one edition does not verify another",
	       Compat::verifiedFor (true, v.uuid, other, v.extension, v.source) == nullptr &&
	           Compat::verifiedWithOtherVersion (true, v.uuid, other, v.extension, v.source) == &v);
	check ("verified: an unknown edition is verified by no run",
	       Compat::verifiedFor (true, v.uuid, "unknown", v.extension, v.source) == nullptr &&
	           Compat::verifiedFor (true, v.uuid, "", v.extension, v.source) == nullptr);
	for (auto& e : Compat::kVerified)
		check ((std::string ("verified: a known edition in the row of ") + e.version).c_str (),
		       !CubaseMcp::Edition::displayName (e.edition).empty ());
	bool complete = true;
	for (auto& e : Compat::kVerified)
		complete &= *e.version && *e.uuid && *e.extension && *e.commit && *e.date && *e.suite && e.source && std::strlen (e.source) == 12;
	check ("verified: every entry names version, build, extension, commit, date, suite and source hash", complete);
}

/** issue #47's fixtures: 4 s mono at 48 kHz, a 1 s 100 Hz sine at 10000/32768 peak with 10 ms fades */
static Audio::Buffer tone (double startS)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (1, std::vector<float> (4 * 48000, 0.0f));
	const size_t s0 = (size_t)(startS * 48000), len = 48000, fade = 480;
	for (size_t i = 0; i < len; ++i)
	{
		double g = std::min ({1.0, i / (double)fade, (len - 1 - i) / (double)fade});
		b.channels[0][s0 + i] = (float)(g * 10000.0 / 32768.0 * std::sin (2 * M_PI * 100.0 * i / 48000.0));
	}
	return b;
}

static void bandOverlap ()
{
	auto a = Audio::bandFrames (tone (0)), same = Audio::bandFrames (tone (0)), later = Audio::bandFrames (tone (2));
	auto o = Audio::bandOverlap (a, same, "bass");
	check ("overlap: two tones at the same time overlap about 1 s in the bass band", o.seconds > 0.9 && o.seconds < 1.2 && o.fraction > 0.9,
	       std::to_string (o.seconds) + " s, fraction " + std::to_string (o.fraction));
	check ("overlap: the range is where they sound", !o.ranges.empty () && o.ranges[0].from < 0.1 && o.ranges[0].to > 0.9 && o.ranges[0].to < 1.2,
	       o.ranges.empty () ? "" : std::to_string (o.ranges[0].from) + "-" + std::to_string (o.ranges[0].to));
	auto t = Audio::bandOverlap (a, later, "bass");
	check ("overlap: the same tones one second apart do not overlap (they take turns)", t.seconds < 0.15 && t.activeSeconds > 1.8,
	       std::to_string (t.seconds) + " s of " + std::to_string (t.activeSeconds));
	Audio::Buffer quiet;
	quiet.sampleRate = 48000;
	quiet.channels.assign (1, std::vector<float> (4 * 48000, 0.0f));
	auto s = Audio::bandOverlap (a, Audio::bandFrames (quiet), "bass");
	check ("overlap: against silence nothing overlaps", s.seconds == 0 && s.ranges.empty ());
	check ("overlap: a band where neither sounds", Audio::bandOverlap (a, same, "brilliance").activeSeconds == 0);
	check ("overlap: an unknown band", Audio::bandOverlap (a, same, "nope").seconds == 0);
}

/** issue #49: the demo chorus (companion Demo.swift, bars 9-17) as parts starting at the chorus */
namespace V = Variations;
static std::vector<V::Note> demoChorus (const std::string& which)
{
	static const int chords[4][3] = {{45, 48, 52}, {41, 45, 48}, {48, 52, 55}, {43, 47, 50}};
	static const int roots[4] = {33, 29, 36, 31};
	std::vector<V::Note> n;
	int id = 0;
	auto add = [&] (int p, double st, double len, int vel) { n.push_back ({which + std::to_string (++id), p, st, len, vel, 1}); };
	for (int bar = 0; bar < 8; ++bar)
	{
		if (which == "keys")
			for (int p : chords[bar % 4])
				add (p + 12, bar * 4, 4, 85);
		for (int e = 0; e < 8 && which != "keys"; ++e)
		{
			double at = bar * 4 + e * 0.5;
			if (which == "drums")
			{
				add (42, at + (e % 2 ? 1.0 / 6 : 0), 0.25, e % 2 ? 70 : 90);
				if (e == 0 || e == 4)
					add (36, at, 0.25, 110);
				if (e == 2 || e == 6)
					add (38, at, 0.25, 100);
			}
			else
				add (e == 7 ? roots[bar % 4] + 7 : roots[bar % 4], at, 0.45, e % 2 ? 80 : 100);
		}
	}
	return n;
}

static void variations ()
{
	std::vector<V::Bar> bars;
	for (int b = 0; b < 8; ++b)
		bars.push_back ({b * 4.0, 4, 1});
	V::Constraints c;
	c.partLength = 32;
	auto pos = [] (double b) { return std::to_string (b); };
	auto drums = demoChorus ("drums"), keys = demoChorus ("keys"), bass = demoChorus ("bass");
	V::Spec sparse {"sparse", 0.5, 7};
	auto one = V::transform (sparse, drums, bars, c), two = V::transform (sparse, drums, bars, c);
	check ("variations: the same seed gives the same candidate", V::canonical (one.notes) == V::canonical (two.notes) && one.notes.size () < drums.size ());
	V::Spec other = sparse;
	other.seed = 8;
	check ("variations: another seed may choose other onsets, the same amount", V::transform (other, drums, bars, c).notes.size () == one.notes.size ());

	V::Constraints down = c;
	down.lockDownbeats = true;
	V::Spec all {"sparse", 1.0, 1};
	auto s1 = V::transform (all, drums, bars, down);
	V::check (s1, drums, bars, down, pos);
	int downbeats = 0;
	for (auto& n : s1.notes)
		downbeats += std::fmod (n.start, 4.0) == 0;
	check ("variations: sparse 1.0 with downbeats locked keeps exactly the downbeat notes", s1.refused.empty () && downbeats == 16 && s1.notes.size () == 16,
	       std::to_string (s1.notes.size ()));

	{ // #49: a locked position keeps its notes; positions and lengths the part cannot satisfy are refused up front
		V::Constraints at = c;
		double p = drums[1].start;
		at.lockPositions = {p};
		auto s2 = V::transform (all, drums, bars, at);
		V::check (s2, drums, bars, at, pos);
		int kept = 0, there = 0;
		for (auto& n : drums)
			there += std::fabs (n.start - p) < 1e-9;
		for (auto& n : s2.notes)
			kept += std::fabs (n.start - p) < 1e-9;
		check ("variations: sparse 1.0 keeps exactly the notes at a locked position", s2.refused.empty () && kept == there && (int)s2.notes.size () == there,
		       std::to_string (kept) + "/" + std::to_string (there) + " of " + std::to_string (s2.notes.size ()));
		at.lockPositions = {0.123, 40};
		auto why = V::impossible (drums, bars, at, pos);
		check ("variations: a locked position without a note or outside the part is impossible",
		       why.size () >= 3 && why[0].find ("no note starts") != std::string::npos, why.empty () ? "" : why.back ());
		V::Constraints len = c;
		len.minLength = 2, len.maxLength = 1;
		check ("variations: min_length above max_length is impossible", !V::impossible (drums, bars, len, pos).empty ());
		len.minLength = 0, len.maxLength = 0.01;
		auto cand = V::transform (sparse, drums, bars, c);
		V::check (cand, drums, bars, len, pos);
		bool lenRefused = false;
		for (auto& r : cand.refused)
			lenRefused |= r.find ("longer than allowed") != std::string::npos;
		check ("variations: a candidate with notes longer than max_length is refused", lenRefused, cand.refused.empty () ? "" : cand.refused[0]);
	}

	V::Spec ant {"anticipate", 1.0, 1};
	auto a1 = V::transform (ant, keys, bars, c);
	V::check (a1, keys, bars, c, pos);
	int moved = 0, keptEnd = 0, overlaps = 0;
	for (size_t i = 0; i < keys.size (); ++i)
	{
		moved += a1.notes[i].start == keys[i].start - 0.5;
		keptEnd += a1.notes[i].start + a1.notes[i].length == keys[i].start + keys[i].length;
		for (size_t j = 0; j < keys.size (); ++j)
			overlaps += i != j && a1.notes[i].pitch == a1.notes[j].pitch && a1.notes[i].start < a1.notes[j].start &&
			            a1.notes[i].start + a1.notes[i].length > a1.notes[j].start + 1e-9;
	}
	check ("variations: anticipate moves every chord change an eighth earlier (not the first bar), keeping ends, no same-pitch overlap",
	       a1.refused.empty () && moved == 21 && overlaps == 0 && keptEnd >= 16, std::to_string (moved) + " moved, " + std::to_string (keptEnd) + " ends kept");
	auto d1 = V::diff (keys, a1.notes, 8, pos);
	check ("variations: the diff counts 21 moved notes and 7 changed onsets", d1["notes"]["moved"] == 21 && d1["onsets"]["added_count"] == 7 &&
	       d1["onsets"]["removed_count"] == 7 && d1["pitches"]["added"].empty (), d1.dump ().substr (0, 300));
	V::Constraints first = c;
	first.lockFirstOfBar = true;
	auto a2 = V::transform (ant, keys, bars, first);
	check ("variations: with the first notes of each bar locked, nothing is anticipated and it says so",
	       V::canonical (a2.notes) == V::canonical (keys) && !a2.notes_.empty ());

	// a meter change: bars of 4, 3 (3/4), 4: the 3/4 bar's start is a downbeat, its beats are beats
	std::vector<V::Bar> mixed = {{0, 4, 1}, {4, 3, 1}, {7, 4, 1}};
	check ("variations: a 3/4 bar after a 4/4 bar starts a bar", V::weight (mixed, 4) == 4 && V::weight (mixed, 6) == 3 && V::weight (mixed, 7) == 4 &&
	       V::weight (mixed, 6.5) == 2 && V::weight (mixed, 8) == 3);
	std::vector<V::Bar> eighths = {{0, 3, 0.5}}; // 6/8: the beat is an eighth
	check ("variations: in 6/8 the eighths are beats", V::weight (eighths, 0.5) == 3 && V::weight (eighths, 0.25) == 2);
	std::vector<V::Note> waltz = {{"w1", 60, 0, 4, 90, 1}, {"w2", 62, 4, 3, 90, 1}, {"w3", 64, 7, 4, 90, 1}};
	V::Constraints wc;
	wc.partLength = 11;
	auto a3 = V::transform (ant, waltz, mixed, wc);
	check ("variations: anticipating across a meter change lands an eighth before each bar", a3.notes[1].start == 3.5 && a3.notes[2].start == 6.5);

	V::Constraints imp = c;
	imp.low = 70;
	imp.high = 60;
	imp.lockIds = {"gone"};
	auto why = V::impossible (keys, bars, imp, pos);
	check ("variations: a register upside down and a stale lock are impossible", why.size () == 2, std::to_string (why.size ()));
	V::Constraints reg = c;
	reg.low = 60;
	reg.lockIds = {bass[0].id};
	check ("variations: a locked note outside the register is impossible", V::impossible (bass, bars, reg, pos).size () == 1);

	V::Spec custom {"notes"};
	custom.notes = {{"", 48, 0, 1, 90, 1}, {"", 48, 33, 1, 90, 1}, {"", 20, 1, 1, 90, 1}};
	V::Constraints cr = c;
	cr.low = 30;
	auto cc = V::transform (custom, bass, bars, cr);
	V::check (cc, bass, bars, cr, pos);
	check ("variations: a client's notes outside the part or the register are refused", cc.refused.size () == 2, std::to_string (cc.refused.size ()));

	V::Spec dyn {"dynamics", 0.8, 3};
	auto dy = V::transform (dyn, drums, bars, c);
	check ("variations: dynamics keeps the rhythm and changes velocities",
	       V::rhythm (dy.notes) == V::rhythm (drums) && V::diff (drums, dy.notes, 8, pos)["notes"]["velocity_changed"].get<int> () > 0);
	V::Spec cym {"notes"};
	cym.notes = drums;
	for (auto& n : cym.notes)
		if (n.pitch == 42)
			n.pitch = 46, n.velocity = 64;
	check ("variations: open hi-hats for closed ones at other velocities are rhythmically identical",
	       V::rhythm (V::transform (cym, drums, bars, c).notes) == V::rhythm (drums));

	V::Spec space {"sparse", 1.0, 1};
	space.focus = {38};
	space.step = 0.5;
	auto sp = V::transform (space, drums, bars, c);
	int snares = 0, near = 0;
	for (auto& n : sp.notes)
	{
		snares += n.pitch == 38;
		near += n.pitch != 38 && std::fabs (std::fmod (n.start, 2.0) - 1.0) <= 0.5 && n.start != std::floor (n.start / 4) * 4;
	}
	V::Spec half = space;
	half.amount = 0.25;
	auto sh = V::transform (half, drums, bars, c);
	int nearHalf = 0;
	for (auto& n : sh.notes)
		nearHalf += n.pitch == 42 && std::fabs (std::fmod (n.start, 2.0) - 1.0) <= 0.5 + 1e-9 && std::fabs (std::fmod (n.start, 2.0) - 1.0) > 1e-9;
	check ("variations: sparse around the snare keeps every snare and clears around it first", snares == 16 && nearHalf < 16, std::to_string (nearHalf));
}

/** issue #56: synthetic sounds, 3 s at 48 kHz: harmonics (bright) or a sine (dark), plucked (decays) or held */
static Audio::Buffer synthSound (bool bright, bool pluck, double gain = 0.3)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (2, std::vector<float> (3 * 48000, 0.0f));
	for (size_t i = 4800; i < 3 * 48000; ++i)
	{
		double t = (i - 4800) / 48000.0, env = pluck ? std::exp (-t / 0.12) : std::min (1.0, t / 0.005) * (t < 2.0 ? 1.0 : 0.0), v = 0;
		for (int k = 1; k <= (bright ? 24 : 1); ++k)
			v += std::sin (2 * M_PI * 220.0 * k * t) / k;
		b.channels[0][i] = b.channels[1][i] = (float)(gain * env * v / (bright ? 2.5 : 1.0));
	}
	return b;
}

/** issue #54's and #62's fixtures: 3 s stereo at 48 kHz, a 440 Hz tone at 'gainDb' below -12 dBFS, plus noise (a
 *  synthesizer that varies from render to render) of the given level and seed */
static Audio::Buffer synth (double gainDb, double noise = 0, unsigned seed = 1, double seconds = 3)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	const size_t n = (size_t)(seconds * 48000);
	b.channels.assign (2, std::vector<float> (n, 0.0f));
	const double g = std::pow (10.0, (gainDb - 12.0) / 20.0);
	uint32_t x = seed * 2654435761u + 1;
	for (size_t i = 0; i < n; ++i)
	{
		x = x * 1664525u + 1013904223u;
		double r = ((x >> 8) / 16777216.0 - 0.5) * 2 * noise;
		double v = g * std::sin (2 * M_PI * 440.0 * i / 48000.0);
		b.channels[0][i] = (float)(v + r);
		b.channels[1][i] = (float)(0.9 * v - r);
	}
	return b;
}

static void soundDescriptors ()
{
	auto bp = Audio::describeSound (synthSound (true, true)), bq = Audio::describeSound (synthSound (true, true, 0.02)),
	     dp = Audio::describeSound (synthSound (false, true)), ds = Audio::describeSound (synthSound (false, false)),
	     bs = Audio::describeSound (synthSound (true, false));
	check ("sounds: a gain change alone (-23.5 dB) is no difference", Audio::soundDistance (bp, bq) < 0.15, std::to_string (Audio::soundDistance (bp, bq)));
	std::vector<std::string> why;
	double d = Audio::soundDistance (bp, dp, &why);
	check ("sounds: bright against dark is a clear difference, said as 'darker'", d > 1 && !why.empty () && why[0].rfind ("darker", 0) == 0,
	       std::to_string (d) + " " + (why.empty () ? "" : why[0]));
	why.clear ();
	Audio::soundDistance (dp, ds, &why);
	check ("sounds: a note held 2 s against a pluck has a longer decay (until it stops)", !why.empty () && why[0].find ("longer decay") != std::string::npos &&
	       ds.decayS > 1.9 && ds.decayS < 2.1 && !dp.sustained,
	       why.empty () ? "" : why[0]);
	check ("sounds: the pluck falls 20 dB in about 0.28 s (tau 0.12 s: 0.12 * ln 10)", dp.decayS > 0.24 && dp.decayS < 0.32, std::to_string (dp.decayS));
	check ("sounds: brightness is the centre of the spectrum", bp.centroidHz > 2 * dp.centroidHz && dp.centroidHz > 150 && dp.centroidHz < 300,
	       std::to_string (bp.centroidHz) + " / " + std::to_string (dp.centroidHz));
	// the nearest to a dark pluck among a bright pluck, a dark held note and a quiet dark pluck: the quiet dark pluck
	auto quiet = Audio::describeSound (synthSound (false, true, 0.01));
	double a = Audio::soundDistance (dp, bp), b = Audio::soundDistance (dp, ds), c = Audio::soundDistance (dp, quiet);
	check ("sounds: ranking prefers the same sound at another level over a different sound", c < a && c < b && c < 0.15,
	       std::to_string (a) + " " + std::to_string (b) + " " + std::to_string (c));
	check ("sounds: the bright held sound is far from the dark pluck in two respects", Audio::soundDistance (dp, bs) > Audio::soundDistance (dp, bp));
	Audio::Buffer silent;
	silent.sampleRate = 48000;
	silent.channels.assign (1, std::vector<float> (48000, 0.0f));
	check ("sounds: silence has no descriptors", !Audio::describeSound (silent).valid && !std::isfinite (Audio::soundDistance (dp, Audio::describeSound (silent))));
}

//--- revoicing (issue #53) ----------------------------------------------------------------------
static V::Reading chosen (const std::string& name, double from, double to, const char* source = "chosen")
{
	V::Reading r;
	V::parseChord (name, r);
	r.start = from, r.end = to, r.source = source;
	return r;
}

/** the estimate for each chord onset of a part, as the tool makes it (context: other notes sounding with it) */
static std::vector<V::Reading> estimates (const std::vector<V::Note>& part, const std::vector<Music::Note>& context, double partLength)
{
	std::vector<Music::Note> all = context;
	for (auto& n : part)
		all.push_back ({n.pitch, n.start, n.start + n.length, n.velocity, n.channel});
	std::vector<V::Reading> out;
	auto gs = V::groups (part);
	for (size_t i = 0; i < gs.size (); ++i)
	{
		double from = part[gs[i].front ()].start, to = i + 1 < gs.size () ? part[gs[i + 1].front ()].start : partLength;
		out.push_back (V::inferred (Music::chordIn (all, from, to), from, to));
	}
	return out;
}

static bool sameNote (const V::Note& a, const V::Note& b)
{
	return a.id == b.id && a.pitch == b.pitch && a.start == b.start && a.length == b.length && a.velocity == b.velocity && a.channel == b.channel;
}

static const V::Note* byId (const std::vector<V::Note>& n, const std::string& id)
{
	for (auto& x : n)
		if (x.id == id)
			return &x;
	return nullptr;
}

static void revoicing ()
{
	auto pos = [] (double b) { return std::to_string (b); };
	std::vector<V::Bar> bars;
	for (int b = 0; b < 4; ++b)
		bars.push_back ({b * 4.0, 4, 1});
	V::Constraints c;
	c.partLength = 16;
	V::RevoiceSpec close;

	V::Reading r;
	check ("revoice: chord names parse (Am7/C, C6, F#m7b5, Bb/D)", V::parseChord ("Am7/C", r) && r.root == 9 && r.bass == 0 && r.tones.size () == 4 &&
	       V::parseChord ("C6", r) && r.tones[3] == 9 && V::parseChord ("F#m7b5", r) && r.root == 6 && V::parseChord ("Bb/D", r) && r.bass == 2 && !V::parseChord ("H7", r));

	// a crowded C chord under a vocal: bass C2, inner E3 G3 C4 D4?, top E4; with the outer voices locked
	std::vector<V::Note> crowd = {{"b", 48, 0, 4, 90, 1}, {"i1", 64, 0, 4, 80, 1}, {"i2", 65, 0, 4, 81, 1}, {"i3", 67, 0, 4, 82, 1}, {"t", 76, 0, 4, 100, 1}};
	auto rv = V::revoice (close, crowd, bars, c, {chosen ("C", 0, 16)}, pos);
	V::check (rv, crowd, bars, c, pos);
	bool tonesOnly = true, between = true, timing = true;
	std::set<int> pcs, pitches;
	for (size_t i = 0; i < rv.notes.size (); ++i)
	{
		int p = rv.notes[i].pitch;
		tonesOnly = tonesOnly && (p % 12 == 0 || p % 12 == 4 || p % 12 == 7);
		between = between && (i == 0 || i == 4 || (p > 48 && p < 76));
		timing = timing && rv.notes[i].start == crowd[i].start && rv.notes[i].length == crowd[i].length && rv.notes[i].velocity == crowd[i].velocity;
		pcs.insert (p % 12);
		pitches.insert (p);
	}
	check ("revoice: a crowded C chord gets chord tones only, between the kept bass and top, timing and velocity as played",
	       rv.refused.empty () && tonesOnly && between && timing && pitches.size () == 5 && pcs.size () == 3 && sameNote (rv.notes[0], crowd[0]) &&
	           sameNote (rv.notes[4], crowd[4]),
	       rv.detail.dump ().substr (0, 400));
	check ("revoice: the bar explanation names the moved voices and the kept outer voices",
	       rv.detail["voices_moved"].get<int> () >= 1 && rv.detail["bars"][0]["chords"][0]["kept"].size () == 2 && rv.detail["bars"][0]["chords"][0]["source"] == "chosen");

	// inversions: C/E stays in first inversion (the bass is kept), the inner voices cover C and G
	std::vector<V::Note> inv = {{"b", 52, 0, 4, 90, 1}, {"i1", 53, 0, 4, 80, 1}, {"i2", 55, 0, 4, 80, 1}, {"t", 67, 0, 4, 100, 1}};
	auto ri = V::revoice (close, inv, bars, c, {chosen ("C/E", 0, 16)}, pos);
	std::set<int> ipc;
	for (auto& n : ri.notes)
		ipc.insert (n.pitch % 12);
	check ("revoice: an inversion keeps its bass and gets the missing chord tones", ri.notes[0].pitch == 52 && ipc.count (0) && ipc.count (4) && ipc.count (7) &&
	       ipc.size () == 3, ri.detail.dump ().substr (0, 300));

	// a sustained top line: E4 held over two chords; under it C, then Am; the held note stays, the inner voices below it
	std::vector<V::Note> held = {{"top", 76, 0, 8, 100, 1}, {"b1", 48, 0, 4, 90, 1}, {"x1", 60, 0, 4, 80, 1}, {"x2", 62, 0, 4, 80, 1},
	                             {"b2", 45, 4, 4, 90, 1}, {"y1", 59, 4, 4, 80, 1}, {"y2", 62, 4, 4, 80, 1}, {"y3", 65, 4, 4, 80, 1}};
	auto rh = V::revoice (close, held, bars, c, {chosen ("C", 0, 4), chosen ("Am", 4, 8)}, pos);
	V::check (rh, held, bars, c, pos);
	bool below = true, amTones = true;
	for (size_t i = 5; i < 8; ++i)
	{
		below = below && rh.notes[i].pitch < 76 && rh.notes[i].pitch > 45;
		int pc = rh.notes[i].pitch % 12;
		amTones = amTones && (pc == 9 || pc == 0 || pc == 4);
	}
	check ("revoice: a sustained top line stays exactly and the chord under it stays below it", sameNote (rh.notes[0], held[0]) && below && amTones &&
	       rh.detail["bars"][1]["chords"][0]["kept"][0].get<std::string> ().find ("held") != std::string::npos,
	       rh.detail.dump ().substr (0, 500));

	// C6 or Am7/C: the keys play C2 ... C4 over a pad holding E G A; the estimate is ambiguous and nothing moves until a
	// reading is chosen; C6 wants the third (E), Am7/C the seventh (G)
	std::vector<V::Note> amb = {{"b", 48, 0, 4, 90, 1}, {"m", 60, 0, 4, 80, 1}, {"t", 72, 0, 4, 100, 1}};
	std::vector<Music::Note> pad = {{64, 0, 4, 70, 2}, {67, 0, 4, 70, 2}, {69, 0, 4, 70, 2}};
	auto est = estimates (amb, pad, 16);
	auto ra = V::revoice (close, amb, bars, c, est, pos);
	auto& row = ra.detail["bars"][0]["chords"][0];
	check ("revoice: C6 versus Am7/C is ambiguous and stays as played, with both readings", V::canonical (ra.notes) == V::canonical (amb) &&
	       row.contains ("readings") && row["readings"].dump ().find ("C6") != std::string::npos && row["readings"].dump ().find ("Am7/C") != std::string::npos,
	       row.dump ());
	auto r6 = V::revoice (close, amb, bars, c, V::mergeReadings ({chosen ("C6", 0, 16)}, {}, est), pos);
	auto r7 = V::revoice (close, amb, bars, c, V::mergeReadings ({chosen ("Am7/C", 0, 16)}, {}, est), pos);
	check ("revoice: with C6 chosen the free voice is the third, with Am7/C the seventh", r6.notes[1].pitch % 12 == 4 && r7.notes[1].pitch % 12 == 7 &&
	       r7.detail["bars"][0]["chords"][0]["estimate"] == "C6",
	       std::to_string (r6.notes[1].pitch) + " " + std::to_string (r7.notes[1].pitch) + " " + r7.detail["bars"][0]["chords"][0].dump ());

	// a modulation: C G | D A (from C major to D major), voiced low and muddy: the estimates follow the new key, the
	// moved inner voices take F# and C#
	std::vector<V::Note> mod;
	int chords[4][5] = {{36, 40, 43, 48, 72}, {31, 35, 38, 43, 71}, {38, 42, 45, 50, 69}, {33, 37, 40, 45, 69}};
	for (int b = 0; b < 4; ++b)
		for (int k = 0; k < 5; ++k)
			mod.push_back ({"m" + std::to_string (b) + std::to_string (k), chords[b][k], b * 4.0, 4, 90, 1});
	auto rm = V::revoice (close, mod, bars, c, estimates (mod, {}, 16), pos);
	V::check (rm, mod, bars, c, pos);
	bool fsharp = false, csharp = false, noNaturals = true;
	int movedLate = 0;
	for (size_t i = 10; i < 20; ++i)
	{
		movedLate += rm.notes[i].pitch != mod[i].pitch;
		fsharp = fsharp || (rm.notes[i].pitch % 12 == 6 && rm.notes[i].pitch != mod[i].pitch);
		csharp = csharp || (rm.notes[i].pitch % 12 == 1 && rm.notes[i].pitch != mod[i].pitch);
		noNaturals = noNaturals && rm.notes[i].pitch % 12 != 5 && rm.notes[i].pitch % 12 != 0;
	}
	check ("revoice: after a modulation the moved voices follow the new key (F#, C#, no F or C)", rm.refused.empty () && movedLate > 0 && fsharp && csharp &&
	       noNaturals && rm.detail["bars"][2]["chords"][0]["chord"] == "D" && rm.detail["bars"][3]["chords"][0]["chord"] == "A",
	       rm.detail["bars"].dump ().substr (0, 900));

	// authored harmony that differs from the estimate: the notes say C, the chord track says Am
	std::vector<V::Note> au = {{"b", 48, 0, 4, 90, 1}, {"i1", 64, 0, 4, 80, 1}, {"i2", 67, 0, 4, 80, 1}, {"t", 76, 0, 4, 100, 1}};
	auto ae = estimates (au, {}, 4);
	auto ra2 = V::revoice (close, au, bars, c, V::mergeReadings ({}, {chosen ("Am", 0, 4, "authored")}, ae), pos);
	bool hasA = false;
	for (auto& n : ra2.notes)
		hasA = hasA || n.pitch % 12 == 9;
	auto& arow = ra2.detail["bars"][0]["chords"][0];
	check ("revoice: an authored chord wins over the estimate and says what the estimate was", hasA && arow["source"] == "authored" && arow["chord"] == "Am" &&
	       arow["estimate"] == "C", arow.dump ());

	// an impossible register: two voices, a range of two semitones without two chord tones
	V::RevoiceSpec narrow;
	narrow.low = 70, narrow.high = 71;
	auto rn = V::revoice (narrow, crowd, bars, c, {chosen ("C", 0, 16)}, pos);
	check ("revoice: an impossible range leaves the chord as played and says why", V::canonical (rn.notes) == V::canonical (crowd) &&
	       rn.detail["unsatisfied"].get<int> () == 1 && rn.detail["bars"][0]["chords"][0]["unchanged"].get<std::string> ().find ("no room") != std::string::npos,
	       rn.detail.dump ().substr (0, 300));
	V::RevoiceSpec upside;
	upside.low = 80, upside.high = 60;
	check ("revoice: a range upside down is refused", !V::revoice (upside, crowd, bars, c, {chosen ("C", 0, 16)}, pos).refused.empty ());

	// locked notes stay identical: an inner voice by id, the outer voices, every one of them in every field
	V::Constraints lc = c;
	lc.lockIds = {"i2"};
	auto rl = V::revoice (close, crowd, bars, lc, {chosen ("C", 0, 16)}, pos);
	V::check (rl, crowd, bars, lc, pos);
	check ("revoice: locked notes remain identical (id, pitch, start, length, velocity, channel)", rl.refused.empty () && sameNote (*byId (rl.notes, "i2"), crowd[2]) &&
	       sameNote (*byId (rl.notes, "b"), crowd[0]) && sameNote (*byId (rl.notes, "t"), crowd[4]) && rl.detail["retained"]["locked_notes"] == 1,
	       rl.detail.dump ().substr (0, 300));
	V::RevoiceSpec open;
	open.voicing = "open";
	auto ro = V::revoice (open, crowd, bars, c, {chosen ("C", 0, 16)}, pos);
	int span = 0;
	for (size_t i = 1; i < 4; ++i)
		span = std::max (span, 76 - ro.notes[i].pitch);
	check ("revoice: open spreads the inner voices over more than an octave below the top", ro.refused.empty () && span > 12, std::to_string (span));
	// minimal movement: the same chord twice in a row gets the same voicing
	std::vector<V::Note> twice = crowd;
	for (auto n : crowd)
		n.id += "2", n.start = 4, twice.push_back (n);
	auto rt = V::revoice (close, twice, bars, c, {chosen ("C", 0, 16)}, pos);
	bool same = true;
	for (size_t i = 0; i < 5; ++i)
		same = same && rt.notes[i].pitch == rt.notes[i + 5].pitch;
	check ("revoice: a repeated chord keeps its voicing (no needless movement)", same);
}

//--- combining takes (issue #52) ----------------------------------------------------------------
static bool cleanTake (const std::vector<V::Note>& n, std::string& why)
{
	for (size_t i = 0; i < n.size (); ++i)
	{
		if (!(n[i].length > 0))
			return why = "a note without length", false;
		for (size_t j = 0; j < n.size (); ++j)
			if (i != j && n[i].pitch == n[j].pitch && n[i].channel == n[j].channel && n[i].start <= n[j].start && n[j].start < n[i].start + n[i].length - 1e-9)
				return why = "the same pitch twice at " + std::to_string (n[j].start), false;
	}
	return true;
}

static void combining ()
{
	auto pos = [] (double b) { return std::to_string (b); };
	std::vector<V::Bar> bars;
	for (int b = 0; b < 8; ++b)
		bars.push_back ({b * 4.0, 4, 1});
	auto keys = demoChorus ("keys");
	V::Donor B {"B", keys}, C {"C", {}};
	for (auto n : keys) // take C: the same chords an octave up, and a pickup into bar 5 that holds into it
		n.id = "", n.pitch += 12, C.notes.push_back (n);
	C.notes.push_back ({"", 69, 15.5, 1.0, 95, 1}); // A3 pickup, held over the bar line
	B.notes.push_back ({"held", 69, 12, 4, 80, 1});  // B holds A3 through bar 4
	const auto bCopy = V::canonical (B.notes), cCopy = V::canonical (C.notes);

	auto last4 = V::barPattern (bars, 4, 4, 0, 1);
	check ("combine: 'the last beat of every fourth bar' is beat 4 of bars 4 and 8", last4.size () == 2 && last4[0].first == 15 && last4[0].second == 16 &&
	       last4[1].first == 31);
	std::vector<V::TakeRange> ranges;
	for (auto& [f, t] : last4)
		ranges.push_back ({f, t, 0, "C"});
	auto k = V::combine (B, {C}, ranges, bars, 32, {}, pos);
	std::string why;
	check ("combine: B with the last beat of every fourth bar from C has no double trigger and no hanging note", k.refused.empty () && cleanTake (k.notes, why), why);
	check ("combine: the parent takes are not changed", V::canonical (B.notes) == bCopy && V::canonical (C.notes) == cCopy);
	int fromC = 0, outside = 0;
	for (auto& n : k.notes)
	{
		bool inRange = (n.start >= 15 && n.start < 16) || (n.start >= 31 && n.start < 32);
		fromC += inRange;
		outside += !inRange && n.pitch > 72;
	}
	check ("combine: only notes starting in the ranges come from C", fromC == 1 && outside == 0, std::to_string (fromC));
	const V::Note* heldNote = byId (k.notes, "held");
	check ("combine: a note sustained into a range ends where the same pitch starts from the other take", heldNote && heldNote->length == 3.5,
	       heldNote ? std::to_string (heldNote->length) : "missing");
	auto& j0 = k.detail["joins"][0];
	check ("combine: the joins are listed with a loop range and what to listen for", k.detail["joins"].size () == 3 && j0["from_take"] == "B" &&
	       j0["to_take"] == "C" && j0.contains ("check") && j0["loop"].size () == 2,
	       k.detail["joins"].dump ().substr (0, 500));
	// the pickup: C's A3 at 15.5 holds into bar 5 and ends where B plays A3 again at 16
	V::Donor B2 = B;
	B2.notes.push_back ({"down", 69, 16, 1, 90, 1});
	auto k2 = V::combine (B2, {C}, {{15, 16, 0, "C"}}, bars, 32, {}, pos);
	const V::Note* pickup = nullptr;
	for (auto& n : k2.notes)
		if (n.start == 15.5)
			pickup = &n;
	check ("combine: a pickup before the chorus ends where the chorus plays its pitch (no double trigger)", pickup && pickup->length == 0.5 && cleanTake (k2.notes, why),
	       pickup ? std::to_string (pickup->length) : why);
	check ("combine: the bars are attributed to their takes", k.detail["bars_from_other_takes"].size () == 2 && k.detail["bars_from_other_takes"][0]["takes"].size () == 2);

	// a meter change: 4/4, 3/4, 4/4: the last beat of the 3/4 bar is its third beat
	std::vector<V::Bar> mixed = {{0, 4, 1}, {4, 3, 1}, {7, 4, 1}};
	auto lm = V::barPattern (mixed, 2, 2, 0, 1);
	check ("combine: across a meter change the last beat of a 3/4 bar is beat 3", lm.size () == 1 && lm[0].first == 6 && lm[0].second == 7);

	// an empty donor passage: the range becomes rests and says so
	V::Donor E {"E", {{"", 60, 0, 1, 90, 1}}};
	auto ke = V::combine (B, {E}, {{4, 8, 0, "E"}}, bars, 32, {}, pos);
	int inBar2 = 0;
	for (auto& n : ke.notes)
		inBar2 += n.start >= 4 && n.start < 8;
	check ("combine: an empty passage of the donor becomes rests and is flagged", inBar2 == 0 && ke.detail["ranges"][0].contains ("empty"));

	// the sustain pedal down at a join is flagged; controllers are never combined
	std::vector<V::Control> pedal = {{14, "cc", 64, 127}};
	auto kp = V::combine (B, {C}, {{15, 16, 0, "C"}}, bars, 32, pedal, pos);
	check ("combine: the sustain pedal held across a join is flagged", kp.detail["joins"][0]["check"].dump ().find ("pedal") != std::string::npos);
	std::vector<V::Control> bent = {{14, "pitchbend", 0, 0.4}};
	auto kb = V::combine (B, {C}, {{15, 16, 0, "C"}}, bars, 32, bent, pos);
	check ("combine: pitch bend off centre at a join is flagged", kb.detail["joins"][0]["check"].dump ().find ("pitch bend") != std::string::npos);
	// expression: the part keeps CC11 at 40, the donor was played at 110: a level jump at the join (#52)
	V::Donor Cx = C;
	Cx.controls = {{0, "cc", 11, 110}};
	auto kx = V::combine (B, {Cx}, {{15, 16, 0, "C"}}, bars, 32, {{0, "cc", 11, 40}}, pos);
	check ("combine: an expression (CC11) jump at a join is flagged", kx.detail["joins"][0]["check"].dump ().find ("expression (CC11)") != std::string::npos,
	       kx.detail["joins"][0]["check"].dump ());
	auto ky = V::combine (B, {Cx}, {{15, 16, 0, "C"}}, bars, 32, {{0, "cc", 11, 105}}, pos);
	check ("combine: a small CC11 difference is not flagged", ky.detail["joins"][0]["check"].dump ().find ("CC11") == std::string::npos);

	// requests that cannot be combined are explained before anything is made
	auto bad = V::combine (B, {C}, {{4, 9, 0, "C"}, {8, 12, 0, "C"}, {30, 40, 0, "C"}, {2, 3, 5, "X"}}, bars, 32, {}, pos);
	check ("combine: overlapping, out-of-bounds and unknown ranges are refused with reasons", bad.refused.size () == 3, std::to_string (bad.refused.size ()));
	V::Donor part {"prt_x", {}};
	part.from = 8, part.to = 16;
	check ("combine: a range outside the donor part is refused", V::combine (B, {part}, {{4, 8, 0, "prt_x"}}, bars, 32, {}, pos).refused.size () == 1);
}

static uint32_t be32At (const std::string& s, size_t o)
{
	return (uint32_t)(unsigned char)s[o] << 24 | (uint32_t)(unsigned char)s[o + 1] << 16 | (uint32_t)(unsigned char)s[o + 2] << 8 | (unsigned char)s[o + 3];
}

static void previews ()
{
	check ("base64: known vectors", Audio::base64 ("") == "" && Audio::base64 ("f") == "Zg==" && Audio::base64 ("fo") == "Zm8=" &&
	                                    Audio::base64 ("foobar") == "Zm9vYmFy");
	// a WAV excerpt reads back as the same tone
	auto t = synth (0);
	std::string wav = Audio::wav16 (t);
	std::string path = temporaryPath ("-wav16.wav");
	FILE* f = fopen (path.c_str (), "wb");
	fwrite (wav.data (), 1, wav.size (), f);
	fclose (f);
	auto back = Audio::read (path);
	check ("native export: PCM16 cannot pass as float32", !Audio::fileFormat (path).floatWave32 () &&
	       Audio::fileFormat (path).sampleFormat == "int16");
	remove (path.c_str ());
	double maxErr = 0;
	for (size_t c = 0; c < 2; ++c)
		for (size_t i = 0; i < t.frames (); ++i)
			maxErr = std::max (maxErr, std::fabs ((double)back.channels[c][i] - t.channels[c][i]));
	check ("wav16: 16-bit excerpt reads back (rate, channels, samples within one step)",
	       back.sampleRate == 48000 && back.channels.size () == 2 && back.frames () == t.frames () && maxErr < 1.0 / 32767, std::to_string (maxErr));
	check ("wav16: mono folds the channels", Audio::wav16 (t, true).size () == 44 + t.frames () * 2);
	// PNG structure: signature, IHDR, palette, chunk CRCs (the pixels are decoded by tests/media_test.py with zlib)
	std::string p = Audio::waveformPng (t, 300, 80, {{0.0, "1"}, {1.5, "2"}});
	bool sig = p.compare (0, 8, "\x89PNG\r\n\x1a\n") == 0;
	check ("png: signature and IHDR size", sig && p.compare (12, 4, "IHDR") == 0 && be32At (p, 16) == 300 && be32At (p, 20) == 80 && p[24] == 8 && p[25] == 3);
	check ("png: ends with IEND", p.size () > 12 && p.compare (p.size () - 8, 4, "IEND") == 0);
	Audio::SpectrogramInfo info;
	std::string sp = Audio::spectrogramPng (t, 200, 128, {}, info);
	check ("spectrogram: PNG of the asked size, 20 Hz to 20 kHz, -100..0 dB", be32At (sp, 16) == 200 && be32At (sp, 20) == 128 && info.fromHz == 20 &&
	                                                                         info.toHz == 20000 && info.floorDb == -100 && info.fftSize == 2048);
	Audio::Buffer silence = synth (0);
	for (auto& c : silence.channels)
		std::fill (c.begin (), c.end (), 0.0f);
	std::string sil = Audio::waveformPng (silence, 400, 100);
	check ("png: silence compresses to a few hundred bytes", sil.size () < 600, std::to_string (sil.size ()));
	int calls = 0;
	std::string why = thrown ([&] { Audio::spectrogramPng (t, 400, 64, {}, info, [&] { return ++calls > 2; }); });
	check ("spectrogram: a cancelled request stops between columns", why == "cancelled" && calls == 3, why);
	why = thrown ([&] { Audio::waveformPng (t, 400, 64, {}, [] { return true; }); });
	check ("waveform: a cancelled request stops", why == "cancelled", why);
}

static void renderVariation ()
{
	auto an = [] (const Audio::Buffer& b) { return Audio::analyze (b); };
	auto same = an (synth (0));
	auto v = Audio::variation ({same, same, same}, {{{"identical", true}}, {{"identical", true}}});
	check ("variation: identical renders spread 0 and pass the null test",
	       v["metrics"]["integrated_lufs"]["spread"] == 0.0 && v["null_test"]["identical"] == true && v["metrics"]["integrated_lufs"]["values"].size () == 3);
	check ("variation: band levels and stereo are measured", v["metrics"].contains ("band_mid_db") && v["metrics"].contains ("stereo_correlation"));
	auto louder = Audio::classify (v, an (synth (1.0)));
	check ("variation: a 1 dB gain change is larger than the spread of identical renders",
	       louder["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread" && louder["metrics"]["true_peak_dbtp"]["verdict"] == "larger_than_spread",
	       louder["metrics"]["integrated_lufs"].dump ());
	check ("variation: ... and the correlation of a gain change stays within", louder["metrics"]["stereo_correlation"]["verdict"] == "within_spread");
	auto again = Audio::classify (v, same);
	check ("variation: the same render again is within the spread", again["summary"]["larger_than_spread"].empty () && again["summary"]["insufficient"].empty ());
	auto two = Audio::classify (Audio::variation ({same, same}), an (synth (1.0)));
	check ("variation: two passes are insufficient evidence for anything outside", two["metrics"]["integrated_lufs"]["verdict"] == "insufficient");
	// a synthesizer that varies: noise of another seed in every pass
	std::vector<json> varying;
	for (unsigned s = 1; s <= 4; ++s) // and a level that drifts by up to 0.15 dB, like a free-running LFO
		varying.push_back (an (synth (0.15 * ((int)(s % 3) - 1), 0.02 * (1 + 0.1 * s), s)));
	auto vv = Audio::variation (varying, {{{"identical", false}, {"difference_db", -20.0}}});
	double spread = vv["metrics"]["integrated_lufs"]["spread"];
	auto fifth = Audio::classify (vv, an (synth (0, 0.025, 9)));
	check ("variation: a varying synth has a spread, and a fifth unchanged render is not called a change",
	       spread >= 0.2 && vv["metrics"]["band_brilliance_db"]["spread"].get<double> () > 0 && fifth["summary"]["larger_than_spread"].empty (),
	       std::to_string (spread) + " " + fifth["summary"].dump ());
	check ("variation: its null test is flagged as no evidence", vv["null_test"]["identical"] == false && fifth["notes"].dump ().find ("null test") != std::string::npos);
	auto big = Audio::classify (vv, an (synth (3.0, 0.02, 9)));
	check ("variation: a 3 dB change on the varying synth is larger than its spread", big["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread",
	       big["metrics"]["integrated_lufs"].dump ());
	// silence: loudness is not measurable, said so
	Audio::Buffer quiet = synth (0);
	for (auto& c : quiet.channels)
		std::fill (c.begin (), c.end (), 0.0f);
	auto sv = Audio::variation ({an (quiet), an (quiet), an (quiet)});
	check ("variation: silence lists loudness as unavailable with a reason",
	       sv["unavailable"].contains ("integrated_lufs") && !sv["metrics"].contains ("integrated_lufs") &&
	           sv["unavailable"]["integrated_lufs"]["reason"].get<std::string> ().find ("silent") != std::string::npos,
	       sv["unavailable"].dump ().substr (0, 200));
	auto cs = Audio::classify (sv, an (synth (0)));
	check ("variation: against a silent baseline loudness is unavailable, not a change",
	       cs["metrics"]["integrated_lufs"]["verdict"] == "unavailable");
	auto cm = Audio::classify (v, an (Audio::slice (synth (0), 0, 3)));
	Audio::Buffer mono = synth (0);
	mono.channels.resize (1);
	auto cmono = Audio::classify (v, an (mono));
	check ("variation: a mono render reports the stereo metrics as unavailable", cmono["metrics"]["stereo_correlation"]["verdict"] == "unavailable" &&
	                                                                                  cm["metrics"]["stereo_correlation"]["verdict"] == "within_spread");
}

static void listening ()
{
	namespace L = Listening;
	// issue #54: when a baseline applies
	L::BaselineKey b {"prj_1", 10, 20, "", "r1", "c1", 3};
	L::BaselineKey now = b;
	now.content = "c2"; // the edit being judged
	check ("baseline: a content edit is what is judged, it does not invalidate", L::staleReason (b, now).empty ());
	now.from = 10.5;
	check ("baseline: another range invalidates", L::staleReason (b, now).find ("range") != std::string::npos);
	now = b, now.tracks = "[\"Bass\"]";
	check ("baseline: other tracks invalidate", !L::staleReason (b, now).empty ());
	now = b, now.routing = "r2";
	check ("baseline: another plug-in or send invalidates", L::staleReason (b, now).find ("plug-ins") != std::string::npos);
	now = b, now.project = "prj_2";
	check ("baseline: another project invalidates", L::staleReason (b, now) == "another project is open");
	now = b, now.handEdits = 4;
	check ("baseline: a hand edit during the passes invalidates it", L::changedDuring (b, now).find ("by hand") != std::string::npos);
	now = b, now.content = "c2";
	check ("baseline: a parameter change during the passes invalidates it", !L::changedDuring (b, now).empty () && L::changedDuring (b, b).empty ());
	json cs = {{"trk_1", {{"track", "Synth"}, {"inserts", {{{"slot", 1}, {"plugin", "EQ"}, {"bypass", false}}}}, {"sends", json::array ()},
	                     {"strip", {{{"slot", 1}, {"module", "Comp"}, {"params", {{{"name", "Ratio"}, {"value", "4:1"}}}}}}}, {"eq", {{"on", true}}}}}};
	json knob = cs;
	knob["trk_1"]["strip"][0]["params"][0]["value"] = "8:1";
	json bypass = cs;
	bypass["trk_1"]["inserts"][0]["bypass"] = true;
	check ("baseline: routing ignores knobs and keeps plug-ins and bypass",
	       L::routingOf (cs) == L::routingOf (knob) && L::routingOf (cs) != L::routingOf (bypass));
	// issue #64: watched parameters
	json before = {{"plugin", "Filter"}, {"params", {{{"index", 0}, {"name", "Cutoff"}, {"value", "1.2 kHz"}, {"normalized", 0.5}},
	                                                 {{"index", 1}, {"name", "Resonance"}, {"value", "10 %"}, {"normalized", 0.1}}}}};
	json swept = before;
	swept["params"][0]["value"] = "3.4 kHz", swept["params"][0]["normalized"] = 0.7;
	auto pb = L::paramsOf (before), ps = L::paramsOf (swept);
	auto ch = L::paramChanges (pb, ps);
	check ("watch: a filter sweep is one change, in the plug-in's units",
	       ch["count"] == 1 && ch["changed"][0]["before"] == "1.2 kHz" && ch["changed"][0]["now"] == "3.4 kHz" && ch["changed"][0]["normalized_change"] == 0.2,
	       ch.dump ());
	check ("watch: an unchanged sound has no changes", L::paramChanges (pb, pb)["count"] == 0);
	check ("watch: still moving between two reads", L::motion (pb, ps) == L::Motion::Moving && L::motion (ps, ps) == L::Motion::Settled);
	json other = {{"params", {{{"index", 0}, {"name", "Drive"}, {"value", "0"}, {"normalized", 0}}}}};
	check ("watch: a replaced plug-in is not the same plug-in", !L::samePlugin (pb, L::paramsOf (other)) && L::samePlugin (pb, ps));
	json metered = before;
	metered["params"].push_back ({{"index", 2}, {"name", "OutVu Max"}, {"value", "-18.9"}, {"normalized", 0.11}, {"read_only", true}});
	json playing = metered;
	playing["params"][2]["value"] = "-6.0", playing["params"][2]["normalized"] = 0.5;
	check ("watch: a meter (read-only parameter) is not watched, so playback is no change",
	       L::paramsOf (metered).size () == 2 && L::paramChanges (L::paramsOf (metered), L::paramsOf (playing))["count"] == 0);
	json lane = swept;
	lane["params"][0]["automated"] = true;
	auto lc = L::paramChanges (pb, L::paramsOf (lane));
	check ("watch: a changed parameter with an automation lane is marked, and noted only while the track reads",
	       lc["changed"][0].value ("automated", false) && !L::automatedNote (lc, true).empty () && L::automatedNote (lc, false).empty () &&
	           L::automatedNote (ch, true).empty (),
	       lc.dump ());
	json shown = before;
	shown["params"].push_back ({{"index", 2}, {"name", "Show Spectrum"}, {"value", "Off"}, {"normalized", 0}, {"display_only", true}});
	check ("watch: a display switch (Show Spectrum) is not watched", L::paramsOf (shown).size () == 2);
	// issue #51: auditions
	std::vector<L::Take> t = {{"a", -14.0, -1.0, 8, 48000, 2}, {"b", -11.0, 0.5, 8, 48000, 2}, {"c", -16.5, -3.0, 8, 48000, 2}};
	auto m = L::matchLevels (t);
	check ("audition: every take turned down to the quietest, never up", m.matched && m.gainDb[0] == -2.5 && m.gainDb[1] == -5.5 && m.gainDb[2] == 0,
	       m.note);
	t.push_back ({"d", std::nullopt, std::nullopt, 6, 44100, 1});
	auto m2 = L::matchLevels (t);
	auto notes = L::compatibility (t);
	std::string all;
	for (auto& n : notes)
		all += n + " | ";
	check ("audition: a silent take plays unchanged, and lengths, rates, channels and silence are explained",
	       m2.gainDb[3] == 0 && notes.size () == 4 && all.find ("'d' is silent") != std::string::npos && all.find ("8.000") != std::string::npos, all);
	check ("audition: level matching off says so", !L::matchLevels (t, false).matched && L::matchLevels (t, false).gainDb == std::vector<double> (4, 0.0));
	auto p1 = L::shuffle (5, 42), p2 = L::shuffle (5, 42), p3 = L::shuffle (5, 43);
	auto sorted = p1;
	std::sort (sorted.begin (), sorted.end ());
	check ("audition: the shuffle is a permutation, fixed by its seed", p1 == p2 && sorted == std::vector<int> ({0, 1, 2, 3, 4}) && p1 != p3);
	bool moved = true;
	for (uint64_t seed = 1; seed < 200 && moved; ++seed)
		for (size_t n = 2; n <= 8 && moved; ++n)
		{
			auto prev = L::shuffle (n, seed * 7 + n), next = L::reorder (prev, seed);
			auto s1 = prev, s2 = next;
			std::sort (s1.begin (), s1.end ()), std::sort (s2.begin (), s2.end ());
			for (size_t i = 0; i < n; ++i)
				moved = moved && next[i] != prev[i];
			moved = moved && s1 == s2;
		}
	check ("audition round: every take moves to another place (2 to 8 takes), the takes stay the same", moved);
	check ("audition round: two takes swap", L::reorder ({1, 0}, 5) == std::vector<int> ({0, 1}));
	// takes 0, 1, 2; take 3 is a control of take 0
	std::vector<int> ctl = {-1, -1, -1, 0};
	check ("audition round: a vote for a control counts for its source", L::preferredSource ({3, 3, 1}, ctl) == 0);
	check ("audition round: a tie or no vote has no preference", L::preferredSource ({1, 2}, ctl) == -1 && L::preferredSource ({}, ctl) == -1);
	check ("audition round: the same take in every round is stable", L::roundsVerdict ({0, 0}) == "stable" && L::roundsVerdict ({2, -1, 2}) == "stable");
	check ("audition round: another take in another round is unstable", L::roundsVerdict ({0, 1}) == "unstable");
	check ("audition round: fewer than two clear rounds is too few", L::roundsVerdict ({0, -1}) == "too_few" && L::roundsVerdict ({}) == "too_few");
	{ // the words of a sung line
		namespace V = CubaseMcp::Vocal;
		auto s = V::syllables ("When the morn-ing comes, - ne-ver-more!");
		check ("vocal: syllables split at spaces and hyphens, a word that goes on keeps its hyphen, a lone - holds",
		       s == std::vector<std::string> {"When", "the", "morn-", "ing", "comes", "-", "ne-", "ver-", "more"});
		check ("vocal: hyphens at the edges of a word join nothing", V::syllables ("-go go- a--b") == std::vector<std::string> {"go", "go", "a-", "b"});
		std::vector<V::Note> hold = {{0, 0.99, 60, "go"}, {1, 1, 62, "-"}, {2, 0.5, 64, "on"}, {3, 1, 65, "now"}, {5, 1, 65, "-"}};
		check ("vocal: a held syllable touches the note before",
		       V::holdSyllables (hold) == 2 && hold[0].length == 1 && hold[2].length == 0.5 && hold[3].length == 2);
		std::vector<V::Note> line = {{0, 1, 60, "la"}, {1, 1, 62, "la"}, {2, 2, 64, "sing"}};
		check ("vocal: a single line has no overlap", V::firstOverlap (line) == -1);
		auto chord = line;
		chord[1].start = 0.5;
		check ("vocal: overlapping notes are found", V::firstOverlap (chord) == 1);
	}
}

static void delivery ()
{
	using namespace Delivery;
	Audio::Buffer signal;
	signal.sampleRate = 44100;
	signal.channels.assign (2, std::vector<float> (4410, .125f));
	check ("delivery: reject converted previews and missing rates",
	       !nativeRate (48000, 44100) && !nativeRate (44100, 48000) && !nativeRate (0, 0) && !nativeRate (48000, 0));
	for (int hz : {44100, 48000, 88200, 96000, 192000})
		check ("delivery: exact native clock", nativeRate (hz, hz), std::to_string (hz));
	auto copy = signal;
	Audio::sumAligned (copy, signal);
	check ("delivery: float stem sum does not mutate the print", copy.channels[1][120] == .25f && signal.channels[1][120] == .125f);
	bool mismatch = false;
	copy.sampleRate = 48000;
	try { Audio::sumAligned (copy, signal); } catch (const std::runtime_error&) { mismatch = true; }
	check ("delivery: no summing different clocks", mismatch);
	check ("delivery: an encoder message that is not UTF-8 becomes valid text (bytes as ?), UTF-8 kept",
	       validUtf8 ("fail (\xff\xfe\x01x) \xc3\xa4\xe2\x82\xac \xc3 \xed\xa0\x80") == "fail (???x) \xc3\xa4\xe2\x82\xac ? ???" &&
	           json (validUtf8 ("\xc0\xaf\xf8")).dump ().size () > 0,
	       validUtf8 ("fail (\xff\xfe\x01x)"));
	using nlohmann::json;
	std::vector<Track> t = {{"trk_1", "Drums", "instrument", 1}, {"trk_2", "Bass", "audio", 2}, {"trk_3", "Lead Vocal", "audio", 3},
	                        {"trk_4", "Keys", "midi", 4},       {"trk_5", "Reverb", "fx", 5},    {"trk_6", "Vox", "audio", 6},
	                        {"trk_7", "Vox", "audio", 7, true}, {"trk_8", "Band", "folder", 8}};
	Version full, voice, minus;
	voice.fullMix = minus.fullMix = false;
	voice.ids = {"trk_1"};
	minus.ids = {"trk_2", "trk_3", "trk_6"};
	const auto whole = partition (full, t, {"trk_1"});
	check ("delivery: mix, solo and minus reuse the same print keys without muted channels",
	       whole == Parts {{"trk_2", "trk_3", "trk_6"}, {"trk_1"}} &&
	       partition (voice, t, {"trk_1"}) == Parts {whole.back ()} &&
	       partition (minus, t, {"trk_1"}) == Parts {whole.front ()});
	std::vector<std::string> setErr;
	auto p = plan (t, json::parse (R"([{"name": "Full mix"}, {"name": "Instrumental", "without": ["Lead Vocal", "trk_6", 7]},
	                                   {"name": "Backing", "without": ["lead vocal"], "gain_db": -3}])"), "My: Song", setErr);
	check ("delivery: three versions, no set errors", p.size () == 3 && setErr.empty ());
	check ("delivery: the full mix solos nothing", p[0].fullMix && p[0].ids.empty () && p[0].errors.empty ());
	check ("delivery: file names without characters a file system refuses", p[0].file == "My_ Song - Full mix.wav", p[0].file);
	check ("delivery: the instrumental plays every audio and instrument track but the vocals",
	       p[1].ids == std::vector<std::string> ({"trk_1", "trk_2"}) && p[1].leftOut.size () == 3 && p[1].errors.empty (),
	       std::to_string (p[1].ids.size ()));
	bool midiWarned = false;
	for (auto& w : p[1].warnings)
		midiWarned = midiWarned || w.find ("Keys") != std::string::npos;
	check ("delivery: MIDI tracks are not soloed and named in a warning", midiWarned);
	check ("delivery: a name matches ignoring case; gain kept", p[2].ids.size () == 5 - 1 && p[2].gainDb == -3, std::to_string (p[2].ids.size ()));
	p = plan (t, json::parse (R"([{"name": "Vocals", "tracks": ["Vox"]}])"), "", setErr);
	check ("delivery: a name shared by two tracks is ambiguous and names their ids",
	       p[0].errors.size () == 1 && p[0].errors[0].find ("trk_6, trk_7") != std::string::npos, p[0].errors.empty () ? "" : p[0].errors[0]);
	p = plan (t, json::parse (R"([{"name": "Keys", "tracks": ["Keys", "Band"]}, {"name": "keys"}, {"name": "X", "tracks": ["trk_7"]},
	                             {"name": "Y", "tracks": ["Drums"], "without": ["Bass"]}, {"name": "Z", "without": ["Reverb"]}])"), "", setErr);
	check ("delivery: MIDI and folder tracks have no channel to solo", p[0].errors.size () == 2, std::to_string (p[0].errors.size ()));
	// listening views (issue #75): the same membership, at most six, no gain, every error gathered before rendering
	{
		std::vector<std::string> ve;
		auto v = contextViews (t, json::parse (R"([{"name": "Full"}, {"name": "Vocal alone", "tracks": ["Lead Vocal"]},
		                                           {"name": "Minus vocal", "without": ["Lead Vocal"]}])"), ve);
		check ("views: full mix, a solo and a mix-minus resolve by id", ve.empty () && v.size () == 3 && v[0].fullMix &&
		       v[1].ids == std::vector<std::string> ({"trk_3"}) && v[2].leftOut == std::vector<std::string> ({"Lead Vocal"}) &&
		       std::find (v[2].ids.begin (), v[2].ids.end (), "trk_3") == v[2].ids.end ());
		ve.clear ();
		v = contextViews (t, json::parse (R"([{"name": "A", "tracks": ["Nope"]}, {"name": "B", "gain_db": -6}, {"name": "C", "tracks": ["Vox"]}])"), ve);
		std::string all;
		for (auto& e : ve)
			all += e + " | ";
		check ("views: a missing track, gain_db and an ambiguous name are all reported, with the view's name",
		       all.find ("view 'A': tracks: no track named 'Nope'") != std::string::npos && all.find ("'gain_db' is not a view option") != std::string::npos &&
		           all.find ("view 'C'") != std::string::npos && all.find ("ambiguous") != std::string::npos, all);
		ve.clear ();
		contextViews (t, json::parse (R"([{"name":"1"},{"name":"2"},{"name":"3"},{"name":"4"},{"name":"5"},{"name":"6"},{"name":"7"}])"), ve);
		check ("views: at most six", ve.size () == 1 && ve[0].find ("1 to 6") != std::string::npos);
		ve.clear ();
		v = contextViews (t, json::parse (R"([{"name": "Muted", "tracks": ["trk_7"]}])"), ve);
		check ("views: an already muted source is a warning, not an error", ve.empty () && !v[0].warnings.empty ());
		ve.clear ();
		contextViews (t, json::parse (R"([{"name": "Same"}, {"name": "same"}])"), ve);
		check ("views: two views with the same name are refused", ve.size () == 1, std::to_string (ve.size ()));
	}
	check ("delivery: two versions writing the same file are refused", p[1].errors.size () == 1, std::to_string (p[1].errors.size ()));
	check ("delivery: a muted track is a warning, not an error", p[2].errors.empty () && p[2].warnings.size () == 1);
	check ("delivery: tracks and without together are refused", !p[3].errors.empty ());
	check ("delivery: 'without' an FX channel is refused (leave out what feeds it)", !p[4].errors.empty ());
	setErr.clear ();
	plan (t, json::array (), "", setErr);
	check ("delivery: an empty set is refused", setErr.size () == 1);

	// gain-only variation, written and read back; a decoded copy delayed by 100 samples is found
	Audio::Buffer b;
	b.sampleRate = 48000;
	b.channels.assign (2, std::vector<float> (48000 * 2));
	uint32_t seed = 1;
	for (size_t i = 0; i < b.frames (); ++i)
	{
		seed = seed * 1664525u + 1013904223u;
		float v = 0.3f * (float)std::sin (2 * M_PI * 440 * i / 48000.0) + 0.1f * ((seed >> 8) / 8388608.0f - 1.0f);
		b.channels[0][i] = b.channels[1][i] = v;
	}
	std::string path = temporaryPath ("-gain.wav");
	Audio::writeFloatWav (path, Audio::withGain (b, -6));
	check ("native export: IEEE float32 at 48 kHz", Audio::fileFormat (path).floatWave32 () && Audio::fileRate (path) == 48000);
	auto back = Audio::read (path);
	auto r0 = Audio::analyze (b), r1 = Audio::analyze (back);
	check ("delivery: gain_db -6 written as float reads back 6 dB quieter, same length",
	       back.frames () == b.frames () && std::fabs (r1["loudness"]["integrated_lufs"].get<double> () - r0["loudness"]["integrated_lufs"].get<double> () + 6) < 0.05);
	check ("native export: preserve sub-16-bit detail", back.channels == Audio::withGain (b, -6).channels);
	if (auto* f = fopen (path.c_str (), "r+b"))
	{
		fseek (f, 20, SEEK_SET);
		fputc (1, f); // same width and block alignment but integer encoding
		fclose (f);
	}
	check ("native export: PCM32 cannot pass as float32", Audio::fileFormat (path).sampleFormat == "int32" &&
	       !Audio::fileFormat (path).floatWave32 ());
	std::remove (path.c_str ());
	Audio::Buffer late = b;
	for (auto& ch : late.channels)
	{
		ch.insert (ch.begin (), 100, 0.0f);
		ch.resize (b.frames ());
	}
	auto c = Audio::compareDecoded (b, r0, late);
	check ("delivery: a decoded copy 100 samples late is found by cross-correlation", c["delay_samples"] == 100 && c["match"].get<double> () > 0.99, c.dump ());
	Audio::Buffer hot = Audio::withGain (b, 9);
	auto h = Audio::compareDecoded (b, r0, hot);
	check ("delivery: a decoded copy over full scale clips", h["clips"] == true && h["loudness_change_lu"].get<double> () > 8, h.dump ().substr (0, 200));
}

/** Three equal takes; behind the end of their levels lies loud leftover memory that must not be read. */
static void vocalPasses ()
{
	std::vector<Audio::VocalContour> takes;
	takes.reserve (3);
	for (int i = 0; i < 3; ++i)
	{
		Audio::VocalContour take;
		take.rate = 48000, take.frames = 96000, take.channels = 1;
		take.pitch.assign (200, 220.);
		take.level.assign (210, 1e6);
		std::fill (take.level.begin (), take.level.begin () + 200, .1);
		take.level.resize (200);
		takes.push_back (std::move (take)); // a copy would lose the spare capacity
	}
	auto v = Audio::vocalConsistency (takes, {{"integrated_lufs", {{"spread", 0.}}}, {"centroid_hz", {{"spread", 0.}, {"mean", 220.}}}});
	bool aligned = v["pairs"].size () == 3;
	for (auto& pair : v["pairs"])
		aligned = aligned && pair.value ("envelope_lag_ms", -1) == 0;
	check ("vocal consistency: equal takes are consistent without a time offset", v["status"] == "consistent" && aligned, v.dump ());
}

static void review ()
{
	using namespace Review;
	auto ev = [] (uint64_t seq, const char* name, long long ms, bool user = true, bool track = false) {
		return Event {seq, name, user, ms, track, false};
	};
	Part a {"prt_a", "midi", 0, 2, "h1", 4, false}, a2 {"prt_a", "midi", 0, 2, "h2", 5, false}, b {"prt_b", "midi", 2, 4, "h3", 8, false};
	Snapshot before {{"prt_a", a}};

	Tracker play; // ordinary playback: start, stop, nothing edited
	play.feed (ev (1, "transport.started", 1000));
	play.feed (ev (2, "transport.stopped", 9000));
	check ("review: playback that only ended is nothing to review", play.state (20000) == "idle" && play.playbackOnly == 1, play.state (20000));

	Tracker loop; // loop recording: edits while running (two takes), then the stop
	loop.feed (ev (1, "transport.started", 1000));
	loop.feed (ev (2, "project.edited", 5000, true, true));
	check ("review: while the transport runs with new material it waits", loop.state (5100) == "recording", loop.state (5100));
	loop.feed (ev (3, "project.edited", 9000, true, true));
	loop.feed (ev (4, "transport.stopped", 9500));
	check ("review: right after the stop it settles first", loop.state (10000) == "settling", loop.state (10000));
	check ("review: then it is ready", loop.state (11100) == "ready", loop.state (11100));
	Part take2 {"prt_c", "midi", 2, 4, "h4", 8, false};
	auto d = diff (before, {{"prt_a", a}, {"prt_b", b}, {"prt_c", take2}});
	auto p = provenance (d, loop);
	check ("review: two new parts while running are a loop recording", d.fresh.size () == 2 && p["kind"] == "recording" &&
	       p["why"].get<std::string> ().find ("takes") != std::string::npos, p.dump ());

	Tracker take; // Cubase writes the take as the transport stops
	take.feed (ev (1, "transport.started", 1000));
	take.feed (ev (2, "transport.stopped", 8000));
	take.feed (ev (3, "project.edited", 8400, true, true));
	check ("review: a take written with the stop is not ordinary playback", take.playbackOnly == 0 && take.editsWithStop == 1);
	p = provenance (diff (before, {{"prt_a", a}, {"prt_b", b}}), take);
	check ("review: ... and a new part then is a recording", p["kind"] == "recording", p.dump ());

	Tracker quick; // a manual edit immediately after stopping playback: existing notes changed
	quick.feed (ev (1, "transport.started", 1000));
	quick.feed (ev (2, "transport.stopped", 8000));
	quick.feed (ev (3, "project.edited", 8600, true, true));
	p = provenance (diff (before, {{"prt_a", a2}}), quick);
	check ("review: an edit right after a stop that changed an existing part is uncertain", p["kind"] == "uncertain", p.dump ());

	Tracker edit; // stopped, an edit later
	edit.feed (ev (1, "project.edited", 30000, true, true));
	p = provenance (diff (before, {{"prt_a", a2}}), edit);
	check ("review: changed while stopped is an edit", edit.state (32000) == "ready" && p["kind"] == "edit", p.dump ());

	Tracker own; // the assistant's own edits, renders, other tracks, a client's playback: ignored
	own.feed (ev (1, "project.edited", 1000, false, true));
	own.feed (ev (2, "transport.started", 2000, false));
	own.feed (ev (3, "transport.stopped", 3000, false));
	own.feed (ev (4, "render.finished", 3000, false));
	own.feed (ev (5, "project.edited", 4000, true, false));
	own.feed (ev (6, "mixer.changed", 4000));
	check ("review: own edits, renders, a client's playback and other tracks start no review", own.state (60000) == "idle" && own.clientEdits == 1 && own.ignored == 5,
	       std::to_string (own.ignored));

	Tracker dup; // a replay after a reconnection repeats events
	dup.feed (ev (1, "transport.started", 1000));
	dup.feed (ev (2, "project.edited", 2000, true, true));
	dup.feed (ev (3, "transport.stopped", 3000));
	dup.feed (ev (2, "project.edited", 2000, true, true));
	dup.feed (ev (3, "transport.stopped", 3000));
	check ("review: duplicate events count once", dup.editsDuringRun == 1 && dup.userRuns == 1);

	Tracker gap; // an interrupted event stream: judged by content, provenance uncertain
	gap.truncated = true;
	p = provenance (diff (before, {{"prt_a", a}, {"prt_b", b}}), gap);
	check ("review: missed events make the origin uncertain", gap.state (99999) == "ready" && p["kind"] == "uncertain", p.dump ());

    Tracker uncertain;
    uncertain.feed (Event {1, "project.edited", false, 30000, true, false, true});
    p = provenance (diff (before, {{"prt_a", a2}}), uncertain);
    check ("review: unknown-source content is not swallowed as a client edit",
           uncertain.clientEdits == 0 && !uncertain.userChanged () && uncertain.state (32000) == "ready" && p["kind"] == "uncertain");
    check ("events: unknown author matches neither user nor client subscriptions",
           !Events::originMatches ("unknown", "user") && !Events::originMatches ("unknown", "client") &&
           Events::originMatches ("unknown", "unknown") && Events::originMatches ("unknown", "any"));
    check ("events: named clients and real user edits retain their subscriptions",
           Events::originMatches ("assistant A", "client") && Events::originMatches ("user", "user") &&
           !Events::originMatches ("assistant A", "unknown"));
	Tracker sw;
	sw.feed (ev (1, "project.opened", 1000));
	check ("review: a project switch stops watching", sw.state (2000) == "stopped");
	Tracker del;
	del.feed (Event {1, "project.edited", true, 1000, true, true});
	check ("review: a deleted track stops watching", del.state (2000) == "stopped");
	check ("review: nothing changed by content gives an empty diff", diff (before, before).fresh.empty () && diff (before, before).changed.empty ());
}

static void automationShapes ()
{
	namespace A = Automation;
	std::vector<A::Point> ramp = {{0, 0.2}, {10, 0.8}};
	check ("automation: linear between points", std::fabs (*A::valueAt (ramp, 5) - 0.5) < 1e-12);
	check ("automation: first value before, last after", *A::valueAt (ramp, -3) == 0.2 && *A::valueAt (ramp, 12) == 0.8);
	check ("automation: a step lane holds the previous value", *A::valueAt (ramp, 9.9, true) == 0.2);
	check ("automation: an empty lane has no value", !A::valueAt ({}, 1).has_value ());

	// a plateau written into the middle of a moving curve: the curve outside stays exactly as it was
	const double d = 0.01;
	auto sp = A::splice (ramp, {{4, 0.5}, {6, 0.5}}, 4, 6, d, d);
	auto after = A::applied (ramp, sp);
	bool outside = true;
	for (double t : {-1.0, 0.0, 1.0, 3.0, 3.99, 6.01, 7.0, 9.5, 10.0, 11.0})
		outside = outside && std::fabs (*A::valueAt (after, t) - *A::valueAt (ramp, t)) < 1e-9;
	check ("automation: splice keeps the moving curve outside the range", outside, std::to_string (after.size ()) + " points");
	check ("automation: two guards, at the tick before and after", sp.add.size () == 4 && sp.add.front ().guard && sp.add.back ().guard &&
	                                                                     std::fabs (sp.add.front ().t - 3.99) < 1e-12 && std::fabs (sp.add.back ().t - 6.01) < 1e-12);
	check ("automation: inside it is the new shape", std::fabs (*A::valueAt (after, 5) - 0.5) < 1e-12);

	// a shape that starts after 'from': the guard sits on the edge itself
	auto sp2 = A::splice (ramp, {{5, 0.9}}, 4, 6, d, d);
	check ("automation: guard on the edge when the shape starts inside", sp2.add.size () == 3 && sp2.add[0].t == 4 && sp2.add[2].t == 6);

	// existing points inside are removed, also at the edges; a half-open range keeps an old point at its end
	std::vector<A::Point> pts = {{0, 0.1}, {4, 0.3}, {5, 0.9}, {6, 0.3}, {8, 0.1}};
	auto sp3 = A::splice (pts, {{4, 0.6}, {5.5, 0.6}}, 4, 6, d, d, false, true);
	bool removed45 = sp3.remove.size () == 2 && sp3.remove[0].t == 4 && sp3.remove[1].t == 5;
	bool noRightGuard = !sp3.add.back ().guard;
	auto after3 = A::applied (pts, sp3);
	check ("automation: half-open range removes [4, 6) and keeps the point at 6", removed45 && noRightGuard && *A::valueAt (after3, 6) == 0.3 &&
	                                                                              std::fabs (*A::valueAt (after3, 7) - 0.2) < 1e-12);
	check ("automation: an empty lane gets no guards", A::splice ({}, {{2, 0.5}}, 2, 2, d, d).add.size () == 1);
	auto clear = A::splice (pts, {}, 3, 7, d, d, false, true);
	auto after4 = A::applied (pts, clear);
	check ("automation: clearing a range holds the old values at its edges",
	       std::fabs (*A::valueAt (after4, 2) - *A::valueAt (pts, 2)) < 1e-12 && std::fabs (*A::valueAt (after4, 7.5) - *A::valueAt (pts, 7.5)) < 1e-12 &&
	           after4.size () == 4);
	auto muted = A::applied (pts, A::splice (pts, {{4.5, 1}}, 4.5, 4.5, d, d, true));
	check ("automation: a mute point replaces only its own instant of a step lane", *A::valueAt (muted, 4.505, true) == 1 &&
	                                                                                    *A::valueAt (muted, 4.52, true) == 0.3 && *A::valueAt (muted, 4.4, true) == 0.3);

	// gestures
	A::Gesture th;
	th.kind = "throw";
	th.from = 30;
	th.to = 31; // the last word: one beat
	th.targetNorm = 0.7;
	auto g = A::gesturePoints (th, {}, 0.0);
	check ("gesture: a throw opens at the word, holds and closes right after",
	       g.size () >= 4 && g.front ().t == 30 && g.front ().v == 0 && std::fabs (*A::valueAt (g, 30.5) - 0.7) < 1e-12 && g.back ().v == 0 &&
	           std::fabs (g.back ().t - (31 + 1.0 / 16)) < 1e-12);
	A::Gesture rise;
	rise.kind = "rise";
	rise.from = 56;
	rise.to = 64; // the last two bars before the drop
	rise.targetNorm = 1.0;
	std::vector<A::Point> moving = {{40, 0.2}, {70, 0.5}};
	auto r = A::gesturePoints (rise, moving, 0);
	bool starts = std::fabs (r.front ().v - *A::valueAt (moving, 56)) < 1e-12;
	bool ends = std::fabs (r.back ().v - *A::valueAt (moving, r.back ().t)) < 1e-12;
	bool monotone = true;
	for (size_t i = 1; i < r.size (); ++i)
		monotone = monotone && (r[i].t > r[i - 1].t);
	check ("gesture: a filter rise starts and returns on the moving curve", starts && ends && monotone && std::fabs (*A::valueAt (r, 64) - 1.0) < 1e-12,
	       std::to_string (r.size ()) + " points");
	auto s2 = A::splice (moving, r, r.front ().t, r.back ().t, 1.0 / 480, 1.0 / 480);
	auto a2 = A::applied (moving, s2);
	check ("gesture: spliced in, the curve after the drop is the old one", std::fabs (*A::valueAt (a2, 66) - *A::valueAt (moving, 66)) < 1e-12 &&
	                                                                              std::fabs (*A::valueAt (a2, 50) - *A::valueAt (moving, 50)) < 1e-12);
	A::Gesture dip;
	dip.kind = "dip";
	dip.from = 8;
	dip.to = 16;
	dip.offset = -3; // dB
	A::Converter db; // a toy fader law: 0..1 <-> -60..+6 dB, -inf at 0
	db.toValue = [] (double n) { return n <= 0 ? -INFINITY : -60 + 66 * n; };
	db.toNorm = [] (double v) { return std::isfinite (v) ? std::clamp ((v + 60) / 66, 0.0, 1.0) : 0.0; };
	auto dp = A::gesturePoints (dip, {}, db.toNorm (-6), db);
	check ("gesture: a dip lowers by its offset in dB and comes back", std::fabs (db.toValue (*A::valueAt (dp, 12)) - -9) < 1e-9 &&
	                                                                       std::fabs (db.toValue (dp.back ().v) - -6) < 1e-9);
	check ("gesture: an offset on a silent send is refused", !thrown ([&] {
		                                                         A::Gesture t2 = th;
		                                                         t2.targetNorm.reset ();
		                                                         t2.offset = 6;
		                                                         A::gesturePoints (t2, {}, 0.0, db);
	                                                         }).empty ());
	check ("gesture: unknown kind refused", !thrown ([&] {
		                                        A::Gesture x = th;
		                                        x.kind = "wobble";
		                                        A::gesturePoints (x, {}, 0);
	                                        }).empty ());
}

/** issue #54 baselines kept across restarts, and their reuse by tune_to_target (#60); a temporary HOME */
static void storedBaselines ()
{
	namespace L = Listening;
	// a restart: new session ids, the same name, routing and state
	L::BaselineKey b {"prj_1", 10, 20, "[\"Bass\"]", "r1", "c1", 3, "Song", "s1"};
	L::BaselineKey now = b;
	now.project = "prj_9", now.content = "c9", now.handEdits = 0;
	check ("stored: the same project after a restart applies (name, routing and state match)", L::staleReason (b, now, true).empty (),
	       L::staleReason (b, now, true));
	now.projectName = "Other";
	check ("stored: another project's name is named", L::staleReason (b, now).find ("'Song', now 'Other'") != std::string::npos, L::staleReason (b, now));
	now = b, now.project = "prj_9";
	L::BaselineKey files = b;
	files.routing = "", files.state = "";
	check ("stored: a reopened project cannot be confirmed by a files-only baseline", L::staleReason (files, now).find ("reopened") != std::string::npos,
	       L::staleReason (files, now));
	now = b, now.state = "s2";
	check ("stored: a note edit does not invalidate for analyze_audio ...", L::staleReason (b, now).empty ());
	check ("stored: ... but strict reuse needs the same notes, parts and tempo", L::staleReason (b, now, true).find ("notes") != std::string::npos);
	files.project = b.project;
	check ("stored: strict reuse needs the routing (a files baseline is not reused)", L::staleReason (files, b, true).find ("routing") != std::string::npos);
	// routing survives new ids and another channel order; a plug-in change does not
	json cs1 = {{"trk_a", {{"track", "Bass"}, {"inserts", {{{"slot", 1}, {"plugin", "Comp"}}}}, {"sends", {{{"slot", 1}, {"destination", "FX"}, {"volume_db", -6}}}}}},
	            {"trk_b", {{"track", "Drums"}, {"inserts", json::array ()}, {"sends", json::array ()}}}};
	json cs2 = {{"trk_z", cs1["trk_a"]}, {"trk_0", cs1["trk_b"]}};
	cs2["trk_z"]["sends"][0]["volume_db"] = "-inf";
	json cs3 = cs1;
	cs3["trk_a"]["inserts"][0]["plugin"] = "Limiter";
	check ("stored: routing ignores session ids, channel order and send levels", L::routingKey (cs1) == L::routingKey (cs2));
	check ("stored: routing sees another plug-in", L::routingKey (cs1) != L::routingKey (cs3));
	// keys round-trip
	L::BaselineKey rt = L::keyFromJson (L::keyJson (b));
	check ("stored: a key round-trips (session-only fields are not stored)",
	       rt.project == b.project && rt.projectName == "Song" && rt.from == 10 && rt.to == 20 && rt.tracks == b.tracks && rt.routing == "r1" &&
	           rt.state == "s1" && rt.content.empty () && rt.handEdits == 0);
	// picking: the newest that applies; newer ones of the same passage that do not are reported with why
	auto rec = [&] (const std::string& id, L::BaselineKey k, bool bound = true) {
		return json {{"id", id}, {"created", "t_" + id}, {"bound", bound}, {"key", L::keyJson (k)},
		             {"variation", {{"passes", 3}, {"metrics", {{"integrated_lufs", {{"spread", 0.3}}}, {"band_bass_db", {{"spread", nullptr}}}}}}}};
	};
	L::BaselineKey oldRouting = b, otherRange = b, otherProject = b, edited = b;
	oldRouting.routing = "r0", otherRange.from = 30, otherProject.projectName = "Other", otherProject.project = "prj_7", edited.state = "s0";
	json list = json::array ({rec ("a", b), rec ("b", oldRouting), rec ("c", otherRange), rec ("d", otherProject), rec ("e", edited), rec ("f", b, false)});
	L::Pick pk = L::pickStored (list, b, true);
	check ("stored: the newest matching baseline is picked", pk.index == 0, std::to_string (pk.index));
	check ("stored: newer baselines of the same passage that no longer match are reported, with why",
	       pk.ignored.size () == 2 && pk.ignored[0]["baseline"] == "e" && pk.ignored[0]["why"].get<std::string> ().find ("notes") != std::string::npos &&
	           pk.ignored[1]["baseline"] == "b" && pk.ignored[1]["why"].get<std::string> ().find ("plug-ins") != std::string::npos,
	       pk.ignored.dump ());
	L::BaselineKey nowRouting = b;
	nowRouting.routing = "r5";
	check ("stored: nothing matches after a plug-in change", L::pickStored (list, nowRouting, true).index == -1 &&
	                                                             L::pickStored (list, nowRouting, true).ignored.size () == 3);
	check ("stored: a metric's spread, none where unavailable",
	       L::metricSpread (list[0]["variation"], "integrated_lufs") == 0.3 && !L::metricSpread (list[0]["variation"], "band_bass_db") &&
	           !L::metricSpread (list[0]["variation"], "band_sub_db"));
	// bounded: count and bytes
	json many = json::array ();
	for (int i = 0; i < 30; ++i)
		many.push_back (rec ("n" + std::to_string (i), b));
	json t = L::trimStore (many);
	check ("stored: at most 20, the newest kept", t.size () == 20 && t[0]["id"] == "n10" && t[19]["id"] == "n29");
	check ("stored: and at most the byte limit", L::trimStore (many, 100, 2000).dump ().size () <= 2000 && L::trimStore (many, 100, 2000).back ()["id"] == "n29");
	// the file: a temporary HOME, an atomic write, a corrupt file moved aside
	std::string home = temporaryPath ("-home");
	if (!std::filesystem::create_directory (home))
		throw std::runtime_error ("test directory already exists: " + home);
	std::string path = L::storePath (home.c_str ());
#ifdef _WIN32
	check ("stored: under the temporary LOCALAPPDATA", path == home + "/cubase-mcp/render_baselines.json", path);
#else
	check ("stored: under the temporary HOME", path == home + "/Library/Application Support/cubase-mcp/render_baselines.json", path);
#endif
	check ("stored: no file is an empty list", L::loadStore (path).empty ());
	L::saveStore (path, many);
	json back = L::loadStore (path);
	bool noTmp = true;
	for (auto& e : std::filesystem::directory_iterator (std::filesystem::path (path).parent_path ()))
		noTmp = noTmp && e.path ().string ().find (".tmp") == std::string::npos;
	check ("stored: written trimmed and read back, no temporary file left", back.size () == 20 && back[19]["id"] == "n29" && noTmp);
	{
		std::ofstream (path) << "{\"version\": 1, \"baselines\": [ broken";
	}
	std::string problem;
	check ("stored: a corrupt file starts empty, is moved aside and reported",
	       L::loadStore (path, &problem).empty () && problem.find ("corrupt") != std::string::npos && std::filesystem::exists (path + ".corrupt") &&
	           !std::filesystem::exists (path),
	       problem);
	std::filesystem::remove_all (home);
	// tune_to_target: how the spread is known, and what it costs
	using Tune::planSpread;
	auto p = planSpread ("auto", true, 6, 1);
	check ("tune spread: a stored baseline costs no render", p.useStored && p.renders == 0);
	p = planSpread ("auto", false, 6, 1);
	check ("tune spread: none stored, the budget allows a repeat", !p.useStored && p.renders == 1);
	p = planSpread ("auto", false, 4, 1);
	check ("tune spread: none stored, too tight for a repeat: none, and why", p.renders == 0 && p.why.find ("max_renders to 5") != std::string::npos, p.why);
	p = planSpread ("auto", false, 8, 3);
	check ("tune spread: the mix renders count too", p.renders == 1 && planSpread ("auto", false, 6, 3).renders == 0);
	p = planSpread ("stored", false, 16, 1);
	check ("tune spread: stored never renders", p.renders == 0 && !p.useStored && !p.why.empty ());
	p = planSpread ("measure", true, 6, 1);
	check ("tune spread: measure renders even with a stored one", p.renders == 1 && !p.useStored);
	p = planSpread ("measure", false, 2, 1);
	check ("tune spread: measure without room is refused before anything changes", !p.error.empty () && p.error.find ("Nothing was changed") != std::string::npos, p.error);
	p = planSpread ("off", true, 6, 1);
	check ("tune spread: off", !p.useStored && p.renders == 0);
	bool below = false;
	std::string n = Tune::spreadNote (0.6, 0.5, &below);
	check ("tune spread: a tolerance below the spread is said", below && n.find ("smaller than the normal render variation (0.60)") != std::string::npos, n);
	check ("tune spread: half the tolerance is weak evidence", !Tune::spreadNote (0.3, 0.5, &below).empty () && !below);
	check ("tune spread: a small spread needs no note", Tune::spreadNote (0.05, 0.5, &below).empty () && !below);
}

static void tuneSearch ()
{
	using namespace Tune;
	// runs a search against a response curve; returns the stop and the trials
	auto run = [] (Spec s, double start, const std::function<double (double)>& f, std::vector<Trial>& trials) {
		trials = {{start, f (start)}};
		for (int guard = 0; guard < 50; ++guard)
		{
			Next n = next (s, trials);
			if (n.stop != Stop::None)
				return n;
			trials.push_back ({n.value, f (n.value)});
		}
		return Next {};
	};
	std::vector<Trial> tr;
	Spec lin;
	lin.target = -22;
	lin.lo = -12, lin.hi = 6;
	lin.slopeGuess = 1;
	auto n = run (lin, 0, [] (double v) { return v - 20; }, tr);
	check ("tune: linear gain converges with one render after the baseline", n.stop == Stop::Converged && tr.size () == 2 && std::fabs (tr[1].value + 2) < 1e-9,
	       n.why);
	Spec lim = lin;
	lim.target = -10;
	lim.hi = 12;
	n = run (lim, 0, [] (double v) { return std::min (v - 20, -14.0); }, tr);
	check ("tune: a limiter that holds the level is reported unreachable, not chased", n.stop == Stop::Unreachable && tr.size () <= 4, n.why);
	Spec far = lin;
	far.target = -40;
	n = run (far, 0, [] (double v) { return v - 20; }, tr);
	check ("tune: a target beyond the permitted range stops at the limit", n.stop == Stop::Unreachable && tr.back ().value == -12, n.why);
	Spec rnd = lin;
	rnd.target = -25;
	rnd.maxTrials = 6;
	n = next (rnd, {{0, -20}, {-2, -21}, {-1, -23.5}});
	check ("tune: a response that is not monotone stops the search", n.stop == Stop::NonMonotone, n.why);
	Spec bud = lin;
	bud.maxTrials = 1;
	n = run (bud, 0, [] (double v) { return -20 + 0.3 * v; }, tr);
	check ("tune: the render budget is respected", n.stop == Stop::Budget && tr.size () == 2, n.why);
	Spec plug;
	plug.target = -16;
	plug.lo = 0, plug.hi = 1;
	plug.probeStep = 0.1;
	n = run (plug, 0.5, [] (double v) { return -30 + 20 * v; }, tr);
	check ("tune: an unknown slope is probed, then followed", n.stop == Stop::Converged && tr.size () == 3, n.why + " " + std::to_string (tr.size ()));
	Spec curve = lin;
	curve.target = -26;
	curve.tolerance = 0.1;
	curve.maxTrials = 8;
	n = run (curve, 0, [] (double v) { return -20 + 0.6 * v - 0.02 * v * v; }, tr);
	check ("tune: a curved response is bracketed and narrowed", n.stop == Stop::Converged && tr.size () <= 6, std::to_string (tr.size ()) + " " + n.why);
	n = next (lin, {{0, -21.8}});
	check ("tune: the baseline itself can already be within tolerance", n.stop == Stop::Converged);
}

static void mixSetup ()
{
	namespace M = MixSetup;
	using json = nlohmann::json;
	json src = json::parse (R"({
	  "key": "Lead Vox", "mixer": {"volume_db": -3.5, "pan": -20, "output": "Stereo Out"},
	  "inserts": [{"slot": 1, "plugin": "StereoDelay", "bypass": false,
	               "params": [{"index": 0, "param_id": 10, "name": "Mix", "normalized": 0.3, "value": "30"},
	                          {"index": 1, "param_id": 11, "name": "Feedback", "normalized": 0.5, "value": "50"}],
	               "sidechain": {"active": false}},
	              {"slot": 2, "plugin": "MissingFX", "params": []}],
	  "eq": {"bands": [{"band": 1, "on": true, "type": "High Pass II", "freq_hz": 90, "gain_db": 0, "q": 1, "inverted": false}], "bypass": false},
	  "strip": [{"kind": "compressor", "module": "Standard Compressor", "bypass": false, "params": [{"index": 0, "name": "Threshold", "normalized": 0.4, "value": "-20"}]}],
	  "sends": [{"slot": 1, "destination": "FX 1-Vocal Verb", "volume_db": -10, "on": true, "pre_fader": false},
	            {"slot": 2, "destination": "FX 2-Delay Bus", "volume_db": -12, "on": true}],
	  "instrument": null})");
	json fresh = json::parse (R"({"mixer": {"volume_db": 0, "pan": 0, "output": "Stereo Out"}, "inserts": [], "sends": [],
	  "eq": {"bands": [{"band": 1, "on": false, "type": "Parametric II", "freq_hz": 100, "gain_db": 0, "q": 1, "inverted": false}], "bypass": false},
	  "strip": [{"kind": "compressor", "module": null}]})");
	M::Env env;
	env.plugins = {"stereodelay", "chorus"};
	env.returns = {"Vocal Verb", "Drum Room"};
	M::Options o;
	json plan = M::planChannel (src, fresh, "trk_new", o, env);
	auto find = [&] (const std::string& area, const std::string& status, int slot = 0) {
		for (auto& s : plan)
			if (s["area"] == area && s["status"] == status && (!slot || s.value ("slot", 0) == slot))
				return s;
		return json ();
	};
	json mixer = find ("mixer", "apply");
	check ("mix setup: level and pan planned, the same output left alone",
	       !mixer.is_null () && mixer["arguments"]["volume_db"] == -3.5 && mixer["arguments"]["pan"] == -20 && !mixer["arguments"].contains ("output"));
	check ("mix setup: an empty slot gets the plug-in, then its parameters",
	       find ("insert", "apply", 1)["tool"] == "set_insert" && plan.dump ().find ("\"set_plugin_params\"") != std::string::npos);
	check ("mix setup: a missing plug-in is skipped with the reason", find ("insert", "skip", 2).value ("why", "").find ("missing plug-in") == 0);
	check ("mix setup: EQ and strip module planned", find ("eq", "apply")["tool"] == "set_channel_eq" && find ("strip", "apply")["arguments"]["load"] == "Standard Compressor");
	json send = find ("send", "apply", 1);
	check ("mix setup: a send goes to the return of the same name here", send["arguments"]["destination"] == "Vocal Verb" && send["arguments"]["volume_db"] == -10);
	check ("mix setup: a send whose return does not exist here is skipped", find ("send", "skip", 2).value ("why", "").find ("no FX channel") == 0);
	auto sum = M::summary (plan);
	check ("mix setup: summary counts", sum["skip"] == 2 && sum["conflict"] == 0, sum.dump ());

	{ // #61: plug-ins are the same by class ID where both sides have one, a same-named one of another class is not
		json withId = src, dst = fresh;
		withId["inserts"] = json::array ({{{"slot", 1}, {"plugin", "StereoDelay"}, {"class_id", "001DCD3345D14A13B59DAECF75A37536"}, {"params", json::array ()}}});
		dst["inserts"] = json::array ({{{"slot", 1}, {"plugin", "StereoDelay"}, {"class_id", "001DCD3345D14A13B59DAECF75A37536"}, {"params", json::array ()}}});
		auto sameId = M::planChannel (withId, dst, "trk", o, env);
		bool anyInsert = false;
		for (auto& st : sameId)
			anyInsert = anyInsert || (st["area"] == "insert" && st["status"] != "same");
		check ("mix setup: the same class ID in the slot is the same plug-in", !anyInsert, sameId.dump ());
		dst["inserts"][0]["class_id"] = "5653544E6924517261756D0000000000";
		auto other = M::planChannel (withId, dst, "trk", o, env);
		bool conflict = false;
		for (auto& st : other)
			conflict = conflict || (st["area"] == "insert" && st["status"] == "conflict" && st.value ("why", "").find ("different plug-in of the same name") != std::string::npos);
		check ("mix setup: a same-named plug-in of another class is a conflict, not the same", conflict, other.dump ());
		dst["inserts"][0].erase ("class_id");
		auto noId = M::planChannel (withId, dst, "trk", o, env);
		bool same = false;
		for (auto& st : noId)
			same = same || (st["area"] == "insert" && st["status"] == "same");
		check ("mix setup: without a class ID on one side the name decides", same, noId.dump ());
	}

	{ // #61: an output that is not offered here is skipped, a known one (also as "<kind> - <name>") is routed
		json elsewhere = src, dst = fresh;
		elsewhere["mixer"]["output"] = "Group 7";
		M::Env e2 = env;
		e2.outputs = {"Stereo Out", "Drums Bus"};
		json p2 = M::planChannel (elsewhere, dst, "trk_new", o, e2);
		bool skipped = false;
		for (auto& st : p2)
			skipped |= st["area"] == "mixer" && st["status"] == "skip" && st.value ("what", "").find ("Group 7") != std::string::npos;
		check ("mix setup: an output this project does not offer is skipped, not tried", skipped, p2.dump ().substr (0, 300));
		elsewhere["mixer"]["output"] = "Group - Drums Bus";
		p2 = M::planChannel (elsewhere, dst, "trk_new", o, e2);
		bool routed = false;
		for (auto& st : p2)
			routed |= st["area"] == "mixer" && st["status"] == "apply" && st["arguments"].value ("output", "") == "Group - Drums Bus";
		check ("mix setup: an output named with its kind is found among the choices", routed);
	}

	json occupied = fresh;
	occupied["inserts"] = json::parse (R"([{"slot": 1, "plugin": "Chorus", "params": []}])");
	plan = M::planChannel (src, occupied, "trk_new", o, env);
	check ("mix setup: an occupied insert is a conflict, never silently replaced", find ("insert", "conflict", 1).value ("why", "").find ("Chorus") != std::string::npos &&
	                                                                                 find ("insert", "apply", 1).is_null ());
	o.replaceOccupied = true;
	plan = M::planChannel (src, occupied, "trk_new", o, env);
	check ("mix setup: replace_occupied replaces with discard", find ("insert", "apply", 1)["arguments"].value ("discard", false));
	o.replaceOccupied = false;

	// the destination already as the recipe (a round trip): nothing to apply
	json same = src;
	same["sends"][0]["destination"] = "FX 1-Vocal Verb";
	same["inserts"].erase (1);
	json src2 = src;
	src2["inserts"].erase (1);
	src2["sends"].erase (1);
	plan = M::planChannel (src2, same, "trk_x", o, env);
	check ("mix setup: a channel already set up has nothing to apply", M::summary (plan)["apply"] == 0, plan.dump ().substr (0, 300));
	// a manual adjustment shows up as a one-parameter diff
	same["inserts"][0]["params"][1]["normalized"] = 0.7;
	plan = M::planChannel (src2, same, "trk_x", o, env);
	json pp = find ("insert", "apply", 1);
	check ("mix setup: a hand-changed parameter is the only change", pp["tool"] == "set_plugin_params" && pp["arguments"]["params"].size () == 1 &&
	                                                                     pp["arguments"]["params"][0]["index"] == 1);
	check ("mix setup: format and version are checked", !thrown ([] { M::checkRecipe (json {{"format", "x"}}); }).empty () &&
	                                                        !thrown ([] { M::checkRecipe (json {{"format", M::kFormat}, {"version", 99}, {"channels", {1}}}); }).empty ());
	check ("mix setup: file names stay in their folder", M::fileName ("../../etc/passwd") == "______etc_passwd.json");
}

static void mixReview ()
{
	namespace R = MixReview;
	using json = nlohmann::json;
	// segment stats: bar 1 clean and in phase, bar 2 clipping, bar 3 out of phase
	Audio::Buffer b;
	b.sampleRate = 1000;
	b.channels.assign (2, std::vector<float> (3000));
	for (int i = 0; i < 3000; ++i)
	{
		float v = 0.5f * (float)std::sin (i * 0.3);
		b.channels[0][i] = i >= 1000 && i < 2000 ? (i % 4 == 0 ? 1.0f : v) : v;
		b.channels[1][i] = i >= 2000 ? -v : b.channels[0][i];
	}
	auto st = Audio::segmentStats (b, {{0, 1, "1"}, {1, 2, "2"}, {2, 3, "3"}});
	check ("segment stats: clipping only where it is", st[0].clipped == 0 && st[1].clipped == 2 * 250 && st[2].clipped == 0, std::to_string (st[1].clipped));
	check ("segment stats: correlation +1 in phase, -1 out of phase", st[0].correlation > 0.99 && st[2].correlation < -0.99);
	std::vector<R::Bar> bars;
	for (int i = 0; i < 3; ++i)
		bars.push_back ({std::to_string (i + 1) + ".1.1.0", std::to_string (i + 2) + ".1.1.0", st[i]});
	json cmp = json::parse (R"({"tracks": [{"track": "Bass", "integrated_lufs": -14}, {"track": "Kick", "integrated_lufs": -16}],
	  "conflicts": [{"band": "bass", "hz": [60, 250], "levels_db": {"Bass": -18, "Kick": -20},
	                 "overlap": [{"tracks": ["Bass", "Kick"], "overlap_s": 3.2, "overlap_fraction": 0.6,
	                              "strongest_ranges": [{"from": "5.1.1.0", "to": "7.1.1.0", "level_db": -15}]}]}]})");
	std::map<std::string, std::string> ids = {{"Bass", "trk_b"}, {"Kick", "trk_k"}};
	R::Options o;
	json r = R::findings (bars, cmp, ids, o);
	const json& f = r["findings"];
	check ("review: clipping first, then stereo, then band competition", f.size () == 3 && f[0]["kind"] == "clipping" && f[1]["kind"] == "stereo_cancellation_risk" &&
	                                                                         f[2]["kind"] == "band_competition", f.dump ().substr (0, 200));
	check ("review: ranges are the bars where it happens", f[0]["range"]["from"] == "2.1.1.0" && f[0]["range"]["to"] == "3.1.1.0" && f[1]["range"]["from"] == "3.1.1.0");
	check ("review: without focus the louder track in the band is dipped", f[2]["experiment"]["track"] == "trk_b" && f[2]["experiment"]["from"] == "5.1.1.0");
	check ("review: competition is possible masking, not proof", f[2]["uncertainty"].get<std::string> ().find ("possible masking") == 0);
	check ("review: stereo finding offers no experiment (no track known)", f[1]["experiment"].is_null ());
	o.focus = "trk_b";
	r = R::findings (bars, cmp, ids, o);
	check ("review: with a focus the other track makes room", r["findings"][2]["experiment"]["track"] == "trk_k");
	o.maxFindings = 1;
	r = R::findings (bars, cmp, ids, o);
	check ("review: bounded list, the rest counted", r["findings"].size () == 1 && r["more"] == 2);
	check ("review: nothing found in a clean mix", R::findings ({bars[0]}, json (), {}, R::Options ())["findings"].empty ());
}

// synthetic bars for review_mix (issue #59): 'f' gives the left and right sample of bar 'bar' at time t (seconds)
static Audio::Buffer barsBuffer (int nbars, const std::function<void (int bar, double t, double& l, double& r)>& f, double barS = 0.5)
{
	Audio::Buffer b;
	b.sampleRate = 48000;
	size_t n = (size_t)(nbars * barS * b.sampleRate);
	b.channels.assign (2, std::vector<float> (n));
	for (size_t i = 0; i < n; ++i)
	{
		double t = i / b.sampleRate, l = 0, r = 0;
		f ((int)(t / barS), t, l, r);
		b.channels[0][i] = (float)l, b.channels[1][i] = (float)r;
	}
	return b;
}
static std::vector<Audio::Segment> barSegs (int nbars, double barS = 0.5)
{
	std::vector<Audio::Segment> s;
	for (int i = 0; i < nbars; ++i)
		s.push_back ({i * barS, (i + 1) * barS, std::to_string (i + 1)});
	return s;
}
static std::map<std::string, double> bandMapOf (const Audio::BandFrames& f, const std::vector<double>& v)
{
	std::map<std::string, double> m;
	for (size_t j = 0; j < f.bands.size () && j < v.size (); ++j)
		m[f.bands[j]] = v[j];
	return m;
}
static std::vector<MixReview::Bar> reviewBars (const Audio::Buffer& b, int nbars)
{
	auto segs = barSegs (nbars);
	auto st = Audio::segmentStats (b, segs);
	auto fr = Audio::bandFrames (b);
	auto bands = Audio::segmentBands (fr, segs);
	std::vector<MixReview::Bar> out;
	for (int i = 0; i < nbars; ++i)
		out.push_back ({std::to_string (i + 1) + ".1.1.0", std::to_string (i + 2) + ".1.1.0", st[i], bandMapOf (fr, bands[i])});
	return out;
}
static MixReview::TrackBars reviewTrack (const std::string& name, const std::string& id, const Audio::Buffer& b, int nbars)
{
	auto segs = barSegs (nbars);
	auto fr = Audio::bandFrames (b);
	MixReview::TrackBars t {name, id, Audio::segmentStats (b, segs), {}};
	for (auto& v : Audio::segmentBands (fr, segs))
		t.bands.push_back (bandMapOf (fr, v));
	return t;
}
static Audio::Buffer addBuffers (const Audio::Buffer& x, const Audio::Buffer& y)
{
	Audio::Buffer s = x;
	for (size_t c = 0; c < s.channels.size (); ++c)
		for (size_t i = 0; i < s.channels[c].size (); ++i)
			s.channels[c][i] += y.channels[c][i];
	return s;
}
static const json* findingOf (const json& r, const std::string& kind)
{
	for (auto& f : r["findings"])
		if (f["kind"] == kind)
			return &f;
	return nullptr;
}
static int countOf (const json& r, const std::string& kind)
{
	int n = 0;
	for (auto& f : r["findings"])
		n += f["kind"] == kind;
	return n;
}

static void mixReviewKinds ()
{
	namespace R = MixReview;
	const double tau = 2 * M_PI;
	const int N = 8;
	unsigned seed = 7;
	auto noise = [&] () { seed = seed * 1103515245u + 12345u; return ((seed >> 8) & 0xffff) / 32768.0 - 1.0; };

	// segment bands: a 100 Hz bar, then a 3 kHz bar
	{
		auto b = barsBuffer (2, [&] (int bar, double t, double& l, double& r) { l = r = 0.3 * std::sin (tau * (bar ? 3000 : 100) * t); });
		auto fr = Audio::bandFrames (b);
		auto m0 = bandMapOf (fr, Audio::segmentBands (fr, barSegs (2))[0]), m1 = bandMapOf (fr, Audio::segmentBands (fr, barSegs (2))[1]);
		check ("segment bands: each bar's tone in its band", m0["bass"] > m0["high_mid"] + 30 && m1["high_mid"] > m1["bass"] + 30,
		       std::to_string (m0["bass"]) + " " + std::to_string (m1["high_mid"]));
	}

	// low-end build-up in bars 5-6, carried by the bass track; the keys play throughout
	{
		auto keys = barsBuffer (N, [&] (int, double t, double& l, double& r) { l = r = 0.2 * std::sin (tau * 1000 * t); });
		auto bass = barsBuffer (N, [&] (int bar, double t, double& l, double& r) { l = r = (bar == 4 || bar == 5 ? 0.25 : 0.03) * std::sin (tau * 100 * t); });
		auto mix = addBuffers (keys, bass);
		auto bars = reviewBars (mix, N);
		json r = R::findings (bars, json (), {}, R::Options ());
		const json* f = findingOf (r, "low_end_buildup");
		check ("review: low-end build-up where the bass swells", f && (*f)["range"]["from"] == "5.1.1.0" && (*f)["range"]["to"] == "7.1.1.0" &&
		                                                             (*f)["measured"]["above_median_db"].get<double> () >= R::kBuildupDb,
		       r.dump ().substr (0, 300));
		check ("review: without tracks a build-up names no experiment and says why", f && (*f)["experiment"].is_null () && (*f).contains ("why_no_experiment"));
		check ("review: a swell of the bass is no level spike (2 bars, under 6 dB)", !findingOf (r, "level_spike"));
		std::vector<R::TrackBars> tracks = {reviewTrack ("Keys", "trk_keys", keys, N), reviewTrack ("Bass", "trk_bass", bass, N)};
		r = R::findings (bars, json (), {{"Keys", "trk_keys"}, {"Bass", "trk_bass"}}, R::Options (), tracks);
		f = findingOf (r, "low_end_buildup");
		check ("review: with tracks the carrier gets a passage-only dip", f && (*f)["experiment"]["track"] == "trk_bass" && (*f)["experiment"]["band"] == "bass" &&
		                                                                     (*f)["experiment"]["from"] == "5.1.1.0" && (*f)["experiment"]["preview"]["whole_track"] == false &&
		                                                                     (*f)["measured"]["carrier_share"].get<double> () > 0.9,
		       f ? f->dump ().substr (0, 300) : "");
		check ("review: the EQ alternative says it changes the whole track", f && (*f)["alternatives"][0]["kind"] == "eq_cut" &&
		                                                                       (*f)["alternatives"][0]["preview"]["whole_track"] == true &&
		                                                                       (*f)["alternatives"][0]["freq_hz"] == 122.0);
	}

	// harshness: a 3.5 kHz tone enters in bar 3 only; sibilance: 8 kHz in bar 7
	{
		auto mix = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			l = r = 0.2 * std::sin (tau * 300 * t) + (bar == 2 ? 0.15 * std::sin (tau * 3500 * t) : 0.0) + (bar == 6 ? 0.15 * std::sin (tau * 8000 * t) : 0.0);
		});
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options ());
		const json *h = findingOf (r, "harshness_buildup"), *s = findingOf (r, "sibilance_buildup");
		check ("review: harshness build-up in 2-6 kHz where it is", h && (*h)["range"]["from"] == "3.1.1.0" && (*h)["measured"]["band_hz"] == "2-6 kHz", r.dump ().substr (0, 300));
		check ("review: sibilance build-up in 6-20 kHz where it is", s && (*s)["range"]["from"] == "7.1.1.0");
		check ("review: no low-end finding in a mix without a change of low end", !findingOf (r, "low_end_buildup") && !findingOf (r, "thin_low_end"));
	}

	// a wide mix that collapses to mono in bars 4-5
	{
		auto mix = barsBuffer (N, [&] (int bar, double, double& l, double& r) {
			double c = noise () * 0.2, d = noise () * 0.2;
			l = c + (bar == 3 || bar == 4 ? 0 : d);
			r = c - (bar == 3 || bar == 4 ? 0 : d) * 0.0 + (bar == 3 || bar == 4 ? 0 : noise () * 0.2);
		});
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options ());
		const json* w = findingOf (r, "width_collapse");
		check ("review: width collapse where the wide mix turns mono", w && (*w)["range"]["from"] == "4.1.1.0" && (*w)["range"]["to"] == "6.1.1.0", r.dump ().substr (0, 300));
		check ("review: a wide but in-phase mix is no cancellation risk", !findingOf (r, "stereo_cancellation_risk"));
	}

	// an intentional wide passage in a narrow mix: no cancellation, no collapse
	{
		auto mix = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			double c = 0.2 * std::sin (tau * 440 * t);
			bool wide = bar == 5 || bar == 6;
			double d = wide ? noise () * 0.15 : 0.0;
			l = c + d, r = c - 0.3 * d;
		});
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options ());
		json w = json::array ();
		for (auto& f : r["findings"])
			if (f["kind"] == "stereo_cancellation_risk" || f["kind"] == "width_collapse")
				w.push_back (f);
		check ("review: an intentional wide passage is no finding of stereo or width", w.empty (), w.dump ().substr (0, 300));
	}

	// a cancellation with a culprit: one track is out of phase on its own
	{
		auto pad = barsBuffer (N, [&] (int, double t, double& l, double& r) { l = 0.05 * std::sin (tau * 220 * t), r = l; });
		auto fx = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			l = bar >= 2 && bar <= 3 ? 0.3 * std::sin (tau * 600 * t) : 0.0;
			r = -l;
		});
		auto mix = addBuffers (pad, fx);
		std::vector<R::TrackBars> tracks = {reviewTrack ("Pad", "trk_pad", pad, N), reviewTrack ("FX", "trk_fx", fx, N)};
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options (), tracks);
		const json* c = findingOf (r, "stereo_cancellation_risk");
		check ("review: cancellation names the track that is out of phase on its own, with the mono loss in dB",
		       c && (*c)["experiment"]["track"] == "trk_fx" && (*c)["measured"]["track_correlation"].get<double> () < -0.9 &&
		           (*c)["measured"]["mono_level_change_db"].get<double> () < -3,
		       c ? c->dump ().substr (0, 300) : r.dump ().substr (0, 300));
	}

	// a level spike in bar 4 (a hit), a jump between bars 6 and 7 (a new section)
	{
		auto mix = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			double g = bar == 3 ? 0.5 : bar >= 6 ? 0.3 : 0.08;
			l = r = g * std::sin (tau * 500 * t);
		});
		auto snare = barsBuffer (N, [&] (int bar, double t, double& l, double& r) { l = r = bar == 3 ? 0.42 * std::sin (tau * 500 * t) : 0.0; });
		auto rest = barsBuffer (N, [&] (int bar, double t, double& l, double& r) { l = r = (bar == 3 ? 0.08 : bar >= 6 ? 0.3 : 0.08) * std::sin (tau * 500 * t); });
		std::vector<R::TrackBars> tracks = {reviewTrack ("Rest", "trk_rest", rest, N), reviewTrack ("Snare", "trk_snare", snare, N)};
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options (), tracks);
		const json *s = findingOf (r, "level_spike"), *j = findingOf (r, "level_jump");
		check ("review: a level spike in the bar that is much louder than both neighbours", s && (*s)["range"]["from"] == "4.1.1.0" && (*s)["range"]["to"] == "5.1.1.0" &&
		                                                                                     (*s)["measured"]["above_neighbours_db"].get<double> () >= R::kSpikeDb,
		       r.dump ().substr (0, 400));
		check ("review: the spike's dip goes to the track that rises there", s && (*s)["experiment"]["track"] == "trk_snare");
		check ("review: the step into a louder section is a level jump with no experiment", j && (*j)["range"]["from"] == "6.1.1.0" && (*j)["experiment"].is_null () &&
		                                                                                       (*j)["uncertainty"].get<std::string> ().find ("on purpose") != std::string::npos);
		check ("review: a spike is not also reported as two jumps", countOf (r, "level_jump") == 1);
	}

	// dynamics squashed: sparse clicks over a quiet tone (high crest), then a square wave of the same RMS (crest 0 dB)
	{
		auto mix = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			if (bar >= 6)
				l = r = 0.1 * (std::sin (tau * 200 * t) >= 0 ? 1 : -1);
			else
			{
				double ph = std::fmod (t, 0.125);
				l = r = (ph < 0.0005 ? 0.9 : 0.0) + 0.09 * std::sin (tau * 200 * t);
			}
		});
		auto bars = reviewBars (mix, N);
		json r = R::findings (bars, json (), {}, R::Options ());
		const json* d = findingOf (r, "dynamics_squashed");
		check ("review: squashed dynamics where peak-to-RMS falls against the rest", d && (*d)["range"]["from"] == "7.1.1.0" &&
		                                                                               (*d)["measured"]["crest_db"].get<double> () < (*d)["measured"]["median_crest_db"].get<double> () - R::kCrestDropDb,
		       r.dump ().substr (0, 300));
		check ("review: a short range has no baseline (no comparisons with the rest)",
		       R::findings (std::vector<R::Bar> (bars.begin (), bars.begin () + 3), json (), {}, R::Options ())["findings"].empty ());
	}

	// two instruments that take turns: compare_tracks lists them as alternating, so no competition finding
	{
		json cmp = json::parse (R"({"tracks": [{"track": "A", "integrated_lufs": -14}, {"track": "B", "integrated_lufs": -15}], "conflicts": [],
		  "alternating": [{"band": "mid", "hz": [500, 2000], "levels_db": {"A": -18, "B": -19}, "overlap": [{"tracks": ["A", "B"], "overlap_s": 0.0, "overlap_fraction": 0.0, "strongest_ranges": []}]}]})");
		auto quiet = barsBuffer (N, [&] (int, double t, double& l, double& r) { l = r = 0.1 * std::sin (tau * 700 * t); });
		json r = R::findings (reviewBars (quiet, N), cmp, {{"A", "trk_a"}, {"B", "trk_b"}}, R::Options ());
		check ("review: instruments that take turns are no band competition", !findingOf (r, "band_competition") && r["findings"].empty (), r.dump ().substr (0, 300));
	}

	// many clipping passages: at most kMaxPerKind of a kind, the rest counted in 'more'
	{
		std::vector<R::Bar> bars;
		for (int i = 0; i < 12; ++i)
		{
			Audio::SegmentStats st;
			st.rmsDb = -12, st.peakDb = i % 2 ? 0 : -3, st.clipped = i % 2 ? 10 + i : 0, st.correlation = 0.8, st.sideToMidDb = -12;
			bars.push_back ({std::to_string (i + 1) + ".1.1.0", std::to_string (i + 2) + ".1.1.0", st, {}});
		}
		R::Options o;
		o.maxFindings = 20;
		json r = R::findings (bars, json (), {}, o);
		check ("review: at most three of a kind, the rest counted", countOf (r, "clipping") == (int)R::kMaxPerKind && r["more"] == 6 - (int)R::kMaxPerKind,
		       r["more"].dump ());
		check ("review: the worst clipping first", r["findings"][0]["measured"]["clipped_samples"] == 21);
	}

	// every finding: a range, measured values, certainty, uncertainty, what to listen for, and an experiment or why not
	{
		auto mix = barsBuffer (N, [&] (int bar, double t, double& l, double& r) {
			l = r = (bar == 3 ? 0.99 : 0.1) * std::sin (tau * 500 * t) + (bar == 6 ? 0.3 * std::sin (tau * 80 * t) : 0.0);
			if (bar == 3)
				l = std::clamp (l * 1.5, -1.0, 1.0), r = l;
		});
		json r = R::findings (reviewBars (mix, N), json (), {}, R::Options ());
		bool ok = !r["findings"].empty ();
		for (auto& f : r["findings"])
			ok = ok && f.contains ("range") && f["measured"].is_object () && f.contains ("certainty") && f.contains ("uncertainty") && f.contains ("listen_for") &&
			     f.contains ("suggestion") && (f["experiment"].is_object () || f.contains ("why_no_experiment"));
		check ("review: every finding is complete (evidence, honesty, listening, experiment or why not)", ok, r.dump ().substr (0, 300));
	}
}

/** the demo song's chorus (issue #40): swung off-beat hi-hats over a straight bass. The groove prompt names no grid,
 *  so the grid must be one where the bass off-beats find the swung hats */
static void demoGroove ()
{
	using namespace CubaseMcp;
	Music::BarStart bars = [] (double b) { return std::floor (b / 4) * 4; };
	const double swing = 1.0 / 6.0, start = 16; // written from bar 5
	std::vector<Music::Hit> drums;
	std::vector<double> bass;
	for (int bar = 0; bar < 12; ++bar)
		for (int e = 0; e < 8; ++e)
		{
			double at = start + bar * 4 + e * 0.5;
			if (bar < 4) // "in the chorus": source and target are bars 9-17
				continue;
			drums.push_back ({at + (e % 2 ? swing : 0), e % 2 ? 70 : 90});
			bass.push_back (at);
		}
	std::sort (drums.begin (), drums.end (), [] (auto& x, auto& y) { return x.beat < y.beat; });
	auto moves = [&] (const Music::Groove& g, int* noData) {
		int moved = 0;
		*noData = 0;
		for (double b : bass)
		{
			double to = Music::grooveTarget (b, g, 1.0, bars);
			if (std::isnan (to))
				++*noData;
			else if (std::fabs (to - b - swing) < 1e-6 && std::fmod (b - start, 1.0) > 0.25)
				++moved;
		}
		return moved;
	};
	int noData16 = 0, noData = 0;
	moves (Music::extractGroove (drums, 0.25, bars), &noData16);
	auto g = Music::grooveForTargets (drums, bass, bars);
	int moved = moves (g, &noData);
	check ("groove: on a 1/16 grid the swung off-beats leave the bass off-beats without groove data", noData16 > 0, std::to_string (noData16));
	check ("groove: with no grid given the demo chorus is read on 1/8", g.grid == 0.5, std::to_string (g.grid));
	check ("groove: all 32 chorus bass off-beats move 1/6 beat (80 ticks) later, nothing is left without data",
	       moved == 32 && noData == 0, std::to_string (moved) + " moved, " + std::to_string (noData) + " without data");
	std::vector<Music::Hit> straight;
	for (int i = 0; i < 64; ++i)
		straight.push_back ({i * 0.25, 90});
	check ("groove: a straight sixteenth source stays on 1/16", Music::grooveForTargets (straight, {0.25, 0.75, 1.5}, bars).grid == 0.25);
}

// --- revert planning (issues #22, #25, #46): whether undoing a set's steps undoes exactly them -------------------
static void revertPlan ()
{
	using R = RevertPlan::Rec;
	auto rec = [] (int seq, const char* set, int undo, const char* tool = "write_notes", const char* kind = "undo", const char* fp = "") {
		R r;
		r.seq = seq, r.set = set, r.project = "p1", r.tool = tool, r.recoveryKind = kind, r.undo = undo, r.fpAfter = fp;
		return r;
	};
	{ // a newer restore that an older change's undo takes back is not run on its own
		using O = RevertPlan::Older;
		auto o = [] (int seq, const char* tool, int undo, std::vector<std::string> keys) {
			O x;
			x.seq = seq, x.tool = tool, x.undo = undo, x.keys = keys;
			return x;
		};
		std::vector<O> older = {o (1, "add_track", 1, {"Bass", "trk_b"}), o (2, "follow_chord_track", 1, {"trk_b"})};
		check ("revert plan: project map survives removing its track, so run its restore",
		       !RevertPlan::coveredByOlder ("set_expression_map", 3, {"trk_b"}, older, true));
		check ("revert plan: assignment alone goes with a new track",
		       RevertPlan::coveredByOlder ("set_expression_map", 3, {"trk_b"}, older));
		std::vector<O> imported = {o (1, "import_audio", 1, {"trk_audio"})};
		for (auto tool : {"set_insert", "set_mixer", "set_channel_strip"})
			check (tool, RevertPlan::coveredByOlder (tool, 2, {"trk_audio"}, imported) &&
			             !RevertPlan::coveredByOlder (tool, 2, {"trk_else"}, imported));
		check ("revert plan: imports cannot cover chord following",
		       !RevertPlan::coveredByOlder ("follow_chord_track", 2, {"trk_audio"}, imported));
		check ("revert plan: switching off a track the set started following is covered",
		       RevertPlan::coveredByOlder ("follow_chord_track", 3, {"trk_b"}, older));
		check ("revert plan: a track that followed before the set is not covered",
		       !RevertPlan::coveredByOlder ("follow_chord_track", 3, {"trk_b", "trk_k"}, older));
		check ("revert plan: a sound on a track the set added is covered", RevertPlan::coveredByOlder ("load_preset", 3, {"Bass"}, older));
		check ("revert plan: a sound on another track is not covered", !RevertPlan::coveredByOlder ("load_preset", 3, {"Lead"}, older));
		check ("revert plan: only older changes cover", !RevertPlan::coveredByOlder ("load_preset", 1, {"Bass"}, older));
		older[0].reverted = true;
		check ("revert plan: a change taken back already covers nothing", !RevertPlan::coveredByOlder ("load_preset", 3, {"trk_b"}, older));
		check ("revert plan: no targets, not covered", !RevertPlan::coveredByOlder ("set_track", 3, {}, older));
	}
	// A1, A2 alone: clean, two steps
	std::vector<R> a = {rec (1, "cs_a", 1, "write_notes", "undo", "f1"), rec (2, "cs_a", 1, "write_notes", "undo", "f2")};
	auto c = RevertPlan::undoCheck ("cs_a", a, a, "p1");
	check ("revert plan: the set alone is undone, all its steps", !c.laterUndo && c.undoSteps == 2 && c.fpEnd == "f2" && c.firstUndo == 1 &&
	                                                               RevertPlan::historyClean (c, 0, false, "f2"));
	// A1, B, A2: another set's step in between
	std::vector<R> h = {a[0], rec (2, "cs_b", 1), rec (3, "cs_a", 1, "write_notes", "undo", "f3")};
	std::vector<R> mine = {h[0], h[2]};
	c = RevertPlan::undoCheck ("cs_a", mine, h, "p1");
	check ("revert plan: another set's step between the set's changes makes undo unsafe (#22)", c.laterUndo && c.laterSet == "cs_b" &&
	                                                                                            !RevertPlan::historyClean (c, 0, false, "f3"));
	// another client's undo (0 steps of its own) or run_command between: unsafe too
	for (const char* t : {"undo", "run_command"})
	{
		std::vector<R> hu = {a[0], rec (2, "cs_b", 0, t, t == std::string ("undo") ? "restore" : "unknown"), rec (3, "cs_a", 1, "write_notes", "undo", "f3")};
		c = RevertPlan::undoCheck ("cs_a", {hu[0], hu[2]}, hu, "p1");
		check ((std::string ("revert plan: another client's ") + t + " between the set's changes makes undo unsafe (#22)").c_str (), c.laterUndo && c.laterSet == "cs_b");
	}
	// a later change that only restores values (0 steps, kind restore, not undo) does not move the history
	std::vector<R> hr = {a[0], rec (2, "cs_b", 0, "set_mixer", "restore")};
	c = RevertPlan::undoCheck ("cs_a", {a[0]}, hr, "p1");
	check ("revert plan: a later mixer restore of another set moves no undo step", !c.laterUndo);
	// what was reverted by undo is out of Cubase's history; changes in another project do not count
	R undone = rec (2, "cs_b", 1);
	undone.reverted = true, undone.revertedByUndo = true;
	R elsewhere = rec (3, "cs_c", 1);
	elsewhere.project = "p2";
	c = RevertPlan::undoCheck ("cs_a", {a[0]}, {a[0], undone, elsewhere}, "p1");
	check ("revert plan: steps already undone and another project's steps are ignored", !c.laterUndo);
	// the set's own change taken back by deleting what it wrote: its steps are still there
	R own = rec (2, "cs_a", 1);
	own.reverted = true;
	c = RevertPlan::undoCheck ("cs_a", {a[0], own}, {a[0], own}, "p1");
	check ("revert plan: the set's own change reverted by deletion makes undo unsafe", c.laterUndo && c.laterSet == "cs_a");
	// a newer restore explains a different fingerprint; a missing record or a hand edit never undoes (#25)
	R restore = rec (2, "cs_a", 0, "set_tempo", "restore");
	restore.hasRestore = true;
	c = RevertPlan::undoCheck ("cs_a", {a[0], restore}, {a[0], restore}, "p1");
	check ("revert plan: a restore after the last undo step explains another fingerprint", c.restoreNewer && RevertPlan::historyClean (c, 0, false, "other"));
	c = RevertPlan::undoCheck ("cs_a", a, a, "p1");
	check ("revert plan: a record the history no longer holds, a hand edit or other content: no undo",
	       !RevertPlan::historyClean (c, 1, false, "f2") && !RevertPlan::historyClean (c, 0, true, "f2") && !RevertPlan::historyClean (c, 0, false, "f9"));
	c = RevertPlan::undoCheck ("cs_a", {rec (1, "cs_a", 0, "set_mixer", "restore")}, {}, "p1");
	check ("revert plan: a set without undo steps has nothing to undo", c.firstUndo == INT_MAX && c.undoSteps == 0 && !RevertPlan::historyClean (c, 0, false, ""));
}

/** map_project_time (issue #78): a fake map at 120 bpm 4/4 with a jump to 60 bpm at 8 s (bar 5) */
struct FakeMap
{
	double secondsToBeats (double s) const { return s <= 8 ? s * 2 : 16 + (s - 8); }
	double beatsToSeconds (double b) const { return b <= 16 ? b / 2 : 8 + (b - 16); }
	std::string format (double s) const
	{
		double b = secondsToBeats (s);
		long ticks = std::lround (b * 480);
		long bar = ticks / 1920, rest = ticks % 1920;
		return std::to_string (bar + 1) + "." + std::to_string (rest / 480 + 1) + "." + std::to_string (rest % 480 / 120 + 1) + "." + std::to_string (rest % 120);
	}
	double parsePosition (const nlohmann::json& v) const
	{
		if (v.is_number ())
			return beatsToSeconds ((v.get<double> () - 1) * 4);
		std::string t = v.get<std::string> ();
		if (!t.empty () && t.back () == 's')
			return std::stod (t);
		throw std::runtime_error ("bad position '" + t + "'");
	}
};

static void timeBatch ()
{
	using nlohmann::json;
	FakeMap m;
	auto r = TimeBatch::map (m, json::parse (R"({"items": [0, 1.5, {"start": 7.5, "end": 9.0}, "x", -1, 12], "relative_to": 3})"));
	auto& it = r["items"];
	check ("time batch: input order kept, bad items get their own error", it.size () == 6 && it[3].contains ("error") && it[4].contains ("error") &&
	       r["errors"] == 2 && it[5]["pos"] == "6.1.1.0", r.dump ());
	check ("time batch: seconds to beats and bar.beat.sixteenth.tick", it[1]["beats"] == 3.0 && it[1]["pos"] == "1.4.1.0", it[1].dump ());
	check ("time batch: a note across a tempo change: start and end converted separately",
	       it[2]["start"]["beats"] == 15.0 && it[2]["end"]["beats"] == 17.0 && it[2]["length_beats"] == 2.0 && it[2]["length_s"] == 1.5, it[2].dump ());
	check ("time batch: beats_after relative_to (bar 3 = beat 8), ready for write_notes", it[2]["start"]["beats_after"] == 7.0, it[2].dump ());
	r = TimeBatch::map (m, json::parse (R"({"items": [48000, {"start": 0, "end": 24000}], "unit": "samples", "sample_rate": 48000, "origin": "2s"})"));
	check ("time batch: samples from an origin", r["items"][0]["seconds"] == 3.0 && r["items"][1]["start"]["seconds"] == 2.0 &&
	       r["items"][1]["end"]["beats"] == 5.0 && r["origin"] == "2.1.1.0", r.dump ());
	r = TimeBatch::map (m, json::parse (R"({"items": [5, "2s", {"segment": 2, "start": 1, "end": 2}], "unit": "position"})"));
	check ("time batch: positions, and arranger chain items refused",
	       r["items"][0]["seconds"] == 8.0 && r["items"][1]["pos"] == "2.1.1.0" && r["items"][2]["error"].get<std::string> ().find ("arranger") != std::string::npos,
	       r.dump ());
	auto refused = [&] (const char* a) {
		try
		{
			TimeBatch::map (m, json::parse (a));
			return false;
		}
		catch (const std::exception&)
		{
			return true;
		}
	};
	check ("time batch: samples need a sample rate, origin only for seconds or samples, unknown units and empty lists refused",
	       refused (R"({"items": [1], "unit": "samples"})") && refused (R"({"items": [1], "unit": "beats", "origin": 2})") &&
	           refused (R"({"items": [1], "unit": "ticks"})") && refused (R"({"items": []})") && refused (R"({"items": [1], "sample_rate": 44100})"));
	json many = {{"items", json::array ()}};
	for (int i = 0; i < 2001; ++i)
		many["items"].push_back (i * 0.01);
	check ("time batch: at most 2000 items", refused (many.dump ().c_str ()));
}

/** Standard MIDI Files (import_midi), built byte by byte */
static std::string smf (int format, int division, const std::vector<std::string>& tracks)
{
	auto be = [] (uint32_t v, int n) { std::string s; while (n--) s += (char)((v >> (8 * n)) & 0xFF); return s; };
	std::string f = "MThd" + be (6, 4) + be (format, 2) + be ((uint32_t)tracks.size (), 2) + be (division, 2);
	for (auto& t : tracks)
		f += "MTrk" + be ((uint32_t)t.size (), 4) + t;
	return f;
}
static MidiFile::File readSmf (const std::string& s) { return MidiFile::parse ((const uint8_t*)s.data (), s.size ()); }
static std::string refusedSmf (const std::string& s)
{
	try { readSmf (s); }
	catch (const std::runtime_error& e) { return e.what (); }
	return "";
}

static void midiFile ()
{
	using namespace std::string_literals;
	auto near = [] (double a, double b) { return std::fabs (a - b) < 1e-9; };
	const std::string eot = "\x00\xFF\x2F\x00"s;
	// division 96: \x60 = one beat
	const std::string conductor = "\x00\xFF\x03\x04Song\x00\xFF\x58\x04\x03\x02\x18\x08\x00\xFF\x51\x03\x0A\x2C\x2A"s + eot; // 3/4, 90 bpm
	const std::string bass = "\x00\xFF\x03\x04""Bass\x00\xC1\x20\x00\xB1\x07\x64\x00\x91\x24\x50\x60\x24\x00\x00\x26\x51\x30\x81\x26\x40\x00\xE1\x00\x60"s + eot;
	{
		auto f = readSmf (smf (1, 96, {conductor, bass}));
		check ("midi file: the conductor track is no music track", f.tracks.size () == 1 && f.tracks[0].name == "Bass" && f.tracks[0].index == 1);
		auto& t = f.tracks[0];
		check ("midi file: running status, note-on velocity 0 ends a note", t.notes.size () == 2 && t.notes[0].pitch == 36 && t.notes[0].velocity == 80 &&
		       near (t.notes[0].length, 1) && near (t.notes[1].beat, 1) && near (t.notes[1].length, 0.5) && t.notes[1].channel == 1 && t.unended == 0);
		check ("midi file: program, CC and pitch bend", t.ctls.size () == 3 && t.ctls[0].type == MidiFile::CtlType::Program && t.ctls[0].value == 32 &&
		       t.ctls[1].controller == 7 && t.ctls[1].value == 100 && t.ctls[2].type == MidiFile::CtlType::PitchBend && t.ctls[2].value == 4096);
		check ("midi file: tempo and time signature", f.tempi.size () == 1 && std::fabs (f.tempi[0].bpm - 90) < 0.001 && f.signatures.size () == 1 && f.signatures[0].num == 3 && f.signatures[0].den == 4);
		check ("midi file: end of the music", near (f.end, 1.5));
		std::string m = smf (1, 96, {conductor, bass});
		std::string len; for (int i = 0; i < 4; ++i) len += (char)((m.size () >> (8 * i)) & 0xFF);
		check ("midi file: RMID wrapper", readSmf ("RIFF"s + len + "RMID" + "data" + len + m).tracks.size () == 1);
		for (size_t cut = 0; cut < m.size (); ++cut) // every truncation is read or refused, never a crash
			refusedSmf (m.substr (0, cut));
		for (size_t i = 0; i < m.size (); ++i)
			for (int v : {0x00, 0x7F, 0x80, 0xFF})
			{
				std::string x = m;
				x[i] = (char)v;
				refusedSmf (x);
			}
		check ("midi file: damaged files do not crash", true);
	}
	{ // format 0 with two channels: one track each; a note without note-off ends with the track
		auto f = readSmf (smf (0, 96, {"\x00\xFF\x03\x03""Mix\x00\x90\x3C\x64\x00\x99\x24\x64\x60\x89\x24\x00\x60\xFF\x2F\x00"s}));
		check ("midi file: format 0 is split by channel", f.tracks.size () == 2 && f.tracks[0].name == "Mix Ch 1" && f.tracks[1].name == "Mix Ch 10" && f.tracks[1].index == 2);
		check ("midi file: a note without note-off ends with its track", f.tracks[0].unended == 1 && near (f.tracks[0].notes[0].length, 2) && f.tracks[1].unended == 0);
	}
	{ // two overlapping notes of one pitch: first on, first off; a zero length becomes one tick
		auto f = readSmf (smf (1, 96, {"\x00\x90\x3C\x64\x30\x3C\x65\x30\x3C\x00\x30\x3C\x00\x00\x3E\x64\x00\x3E\x00"s + eot}));
		check ("midi file: overlapping notes of one pitch", f.tracks[0].notes.size () == 3 && near (f.tracks[0].notes[0].length, 1) && near (f.tracks[0].notes[1].length, 1));
		check ("midi file: no note of length 0", near (f.tracks[0].notes[2].length, 1.0 / 96));
	}
	{
		// Musical positions converted to seconds may fall just before a boundary.
		const double edge = 192 * 60.0 / 116;
		check ("replace: rounded boundary belongs to exactly one window",
		       MidiFile::inRange (edge - 0.000002, edge, edge + 1) &&
		       !MidiFile::inRange (edge - 0.000002, 0, edge) &&
		       !MidiFile::inRange (edge - 0.001, edge, edge + 1));
		MidiFile::File f;
		MidiFile::Track t;
		t.notes = {{0, 1, 60, 90, 0}, {1, 1, 61, 91, 0}};
		t.lyrics = {{0, "go-"}, {1, "\xe3\x81\x82"}};
		f.tracks.push_back (t);
		const auto bytes = MidiFile::write (f, "Lyrics");
		check ("midi import: UTF-8 and hyphens survive", readSmf (bytes).tracks.at (0).lyrics == t.lyrics);
		f.tracks[0].lyrics.emplace_back (1, "duplicate");
		f.tracks[0].lyrics.emplace_back (1.5, "orphan");
		auto filtered = readSmf (MidiFile::write (f, "Lyrics"));
		check ("midi import: skip duplicate and orphan", filtered.lyricsSkipped == 2 && filtered.tracks.at (0).lyrics == t.lyrics);
		check ("midi write: UTF-8 lyric meta events precede note-ons at the same tick",
		       bytes.find (std::string ("\xff\x05\x03go-\0\x90\x3c", 9)) != std::string::npos &&
		       bytes.find (std::string ("\xff\x05\x03\xe3\x81\x82\0\x90\x3d", 9)) != std::string::npos &&
		       readSmf (bytes).tracks.at (0).notes.size () == 2);
	}
	{ // what export_midi writes reads back as it was
		MidiFile::File f;
		f.tempi = {{0, 100}, {4, 133.7}};
		f.signatures = {{0, 3, 4}, {3, 7, 8}};
		MidiFile::Track t;
		t.name = "B\xC3\xA4ss\n";
		t.notes = {{1, 1, 60, 100, 2}, {0, 1, 60, 1, 2}, {0, 200, 127, 127, 15}, {2, 0, 0, 200, 0}};
		t.ctls = {{0, MidiFile::CtlType::CC, 0, 5, 2}, {0, MidiFile::CtlType::Program, 0, 33, 2}, {0.5, MidiFile::CtlType::PitchBend, 0, -8192, 2},
		          {0.5, MidiFile::CtlType::PitchBend, 0, 8191, 2}, {1, MidiFile::CtlType::Aftertouch, 0, 9, 2}, {1, MidiFile::CtlType::PolyPressure, 60, 8, 2}};
		MidiFile::Track empty;
		f.tracks = {t, empty};
		f.end = 8;
		const std::string bytes = MidiFile::write (f, "Song");
		auto r = readSmf (bytes);
		check ("midi write: format 1, 480 ppq, conductor and one chunk per track", r.format == 1 && r.ppq == 480 && (unsigned char)bytes[11] == 3 && r.tracks.size () == 1 && r.tracks[0].name == "B\xC3\xA4ss");
		check ("midi write: tempo and time signatures", r.tempi.size () == 2 && std::fabs (r.tempi[0].bpm - 100) < 1e-3 && std::fabs (r.tempi[1].bpm - 133.7) < 1e-3 && near (r.tempi[1].beat, 4) &&
		       r.signatures.size () == 2 && r.signatures[1].num == 7 && r.signatures[1].den == 8 && near (r.signatures[1].beat, 3));
		auto& n = r.tracks[0].notes;
		auto has = [&] (double beat, double len, int pitch, int vel, int ch) {
			return std::any_of (n.begin (), n.end (), [&] (auto& x) { return near (x.beat, beat) && near (x.length, len) && x.pitch == pitch && x.velocity == vel && x.channel == ch && !x.unended; });
		};
		check ("midi write: notes, repeated without a gap, long, shortest", n.size () == 4 && has (0, 1, 60, 1, 2) && has (1, 1, 60, 100, 2) && has (0, 200, 127, 127, 15) && has (2, 1.0 / 480, 0, 127, 0));
		auto& c = r.tracks[0].ctls;
		check ("midi write: controllers in their order", c.size () == 6 && c[0].type == MidiFile::CtlType::CC && c[1].type == MidiFile::CtlType::Program && c[1].value == 33 && c[2].value == -8192 &&
		       c[3].value == 8191 && c[4].type == MidiFile::CtlType::Aftertouch && c[4].value == 9 && c[5].controller == 60 && c[5].value == 8);
		check ("midi write: overlapping notes of one pitch are counted", MidiFile::overlaps (t) == 0 && [&] { t.notes[1].length = 1.5; return MidiFile::overlaps (t); }() == 1);
		f.end = 1e9;
		bool tooLong = false;
		try { MidiFile::write (f, ""); } catch (const std::runtime_error&) { tooLong = true; }
		check ("midi write: a range no MIDI file can hold is refused", tooLong);
	}
	check ("midi file: SMPTE time is refused", refusedSmf (smf (1, 0xE728, {bass})).find ("SMPTE") != std::string::npos);
	check ("midi file: format 2 is refused", refusedSmf (smf (2, 96, {bass})).find ("format 2") != std::string::npos);
	check ("midi file: another file is refused", refusedSmf ("RIFF....WAVEfmt ....").find ("not a Standard MIDI File") != std::string::npos);
	check ("midi file: SysEx is counted and skipped", [&] { auto f = readSmf (smf (1, 96, {"\x00\xF0\x03\x7E\x09\xF7"s + bass})); return f.sysex == 1 && f.tracks[0].notes.size () == 2; }());
	check ("midi file: names in Latin-1 and UTF-8", MidiFile::cleanText ("Fl\xF6te") == "Fl\xC3\xB6te" && MidiFile::cleanText ("Fl\xC3\xB6te\n ") == "Fl\xC3\xB6te" &&
	       MidiFile::cleanText ("\xC3") == "\xC3\x83");
	{
		MidiFile::File f;
		check ("midi file: no tempo, nothing to write", MidiFile::tempoPlan (f).empty () && MidiFile::signaturePlan (f).empty ());
		f.tempi = {{4, 100}, {8, 100}, {12, 90}};
		auto p = MidiFile::tempoPlan (f);
		check ("midi file: 120 bpm up to a later first tempo, repeats dropped", p.size () == 3 && p[0].bpm == 120 && p[1].beat == 4 && p[2].beat == 12);
		f.signatures = {{0, 4, 4}, {8, 3, 4}, {11, 3, 4}, {14, 6, 8}};
		check ("midi file: time signatures on bar lines", MidiFile::signaturePlan (f).size () == 3);
		f.signatures = {{0, 4, 4}, {6, 3, 4}};
		bool refused = false;
		try { MidiFile::signaturePlan (f); } catch (const std::runtime_error&) { refused = true; }
		check ("midi file: a time signature inside a bar is refused", refused);
	}
	{ // limits apply while the file is read, before a whole file of tiny tracks or notes is held
		std::vector<std::string> many (MidiFile::kMaxFileTracks + 1, "\x00\x90\x3C\x40"s);
		check ("midi file: too many tracks are refused while reading", refusedSmf (smf (1, 96, many)).find ("more than") != std::string::npos);
		std::string notes = "\x00\x90\x3C\x40"s;
		for (size_t i = 0; i < MidiFile::kMaxFileEvents; ++i)
			notes += "\x00\x3C\x40"s; // running status
		check ("midi file: too many events are refused while reading", refusedSmf (smf (0, 96, {notes})).find ("notes and controller events") != std::string::npos);
	}
	{
		MidiFile::File f;
		f.tracks.resize (0xFFFF);
		bool refused = false;
		try { MidiFile::write (f, "x"); } catch (const std::runtime_error&) { refused = true; }
		check ("midi file: more tracks than a file header counts are refused", refused);
	}
}

/** save_project: what is written where, and what is refused */
static void savePlan ()
{
	using namespace SavePlan;
#ifdef _WIN32
	check ("save: native path", target ("Piano", "C:\\m\\Song") == "C:\\m\\Song\\Piano.cpr");
	check ("save: Windows drive root", target ("D:/Song", "") == "D:\\Song.cpr");
	check ("save: absolute MIDI path", target ("C:/Musik/Grüße.MID", "", ".mid") == "C:\\Musik\\Grüße.MID");
	for (std::string bad : {"C:rel", "/rel", "d/rel", "D:\\..\\Song", "D:/./Song", "CON", "nul.mid", "COM1.ext", "file:stream", "\\\\host\\x", "x?", "D:\\x.\\a"})
	{
		bool rejected = false;
		try { target (bad, "C:\\m\\Song"); }
		catch (const std::runtime_error&) { rejected = true; }
		check ("save: invalid Windows path", rejected);
	}
#endif
	// Use the same save policy examples on both platforms. The fixture disk
	// spells its absolute paths with a leading slash and no drive.
	auto native = [] (std::string p) {
#ifdef _WIN32
		if (!p.empty () && p.front () == '/') p = "C:" + p;
#endif
		return nativePath (p);
	};
	auto fixture = [] (std::string p) {
#ifdef _WIN32
		if (p.rfind ("C:\\", 0) == 0) p.erase (0, 2);
		std::replace (p.begin (), p.end (), '\\', '/');
#endif
		return p;
	};
	std::set<std::string> disk;
	auto exists = [&] (const std::string& p) { return disk.count (fixture (p)) > 0; };
	auto got = [&] (const State& s, const char* path, bool copy) -> std::string {
		std::string p = path ? native (path) : "";
		try
		{
			auto r = plan ({native (s.path), native (s.folder), s.otherVersion}, path ? &p : nullptr, copy, exists);
			return std::string (r.kind == Kind::InPlace ? "save " : r.kind == Kind::First ? "first " : "copy ") + fixture (r.path);
		}
		catch (const std::runtime_error& e)
		{
			return std::string ("refused: ") + e.what ();
		}
	};
	auto refused = [&] (const State& s, const char* path, bool copy, const char* why) {
		auto r = got (s, path, copy);
		return r.rfind ("refused: ", 0) == 0 && r.find (why) != std::string::npos;
	};
	State fresh {"", "/m/Song"}, saved {"/m/Song/Song 1.2.cpr", "/m/Song"}, older {"/m/Song/Old.cpr", "/m/Song", true}, nowhere;

	check ("save: a new project needs a name", refused (fresh, nullptr, false, "never saved"));
	check ("save: a file name goes into the project folder", got (fresh, "Song", false) == "first /m/Song/Song.cpr");
	check ("save: the ending is not doubled, dots in a name stay", got (fresh, "v1.2.CPR", false) == "first /m/Song/v1.2.CPR" && got (fresh, "v1.2", false) == "first /m/Song/v1.2.cpr");
	check ("save: an absolute path", got (fresh, "/x/a.cpr", false) == "first /x/a.cpr" && got (nowhere, "/a", false) == "first /a.cpr");
	check ("save: a bare name without a project folder", refused (nowhere, "a", false, "absolute path"));
	check ("save: relative, dotted, hidden and empty names",
	       refused (fresh, "a/b.cpr", false, "absolute") && refused (fresh, "/m/../b.cpr", false, "..") && refused (fresh, "/m/./b", false, "..") &&
	           refused (fresh, ".cpr", false, "dot") && refused (fresh, "", false, "empty") && refused (fresh, "/m/", false, "dot") &&
	           refused (fresh, "..", false, "dot"));
	check ("save: characters and lengths", refused (fresh, "a:b", false, "character") && refused (fresh, "a\nb", false, "character") &&
	                                         refused (fresh, std::string (260, 'x').c_str (), false, "too long") && refused (fresh, std::string (1000, 'x').c_str (), false, "too long"));
	check ("save: a saved project goes to its own file", got (saved, nullptr, false) == "save /m/Song/Song 1.2.cpr" && got (saved, "/m/Song/Song 1.2.cpr", false) == "save /m/Song/Song 1.2.cpr" &&
	                                                         got (saved, "Song 1.2.cpr", false) == "save /m/Song/Song 1.2.cpr");
	check ("save: another name for a saved project is no silent Save As", refused (saved, "New", false, "copy: true"));
	check ("save: a file of another Cubase version", refused (older, nullptr, false, "another version") && got (older, nullptr, true) == "copy /m/Song/Old copy.cpr");
	check ("save: a backup file that is open", refused ({"/m/Song/Song.bak", "/m/Song"}, nullptr, false, "not a .cpr"));
	check ("save: a copy gets a free name", got (saved, nullptr, true) == "copy /m/Song/Song 1.2 copy.cpr");
	disk = {"/m/Song/Song 1.2 copy.cpr", "/m/Song/Song 1.2 copy 2.cpr", "/m/Song/Taken.cpr"};
	check ("save: ... also when there are copies", got (saved, nullptr, true) == "copy /m/Song/Song 1.2 copy 3.cpr");
	check ("save: nothing that exists is replaced", refused (saved, "Taken", true, "already a file") && refused (fresh, "Taken", false, "already a file") && refused (saved, "Song 1.2", true, "") == false);
	disk.insert (saved.path);
	check ("save: a copy never replaces the project itself", refused (saved, "Song 1.2.cpr", true, "already a file"));
	check ("save: a copy stays next to the project", refused (saved, "/x/b.cpr", true, "next to the project"));
	check ("save: no copy of a project that was never saved", refused (fresh, "b", true, "never saved"));
}

/** set_recording_setup: what a call asks for, what is missing before a recording, and the way back */
static void recordingSetup ()
{
	using namespace RecordingSetup;
	auto refused = [] (const json& a, const char* why) {
		try { parse (a); } catch (const std::runtime_error& e) { return std::string (e.what ()).find (why) != std::string::npos; }
		return false;
	};
	check ("recording: an empty call is refused", refused (json::object (), "nothing to set") && refused ({{"disarm_others", false}}, "nothing to set"));
	check ("recording: a track without a setting", refused ({{"tracks", json::array ({{{"track", "Vox"}}})}}, "say what to set"));
	check ("recording: an entry without a track", refused ({{"tracks", json::array ({{{"armed", true}}})}}, "needs 'track'"));
	check ("recording: switches are true or false", refused ({{"metronome", 1}}, "'metronome'") && refused ({{"tracks", json::array ({{{"track", 1}, {"armed", "yes"}}})}}, "'armed'"));
	check ("recording: an input is a name or null", refused ({{"tracks", json::array ({{{"track", 1}, {"input", 2}}})}}, "'input'"));
	for (json bars : {json (0), json (17), json (2.5), json ("2"), json (1e300)})
		check (("recording: count-in of " + bars.dump () + " bars is refused").c_str (), refused ({{"count_in_bars", bars}}, "1 to 16"));
	auto p = parse ({{"tracks", json::array ({{{"track", 2}, {"armed", true}, {"input", nullptr}}})}, {"count_in_bars", 2}, {"disarm_others", true}});
	check ("recording: only what is named is set", p.tracks.size () == 1 && p.tracks[0].armed == true && !p.tracks[0].monitor && p.tracks[0].input && p.tracks[0].input->is_null () && p.onlyThese && !p.metronome);
	check ("recording: a length switches the count-in on, unless it says otherwise",
	       p.countIn == true && p.countInBars == 2 && parse ({{"count_in_bars", 2}, {"count_in", false}}).countIn == false);

	json vox = {{"track", "Vox"}, {"id", "trk_1"}, {"armed", false}, {"monitor", false}, {"input", "Stereo In"}};
	json keys = {{"track", "Keys"}, {"id", "trk_2"}, {"armed", true}, {"monitor", true}, {"input", nullptr}};
	json before = {{"tracks", {vox, keys}}, {"metronome", {{"on", false}, {"while_recording", true}, {"while_playing", true}, {"count_in", false}, {"count_in_bars", 4}}}};
	json n = notes (before);
	check ("recording: an armed track without an input is named", n.size () == 1 && n[0].get<std::string> ().find ("'Keys'") == 0);
	json after = before;
	after["tracks"][0]["armed"] = true;
	after["tracks"][0]["input"] = "Mic 1";
	after["tracks"][1]["armed"] = false;
	after["metronome"] = {{"on", true}, {"while_recording", false}, {"while_playing", true}, {"count_in", true}, {"count_in_bars", 2}};
	n = notes (after);
	check ("recording: a click that is silent while recording is named", n.size () == 1 && n[0].get<std::string> ().find ("silent while recording") != std::string::npos);
	check ("recording: no armed track", notes ({{"tracks", {vox}}})[0].get<std::string> ().find ("no track is armed") == 0);
	json back = restoring (before, after);
	check ("recording: the way back holds exactly what changed",
	       back == json ({{"tracks", {{{"track", "trk_1"}, {"armed", false}, {"input", "Stereo In"}}, {{"track", "trk_2"}, {"armed", true}}}},
	                      {"metronome", false}, {"click_while_recording", true}, {"count_in", false}, {"count_in_bars", 4}}));
	auto again = parse (back);
	check ("recording: the way back can be called, and keeps the count-in off", again.tracks.size () == 2 && again.countIn == false && again.countInBars == 4);
	json bars = before;
	bars["metronome"]["count_in_bars"] = 1;
	check ("recording: only the length changed", parse (restoring (before, bars)).countIn == false);
	check ("recording: nothing changed, nothing to restore", restoring (before, before).empty ());
}

static void pluginInventory ()
{
	namespace fs = std::filesystem;
	const fs::path root = temporaryPath ("-plugins");
	fs::create_directories (root);
	auto present = [&] { return PluginInventory::installed ({root / "missing", root}, "Omnivocal", true); };
	check ("plug-in inventory: missing installation", !present ());
	const auto bundle = root / "Vendor/Nested/Omnivocal.vst3";
	fs::create_directories (bundle / "Contents/Resources");
	std::ofstream (bundle / "Contents/Resources/icon.png") << "resource";
	check ("plug-in inventory: resources alone are not an installed binary", !present ());
#ifdef _WIN32
	const auto module = bundle / "Contents/x86_64-win/Omnivocal.vst3";
	const auto other = bundle / "Contents/arm64-win/Omnivocal.vst3";
#else
	const auto module = bundle / "Contents/MacOS/Omnivocal";
	const auto other = bundle / "Contents/x86_64-win/Omnivocal.vst3";
#endif
	fs::create_directories (other.parent_path ());
	std::ofstream (other) << "other platform";
	check ("plug-in inventory: another platform does not qualify", !present ());
	fs::create_directories (module.parent_path ());
	std::ofstream (module).close ();
	check ("plug-in inventory: empty binary does not qualify", !present ());
	std::ofstream (module) << "fixture binary";
	check ("plug-in inventory: nested installed bundle", present ());
	check ("plug-in inventory: names ignore case", PluginInventory::installed ({root}, "OMNIVOCAL", true));
	check ("plug-in inventory: no partial name match", !PluginInventory::installed ({root}, "Omni", true));
	fs::remove (module);
	check ("plug-in inventory: removal is seen on the next check", !present ());
#ifdef _WIN32
	std::ofstream (root / "Omnivocal.vst3") << "single DLL";
	check ("plug-in inventory: Windows single-file VST3", present ());
#endif
	fs::remove_all (root);
}

static void audioImport ()
{
	auto probe = [] (const char* name, const std::string& header, int expected, double duration) {
		FILE* f = std::tmpfile ();
		if (!f)
		{
			check (name, false, "tmpfile failed");
			return;
		}
		std::fwrite (header.data (), 1, header.size (), f);
		std::rewind (f);
		int channels = -1;
		double seconds = AudioImport::seconds (f, channels);
		std::fclose (f);
		check (name, channels == expected && seconds == duration);
	};
	using namespace std::string_literals;
	auto wave = "RIFF\x24\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x80\xbb\0\0\0\xee\2\0\4\0\x10\0data\0\xee\2\0"s;
	probe ("stereo WAV", wave, 2, 1);
	probe ("truncated fmt", wave.substr (0, 25), 0, -1);
	probe ("RF64 stereo", "RF64"s + wave.substr (4), 2, 1);
	wave[22] = 1;
	wave[29] = 0x77;
	wave[30] = 1;
	wave[32] = 2;
	probe ("mono WAV", wave, 1, 2);
	auto aiff = "FORM\0\0\0\x1e""AIFFCOMM\0\0\0\x12\0\2\0\0\xbb\x80\0\x10\x40\x0e\xbb\x80\0\0\0\0\0\0"s;
	probe ("stereo AIFF", aiff, 2, 1);
	aiff[21] = 1;
	probe ("mono AIFF", aiff, 1, 1);
}

static void audioFileMetadata () {
    const auto path = std::filesystem::temp_directory_path () / std::filesystem::u8path (u8"cubase-Pr\u00fcfung-\u6771\u4eac-" + std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ()) + ".wav");
    Audio::Buffer b; b.sampleRate = 48000; b.channels.assign (2, std::vector<float> (10001));
    for (size_t i = 0; i < b.frames (); ++i) { b.channels[0][i] = float (int (i % 101) - 50) / 100; b.channels[1][i] = -b.channels[0][i]; }
    Audio::writeFloatWav (path.u8string (), b);
    int channels = 0;
    const auto duration = AudioImport::seconds (path.u8string (), channels);
    check ("UTF-8 import path", channels == 2 && std::abs (duration - b.seconds ()) < 1e-9);
    auto read = Audio::read (path.u8string ());
    if (Audio::fileFrames (path.u8string ()) != b.frames () || read.channels != b.channels) ++failures;
    // A truncated final frame is not counted, even if the header claims more.
    auto size = std::filesystem::file_size (path);
    std::filesystem::resize_file (path, size - 11);
    if (Audio::fileFrames (path.u8string ()) != b.frames () - 2 || Audio::read (path.u8string ()).frames () != b.frames () - 2) ++failures;
    std::filesystem::remove (path);
}

int main ()
{
    {
        using CubaseMcp::ProjectSafety::uniqueProject;
        int reads = 0, project = 1;
        auto first = [&] { ++reads; return &project; };
        check ("project lookup: empty hub", !uniqueProject ([] { return 0; }, first) && !reads);
        for (int count : {-1, 2})
        {
            bool refused = false;
            try { uniqueProject ([=] { return count; }, first); }
            catch (const std::runtime_error&) { refused = true; }
            check ("project lookup: no guessing", refused && !reads);
        }
        check ("project lookup: singleton", uniqueProject ([] { return 1; }, first) == &project && reads == 1);
        bool failed = false;
        try { uniqueProject ([] { return 1; }, [] () -> int* { return nullptr; }); }
        catch (const std::runtime_error&) { failed = true; }
        check ("project lookup: missing singleton is an error", failed);
    }
    {
        using Cache = RecoverySnapshot::Notes;
        Cache cache;
        const Cache::Key a {"A", "1", 0., 1.}, b {"B", "2", 0., 1.};
        auto seed = [&] {
            cache.prepare ("p", "set", "120", 0, "");
            cache.parts[a] = {1, 2, 3};
            cache.parts[b] = {4};
        };
        seed ();
        cache.prepare ("p", "set", "120", 0, "A");
        check ("undo: writing A preserves only untouched B", !cache.parts.count (a) && cache.parts.at (b)[0] == 4);
        check ("undo: moved part misses", !cache.parts.count ({"B", "2", 1., 2.}));
        for (int i = 0; i < 5; ++i)
        {
            seed ();
            cache.prepare (i == 0 ? "other" : "p", i == 1 ? "new" : i == 2 ? "" : "set",
                           i == 3 ? "99" : "120", i == 4, "");
            check ("undo: project, set, unnamed call, timing or hand edit invalidates notes", cache.parts.empty ());
        }

    }
    using namespace CubaseMcp::Watch;
    check ("watch: processing toggles with an attached observer do not invalidate undo",
           !lostObservation (true, true) && lostObservation (true, false));
    check ("watch: delayed client notification stays attributed on late poll", !externalEdit (1999, 2000, false));
    check ("watch: manual edit at expiry protects undo", externalEdit (2000, 2000, false));
    check ("watch: long active client edit does not become a hand edit", !externalEdit (20000, 2000, false, true));
    check ("watch: real hand edit after completion remains external", externalEdit (20000, 2000, false, false));
    check ("watch: render notification stays attributed on late poll", !externalEdit (3100, 2000, true));
    unsigned pending = 0;
    for (auto received : {1200, 1900, 2200})
        pending += externalEdit (received, 2000, false);
    check ("watch: suspended poll preserves intervening user edit", pending == 1);
    check ("watch: pending work resumes faster than idle polling", pollDelayMs (true) > 0 && pollDelayMs (true) < pollDelayMs (false));
    {
        using Cache = CubaseMcp::ExpiringCache<int>;
        Cache cache (2, std::chrono::seconds (30));
        const auto t = Cache::Clock::time_point {};
        cache.put ("library-v1/query", 7, t);
        if (cache.get ("library-v1/query", t) != 7 || cache.get ("library-v2/query", t)) ++failures;
        if (cache.get ("library-v1/query", t + std::chrono::seconds (30))) ++failures;
        cache.put ("old", 1, t); cache.put ("new", 2, t + std::chrono::seconds (1)); cache.put ("newest", 3, t + std::chrono::seconds (2));
        if (cache.get ("old", t + std::chrono::seconds (3)) || cache.get ("newest", t + std::chrono::seconds (3)) != 3) ++failures;
    }
    audioFileMetadata ();
    {
        using RevertPlan::sendSnapshot;
        const json a = {{"slot", 2}, {"destination", "Room"}, {"volume_db", -3}, {"on", true}, {"pre_fader", false}};
        const json b = {{"slot", 7}, {"destination", "Delay"}};
        const json one = {{"track", "Lead"}, {"sends", json::array ({a})}};
        json both = {{"track", "Lead"}, {"sends", json::array ({b, a})}};
        check ("other sends and sparse ordering do not conflict", sendSnapshot (one, 2) == sendSnapshot (both, 2));
        check ("empty slot distinguishes removal and reuse", sendSnapshot (one, 7) != sendSnapshot (both, 7) &&
               sendSnapshot (one, 4) == sendSnapshot (both, 4));
        for (auto key : {"destination", "volume_db", "on", "pre_fader"})
        {
            auto later = both;
            later["sends"][1][key] = nullptr;
            check ("later change on the same send protected", sendSnapshot (one, 2) != sendSnapshot (later, 2));
        }
        both["track"] = "Other";
        check ("different source is protected", sendSnapshot (one, 2) != sendSnapshot (both, 2));
        both["sends"].push_back (a);
        bool refused = false;
        try { sendSnapshot (both, 2); } catch (const std::runtime_error&) { refused = true; }
        check ("duplicate send slots are ambiguous", refused);
    }
    if (RevertPlan::needsFingerprint (0) || !RevertPlan::needsFingerprint (1)) ++failures;
    {
        using namespace CubaseMcp::ProjectSafety;
        check ("manual solo changes win", soloConflict ({{"a", false}}, "a", true) &&
               !soloConflict ({{"a", true}}, "a", true) && !soloConflict (json::object (), "a", true));
        check ("zero steps cannot imply restoration", previewOutcome (false, 0, "rev").find ("incomplete") != std::string::npos &&
               previewOutcome (true, 0, "rev").find ("Nothing was changed") != std::string::npos);
        namespace fs = std::filesystem;
        const auto scratch = fs::temp_directory_path () / fs::u8path ("MCP-Jörg-" + std::to_string (std::chrono::steady_clock::now ().time_since_epoch ().count ()));
        fs::create_directory (scratch);
        auto file = scratch / fs::u8path ("Hörvergleich.json");
        CubaseMcp::writeAtomic (file, "old");
        CubaseMcp::writeAtomic (file, "new");
        std::string text;
        std::ifstream (file) >> text;
        bool rejectedWrite = false;
        try { CubaseMcp::writeAtomic (scratch, "invalid"); } catch (const std::exception&) { rejectedWrite = true; }
        check ("failed atomic publish preserves existing directory and contents", rejectedWrite && text == "new" && fs::exists (file));
        fs::remove (file);
        fs::remove (scratch);
        using namespace CubaseMcp::ProjectApi;
        for (auto v : {"loud", "5.3.1.0", "nan", "0x12", "1e999", "127.1", "128", "1x"})
        {
            bool refused = false;
            try { strictInt (v, "velocity", 1, 127); } catch (const std::exception&) { refused = true; }
            check ("invalid MIDI value", refused);
        }
        check ("numeric text retained", strictInt ("101", "velocity", 1, 127) == 101);
        json mix = {{"id","track"}, {"volume_db",0}, {"output","Stereo Out"}};
        json args = {{"volume_db",-17}, {"output","missing"}};
        check ("mixer preflight refusal", mixerFailure (args, mix, mix).at ("kind") == "unchanged");
        auto moved = mix;
        moved["volume_db"] = -17;
        auto partial = mixerFailure (args, mix, moved);
        check ("partial mixer restore only includes changed controls", partial.at ("kind") == "restore" &&
               partial.at ("restore").at (0).at ("arguments") == json {{"track","track"}, {"volume_db",0}});
        moved["id"] = "different";
        check ("identity change cannot restore", mixerFailure (args, mix, moved).at ("kind") == "unknown");
        check ("timeout outcomes", std::string (CubaseMcp::HostSafety::timeoutMessage (true)).find ("unknown") != std::string::npos &&
               std::string (CubaseMcp::HostSafety::timeoutMessage (false)).find ("not sent") != std::string::npos);
        auto undo = failedChange (2, true, nullptr);
        auto unknown = failedChange (0, false, {{"level", 0.3}});
        check ("failure after undo steps takes priority", undo.at ("kind") == "undo" &&
               explanation (undo).find ("2 undo step") != std::string::npos);
        check ("preflight and uncertain failures differ", failedChange (0, true, nullptr).at ("kind") == "unchanged" &&
               unknown.at ("before").at ("level") == 0.3 && failedChange (0, false, nullptr).at ("kind") == "unknown");
        json track = {{"type", "midi"}, {"parts", json::array ()}};
        check ("empty track can go", keepReason (track).empty ());
        for (auto k : {"unrecognized", "inspection_incomplete", "versions"}) {
            auto t = track; t[k] = {1, 2};
            check ("keep uncertain track", !keepReason (t).empty ());
        }
        check ("keep folder with children", !keepReason ({{"type", "folder"}, {"child_tracks", 1}}).empty ());
    }
    using TC = ToolContract;
    using M = TC::Mutation;
    using F = TC::Files;
    check ("contracts: transport playback is observational and recording needs consent",
        !TC(M::Transport).evaluate({{"action", "play"}}).changesProject &&
        TC(M::Transport).evaluate({{"action", "record"}}).consent.count("record") == 1);
    check ("contracts: export writes files only outside dry run",
        !TC(M::Never, F::Midi).evaluate({}).changesProject && TC(M::Never, F::Midi).evaluate({}).writesFiles &&
        !TC(M::Never, F::Midi).evaluate({{"dry_run", true}}).writesFiles);
    check ("contracts: preview, confirmation and save effects",
        !TC(M::Apply).evaluate({}).changesProject && TC(M::Apply).evaluate({{"apply", true}}).changesProject &&
        !TC(M::Confirm).evaluate({}).changesProject && TC(M::Confirm).evaluate({{"confirm", true}}).changesProject &&
        TC(M::Default, F::None, TC::Save).evaluate({{"path", "test.cpr"}}).saveOver &&
        !TC(M::Default, F::None, TC::Save).evaluate({{"copy", true}}).saveOver);
    check ("contracts: preparation and note caching are explicit capabilities",
        !TC(M::Never, F::None, TC::Passive).nativePreparation && TC().nativePreparation &&
        TC(M::Default, F::None, TC::PreserveNotes).preservesNotes && !TC().preservesNotes);
    {
        const json schema = {{"type", "object"}, {"additionalProperties", false},
            {"properties", {{"windows", {{"type", "array"}, {"minItems", 1}, {"maxItems", 2},
                {"items", {{"type", "object"}, {"required", {"from"}}, {"additionalProperties", false},
                    {"properties", {{"from", {{"type", "number"}, {"minimum", 0}}}}}}}}},
                {"mode", {{"type", "string"}, {"enum", {"bars", "none"}}}},
                {"count", {{"type", "integer"}, {"maximum", 4}}}}}};
        auto accepts = [&](const json& args) { return thrown([&] { ToolArguments::normalize(schema, args); }).empty(); };
        check ("arguments: nested shapes, enums and bounds accept documented values",
            accepts({{"windows", {{{"from", 0}}}}, {"mode", "bars"}, {"count", 3.0}}));
        check ("arguments: nested type, required fields and unknown keys are checked",
            !accepts({{"windows", {{{"from", "zero"}}}}}) && !accepts({{"windows", {json::object()}}}) &&
            !accepts({{"windows", {{{"from", 0}, {"extra", true}}}}}));
        check ("arguments: arrays, enums and numeric bounds are checked",
            !accepts({{"windows", json::array()}}) && !accepts({{"windows", {{{"from", 0}}, {{"from", 1}}, {{"from", 2}}}}}) &&
            !accepts({{"mode", "typo"}}) && !accepts({{"count", 5}}) && !accepts({{"windows", {{{"from", -1}}}}}));
        check ("arguments: optional top-level null is omitted; non-object and unknown arguments fail",
            accepts({{"mode", nullptr}}) && !accepts(json::array()) && !accepts({{"extra", 1}}));
    }
    if (!CubaseMcp::HostImage::matchesMajor("99", "99.12.34.5678") ||
        CubaseMcp::HostImage::matchesMajor("99", "16.0.10.208") ||
        CubaseMcp::HostImage::matchesMajor("invalid", "16.0") ||
        !CubaseMcp::HostImage::matchesMajor("", "future")) ++failures;
    Abi::ResolutionState resolution;
    resolution.set("method", 1, "missing", "ambiguous method");
    resolution.set("method", 2, "code_resolved");
    if (!resolution.record("method")["partial"].get<bool>() || resolution.record("method")["reason"] != "ambiguous method") ++failures;
    resolution.set("method", 1, "code_resolved");
    if (resolution.record("method")["state"] != "code_resolved") ++failures;
    auto scope = CubaseMcp::changeScope({{"track", "Piano from=🎹"}, {"tracks", {"Piano from=🎹", "Bass", 42}}, {"from", "9.1.1.0"}});
    if (scope["tracks"].size() != 3 || scope["tracks"][0] != "Piano from=🎹" || scope["from"] != "9.1.1.0") ++failures;
    { // Cubase follows the modules' switches with modules_bypass only after the call: the late value is no edit
        auto strip = [](bool all, json comp, json gate = nullptr, double threshold = .5) {
            json modules = {{{"kind", "compressor"}, {"module", "Standard Compressor"}, {"bypass", comp}, {"params", {{{"index", 0}, {"normalized", threshold}}}}},
                            {{"kind", "gate"}, {"module", gate.is_null() ? json() : json("Noise Gate")}}};
            if (!gate.is_null()) modules[1]["bypass"] = gate;
            return CubaseMcp::settledStrip({{"modules", modules}, {"modules_bypass", all}});
        };
        const json empty = {{"modules", json::array({{{"kind", "gate"}, {"module", nullptr}}})}, {"modules_bypass", true}};
        if (strip(false, true) != strip(true, true) || strip(true, true, false) != strip(false, true, false) ||
            strip(false, true) == strip(true, false) || strip(false, true) == strip(true, true, nullptr, .6) ||
            strip(false, true, true) == strip(false, true, false) || CubaseMcp::settledStrip(empty) != empty) ++failures;
    }
	audioImport ();
	pluginInventory ();
	recordingSetup ();
	savePlan ();
	midiFile ();
	timeBatch ();
	demoGroove ();
	soundDescriptors ();
	listening ();
	previews ();
	renderVariation ();
	vocalPasses ();
	review ();
	delivery ();
	mixReview ();
	mixReviewKinds ();
	mixSetup ();
	tuneSearch ();
	storedBaselines ();
	automationShapes ();
	variations ();
	revoicing ();
	combining ();
	bandOverlap ();
	verifiedBuilds ();
	windowChoice ();
	editionFromTitles ();
	hostImage ();
	hostCode ();
	jobLanes ();
	answerPlan ();
	transportClaims ();
	noteSelection ();
	projectWorkflows ();
	compTests ();
	regionTests ();
	organizerTests ();
	trackRefs ();
	revertPlan ();
	printf ("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
