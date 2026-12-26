// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <functional>
#include <set>
#include <string>
namespace CubaseMcp {
struct CallEffects {
    bool changesProject = false, writesFiles = false, diagnostic = false, saveOver = false;
    std::string consent;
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
        else if (mutation == Mutation::Confirm) e.changesProject = flag(a, "confirm");
        else if (mutation == Mutation::Variation) e.changesProject = a.contains("apply") || a.contains("preview");
        else if (mutation == Mutation::Apply) e.changesProject = flag(a, "apply");
        else if (mutation == Mutation::MixExperiment) e.changesProject = text("kind") != "eq_cut" || flag(a, "confirm_whole_track");
        e.writesFiles = (files == Files::Delivery && flag(a, "confirm")) || (files == Files::Midi && !flag(a, "dry_run")) ||
            (files == Files::Preview && a.contains("preview_folder") && a.contains("encode"));
        if (command) e.consent = "run_command";
        else if (mutation == Mutation::Transport && text("action") == "record") e.consent = "record";
        else if (flag(a, "discard")) e.consent = "discard";
        else if (save && e.changesProject && !flag(a, "copy")) {
            if (!a.contains("path")) e.consent = "save";
            else e.saveOver = true;
        }
        return e;
    }
    static ToolContract forTool(const std::string& name, bool readOnly, bool debug) {
        ToolContract c;
        static const std::set<std::string> no = {
            "export_mix", "analyze_audio", "compare_tracks", "compare_reference", "list_commands", "cubase_status",
            "measure_render_variation", "watch_sound", "audition_takes", "compare_structure", "export_delivery",
            "render_contexts", "check_delivery", "review_passage", "capture_mix_setup", "review_mix", "export_midi",
            "begin_changes", "end_changes", "debug_event"};
        if (readOnly || debug || no.count(name)) c.mutation = Mutation::Never;
        else if (name == "transport") c.mutation = Mutation::Transport;
        else if (name == "revert_changes") c.mutation = Mutation::Confirm;
        else if (name == "create_variations") c.mutation = Mutation::Variation;
        else if (name == "automation_gesture" || name == "apply_mix_setup") c.mutation = Mutation::Apply;
        else if (name == "try_mix_experiment") c.mutation = Mutation::MixExperiment;
        if (name == "export_delivery") c.files = Files::Delivery;
        else if (name == "export_midi") c.files = Files::Midi;
        else if (name == "check_delivery") c.files = Files::Preview;
        // These endpoints consume cached state or perform their own targeted diagnostics.
        static const std::set<std::string> passive = {"cubase_status", "diagnostics", "get_events", "wait_for_event", "list_changes", "begin_changes", "end_changes"};
        c.nativePreparation = !passive.count(name);
        c.diagnostic = name == "cubase_status" || name == "diagnostics";
        c.command = name == "run_command";
        c.save = name == "save_project";
        static const std::set<std::string> track = {"set_mixer", "set_channel_strip", "set_insert", "set_send", "set_channel_eq", "set_sidechain",
            "set_plugin_params", "set_instrument", "load_preset", "set_expression_map", "write_automation"};
        c.canonicalTrack = track.count(name) != 0;
        return c;
    }
};
}
