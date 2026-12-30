// SPDX-License-Identifier: Apache-2.0
#include "editor_workflows.h"
#include <iostream>
#include <stdexcept>
using namespace CubaseMcp::Editor;
void check (bool ok, const char* text) { if (!ok) throw std::runtime_error (text); }
template<class F> void refuses (F fn) { bool failed = false; try { fn (); } catch (const std::exception&) { failed = true; } check (failed, "unsafe operation accepted"); }
int main () {
    try {
        json files = {{"access.json", {{"default", "assist"}, {"custom", 42}, {"allow", {"unknown"}}}}, {"references.json", {{"references", json::array ()}}}, {"auditions.json", json::array ()}};
        json edit = {{"project", "p"}, {"change_set", "cs_1"}, {"started", "2026-01-01"}, {"status", "finished"}, {"records", {{{"seq", 1}}}}};
        std::string project = "p", language; int writes = 0, confirms = 0; bool malformed = false, changePlan = false;
        Services s;
        s.read = [&] (auto name) { return files.contains (name) ? files[name] : json::object (); };
        s.edit = [&] (auto name, auto change) { auto copy = s.read (name); change (copy); files[name] = copy; ++writes; };
        s.token = [] { return std::string (64, 'a'); };
        s.revision = [] (auto path) { return path == "reference.wav" ? "rv_test" : ""; };
        s.saveLanguage = [&] (auto code) { language = code; };
        s.call = [&] (auto tool, const json& args) -> json {
            if (tool == "cubase_status") return {{"project", {{"id", project}, {"name", "Fixture"}, {"open", !project.empty ()}}}};
            if (tool == "list_changes") return args.contains ("change_set") ? edit : json {{"change_sets", {edit}}};
            if (tool == "revert_changes") {
                if (args.value ("confirm", false)) { ++confirms; return {{"complete", !changePlan}, {"plan_changed", changePlan}}; }
                return malformed ? json::object () : json {{"change_set", "cs_1"}, {"plan", {{{"change", "Fixture"}, {"status", "will do"}, {"action", "restore"}}}}};
            }
            throw std::runtime_error ("Unexpected tool");
        };
        for (auto code : {"en", "de", "fr", "es", "it", "pt", "ja", "zh", "ru"}) {
            Workflows w (s, code);
            for (auto page : {"permissions", "references", "language", "changes", "auditions"}) check (!w.show (page).title.empty (), "empty translated page");
        }
        Workflows w (s, "en"); w.show ("permissions");
        w.action ("allow", {{"save", true}});
        check (files["access.json"]["custom"] == 42 && files["access.json"]["allow"] == json::array ({"unknown", "save"}), "unknown policy keys lost");
        w.action ("client", {{"client", "  Example  "}, {"mode", 1}});
        check (files["access.json"]["clients"]["example"] == "assist", "client normalization");
        check (w.action ("key:example").copy.size () == 64, "key copy");
        w.action ("remove-client:example"); check (!files["access.json"]["keys"].contains ("example"), "removed key retained");
        w.show ("changes"); w.action ("review:0"); check (!confirms, "preview changed project");
        project = "other"; refuses ([&] { w.action ("revert"); }); check (!confirms, "wrong project reverted"); project = "p";
        edit["records"][0]["seq"] = 2; refuses ([&] { w.action ("revert"); }); edit["records"][0]["seq"] = 1;
        malformed = true; refuses ([&] { w.action ("review:0"); }); malformed = false;
        changePlan = true; auto recheck = w.action ("revert"); check (confirms == 1 && recheck.title == "What will change", "changed plan applied automatically");
        changePlan = false; w.action ("revert"); check (confirms == 2, "confirmed recovery missing");
        w.show ("references"); project = "other"; int before = writes; refuses ([&] { w.action ("reference", {{"path", "reference.wav"}}); }); check (writes == before, "reference approved for changed project"); project = "p";
        w.action ("reference", {{"path", "reference.wav"}, {"label", "Fixture"}});
        auto id = files["references.json"]["references"][0]["id"];
        files["references.json"]["references"].insert (files["references.json"]["references"].begin (), json {{"id", "unrelated"}});
        check (w.action ("reference-code:0").copy == id, "reference copy changed after refresh");
        w.action ("revoke:1"); check (files["references.json"]["references"].size () == 1, "reference revocation");
        w.show ("language"); w.action ("language", {{"language", 9}}); check (language == "ru", "language selection");
        check (Workflows::ranking ("B A", 2, 2) == json::array ({2, 1}), "ranking");
        for (auto bad : {"B B", "B C", "A B"}) refuses ([&] { Workflows::ranking (bad, 2, 2); });
        json audition = {{"created", "2026-01-01T10:00:00"}, {"takes", {json::object (), json::object ()}}, {"order", {1, 0}}};
        check (Workflows::pending (audition, "2026-01-01T00:00:00"), "valid comparison");
        check (!Workflows::pending (audition, "2026-01-02T00:00:00"), "expired comparison");
        audition["order"] = {0, 0}; check (!Workflows::pending (audition, ""), "duplicate take");
        std::cout << "Editor workflows: nine languages, permission preservation, project/record guards, preview validation, reference identity and ranking passed\n";
    } catch (const std::exception& e) { std::cerr << e.what () << '\n'; return 1; }
}
