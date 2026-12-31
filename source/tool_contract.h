// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <functional>
#include <set>
#include <string>
namespace CubaseMcp {
struct CallEffects {
    bool changesProject = false, writesFiles = false, diagnostic = false, saveOver = false;
    std::set<std::string> consent;
};
// One argument-dependent contract drives access checks, serialization and recovery.
struct ToolContract {
    enum class Mutation { Default, Never, Transport, Confirm, Variation, Apply, MixExperiment };
    enum class Files { None, Delivery, Midi, Preview };
    Mutation mutation = Mutation::Default;
    Files files = Files::None;
    bool diagnostic = false, command = false, save = false, canonicalTrack = false, nativePreparation = true;
    static bool flag(const nlohmann::json& a, const char* k) {
        return a.contains(k) && a[k].is_boolean() && a[k].get<bool>();
    }
    CallEffects evaluate(const nlohmann::json& a) const {
        auto text = [&](const char* k) { return a.contains(k) && a[k].is_string() ? a[k].get<std::string>() : std::string(); };
        CallEffects e;
        e.diagnostic = diagnostic;
        e.changesProject = mutation != Mutation::Never;
        if (mutation == Mutation::Transport) e.changesProject = text("action") != "position" && text("action") != "play" && text("action") != "stop";
        else if (flag(a, "dry_run") || flag(a, "check_only")) e.changesProject = false;
        else if (layoutPreview && a.contains("layout") && !a.contains("revision")) e.changesProject = false;
        else if (mutation == Mutation::Confirm) e.changesProject = flag(a, "confirm");
        else if (mutation == Mutation::Variation) e.changesProject = a.contains("apply") || a.contains("preview");
        else if (mutation == Mutation::Apply) e.changesProject = flag(a, "apply");
        else if (mutation == Mutation::MixExperiment) e.changesProject = text("kind") != "eq_cut" || flag(a, "confirm_whole_track");
        e.writesFiles = (files == Files::Delivery && flag(a, "confirm")) || (files == Files::Midi && !flag(a, "dry_run")) ||
            (files == Files::Preview && a.contains("preview_folder") && a.contains("encode"));
        if (command) {
            e.consent.insert("run_command");
            if (!flag(a, "check_only")) {
                auto canonical = [](std::string s) {
                    for (auto& ch : s)
                        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
                    return s;
                };
                const auto category = canonical(text("category")), name = canonical(text("name"));
                if (category == "macro" || category == "macros")
                    e.consent.insert({"record", "save", "discard"});
                if (category == "file") {
                    if (name == "save" || name == "save as" || name == "save new version")
                        e.consent.insert("save");
                    if (name == "revert") e.consent.insert("discard");
                }
                if (category == "transport" && name.find("record") != std::string::npos)
                    e.consent.insert("record");
            }
        }
        else if (mutation == Mutation::Transport && text("action") == "record") e.consent.insert("record");
        else if (flag(a, "discard")) e.consent.insert("discard");
        else if (save && e.changesProject && !flag(a, "copy")) {
            if (!a.contains("path")) e.consent.insert("save");
            else e.saveOver = true;
        }
        return e;
    }
    enum Option { Diagnostic = 1, Command = 2, Save = 4, CanonicalTrack = 8, Passive = 16, PreserveNotes = 32, LayoutPreview = 64 };
    bool preservesNotes = false, layoutPreview = false;
    ToolContract(Mutation m = Mutation::Default, Files f = Files::None, unsigned options = 0)
        : mutation(m), files(f), diagnostic(options & Diagnostic), command(options & Command),
          save(options & Save), canonicalTrack(options & CanonicalTrack), nativePreparation(!(options & Passive)),
          preservesNotes(options & PreserveNotes), layoutPreview(options & LayoutPreview) {}
};
}
