// SPDX-License-Identifier: Apache-2.0
// Contract tests against the production catalog and validator, with no host calls.
#include "tool_arguments.h"
#include "tool_definition.h"
#include <iostream>

using namespace CubaseMcp;
using nlohmann::json;

int main (int argc, char** argv)
{
    int failures = 0, checks = 0;
    const auto& catalog = Tools::tools ();
    if (argc == 2 && std::string (argv[1]) == "--policies") {
        json entries = json::object ();
        for (const auto& t : catalog) {
            if (t.debug) continue;
            const auto& c = t.contract;
            entries[t.name] = {{"mutation", c.mutation}, {"files", c.files}, {"diagnostic", c.diagnostic},
                               {"command", c.command}, {"save", c.save}, {"recovery", t.recovery.has_value ()}};
        }
        std::cout << entries.dump () << '\n';
        return 0;
    }
    if (argc == 2 && std::string (argv[1]) == "--catalog") {
        json definitions = json::array ();
        for (const auto& t : catalog)
            definitions.push_back ({{"name", t.name}, {"title", t.title}, {"description", t.description},
                {"inputSchema", t.input}, {"annotations", {{"readOnlyHint", t.hints.readOnly},
                    {"destructiveHint", t.hints.destructive}, {"idempotentHint", t.hints.idempotent}}}});
        std::cout << definitions.dump (2) << '\n';
        return 0;
    }
    auto check = [&] (const char* tool, const char* text, bool expected = true) {
        ++checks;
        auto found = std::find_if (catalog.begin (), catalog.end (), [&] (const auto& t) { return t.name == tool; });
        bool accepted = false;
        std::string error;
        try {
            if (found == catalog.end ()) throw std::logic_error ("tool missing from catalog");
            ToolArguments::normalize (found->input, json::parse (text));
            accepted = true;
        } catch (const std::exception& e) { error = e.what (); }
        if (found == catalog.end () || accepted != expected) {
            ++failures;
            std::cerr << "FAIL " << tool << " " << text << ": " << error << '\n';
        }
    };

    // Arranger section names/ids and objects can be mixed; object requirements still apply.
    check ("write_arranger_chain", R"({"entries":["Verse",{"section":"arr_123","repeats":2},"Chorus"]})");
    check ("write_arranger_chain", R"({"entries":[{"section":"Verse"}]})");
    check ("write_arranger_chain", R"({"entries":[]})");
    check ("write_arranger_chain", R"({"entries":[true]})", false);
    check ("write_arranger_chain", R"({"entries":[{}]})", false);
    check ("write_arranger_chain", R"({"entries":[{"section":"Verse","repeats":"2"}]})", false);
    check ("write_arranger_chain", R"({"entries":[{"section":"Verse","typo":1}]})", false);

    // Values the shared MIDI parser already reads, and its existing defaults.
    check ("write_notes", R"({"track":1,"start":"marker:Verse","notes":[{"pitch":"C3"},{"pitch":60.4,"start":"0.5","length":"1","velocity":"90","channel":"2"}]})");
    check ("write_notes", R"({"track":1,"start":1,"notes":[{}]})", false);
    check ("write_notes", R"({"track":1,"start":1,"notes":[{"pitch":60,"length":{}}]})", false);
    check ("edit_notes", R"({"changes":[{"id":"note_1","transpose":"2","velocity":"95","move":"0.5","length":"1"}]})");
    check ("write_controllers", R"({"track":"Bass","start":1,"events":[{"controller":"mod"},{"type":"pitchbend","value":"-200","start":"0.5","channel":"2"}],"ramps":[{"controller":"cutoff","from_value":"0","to_value":"127","length":"4","resolution":"0.25","channel":"1"}]})");
    check ("write_controllers", R"({"track":1,"start":1,"ramps":[{"controller":1}]})");
    check ("write_controllers", R"({"track":1,"start":1,"events":[{"controller":1,"value":[]}]})", false);

    check ("set_plugin_params", R"({"track":1,"slot":"instrument","params":[{"name":"On","value":true},{"index":2,"value":false},{"index":3,"value":"300 ms"},{"index":4,"normalized":0.5}]})");
    check ("set_channel_strip", R"({"track":1,"module":"gate","params":[{"name":"On","value":true}]})");
    check ("set_plugin_params", R"({"track":1,"slot":1,"params":[{"index":0,"value":{}}]})", false);
    check ("write_automation", R"({"track":1,"target":{"kind":"plugin","slot":1,"index":0},"ramps":[{"from_value":false,"to_value":true}]})");
    check ("write_automation", R"({"track":1,"points":[{"pos":1,"value":"-inf"},{"start":1,"normalized":0.5}]})");
    check ("write_automation", R"({"track":1,"points":[{"pos":1,"value":null}]})", false);
    check ("set_channel_eq", R"({"track":1,"bands":[{"band":2,"_normalized":{"freq":0.5,"gain":0.4,"q":0.3}}]})");
    check ("set_channel_eq", R"({"track":1,"bands":[{"band":2,"_normalized":{"gain":1.5}}]})", false);

    check ("create_variations", R"({"track":1,"variations":[{"kind":"notes","notes":[{}]},{"kind":"revoice","chords":[{"chord":"C6","start":4}]},{"kind":"combine","base":0,"ranges":[{"take":"original","every_bars":4,"beat":"last"}]}]})");
    check ("create_variations", R"({"track":1,"variations":[{"kind":"revoice","chords":[{"chord":"C6","start":"four"}]}]})", false);
    check ("create_variations", R"({"track":1,"variations":[{"kind":"notes","notes":[{"unknown":1}]}]})", false);

    // Other existing alternatives: paths/objects, track indexes/names and positions.
    check ("check_delivery", R"({"files":["/tmp/a.wav",{"file":"/tmp/b.wav","name":"Stem","role":"stem"}]})");
    check ("audition_takes", R"({"action":"prepare","takes":["/tmp/a.wav",{"file":"/tmp/b.wav","revision":"rv_1","label":"B"}]})");
    check ("preview_audio", R"({"audition":"aud_1","take":"B"})");
    check ("preview_audio", R"({"audition":"aud_1","take":2})");
    check ("apply_mix_setup", R"({"recipe":"Vocal","mapping":[{"from":"Voice","to":1}]})");
    check ("apply_mix_setup", R"({"recipe":{"channels":[]},"mapping":[{"from":"Voice","to":"trk_1"}]})");
    check ("analyze_harmony", R"({"tracks":[1,"Bass"],"from":1,"to":"9.1.1.0","resolution":0.5})");
    check ("analyze_harmony", R"({"tracks":[1,"Bass"],"from":"marker:Verse","to":"marker:Verse@end","resolution":"beat"})");
    check ("map_project_time", R"({"unit":"position","items":[1,"2.1.1.0",{"start":3,"end":"4.1.1.0"}]})");
    check ("set_instrument", R"({"track":1,"plugin":null})");
    check ("update_events", R"({"changes":[{"id":"evt_1","volume_db":null,"fade_in":"1.5s"}]})");
    check ("follow_chord_track", R"({"tracks":[{"track":1,"mode":"drums"}]})", false);
    check ("analyze_audio", R"({"windows":[{"from_s":0,"to_s":1,"typo":true}]})", false);
    check ("export_delivery", R"({"versions":[]})", false);

    check ("get_controllers", R"({"track":"Bass","controller":"mod"})");
    check ("get_controllers", R"({"track":1,"controller":1})");
    check ("quantize_notes", R"({"track":1,"grid":0.5,"pitches":[60,"F#2"]})");
    check ("quantize_notes", R"({"track":1,"grid":"1/16","notes":["note_1"]})");
    check ("quantize_audio", R"({"track":1,"grid":0.25})");
    check ("quantize_audio", R"({"track":1,"grid":"1/8"})");
    check ("find_tracks", R"({"empty":true,"output":null})");
    check ("find_events", R"({"kind":"note","tracks":[1,"Bass"],"velocity_max":32})");
    check ("set_selection", R"({"tracks":[]})", false);
    check ("project_view", R"({"action":"arbitrary command"})", false);
    check ("adjust_levels", R"({"tracks":["Bass",2],"volume_delta_db":-3})");
    check ("set_mixer", R"({"tracks":[1,2],"mute":true})");
    check ("set_send", R"({"tracks":[1,2],"destination":"Bus"})", false);
    check ("manage_inserts", R"({"track":"Bass","slot":2,"to_slot":4,"action":"swap"})");
    check ("update_track", R"({"track":1,"version":2,"folder":null})");
    check ("update_track", R"({"track":"Bass","version":"Original","folder":3})");
    // The existing write policy applies to ordinary edits and to a confirmed
    // layout. Only the new layout preview is read-only.
    const auto update = std::find_if (catalog.begin (), catalog.end (), [] (const auto& t) {
        return t.name == "update_track";
    });
    if (update == catalog.end ()) return 1;
    auto editsProject = [&] (const json& args, bool expected) {
        ++checks;
        if (update->contract.evaluate (args).changesProject != expected) {
            std::cerr << "FAIL update_track write policy for " << args << '\n';
            ++failures;
        }
    };
    editsProject ({{"track", 1}, {"name", "Bass"}}, true);
    editsProject ({{"tracks", {1, 2}}, {"prefix", "Vox"}}, true);
    json layout = {{"project_id", "p"}, {"layout", json::array ({{{"id", "t"}, {"name", "Bass"}}})}};
    editsProject (layout, false);
    layout["revision"] = "previous";
    editsProject (layout, true);
    check ("set_mixer", R"({"track":1,"volume_db":"-inf","output":null})");
    check ("set_send", R"({"track":1,"slot":1,"volume_db":"-6 dB","destination":null})");
    check ("set_recording_setup", R"({"tracks":[{"track":1,"input":null},{"track":"Voice","input":"Stereo In"}]})");
    check ("set_insert", R"({"track":1,"slot":1,"plugin":null})");
    check ("set_expression_map", R"({"track":1,"map":null})");
    check ("set_channel_strip", R"({"track":1,"module":"gate","load":null})");
    check ("compare_reference", R"({"reference":"/tmp/ref.wav","reference_from":"1:15","reference_to":90})");
    check ("import_audio", R"({"files":[{"path":"/tmp/a.wav"},{"path":"/tmp/b.wav","pos":"12.5s"}]})");
    check ("write_chords", R"({"chords":[{"pos":1,"chord":"C/E"},{"pos":"5.1.1.0","root":"A","intervals":[3,7,10],"bass":"G"}]})");
    check ("watch_sound", R"({"action":"pin","track":1,"slot":"instrument"})");
    check ("set_articulations", R"({"track":1,"notes":[{"note":"note_1","articulations":[]}]})");
    check ("set_articulations", R"({"track":1,"notes":[{"note":"note_1","articulations":"Legato"}]})", false);

    std::cout << checks << " schema compatibility checks, " << catalog.size () << " tool definitions, " << failures << " failures\n";
    return failures ? 1 : 0;
}
