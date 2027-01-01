// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "tool_contract.h"
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace CubaseMcp::Tools {
using json = nlohmann::json;
struct Hints
{
	bool readOnly = false, destructive = false, idempotent = false;
};

struct Recovery
{
	std::function<json (const json& args)> before; // the state the call is going to overwrite
	std::function<void (const json& args, const json& before, const json& out, json& rec)> after;
};

struct Tool
{
	std::string name, title, description;
	json input;
	Hints hints;
	std::function<json (const json&)> run;
	bool debug = false;
	bool rangeRequired = false; // from/to (left/right) or a section must be given
	ToolContract contract;
	std::optional<Recovery> recovery;
};

const std::vector<Tool>& tools ();
const Recovery* recoveryFor (const std::string& name);
namespace Handlers {
json find_tracks (const json&);
json find_events (const json&);
json set_selection (const json&);
json create_vca (const json&);
json project_view (const json&);
json trace_signal (const json&);
json manage_inserts (const json&);
json project_overview (const json&);
json get_notes (const json&);
json get_chords_and_keys (const json&);
json get_arranger (const json&);
json write_arranger (const json&);
json write_arranger_chain (const json&);
json write_chords (const json&);
json follow_chord_track (const json&);
json get_expression_maps (const json&);
json set_expression_map (const json&);
json delete_expression_map (const json&);
json get_articulations (const json&);
json set_articulations (const json&);
json create_part (const json&);
json write_notes (const json&);
json edit_notes (const json&);
json project_summary (const json&);
json analyze_harmony (const json&);
json analyze_timing (const json&);
json transfer_groove (const json&);
json create_variations (const json&);
json begin_changes (const json&);
json end_changes (const json&);
json list_changes (const json&);
json revert_changes (const json&);
json get_selection (const json&);
json get_controllers (const json&);
json write_controllers (const json&);
json quantize_notes (const json&);
json get_audio_takes (const json&);
json preview_audio_take (const json&);
json apply_audio_comp (const json&);
json read_event_audio (const json&);
json edit_audio_regions (const json&);
json quantize_audio (const json&);
json humanize_notes (const json&);
json add_track (const json&);
json duplicate_track (const json&);
json update_track (const json&);
json get_mixer (const json&);
json set_mixer (const json&);
json get_recording_setup (const json&);
json set_recording_setup (const json&);
json list_plugins (const json&);
json get_inserts (const json&);
json set_insert (const json&);
json list_presets (const json&);
json audition_sounds (const json&);
json find_similar_sounds (const json&);
json load_preset (const json&);
json sing_melody (const json&);
json set_instrument (const json&);
json get_plugin_params (const json&);
json set_plugin_params (const json&);
json capture_mix_setup (const json&);
json apply_mix_setup (const json&);
json get_channel_strip (const json&);
json set_channel_eq (const json&);
json set_channel_strip (const json&);
json get_sends (const json&);
json set_send (const json&);
json set_sidechain (const json&);
json list_automation_targets (const json&);
json get_automation (const json&);
json write_automation (const json&);
json automation_gesture (const json&);
json get_markers (const json&);
json write_markers (const json&);
json edit_time (const json&);
json edit_arrangement (const json&);
json set_tempo (const json&);
json set_time_signature (const json&);
json update_events (const json&);
json import_audio (const json&);
json import_midi (const json&);
json export_midi (const json&);
json save_project (const json&);
json undo (const json&);
json export_mix (const json&);
json analyze_audio (const json&);
json preview_audio (const json&);
json measure_render_variation (const json&);
json watch_sound (const json&);
json audition_takes (const json&);
json compare_reference (const json&);
json compare_structure (const json&);
json export_delivery (const json&);
json map_project_time (const json&);
json render_contexts (const json&);
json check_delivery (const json&);
json compare_tracks (const json&);
json review_mix (const json&);
json try_mix_experiment (const json&);
json tune_to_target (const json&);
json locators (const json&);
json transport (const json&);
json run_command (const json&);
json list_commands (const json&);
json cubase_status (const json&);
json diagnostics (const json&);
json debug_runloop (const json&);
json debug_windows (const json&);
json debug_inspect (const json&);
json review_passage (const json&);
json get_events (const json&);
json wait_for_event (const json&);
json debug_event (const json&);
json raw_request (const json&);
Recovery recover_save_project ();
Recovery recover_set_mixer ();
Recovery recover_set_recording_setup ();
Recovery recover_set_send ();
Recovery recover_set_channel_eq ();
Recovery recover_set_plugin_params ();
Recovery recover_set_channel_strip ();
Recovery recover_set_insert ();
Recovery recover_load_preset ();
Recovery recover_sing_melody ();
Recovery recover_set_instrument ();
Recovery recover_set_sidechain ();
Recovery recover_locators ();
Recovery recover_set_expression_map ();
Recovery recover_delete_expression_map ();
Recovery recover_follow_chord_track ();
Recovery recover_write_arranger_chain ();
Recovery recover_set_tempo ();
Recovery recover_undo ();
Recovery recover_write_automation ();
Recovery recover_automation_gesture ();
Recovery recover_try_mix_experiment ();
Recovery recover_tune_to_target ();
Recovery recover_apply_mix_setup ();
Recovery recover_create_variations ();
Recovery recover_import_audio ();
Recovery recover_transport ();
Recovery recover_run_command ();
}
}
