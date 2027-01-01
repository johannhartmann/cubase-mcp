# Steinberg SDK integration

The pinned VST3 SDK supplies the public C++ interfaces. Project editing and the project plug-in protocol depend on Cubase internals. A public IID describes an interface, not how to obtain a particular instance from Cubase.

## Updating the registry

Edit [registry.json](../interfaces/registry.json) for reviewed identities. Use 32 uppercase hexadecimal digits in SDK word order. The generated files use SDK macros for platform byte order. Run from the repository root.

    python3 scripts/interface_registry.py --write
    python3 scripts/interface_registry.py --json > /tmp/cubase-inventory.json
    python3 tests/interface_registry_test.py
    python3 scripts/audit_steinberg_sdk.py

The [generated index](interface-index.md) joins reviewed identities with [observations](../interfaces/evidence/observations.json) by UID.
Each observed ID appears once. `observed_interface` and `host_class` are independent labels. A question mark means the name is unknown.
The optional `host_interfaces` array lists the interface names seen on the returned object. It makes no claim about inheritance.
Keep raw addresses, temporary handles and diagnostic output out of this file.

For example, 744BD8D2… is labelled IProjectObject in the observations and IProjectObject2 by the current implementation. A host class ID can equal a public IID. FAttributes, VstAttributeList, CmString and VstMessage illustrate this. Their factory registrations are private.

- **SDK_PUBLIC** means a public declaration with an exact name and UID match. Include its SDK header directly.
- **SDK_REFERENCED** means a name appears in SDK comments. See [iupdatehandler.h](https://github.com/steinbergmedia/vst3_pluginterfaces/blob/4f547e8e102b47de4a8b8aaf343c73b700786372/base/iupdatehandler.h) and [ipersistent.h](https://github.com/steinbergmedia/vst3_pluginterfaces/blob/4f547e8e102b47de4a8b8aaf343c73b700786372/base/ipersistent.h) for IHostClasses. Its signature is reconstructed.
- **RE_VERIFIED** records prior runtime evidence in [internals.md](internals.md) for a specific build. A method can have weaker evidence than its interface.
- **RE_STATIC** is the conservative default for entries without reviewed runtime evidence. A blank build cell makes no compatibility claim. Runtime gating remains in [compat.cpp](../source/compat.cpp) and [verified_builds.h](../source/verified_builds.h).

Each method entry holds the slot followed by its evidence level. Keep ABI resolution in [cubase_abi.h](../source/cubase_abi.h) and the existing resolver. The generator checks overlapping slot records. Keep generated headers directly under source so the existing source hash includes them.

## Reviewing upstream changes

CI checks the pinned SDK. A monthly or manual workflow reads upstream headers without building them or updating the pin. The scanner recognizes literal DECLARE_CLASS_IID calls in pluginterfaces, base and public.sdk headers. It compares unqualified names and four UID words. The public name and ID must still match. Inspect new matches, name collisions and comment references in the job summary. Aliases, macros, other languages and generated documentation need manual review. A match never enables a Cubase feature automatically.

For a new match, compare namespace, inheritance, calling convention, reference ownership and method order. Check [VST3 documentation](https://github.com/steinbergmedia/vst3_doc), [C bindings](https://github.com/steinbergmedia/vst3_c_api) and [SDK examples](https://github.com/steinbergmedia/vst3_public_sdk). Use the pinned SDK type and add compiler checks for the methods actually used. The SDK test exercises observer registration using Steinberg's UpdateHandler. The real host still determines which events fire.

Before recording new live evidence, use two disposable projects. Subscribe to events, edit a note by hand, change it through MCP, undo and redo. Compare the resulting state and event attribution after each operation. Switch projects, close and reopen, then repeat. Check for stale or doubled subscriptions. Record the platform and exact build only after verification.

## Public alternatives by tool

These groups cover the [tool reference](tools.md). The [MIDI Remote API](https://github.com/steinbergmedia/midiremote_api_doc/blob/main/generated-ide-assets/v1/midiremote_api_v1.d.ts) exposes controller mappings in a separate JavaScript environment. Partial matches below require a configured mapping and do not provide the server's transaction semantics. [Example scripts](https://github.com/steinbergmedia/midiremote-userscripts) illustrate bindings.

| Tools | Public coverage and remaining dependency |
|---|---|
| project_overview project_summary get_selection find_tracks find_events | MIDI Remote mTrackSelection covers the selected channel. Full project traversal and event selection require Cubase. |
| get_notes create_part write_notes edit_notes get_controllers write_controllers quantize_notes humanize_notes transfer_groove create_variations | VST3 IEventList carries processing events. It cannot enumerate or commit edits to stored parts. |
| get_chords_and_keys write_chords follow_chord_track get_arranger write_arranger write_arranger_chain get_expression_maps set_expression_map delete_expression_map get_articulations set_articulations | No equivalent project model found. ProcessContext provides limited playback context. |
| analyze_harmony analyze_timing compare_structure review_passage | Analysis can run locally once project data is available. |
| begin_changes end_changes list_changes revert_changes undo | Local journal and Cubase history. A command binding can invoke Undo but cannot validate selective recovery. |
| get_audio_takes preview_audio_take apply_audio_comp read_event_audio edit_audio_regions | No public SDK access to project lanes, event priority, linked fades or temporary playback switching. Rendering requires the host. |
| add_track duplicate_track update_track edit_time edit_arrangement update_events quantize_audio | Individual commands may be bound. No general target, transaction or result API found. |
| get_mixer set_mixer adjust_levels trace_signal get_recording_setup set_recording_setup | MIDI Remote mMixConsole and mRecordEnable cover mapped channels and controls. Routing and full setup snapshots remain host-specific. |
| list_plugins list_presets load_preset | Public factory metadata and preset streams cover accessible plug-ins. Cubase inventory, MediaBay and instance assignment remain host-specific. |
| get_inserts set_insert manage_inserts set_instrument get_plugin_params set_plugin_params | IEditController exposes parameter metadata and values once the instance is available. MIDI Remote exposes mapped parameters. Neither grants arbitrary project instance access. |
| get_channel_strip set_channel_eq set_channel_strip get_sends set_send set_sidechain | Partial MIDI Remote coverage through mChannelEQ, mInsertAndStripEffects and mSends. Preserve host routing and readback. |
| list_automation_targets get_automation write_automation automation_gesture | VST3 edit gestures and MIDI Remote automation switches cover controls, not arbitrary stored curves. |
| get_markers write_markers set_tempo set_time_signature map_project_time locators transport | MIDI Remote supports transport, cycle displays and setTempoBPM. VST3 ITransportControl requests supported actions. Marker and tempo maps need project access. |
| run_command list_commands set_selection project_view | makeCommandBinding binds a known command. Discovery, availability and execution status remain host-specific. |
| import_audio import_midi export_midi save_project export_mix | File codecs can run locally. Cubase project integration, save and mix export require the host. |
| analyze_audio preview_audio measure_render_variation watch_sound audition_takes compare_reference export_delivery render_contexts check_delivery compare_tracks review_mix | File analysis and packaging can run locally. Project renders still require the host. |
| audition_sounds find_similar_sounds sing_melody capture_mix_setup apply_mix_setup try_mix_experiment tune_to_target | Local search and comparison can use captured data. Instrument configuration, rendering and restoration require host access. |
| get_events wait_for_event | IUpdateHandler and IDependent cover notifications. The root, handler factory, attribution and polling are host-specific. |
| cubase_status diagnostics debug_runloop debug_windows debug_inspect debug_event raw_request | Local diagnostics and private host state or service calls. No equivalent public project service found. |
