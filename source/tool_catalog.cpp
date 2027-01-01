// SPDX-License-Identifier: Apache-2.0
#include "tool_definition.h"
#include "project_workflows.h"
#include "recording_setup.h"
#include <set>
namespace CubaseMcp::Tools {
static json obj (json props, json required = json::array ())
{
	if (!required.is_array ()) // {} braces to null: no required properties is an empty list, never null (invalid schema)
		required = json::array ();
	return {{"type", "object"}, {"properties", std::move (props)}, {"required", std::move (required)}, {"additionalProperties", false}};
}
static json str (const std::string& d) { return {{"type", "string"}, {"description", d}}; }
static json integer (const std::string& d) { return {{"type", "integer"}, {"description", d}}; }
static json number (const std::string& d) { return {{"type", "number"}, {"description", d}}; }
// MIDI's existing numeric parser also accepts numbers supplied as text.
static json midiNumber (const std::string& d) { return {{"type", {"number", "string"}}, {"description", d + " (number or numeric text)"}}; }
static json boolean (const std::string& d) { return {{"type", "boolean"}, {"description", d}}; }
static json oneOf (std::vector<std::string> values, const std::string& d) { return {{"type", "string"}, {"enum", values}, {"description", d}}; }

static const json kPos = {
    {"type", {"number", "string"}},
    {"description", "Bar number, bar.beat.sixteenth.tick (2.3.1.0), or seconds (1.5s)"}};
static const json kTrack = {{"type", {"string", "integer"}},
                            {"description", "Track id, index or name"}};
static const json kFxSlot = {{"type", {"integer", "string"}},
                             {"description", "Insert slot 1-16, or \"instrument\" for the instrument of an instrument track"}};
static const json kTracks = {
    {"type", "array"},
    {"items", kTrack},
    {"description", "Render only these tracks (as they sound in the mix, with their effects, groups and sends), not the whole "
                    "mix. Cubase solos them for the render and restores the solo buttons after"}};
static const json kPitch = {{"type", {"number", "string"}}, {"description", "MIDI note number (integer 0-127) or name: 60 = \"C3\", \"F#2\", \"Bb4\""}};
static const json kNoteIds = {{"type", "array"},
                              {"items", {{"type", "string"}}},
                              {"description", "Only these note ids (from get_selection or get_notes). All must still be on the track, "
                                              "else nothing is changed."}};

static std::vector<Tool> makeTools ()
{
	using M = ToolContract::Mutation;
	using F = ToolContract::Files;
	std::vector<Tool> t;

	// --- reading -------------------------------------------------------
	t.push_back ({"project_overview",
	              "Project overview",
	              "The open project at a glance: tempo map, time signatures and every track (id, index, name, type, folder) "
	              "with its parts (id, start/end position, note count) and, for a track with Track Versions, its versions (index, name, "
	              "id, active: the active one plays). Call this first; the ids are used by the other tools.",
	              obj (json::object ()),
	              {true, false, true},
	              Handlers::project_overview,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_notes",
	              "Read MIDI notes",
	              "MIDI notes of a track, optionally only those starting in [from, to). Per note: id, pitch (number and name, "
	              "C3 = 60), pos (bar.beat.sixteenth.tick), start (beats after 'from', or after the project start), length "
	              "(beats, 1 = quarter note), velocity, channel, lyric (when one is written). Notes are grouped by part.",
	              obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"}),
	              {true, false, true},
	              Handlers::get_notes,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_chords_and_keys",
	              "Read chord and key tracks",
	              "Events of the chord track and the key signature track, optionally in [from, to), and the MIDI and "
	              "instrument tracks that follow the chord track (followers: track, mode, voice; follow_chord_track sets it).",
	              obj ({{"from", kPos}, {"to", kPos}}),
	              {true, false, true},
	              Handlers::get_chords_and_keys,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_arranger",
	              "Read the arranger track",
	              "Cubase's arranger track: its sections (native arranger events: id, name, from, to) in time "
	              "order, its chains (name, active, entries [{section, name, repeats}] in play order), the active chain and "
	              "whether arranger mode is on. 'track' false: the project has none (sections may still be cycle markers: get_markers).",
	              obj (json::object ()),
	              {true, false, true},
	              Handlers::get_arranger,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"write_arranger",
	              "Add or delete arranger sections",
	              "Native arranger events on Cubase's arranger track, in one undo step: add [{name, from, to}] or "
	              "from_markers (every cycle marker becomes a section with its name and range), delete [section ids]. "
	              "Creates the arranger track when missing (an undo step of its own). A new section may not overlap an "
	              "existing one. Nothing on other tracks moves: the linear arrangement stays as it is. dry_run: the plan.",
	              obj ({{"add", {{"type", "array"}, {"items", obj ({{"name", str ("Section name")}, {"from", kPos}, {"to", kPos}}, {"name", "from", "to"})}}},
	                    {"from_markers", boolean ("Add a section for every cycle marker")},
	                    {"delete", {{"type", "array"}, {"items", str ("Section id from get_arranger")}}},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              Handlers::write_arranger,
	              false,
	              false,
	              {M::Default, F::None}});

	json chainEntry = obj ({{"section", str ("Section id or name from get_arranger")},
	                       {"repeats", integer ("How often it plays, 1..999 (default 1)")}}, {"section"});
	chainEntry["type"] = {"string", "object"};
	chainEntry["description"] = "Section id/name (one play), or {section, repeats}";
	t.push_back ({"write_arranger_chain",
	              "Build, edit and switch arranger chains",
	              "Arranger chains (play orders) on Cubase's arranger track: which sections play in which order and how often. "
	              "chain: the chain's name (missing: it is created, empty or as a copy of copy_from; omitted: the active chain). "
	              "entries accepts section ids/names as strings (one play) or {section, repeats (1..999, default 1)} objects, "
	              "also mixed in one array, and replaces the chain's entries; "
	              "a section twice in a row becomes one entry with the repeats added, as in Cubase. rename, delete (not the only "
	              "chain), activate (make it the chain that plays; otherwise the active chain stays as it was) and arranger_mode "
	              "(on: playback follows the active chain). Each change is one of the arranger editor's own operations, so a "
	              "call can be several undo steps (undo_steps; the recovery takes them all back). arranger_mode is not in the "
	              "undo history; the recovery restores it. Sections and the linear arrangement stay as they are. dry_run: the plan.",
	              obj ({{"chain", str ("Chain name; created when missing. Omitted: the active chain")},
	                    {"entries", {{"type", "array"},
	                                 {"items", chainEntry}}},
	                    {"copy_from", str ("Create the chain as a copy of this chain")},
	                    {"rename", str ("New name of the chain")},
	                    {"delete", boolean ("Delete the chain")},
	                    {"activate", boolean ("Make it the active chain (the one arranger mode plays)")},
	                    {"arranger_mode", boolean ("Arranger mode on or off")},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              Handlers::write_arranger_chain,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_write_arranger_chain ()});

	t.push_back ({"write_chords",
	              "Write chords on the chord track",
	              "Put chords on Cubase's chord track as native chord events, in one undo step: chords [{pos, chord}] "
	              "with names such as \"Am7\", \"C/E\", \"F#m7b5\", \"Bbmaj7\", \"Gsus4\", \"Dm9\" (inversions and slash "
	              "basses with '/'), or {pos, root, intervals (semitones above the root, e.g. [4, 7, 10, 13] for a 7b9), "
	              "bass}. mode add (default) refuses a position that already has a chord; mode replace with from and to "
	              "removes the chords in [from, to) first (no chords: only clears). Chords outside the range and the key "
	              "track stay as they are. dry_run: the chords there now, what would be removed and added, and whether "
	              "the chord track would be created; nothing changes. The chord track is created when missing (an undo "
	              "step of its own). Afterwards every chord is read back from Cubase (its own name, e.g. \"Amin7/G\") and "
	              "checked (verified).",
	              obj ({{"chords", {{"type", "array"},
	                                {"items", obj ({{"pos", kPos},
	                                                {"chord", str ("Chord name: root, quality, optional /bass")},
	                                                {"root", str ("Instead of chord: the root, e.g. \"A\"")},
	                                                {"intervals", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "With root: semitones above it"}}},
	                                                {"bass", str ("With root: the bass note, e.g. \"G\"")}},
	                                               {"pos"})}}},
	                    {"mode", oneOf ({"add", "replace"}, "default add")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"dry_run", boolean ("Preview only")}}),
	              {false, true, false},
	              Handlers::write_chords,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"follow_chord_track",
	              "Make tracks follow the chord track",
	              "Cubase's Follow Chord Track setting of MIDI and instrument tracks (the Inspector's chord track section): "
	              "tracks [{track, mode, voice}] with mode off, chords, scales, root_notes (e.g. a bass on the roots), "
	              "chords_and_scales, voicings or single_voice (voice soprano, alto, tenor or bass of the chord track's "
	              "voicings). A track that starts following has its notes transposed to the chords at once, and again by "
	              "Cubase whenever the chords change (the stored MIDI changes, not only playback). Switching between modes "
	              "recomputes the notes from the ones the track had when it started following (to or from voicings and "
	              "single_voice the track starts again from its current notes, an undo step); off keeps the notes as they "
	              "are. Switching into or out of scales uses the unchanged starting pitches tracked by MCP in this session and may add undo steps. Refused when the chord track has no chords. dry_run: each track's setting now and what would happen. "
	              "Every setting is read back (verified); notes_changed counts the notes Cubase moved. get_chords_and_keys "
	              "lists the tracks that follow. The setting is not in Cubase's undo history: undo_steps covers the "
	              "transposition when a track starts following, and the recovery switches the setting back.",
	              obj ({{"tracks", {{"type", "array"},
	                                {"items", obj ({{"track", kTrack},
	                                                {"mode", oneOf ({"off", "chords", "scales", "root_notes", "chords_and_scales", "voicings", "single_voice"},
	                                                                "Follow Chord Track mode")},
	                                                {"voice", oneOf ({"soprano", "alto", "tenor", "bass"}, "For single_voice: the voice to follow")}},
	                                               {"track", "mode"})}}},
	                    {"dry_run", boolean ("Preview only")}},
	                   {"tracks"}),
	              {false, true, false},
	              Handlers::follow_chord_track,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_follow_chord_track ()});

	// --- Expression maps and articulations (issue #68) -----------------
	t.push_back ({"get_expression_maps",
	              "Read expression maps",
	              "The project's expression maps (the pool) with their articulations, and which MIDI or instrument track "
	              "uses which map (track given: that track's map only). Per articulation: name, short (the text Cubase shows, "
	              "when it differs), kind and group. kind attribute: Cubase plays it for single notes that carry it; kind "
	              "direction: it applies from its position on until the next direction of the same group. Cubase sends the "
	              "keyswitches or other remotes of the map's sound slots itself when it plays them.",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              Handlers::get_expression_maps,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_expression_map",
	              "Assign an expression map to a track",
	              "Choose the expression map of a MIDI or instrument track (the Inspector's Expression Map setting): map is the "
	              "name of one of the project's maps (get_expression_maps lists them), or null for none. from_instrument: "
	              "true makes a new map first from the articulations the track's instrument offers for its program (as the "
	              "Inspector's create-from-instrument; HALion Sonic presets with articulations have them) and assigns it; map "
	              "then names it (default: the track's name, made unique; created gives the name). Articulations stay with the "
	              "notes; they play again when the track gets a map that has them. Not in Cubase's undo history: the recovery "
	              "sets the previous map again (and deletes a created map). Read back (verified).",
	              obj ({{"track", kTrack},
	                    {"map", {{"type", {"string", "null"}}, {"description", "Name of an expression map of the project, or null for none; with from_instrument the new map's name"}}},
	                    {"from_instrument", {{"type", "boolean"}, {"description", "Make a new map from the instrument's articulations and assign it"}}}},
	                   {"track"}),
	              {false, false, false},
	              Handlers::set_expression_map,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_expression_map ()});

	t.push_back ({"delete_expression_map",
	              "Delete an expression map",
	              "Take an expression map out of the project (the Expression Map Setup's remove): refused while a track uses it "
	              "(set_expression_map gives those tracks another map or none first). Articulations stay with the notes. Not "
	              "in Cubase's undo history, and a deleted map cannot be restored by this extension (one made with "
	              "from_instrument can be made again).",
	              obj ({{"map", str ("Name of an expression map of the project")}}, {"map"}),
	              {false, true, false},
	              Handlers::delete_expression_map,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_delete_expression_map ()});

	t.push_back ({"get_articulations",
	              "Read articulations",
	              "The articulations on a MIDI or instrument track, as its expression map names them, optionally only in "
	              "[from, to): notes [{note, pitch, name, pos, articulations}] (only notes that carry one) and directions "
	              "[{id, pos, articulation}]. A note without an attribute plays with the direction in effect at its position "
	              "(or the map's first sound slot). other_symbols counts score symbols that are not articulations of the map.",
	              obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"}),
	              {true, false, true},
	              Handlers::get_articulations,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_articulations",
	              "Set articulations",
	              "Set articulations of the track's expression map, by name, as one undo step. notes [{note, articulations}]: "
	              "the attribute articulations of these notes (note ids from get_notes or get_articulations); the list replaces "
	              "the note's articulations of this map ([] removes them), at most one per group. directions [{pos, "
	              "articulation}]: add direction articulations at positions inside parts of the track (they apply until the "
	              "next direction of their group). remove_directions: ids from get_articulations. A name that the map does "
	              "not have, a direction given for a note or an attribute given as a direction is refused before anything "
	              "changes. Cubase plays the articulations through the map: they are never written as keyswitch notes. "
	              "For bulk multi-track updates pass 'items' (array of per-track payloads) instead of 'track'.",
	              obj ({{"track", kTrack},
	                    {"notes", {{"type", "array"},
	                               {"items", obj ({{"note", str ("Note id")},
	                                               {"articulations", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names of attribute articulations ([] removes them)"}}}},
	                                              {"note", "articulations"})}}},
	                    {"directions", {{"type", "array"},
	                                    {"items", obj ({{"pos", kPos}, {"articulation", str ("Name of a direction articulation")}}, {"pos", "articulation"})}}},
	                    {"remove_directions", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Direction ids from get_articulations"}}},
	                    {"items", {{"type", "array"}, {"minItems", 1}, {"maxItems", 64},
	                               {"description", "Bulk multi-track articulation updates: [{track, notes?, directions?, remove_directions?}]"},
	                               {"items", obj ({{"track", kTrack},
	                                               {"notes", {{"type", "array"},
	                                                          {"items", obj ({{"note", str ("Note id")},
	                                                                          {"articulations", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names of attribute articulations ([] removes them)"}}}},
	                                                                         {"note", "articulations"})}}},
	                                               {"directions", {{"type", "array"},
	                                                               {"items", obj ({{"pos", kPos}, {"articulation", str ("Name of a direction articulation")}}, {"pos", "articulation"})}}},
	                                               {"remove_directions", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Direction ids from get_articulations"}}}},
	                                              {"track"})}}}}),
	              {false, true, false},
	              Handlers::set_articulations,
	              false,
	              false,
	              {M::Default, F::None}});

	// --- MIDI editing --------------------------------------------------
	t.push_back ({"create_part",
	              "Create an empty MIDI part",
	              "Create an empty MIDI part on a MIDI or instrument track from 'start' to 'end' (default: one bar), "
	              "optionally named. Refused where a part already is. One undo step. write_notes fills it (or creates "
	              "a part by itself).",
	              obj ({{"track", kTrack}, {"start", kPos}, {"end", kPos}, {"name", str ("Name of the part")}}, {"track", "start"}),
	              {false, false, false},
	              Handlers::create_part,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"write_notes",
	              "Write MIDI notes",
	              "Write notes onto a MIDI or instrument track. Note start is given in beats after 'start' (0, 0.5, 1.25 ...) or as an "
	     "absolute 'pos'; length in beats. The notes go into the part under 'start' or the part ending exactly there (which "
	     "is extended); otherwise a new part spanning whole bars is created. mode 'replace' first removes the notes that start "
	     "in [start, start + length) - use it to rewrite a section in place. One undo step (two when a part is created). lyric puts a "
	     "syllable on a note, as Cubase's Key Editor does: Omnivocal, the singer that comes with Cubase, sings it, and the Score Editor shows it. "
	     "For bulk multi-track writes pass 'items' (array of per-track payloads) instead of 'track'/'notes'; omitted start/mode/length/lyric_language in an item inherit top-level values.",
	              obj ({{"track", kTrack},
	           {"start", kPos},
	           {"length", number ("Length of the range in beats, > 0 (default: up to the end of the last note; required for replace without notes)")},
	           {"mode", oneOf ({"add", "replace"}, "add (default) or replace")},
	           {"notes",
	            {{"type", "array"},
	             {"items",
	              obj ({{"pitch", kPitch},
	                    {"start", midiNumber ("Beats after the range start (default 0)")},
	                    {"pos", kPos},
	                    {"length", midiNumber ("Beats (default 1)")},
	                    {"velocity", midiNumber ("1-127 (default 100)")},
	                    {"channel", midiNumber ("1-16 (default 1)")},
	                    {"lyric", str ("One syllable; a hyphen at its end joins the next one (\"ne-\", \"ver\"). Left out or \"-\": the syllable before goes on")}},
	                   {"pitch"})}}},
	           {"lyric_language", oneOf ({"en", "ja"}, "Language of the lyrics (default en)")},
	           {"items",
	            {{"type", "array"}, {"minItems", 1}, {"maxItems", 64},
	             {"description", "Bulk multi-track note writes: [{track, start?, length?, mode?, notes, lyric_language?}]"},
	             {"items",
	              obj ({{"track", kTrack},
	                    {"start", kPos},
	                    {"length", number ("Length of the range in beats, > 0")},
	                    {"mode", oneOf ({"add", "replace"}, "add (default) or replace")},
	                    {"notes",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"pitch", kPitch},
	                             {"start", midiNumber ("Beats after the range start (default 0)")},
	                             {"pos", kPos},
	                             {"length", midiNumber ("Beats (default 1)")},
	                             {"velocity", midiNumber ("1-127 (default 100)")},
	                             {"channel", midiNumber ("1-16 (default 1)")},
	                             {"lyric", str ("One syllable; a hyphen at its end joins the next one")}},
	                            {"pitch"})}}},
	                    {"lyric_language", oneOf ({"en", "ja"}, "Language of the lyrics (default en)")}},
	                   {"track", "notes"})}}}}),
	              {false, true, false},
	              Handlers::write_notes,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::PreserveNotes}});

	t.push_back ({"edit_notes",
	              "Edit or delete MIDI notes",
	              "Change or delete existing notes by id (from get_notes) in one undo step. Per change: pitch or transpose "
	              "(semitones), velocity, move (beats, +/-) or pos (absolute), length (beats). Notes whose pitch or timing "
	              "change are replaced and get new ids, returned in replaced_ids.",
	              obj ({{"changes",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"id", str ("Note id")},
	                             {"pitch", kPitch},
	                             {"transpose", midiNumber ("Semitones, +/-")},
	                             {"velocity", midiNumber ("1-127")},
	                             {"move", midiNumber ("Beats, +/-")},
	                             {"pos", kPos},
	                             {"length", midiNumber ("Beats")}},
	                            {"id"})}}},
	                    {"delete", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Ids of notes to delete"}}}}),
	              {false, true, false},
	              Handlers::edit_notes,
	              false,
	              false,
	              {M::Default, F::None}});

	// --- tracks and arrangement ----------------------------------------
	t.push_back ({"project_summary",
	              "Short summary of the project",
	              "A compact, bounded summary to start from in a large project instead of reading project_overview: "
	              "length, tempo and time-signature changes, the key (from the key signature track; known: false when the "
	              "project has none, nothing is guessed), sections (cycle markers), track counts by type and the tracks that "
	              "have content (id, name, range, number of parts and notes; max_tracks, default 40), the current selection, "
	              "the locators and the section the user is in (by the first selected part, else the left locator). Lists "
	              "are cut with count and 'more' pointing to the detailed tool; ids work with every other tool. The same "
	              "project gives the same summary. Changes nothing.",
	              obj ({{"max_tracks", integer ("At most this many tracks in the list (default 40)")}}),
	              {true, false, true},
	              Handlers::project_summary,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"analyze_harmony",
	              "Chords and key from the notes",
	              "Estimate chords and key from the MIDI notes of a passage, for projects whose chord track is empty. "
	              "tracks (default: every MIDI and instrument track with notes), from/to, resolution: bar (default), half, "
	              "beat or a number of beats per chord. Each chord comes with confidence 0-1, its bass (inversions such "
	              "as Am/C) and alternatives that fit nearly as well (C6 / Am7/C). The key comes with candidates and "
	              "ambiguous: true when e.g. C major and A minor fit almost equally; segments when it modulates "
	              "(key_window_bars, default 4). Drum tracks (channel 10, short hits on drum-map pitches) are left out "
	              "and listed under excluded. Windows with fewer than three pitch classes say why there is no chord; "
	              "status insufficient_evidence when the passage has none at all. What the chord and key signature "
	              "tracks say is returned apart under authored. Changes nothing.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Tracks to read (default: all with notes)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"resolution", {{"type", {"string", "number"}}, {"description", "bar (default), half, beat, or beats per chord"}}},
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "unmuted (default: muted parts do not play and are left out) or all written parts. Part mute only: a muted or unsoloed track channel and its routing are not looked at"}}},
	                    {"key_window_bars", integer ("Bars per window when looking for modulations (default 4)")},
	                    {"include_unpitched", boolean ("Also use tracks that look like drums (default false)")}}),
	              {true, false, true},
	              Handlers::analyze_harmony,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"analyze_timing",
	              "Timing and velocity of a passage",
	              "How a MIDI or audio track sits against the grid in [from, to): mean offset and spread in ms, how many "
	              "notes are early, late or within 5 ms, swing (50 = straight, 66.7 = triplet), the velocity range, and the "
	              "groove: per grid step of the bar the mean offset (ticks, 480 per beat, and ms), its spread, hits and "
	              "mean velocity, with a confidence. Audio tracks are measured by their attacks (as quantize_audio finds "
	              "them; sensitivity). notes / pitches limit it to the selected notes or e.g. the kick. Changes nothing.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}, {"description", "Only these pitches (MIDI)"}}},
	                    {"notes", kNoteIds},
	                    {"parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "MIDI: unmuted (default: muted parts are left out) or all; notes given by id are read as given. Part mute only, not the channel's mute or solo"}}},
	                    {"sensitivity", number ("Audio: 0-1, default 0.5")}},
	                   {"track"}),
	              {true, false, true},
	              Handlers::analyze_timing,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"transfer_groove",
	              "Make notes follow another track's groove",
	              "Move the notes of a MIDI track (or only the given note ids, or [from, to)) towards the groove of a source "
	              "track, e.g. the bass onto the drums: every note goes to the source hit on the same grid position, or, "
	              "where the source plays nothing there, to that grid step's average offset; steps the source never plays "
	              "stay as they are. strength 0-1 (default 1), velocity: also take over the source's accents. Pitch and "
	              "length stay. The source is MIDI (source_pitches: e.g. only the kick) or audio (its attacks). dry_run "
	              "shows the moves first. One undo step; note ids change for moved notes.",
	              obj ({{"track", kTrack},
	                    {"source", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"source_from", kPos},
	                    {"source_to", kPos},
	                    {"source_pitches", {{"type", "array"}, {"items", kPitch}}},
	                    {"source_parts", {{"type", "string"}, {"enum", {"unmuted", "all"}}, {"description", "Source parts: unmuted (default) or all; the target is not affected. Part mute only, not the channel's mute or solo"}}},
	                    {"notes", kNoteIds},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "e.g. \"1/16\", \"1/8\". Omitted: 1/16, or 1/8 when a swung "
				                                                                            "source gives more notes a groove there (the result says which)"}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"velocity", boolean ("Also follow the source's accents (default false)")},
	                    {"sensitivity", number ("Audio source: 0-1, default 0.5")},
	                    {"dry_run", boolean ("Only show the moves (default false)")}},
	                   {"track", "source"}),
	              {false, false, false},
	              Handlers::transfer_groove,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"create_variations",
	              "Propose, hear and keep variations of a MIDI part",
	              "Variations of one MIDI part, as proposals: the part's notes, controllers, tempo and meter are read and bound "
	              "to a revision; nothing is changed. Kinds: original, sparse (leave out the weakest onsets first; focus: "
	              "pitches to make space around, e.g. the snare, within 'step' beats), anticipate (move onsets on a beat, chord "
	              "changes first, 'step' beats earlier, keeping their ends), dynamics (accents, the rhythm stays), notes (a "
	              "candidate the client wrote), revoice (new inner voices for the chords: the top and bass notes and locked "
	              "notes stay exactly, close or open, within 'range', with little movement; harmony: the chord track, else an "
	              "estimate with the other tracks; an ambiguous estimate stays as played unless 'chords' chooses a reading; "
	              "detail explains each bar) and combine (a base take with ranges from other takes: earlier entries by index or "
	              "label, 'original', or a part over the same time by id; ranges as from/to or a bar pattern such as the last "
	              "beat of every fourth bar; detail lists which bars came from which take and the joins to listen to). amount "
	              "0-1 and seed make each repeatable. lock keeps notes as they are (first_of_bar, downbeats, note ids, "
	              "positions); register and min/max_length limit candidates, which are refused when they break a limit. Each "
	              "candidate has a stable id and a musical diff, and rhythm_identical_to names takes with the same onsets. "
	              "preview: [ids] with the revision writes each candidate into the part, renders it through the track's own "
	              "instrument (listen: track or mix) and undoes it, checking the part is as before (nothing is kept). apply: "
	              "<id> with the revision writes that candidate into the part by its id (one undo step; controllers stay; "
	              "verified). Both are refused when the part changed since.",
	              obj ({{"track", kTrack},
	                    {"part", str ("Part id (from project_overview); or from/to around exactly one MIDI part")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"parts", oneOf ({"unmuted", "all"}, "revoice estimates: the other tracks' unmuted parts (default) or all of them")},
	                    {"variations",
	                     {{"type", "array"},
	                      {"description", "Default: original, sparse 0.3, anticipate 0.5"},
	                      {"items", obj ({{"kind", oneOf ({"original", "sparse", "anticipate", "dynamics", "notes", "revoice", "combine"}, "What to make")},
	                                      {"label", str ("A name for it (combine refers to it)")},
	                                      {"amount", number ("0-1 (default 0.5): how much of the part changes")},
	                                      {"seed", integer ("Default 1: the same seed gives the same result")},
	                                      {"step", number ("Beats (default 0.5): how much earlier (anticipate), the space around focus notes (sparse)")},
	                                      {"focus", {{"type", "array"}, {"items", kPitch}, {"description", "sparse: make space around these pitches"}}},
	                                      {"notes", {{"type", "array"}, {"description", "kind notes: start (beats from the part start) or pos, pitch (default 60/C3), length, velocity, channel"},
	                                                 {"items", obj ({{"pitch", kPitch}, {"start", number ("Beats from the part start")}, {"pos", kPos},
	                                                                 {"length", number ("Beats (default 1)")}, {"velocity", integer ("1-127 (default 100)")},
	                                                                 {"channel", integer ("1-16 (default 1)")}})}}},
	                                      {"voicing", oneOf ({"close", "open"}, "revoice: close (default; within an octave below the top) or open (spread)")},
	                                      {"keep", {{"type", "array"}, {"items", oneOf ({"top", "bass"}, "")}, {"description", "revoice: outer voices kept exactly (default both)"}}},
	                                      {"range", obj ({{"low", kPitch}, {"high", kPitch}})},
	                                      {"chords", {{"type", "array"}, {"description", "revoice: the reading to use, e.g. C6 or Am7/C, from a position (until the next)"},
	                                                  {"items", obj ({{"chord", str ("Chord name: C, Am7, F#m7b5, Bb/D, C6, Am7/C, Gsus4, Cadd9")}, {"from", kPos}, {"to", kPos},
	                                                                  {"start", number ("Beats from the part start when from is omitted (default 0)")}}, {"chord"})}}},
	                                      {"harmony", oneOf ({"context", "part"}, "revoice estimates: with the other pitched tracks (default) or the part alone")},
	                                      {"base", {{"type", {"string", "integer"}}, {"description", "combine: the take kept outside the ranges (default 'original')"}}},
	                                      {"ranges", {{"type", "array"}, {"description", "combine: where another take is used, in order"},
	                                                  {"items", obj ({{"take", {{"type", {"string", "integer"}}, {"description", "An earlier entry (index or label), 'original' or a MIDI part id"}}},
	                                                                  {"from", kPos}, {"to", kPos},
	                                                                  {"every_bars", integer ("Bar pattern: every n-th bar of the part")},
	                                                                  {"bar", integer ("Bar pattern: the first of them (1 = the part's first bar; default every_bars)")},
	                                                                  {"beat", {{"type", {"string", "integer"}}, {"description", "Bar pattern: 1-based beat or \"last\" (default)"}}},
	                                                                  {"beats", number ("Bar pattern: how many beats (default 1)")}},
	                                                                 {"take"})}}}},
	                                     {"kind"})}}},
	                    {"lock",
	                     obj ({{"first_of_bar", boolean ("Keep the first note(s) of every bar")},
	                           {"downbeats", boolean ("Keep the notes on the first beat of a bar")},
	                           {"notes", kNoteIds},
	                           {"positions", {{"type", "array"}, {"items", kPos}, {"description", "Keep the notes starting there"}}}})},
	                    {"register", obj ({{"low", kPitch}, {"high", kPitch}})},
	                    {"min_length", number ("Beats: shortest note a candidate may have")},
	                    {"max_length", number ("Beats: longest note a candidate may have")},
	                    {"preview", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Candidate ids to hear: each is written, rendered and undone"}}},
	                    {"listen", oneOf ({"track", "mix"}, "preview: this track alone (default) or the whole mix")},
	                    {"preview_from", kPos},
	                    {"preview_to", kPos},
	                    {"apply", str ("A candidate id: write it into the part")},
	                    {"revision", str ("With apply or preview: the revision of the proposal")}},
	                   {"track"}),
	              {false, false, false},
	              Handlers::create_variations,
	              false,
	              false,
	              {M::Variation, F::None},
	              Handlers::recover_create_variations ()});

	t.push_back ({"begin_changes",
	              "Start a named change set",
	              "Group the following changes under one name, e.g. \"Punchier chorus\", so they can be listed and taken "
	              "back together (revert_changes). Every change by this client goes into it until end_changes; a call "
	              "outside a named set is a change set of its own. Opening a new set finishes the open one.",
	              obj ({{"name", str ("What the changes are for, in the user's words")}}, {"name"}),
	              {false, false, true},
	              Handlers::begin_changes,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Passive}});

	t.push_back ({"end_changes",
	              "Finish the change set",
	              "Finish the open change set of this client and summarize it: each change with its recovery kind and undo "
	              "steps, failures included.",
	              obj (json::object ()),
	              {false, false, true},
	              Handlers::end_changes,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Passive}});

	t.push_back ({"list_changes",
	              "What was changed",
	              "The recent change sets, newest first: name, client, status (open, finished, reverted, partly "
	              "reverted, closed when another project was opened), each change in a short line with its recovery kind "
	              "and the undo steps it recorded, failures. change_set: all details of one set (arguments, recovery). "
	              "Kept in memory until Cubase quits (last 100 sets). Changes nothing.",
	              obj ({{"change_set", str ("Id of one change set for its details")}, {"limit", integer ("Number of sets (default 10)")}}),
	              {true, false, true},
	              Handlers::list_changes,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Passive}});

	t.push_back ({"revert_changes",
	              "Take a change set back",
	              "Take back a change set while keeping what the user did since. First call without confirm: a plan, "
	              "per change: restore (mixer, sends, EQ, plug-in values: only where the value is still what the set "
	              "left; a value the user changed since is a conflict and stays), undo (only if nothing else changed "
	              "since: the project's content is compared with how the set left it, and later MCP for Cubase undo steps "
	              "block it; never a guessed number of steps), or, when the undo history has other edits on top, "
	              "deleting just the notes, parts and tracks the set created. Discarded plug-in settings cannot come "
	              "back. confirm: true applies the plan and reports what was done, refused or skipped. A confirm applies "
	              "only the plan that was previewed: if it changed since (a change joined the set, the project changed), "
	              "nothing is applied and the new plan comes back (plan_changed) for a fresh decision.",
	              obj ({{"change_set", str ("Id from begin_changes, a change result or list_changes")}, {"confirm", boolean ("Apply the plan (default false: only show it)")},
	                    {"plan_id", str ("With confirm: the plan_id of the preview being confirmed (default: the set's last preview)")}},
	                   {"change_set"}),
	              {false, true, false},
	              Handlers::revert_changes,
	              false,
	              false,
	              {M::Confirm, F::None}});

	const json targets = {{"type", "array"}, {"items", kTrack}, {"minItems", 1}, {"maxItems", 64},
	                      {"description", "1-64 distinct track names, indices or ids"}};
	const json limit = {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}, {"description", "Maximum results (default 100)"}};
	t.push_back ({"find_tracks", "Find tracks",
	              "Combine filters. Empty means no parts or events on an inspected track. Returns ids for selection and batches.",
	              obj ({{"name", str ("Name contains")}, {"type", str ("Track type")}, {"folder", str ("Direct parent name")},
	                    {"palette", boolean ("With layout: also read saved_palette (last saved project palette or null). Track colors are live packed ARGB.")},
	                    {"layout", boolean ("Include project ID, parent_id, sibling position, color and active state. Null means unavailable. Omit empty.")},
	                    {"empty", boolean ("No parts or events")}, {"mute", boolean ("Channel mute")}, {"solo", boolean ("Channel solo")},
	                    {"output", {{"type", {"string", "null"}}, {"description", "Group or bus name, null for disconnected"}}}, {"limit", limit}}),
	              {true, false, true}, Handlers::find_tracks, false, false, {M::Never, F::None}});
	t.push_back ({"find_events", "Find parts, audio events or MIDI notes",
	              "Search tracks or the whole project. Parts overlap [from,to), notes start in it. Use kind note for pitch and velocity.",
	              obj ({{"tracks", targets}, {"kind", oneOf ({"part", "audio", "midi", "note"}, "Default part includes audio and MIDI")},
	                    {"from", kPos}, {"to", kPos}, {"name", str ("Part or event name contains")}, {"muted", boolean ("Part mute")},
	                    {"pitch", integer ("MIDI pitch")}, {"velocity_min", integer ("Minimum velocity")}, {"velocity_max", integer ("Maximum velocity")},
	                    {"limit", limit}}),
	              {true, false, true}, Handlers::find_events, false, false, {M::Never, F::None}});
	t.push_back ({"set_selection", "Select tracks, parts or events",
	              "Give tracks or unique named part/event ids (parts), or a native selection action on the current project. "
	              "Select tracks by ID even with duplicate names. Parts and named colors require unique names and the managed preset. "
	              "For individual MIDI notes use find_events and pass note ids directly to edit_notes.",
	              obj ({{"tracks", targets}, {"parts", {{"type", "array"}, {"items", str ("Part id")}, {"minItems", 1}, {"maxItems", 64}}},
	                    {"color", str ("After verifying tracks or parts, request a palette name such as Color 4. Check track_colors and color_verified against the saved palette. Part color is unverified.")},
	                    {"action", oneOf ({"clear", "loop", "under_cursor", "on_tracks", "cycle_notes"}, "Select events. cycle_notes needs a focused MIDI editor.")}}),
	              {false, false, false}, Handlers::set_selection, false, false, {M::Default, F::None, ToolContract::Command}, Handlers::recover_run_command ()});
	std::vector<std::string> actions;
	for (auto& action : Workflows::actions) actions.push_back (action.first);
	t.push_back ({"project_view", "Navigate and organize the project",
	              "Run one available Cubase action on the current selection. Use set_selection first. Up/down/first/last move selected tracks. "
	              "Show/hide use console visibility. check_only checks availability without executing. "
	              "toggle_disabled switches selected audio, MIDI or instrument tracks together. For an explicit state supply active, tracks and project_id. "
	              "Bare toggles require a selection in the same state. "
	              "For this toggle enabled reports selection eligibility and host_check_enabled preserves Cubase's advisory check.",
	              obj ({{"action", oneOf (actions, "Project action")}, {"check_only", boolean ("Check only")},
	                    {"active", boolean ("With toggle_disabled, tracks and project_id: set an explicit target state, verify and restore selection")},
	                    {"project_id", str ("Project from find_tracks layout")}, {"tracks", targets}}, {"action"}),
	              {false, true, false}, Handlers::project_view, false, false, {M::Default, F::None, ToolContract::Command}, Handlers::recover_run_command ()});
	t.push_back ({"trace_signal", "Trace a channel to its output",
	              "Follow main outputs and report mute, silent faders, solo, automation, sends and inserts. Does not measure audio.",
	              obj ({{"track", kTrack}}, {"track"}), {true, false, true}, Handlers::trace_signal, false, false, {M::Never, F::None}});
	t.push_back ({"adjust_levels", "Offset channel levels",
	              "Add dB to each finite fader. Rejects duplicates, clipping, silent faders and volume following automation. "
	              "Returns per-track set_mixer recovery. Check the completed steps before retrying.",
	              obj ({{"tracks", targets}, {"volume_delta_db", number ("dB to add to each fader")}}, {"tracks", "volume_delta_db"}),
	              {false, true, false}, Handlers::set_mixer, false, false, {M::Default, F::None, ToolContract::PreserveNotes}});
	t.push_back ({"manage_inserts", "Compare, copy, move or swap insert settings",
	              "Preview by default. Transfers exposed writable parameters and bypass only, never hidden state, automation or side-chain routing. "
	              "Use apply:true to run. Moving, swapping or replacing needs discard:true and can lose hidden settings.",
	              obj ({{"track", kTrack}, {"slot", integer ("Source slot")}, {"to_track", kTrack}, {"to_slot", integer ("Destination slot")},
	                    {"action", oneOf ({"compare", "copy", "move", "swap"}, "Operation")},
	                    {"apply", boolean ("Perform the planned changes")}, {"discard", boolean ("Accept loss of unexposed settings")}},
	                   {"track", "slot", "to_slot", "action"}),
	              {false, true, false}, Handlers::manage_inserts, false, false, {M::Apply, F::None}});

	t.push_back ({"get_selection",
	              "What is selected in Cubase",
	              "What the user has selected in Cubase right now, so \"these notes\" or \"this part\" can be worked on "
	              "without naming tracks or bars: selected parts and audio events, and the MIDI notes selected in an editor "
	              "(with their track and part), plus the left/right transport locators. They are independent of the editor range. "
	              "Ids are the ones project_overview and get_notes use. To edit exactly the selected notes pass their ids as "
	              "'notes' to quantize_notes or humanize_notes, or as ids to edit_notes; parts and events go to update_events "
	              "or edit_arrangement by id. Edits never widen to the whole track: if a note has changed since, the edit is "
	              "refused. Several selected tracks can share a name: duplicate_track_names lists them, use the ids. "
	              "'tracks' gives selected tracks by id and name. 'selection_range' is the project editor range "
	              "(start/end in bars and start_s/end_s in seconds), null when no range is selected. If it differs from "
	              "locators, ask which to use. 'unsupported' lists unreadable fields. 'empty' only describes readable "
	              "selections. Use transport position for the cursor. Changes nothing.",
	              obj ({{"max_notes", integer ("Return at most this many selected notes (default 500); note_count is always the total")}}),
	              {true, false, true},
	              Handlers::get_selection,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_controllers",
	              "Read MIDI controllers",
	              "Controller events of a track, optionally only those in [from, to) and of one type/controller: CC "
	              "(controller 0-127, value 0-127), pitchbend (value -8192..8191, 0 = centre), aftertouch, poly_pressure "
	              "(controller = pitch), program. Per event: id, type, pos, start (beats after 'from'), value, channel. "
	              "'lanes' counts the events per type and controller.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "Only this type")},
	                    {"controller", {{"type", {"integer", "string"}}, {"description", "Only this CC: number or name (modulation, volume, pan, expression, sustain, cutoff, ...)"}}}},
	                   {"track"}),
	              {true, false, true},
	              Handlers::get_controllers,
	              false,
	              false,
	              {M::Never, F::None}});

	{
		json ctlEvent = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "default cc")},
		                      {"controller", {{"type", {"integer", "string"}}, {"description", "CC number 0-127 or name: modulation (1), volume (7), pan (10), expression (11), sustain (64), cutoff (74) ..."}}},
		                      {"pitch", kPitch},
		                      {"value", midiNumber ("CC/aftertouch/program 0-127; pitchbend -8192..8191 (default 0)")},
		                      {"start", midiNumber ("Beats after the range start (default 0)")},
		                      {"pos", kPos},
		                      {"channel", midiNumber ("1-16 (default 1)")}});
		json ramp = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure"}, "default cc")},
		                  {"controller", {{"type", {"integer", "string"}}, {"description", "CC number or name"}}},
		                  {"pitch", kPitch},
		                  {"from_value", midiNumber ("Value at the start (default 0)")},
		                  {"to_value", midiNumber ("Value at the end (default 0)")},
		                  {"start", midiNumber ("Beats after the range start (default 0)")},
		                  {"pos", kPos},
		                  {"length", midiNumber ("Beats (default 4); the ramp covers [start, start + length): its end value lands one tick before the end")},
		                  {"resolution", midiNumber ("Beats between points (default 0.25)")},
		                  {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "default linear")},
		                  {"channel", midiNumber ("1-16 (default 1)")}});
		json clear = obj ({{"type", oneOf ({"cc", "pitchbend", "aftertouch", "poly_pressure", "program"}, "default cc")},
		                   {"controller", {{"type", {"integer", "string"}}, {"description", "CC number or name (default: all CCs)"}}}});
		t.push_back ({"write_controllers",
	              "Write MIDI controllers",
	              "Write controller data onto a MIDI or instrument track: single events (CC, pitch bend, aftertouch, poly "
		              "pressure, program change) and ramps (e.g. a filter sweep or a volume swell, as points every 'resolution' "
		              "beats). Positions are beats after 'start' or absolute 'pos'. mode 'replace' first removes the existing "
		              "events of the written lanes (and of the lanes in 'clear') in [start, start + length); replace with only "
		              "'clear' deletes. Uses the part under 'start' or creates one, like write_notes. One undo step.",
	              obj ({{"track", kTrack},
		                    {"start", kPos},
		                    {"length", number ("Length of the range in beats (default: up to the last event)")},
		                    {"mode", oneOf ({"add", "replace"}, "add (default) or replace")},
		                    {"events", {{"type", "array"}, {"items", ctlEvent}}},
		                    {"ramps", {{"type", "array"}, {"items", ramp}}},
		                    {"clear", {{"type", "array"}, {"items", clear}, {"description", "Lanes to clear in replace mode"}}}},
		                   {"track", "start"}),
	              {false, true, false},
	              Handlers::write_controllers,
	              false,
	              false,
	              {M::Default, F::None}});
	}

	t.push_back ({"quantize_notes",
	              "Quantize notes",
	              "Move note starts of a track (optionally only in [from, to) and only some pitches) towards a grid. grid: "
	              "\"1/4\", \"1/8\", \"1/16\", \"1/32\", triplets \"1/8T\", dotted \"1/8.\" or beats. strength 0-1 "
	              "(default 1 = exactly on the grid), swing 0-1 delays every second grid step (1 = triplet feel), ends: also "
	              "quantize note lengths. notes: only these note ids (e.g. what get_selection returned). Note ids change for "
	              "moved notes. One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"swing", number ("0-1, default 0")},
	                    {"ends", boolean ("Also quantize lengths (default false)")},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}, {"description", "Only these pitches (e.g. the hi-hat)"}}},
	                    {"notes", kNoteIds}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::quantize_notes,
	              false,
	              false,
	              {M::Default, F::None}});

	const json takeTracks = {{"type", "array"}, {"items", str ("Audio track ID")}, {"minItems", 1}, {"maxItems", 32},
	                         {"description", "Ordered audio track IDs. First is the playback destination. One track for native lanes, or an empty duplicate followed by separate sources."}};
	const json segment = obj ({{"event", str ("Source event ID")}, {"start", integer ("First project sample")},
	                           {"end", integer ("Exclusive end sample")}, {"reason", str ("Choice or locked phrase")}},
	                          {"event", "start", "end"});
	t.push_back ({"get_audio_takes", "Inspect native lanes and overlapping audio takes",
	              "Read sample_rate, event IDs, lane and priority, mute, offset, fades and half-open intervals in project samples. "
	              "Handles are bounded by each event's start and end. Active is null for tied priorities. Verify playback by rendering.",
	              obj ({{"tracks", takeTracks}}, {"tracks"}), {true, false, true}, Handlers::get_audio_takes, false, false, {M::Never, F::None}});
	auto compInput = obj ({{"tracks", takeTracks}, {"project_id", str ("Project from get_audio_takes")},
	                       {"revision", str ("Exact take inventory revision")},
	                       {"segments", {{"type", "array"}, {"items", segment}, {"minItems", 1}, {"maxItems", 64}}}},
	                      {"tracks", "project_id", "revision", "segments"});
	auto previewInput = compInput;
	previewInput["properties"]["segments"]["maxItems"] = 1;
	t.push_back ({"preview_audio_take", "Audition one audio take",
	              "Render one segment up to 30 seconds through the first track. Use an empty clean audio track first for an audition without the lead inserts. "
	              "Temporarily edits the project, verifies restoration and returns a WAV revision for preview_audio. Stop transport first.",
	              previewInput, {false, false, false}, Handlers::preview_audio_take, false, false, {M::Default, F::None, ToolContract::Command}});
	compInput["properties"]["crossfade_samples"] = integer ("Total centered overlap at each cut, 0 for hard cuts. Requires handles on both sides.");
	compInput["properties"]["apply"] = boolean ("Default false previews the source map. True commits the native edit.");
	t.push_back ({"apply_audio_comp", "Assemble editable audio from chosen takes",
	              "Preview or apply contiguous segments in project samples using get_audio_takes IDs and revision. "
	              "One track promotes native clips. For separate tracks use duplicate_track with parts false as the first track and include the full source range. "
	              "The originals remain available. Native crossfades use Cubase's current curves. Verify joins by ear.",
	              compInput, {false, true, false}, Handlers::apply_audio_comp, false, false, {M::Apply, F::None, ToolContract::Command}});

	auto readEvent = previewInput;
	readEvent["properties"]["tracks"]["description"] = "Empty clean print track ID, then source track ID. Use this same order for get_audio_takes.";
	readEvent["properties"]["tracks"]["minItems"] = 2;
	readEvent["properties"]["tracks"]["maxItems"] = 2;
	readEvent["properties"]["mode"] = oneOf ({"clip", "event"}, "clip omits event gain and fades. event includes them (default). Both audition an unmuted copy.");
	t.push_back ({"read_event_audio", "Print a bounded event without the source channel",
	              "Print up to 30 seconds from an isolated Cubase event copy on an empty track with a clean output. Returns WAV, revision and project-frame mapping. "
	              "Check channel format, EQ, pan law and Auto Fades. This is a project-rate print, not raw recording-file samples. Restores the temporary edit via undo.",
	              readEvent, {false, false, false}, Handlers::read_event_audio, false, false, {M::Default, F::None, ToolContract::Command}});

	auto region = obj ({{"start", integer ("First project sample")}, {"end", integer ("Exclusive end sample")},
	                    {"gain_db", number ("Change from the original event level, -120 to 0 dB")},
	                    {"mute", boolean ("Mute this slice instead of gain or crossfade")},
	                    {"fade_in", integer ("Individual fade-in length in samples")},
	                    {"fade_out", integer ("Individual fade-out length in samples")}}, {"start", "end"});
	auto edits = obj ({{"tracks", {{"type", "array"}, {"items", str ("Linked source track ID")}, {"minItems", 1}, {"maxItems", 32}}},
	                  {"sources", {{"type", "array"}, {"items", str ("One event ID per track in track order")}, {"minItems", 1}, {"maxItems", 32}}},
	                  {"project_id", str ("Project from get_audio_takes")}, {"revision", str ("Exact inventory revision for tracks")},
	                  {"regions", {{"type", "array"}, {"items", region}, {"maxItems", 128}}},
	                  {"trim_start", integer ("Optional new first sample on every source")},
	                  {"trim_end", integer ("Optional new exclusive end sample on every source")},
	                  {"crossfade_samples", integer ("Total centered overlap at every interior cut. Zero for independent fades.")},
	                  {"curve", oneOf ({"cubase_default"}, "Required for linked crossfades. Uses the current native preset, verify the curve by rendering.")},
	                  {"apply", boolean ("False previews without writing. True commits the validated plan.")}},
	                 {"tracks", "sources", "project_id", "revision", "regions"});
	t.push_back ({"edit_audio_regions", "Cut and attenuate linked audio events",
	              "Preview or apply ordered nonoverlapping regions in project samples. Omitted gaps keep their original gain. "
	              "All channels share the cuts and one undo step. Native linked crossfades add one undo step. Returns verified event IDs, bounds, offsets, gain and fade lengths.",
	              edits, {false, true, false}, Handlers::edit_audio_regions, false, false, {M::Apply, F::None, ToolContract::Command}});

	t.push_back ({"quantize_audio",
	              "Quantize audio (slice at attacks)",
	              "Tighten the timing of an audio track: finds the attacks (drum hits, picked notes) in what the track "
	              "plays, cuts its audio events just before each attack and moves the slices towards a grid, like "
	              "Cubase's slicing at hitpoints plus quantize. grid, strength and swing as in quantize_notes. "
	              "sensitivity 0-1 (default 0.5; higher finds quieter attacks). Slices never overlap (a slice that a later one "
	              "moves onto ends there). gaps: \"stretch\" (default) time-stretches each slice (0.5..2x, pitch unchanged) "
	              "so it ends where the next one starts, as Cubase closes gaps, its attack staying on the grid; \"silent\" "
	              "leaves the gaps. Stretching moves an attack by up to a few ms depending on Cubase's algorithm (more in "
	              "Cubase Elements): the result is rendered and checked, and while an attack is more than 0.3 ms off the "
	              "step is redone with the measured correction (timing: worst_ms, passes). Slice joints get 3 ms fades. The audio events are replaced by the slices (new ids). Only "
	              "[from, to) when given. dry_run: only report the attacks and where they would go (timing analysis). "
	              "Audio events only (not audio parts). One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"grid", {{"type", {"string", "number"}}, {"description", "default \"1/16\""}}},
	                    {"strength", number ("0-1, default 1")},
	                    {"swing", number ("0-1, default 0")},
	                    {"sensitivity", number ("0-1, default 0.5")},
	                    {"gaps", oneOf ({"stretch", "silent"}, "Close gaps by stretching the slices (default) or leave them")},
	                    {"dry_run", boolean ("Only find the attacks and show the moves (default false)")}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::quantize_audio,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"humanize_notes",
	              "Humanize notes",
	              "Add small random variations to notes of a track (optionally only in [from, to) and some pitches): timing "
	              "by up to timing_ms (default 10 ms), velocity by up to 'velocity' (default 8), length by up to length_pct "
	              "percent (default 0). notes: only these note ids (e.g. what get_selection returned). The same seed gives the "
	              "same result. Note ids change for moved notes. One undo step.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"timing_ms", number ("Maximum timing offset in milliseconds (default 10)")},
	                    {"velocity", number ("Maximum velocity change (default 8)")},
	                    {"length_pct", number ("Maximum length change in percent (default 0)")},
	                    {"seed", integer ("Random seed (default 1)")},
	                    {"pitches", {{"type", "array"}, {"items", kPitch}}},
	                    {"notes", kNoteIds}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::humanize_notes,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"add_track",
	              "Add a track",
	              "Add an empty track at the end of the track list (one undo step). A group channel is created the way "
	              "Cubase does it, in the folder that holds the other group channels (a new folder 'Gruppen' if there is none), "
	              "and can be used as send destination right away. An FX channel (type fx) is created the way MixConsole "
	              "does it, in Cubase's FX channel folder, without the Add Track dialog and without an effect: load one "
	              "with set_insert and feed it with set_send. The result says how many undo steps it took (undo_steps: "
	              "2 when the folder had to be created or a new FX channel was renamed).",
	              obj ({{"type", oneOf ({"midi", "instrument", "audio", "folder", "group", "fx"}, "default midi")},
	                    {"name", str ("Track name")}}),
	              {false, false, false},
	              Handlers::add_track,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::PreserveNotes}});

	t.push_back ({"duplicate_track",
	              "Duplicate a track",
	              "Copy an audio, MIDI or instrument track right below it, with everything: parts, automation, volume, pan, "
	              "EQ, strip, inserts, sends and routing, and an instrument track's own instrument with its sound. For "
	              "layering (then give the copy another sound) or trying something on a copy (mute the original). parts: "
	              "false copies only the track and its sound. Both tracks sound together: the same content twice is louder. "
	              "One undo step (two with parts: false).",
	              obj ({{"track", kTrack},
	                    {"name", str ("Name of the copy (default: the track's name with \" (D)\")")},
	                    {"parts", boolean ("Copy its parts and events too (default true)")}},
	                   {"track"}),
	              {false, false, false},
	              Handlers::duplicate_track,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"update_track",
	              "Rename, move, delete a track or switch its Track Version",
	              "Rename a track, move it into a folder track (folder: the folder's name or id; null = out of any "
	              "folder, to the top level; it goes to the end of the folder and keeps its parts and its channel), or "
	              "delete it together with all its parts (delete: true). One undo step. version: make one of the track's "
	              "Track Versions the active one (its index or name, as project_overview lists them); Cubase's own "
	              "\"Switch to Version\", for this track only, one undo step of its own. Alternatively preview layout with "
	              "project_id from find_tracks(layout=true), then repeat it with the returned revision to apply. Check verified.",
	              obj ({{"track", kTrack},
	                    {"project_id", str ("Project from the layout inventory")},
	                    {"revision", str ("Apply the unchanged layout preview")},
	                    {"layout", {{"type", "array"}, {"minItems", 1}, {"maxItems", 64},
	                                {"items", obj ({{"id", str ("Track ID")}, {"name", str ("New track name")},
	                                                {"parent_id", {{"type", {"string", "null"}}, {"description", "Folder ID or null for root"}}},
	                                                {"position", integer ("Final position among siblings, from 1")},
	                                                {"color", integer ("Packed ARGB value from the project")}}, {"id"})}}},
	                    {"name", str ("New name")},
	                    {"version", {{"type", {"integer", "string"}}, {"description", "Track Version to activate: index (1 = first) or name"}}},
	                    {"folder", {{"type", {"string", "integer", "null"}}, {"description", "Folder track to move into; null = top level"}}},
	                    {"delete", boolean ("Delete the track")}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::update_track,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::LayoutPreview}});

	// --- mixer ---------------------------------------------------------
	t.push_back ({"get_mixer",
	              "Read the mixer",
	              "Channel settings of audio, instrument and group tracks (all, or one 'track'): volume_db (fader, 0 = unity, "
	              "\"-inf\" = silent), pan (-100 = left, 0 = centre, 100 = right), mute, solo (buses show solo while a channel "
	              "feeding them is soloed), output (the group or bus the channel feeds), delay_ms (track delay in ms when supported), automation_read / automation_write "
	              "(the track's R and W buttons); follows_automation lists volume, pan or mute when R is on and the lane exists "
	              "(playback sets that value from the lane, so a value read during or after playback is the lane's). MIDI-only "
	              "tracks have no audio "
	              "channel; they are listed under no_audio_channel.",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              Handlers::get_mixer,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_mixer",
	              "Set volume, pan, mute, solo, output",
	              "Set mixer values of a track's channel; only the given fields change. volume_db: fader level in dB (at most "
	              "+6; \"-inf\" or <= -120 = silent), pan: -100 (left) .. 100 (right), mute and solo: true/false, output: "
	              "where the channel goes (a group track's name, an output bus such as \"Stereo Out\", null = not "
	              "connected; Cubase offers only routings without feedback, an error lists them). Mixer "
	              "changes are not undo steps in Cubase: the result's recovery holds the set_mixer call that puts the old "
	              "values back. automation_read / automation_write: the track's R and W buttons. While W is on, every "
	              "value of this channel that changes during playback (by a tool or by hand: fader, pan, sends, plug-in "
	              "parameters) is recorded as automation by Cubase itself, until W is switched off (to write a curve without "
	              "playback, use write_automation). Returns the new values.",
	              obj ({{"track", kTrack},
	                    {"volume_db", {{"type", {"number", "string"}}, {"description", "dB, e.g. -6.5; \"-inf\" for silence"}}},
	                    {"pan", number ("-100 (left) .. 100 (right)")},
	                    {"mute", boolean ("Mute")},
	                    {"solo", boolean ("Solo")},
	                    {"output", {{"type", {"string", "null"}}, {"description", "Output: group track or output bus name; null = not connected"}}},
	                    {"delay_ms", number ("Track delay in milliseconds (-800 .. 800, negative pulls earlier for legato/sample latency)")},
	                    {"automation_read", boolean ("Automation read (R): lanes play back")},
	                    {"automation_write", boolean ("Automation write (W): changes during playback are recorded")}},
	                   {"track"}),
	              {false, true, true},
	              Handlers::set_mixer,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack | ToolContract::PreserveNotes},
	              Handlers::recover_set_mixer ()});

	// --- recording setup -------------------------------------------------
	t.push_back ({"get_recording_setup",
	              "Read what a recording would capture",
	              "What would happen if recording started now: the audio, MIDI and instrument tracks with armed (record "
	              "enable), monitor and input (an input bus for audio, a MIDI input otherwise; null = not connected), and the "
	              "metronome: on, while_recording and while_playing (when its click sounds), count_in and count_in_bars. "
	              "notes names what is missing, such as no armed track. With 'track': that one, with the inputs it can take "
	              "(input_choices).",
	              obj ({{"track", kTrack}}),
	              {true, false, true},
	              Handlers::get_recording_setup,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_recording_setup",
	              "Prepare a recording",
	              "Get Cubase ready to record without starting it: arm tracks, choose their inputs, switch monitoring, and set "
	              "the metronome and the count-in. Only the given settings change; a wrong track or input changes nothing. To "
	              "record afterwards: transport locate to the place, then transport record. Check the notes of the answer "
	              "first. monitor: true lets the player hear the input through Cubase (with open speakers a microphone can "
	              "feed back). These are not undo steps in Cubase: the result's recovery holds the call that puts the old "
	              "settings back. The metronome and count-in settings belong to Cubase, not to a track. Returns the whole "
	              "setup as get_recording_setup does.",
	              obj ({{"tracks",
	                     {{"type", "array"},
	                      {"description", "The tracks to change"},
	                      {"items", obj ({{"track", kTrack},
	                                      {"armed", boolean ("Record enable")},
	                                      {"monitor", boolean ("Hear the input through Cubase")},
	                                      {"input", {{"type", {"string", "null"}}, {"description", "Input bus (audio) or MIDI input by name, as get_recording_setup lists them in input_choices; null = none"}}}},
	                                     {"track"})}}},
	                    {"disarm_others", boolean ("Disarm every track not listed in 'tracks' (default false)")},
	                    {"metronome", boolean ("Metronome on or off")},
	                    {"click_while_recording", boolean ("The metronome sounds while recording")},
	                    {"click_while_playing", boolean ("The metronome sounds during playback")},
	                    {"count_in", boolean ("Count in before the recording starts")},
	                    {"count_in_bars", {{"type", "integer"}, {"minimum", 1}, {"maximum", RecordingSetup::kMaxCountIn}, {"description", "Length of the count-in in bars; switches it on unless count_in is false"}}}}),
	              {false, false, true},
	              Handlers::set_recording_setup,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_set_recording_setup ()});

	// --- insert effects ---------------------------------------------------
	t.push_back ({"list_plugins",
	              "List available effects or instruments",
	              "kind effect (default): plug-ins that can be put into an insert slot, as \"Category/Name\" (e.g. \"Delay/StereoDelay\"), "
	              "exactly as Cubase offers them in the insert menu (instruments are not inserts). Optional 'filter' "
	              "(substring, case-insensitive) such as \"reverb\", \"comp\" or \"EQ\". kind instrument: VST instruments for "
	              "set_instrument.",
	              obj ({{"filter", str ("Substring of category or name")},
	                    {"kind", oneOf ({"effect", "instrument"}, "default effect")},
	                    {"track", kTrack}}),
	              {true, false, true},
	              Handlers::list_plugins,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_inserts",
	              "Read a track's insert effects",
	              "Occupied insert slots of a track's channel (audio, instrument, group): slot number, plug-in, class_id (the "
	              "plug-in's VST3 class ID: the same plug-in on every machine, also when two plug-ins share a name), bypass, "
	              "sidechain (active; when active its input and the tracks feeding it, see set_sidechain); for "
	              "instrument tracks also the loaded instrument.",
	              obj ({{"track", kTrack}}, {"track"}),
	              {true, false, true},
	              Handlers::get_inserts,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_insert",
	              "Put an effect into an insert slot",
	              "Load an effect into insert slot 1-16 (fewer in smaller editions, see cubase_status limits) of a track ('plugin': name or \"Category/Name\" from list_plugins; "
	              "null or \"\" empties the slot), and/or switch its bypass. Not an undo step in Cubase: the result's recovery "
	              "says how to take it back. Replacing or removing a plug-in throws its settings away for good, so it is "
	              "refused unless discard: true; the same plug-in again keeps it as it is.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Insert slot 1-16")},
	                    {"plugin", {{"type", {"string", "null"}}, {"description", "Effect name, or null to empty the slot"}}},
	                    {"bypass", boolean ("Bypass the effect")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "slot"}),
	              {false, true, true},
	              Handlers::set_insert,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_insert ()});

t.push_back ({"list_presets",
	              "Find sounds and effect presets",
	              "Search Cubase's preset library (the MediaBay: factory and installed content) and the VST3 preset "
	              "folders. query matches the name, character and style (e.g. 'warm', 'Rhodes'); plugin and category "
	              "narrow it (categories such as Piano, Bass, Synth Pad, Drum&Perc, Strings). kind instrument finds "
	              "sounds for instrument tracks, effect finds insert-effect presets. The answer also counts the matches "
	              "per plug-in and category, to browse step by step. Pass a result's 'preset' to load_preset.",
	              obj ({{"query", str ("Words in the name, character or style")},
	                    {"plugin", str ("Plug-in name, e.g. HALion Sonic, Retrologue, Groove Agent SE")},
	                    {"category", str ("Instrument category, e.g. Piano, Bass, Synth Lead, Drum&Perc")},
	                    {"kind", oneOf ({"instrument", "effect", "any"}, "default any")},
	                    {"limit", integer ("Default 50, at most 500")}}),
	              {true, false, true},
	              Handlers::list_presets,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"audition_sounds",
	              "Hear a phrase with other sounds",
	              "Play a MIDI phrase ([from, to) of a MIDI or instrument track) with up to four instrument presets from "
	              "list_presets, without touching the source's instrument: each preset gets a preview instrument track with a "
	              "copy of the phrase's notes, lyrics and controllers and the source's output. Each is rendered alone (until it sounds, "
	              "at most wait_s, for samplers that load in the background; the solo file is at its own level, gain_db says the "
	              "match), its fader set to match the source's loudness, then "
	              "in the mix with the source muted and only that preview playing (context: false skips it); mute states are "
	              "put back. Results: per preset ready, loading (nothing sounds yet, not even a probe note), silent (it sounds, not with these notes) or unavailable (also a preset of a plug-in Cubase does not offer), the files and levels, and what a preview does "
	              "not copy (the source's inserts and sends). Then audition: <id> with keep: <track id or preset> keeps that "
	              "preview and removes the other previews the user did not edit: notes, lyrics, volume/pan/mute automation, name or channel (without keep, all "
	              "unedited previews go). "
	              "Cancelling removes the previews made so far.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"presets", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "1-4 'preset' values from list_presets (kind instrument)"}}},
	                    {"context", boolean ("Also render each in the mix, replacing the source (default true)")},
	                    {"wait_s", integer ("Seconds to wait for a sound that is still loading (default 20, at most 60)")},
	                    {"audition", str ("Finish an audition: its id")},
	                    {"keep", str ("With audition: the preview track (id) or preset to keep")}}),
	              {false, true, false},
	              Handlers::audition_sounds,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"find_similar_sounds",
	              "Find sounds that sound like a reference",
	              "Rank instrument presets by how they sound compared with a reference excerpt (a WAV/AIFF file, e.g. a render "
	              "from audition_sounds): attack, decay, brightness and low end, independent of level, optionally shifted by "
	              "adjust (\"a shorter decay and less top end\": decay shorter, brightness darker). Candidates come from the "
	              "MediaBay search (query, plugin, category; at most 'limit', default 6, max 12); each one not measured before "
	              "plays one probe note on a temporary track that is deleted again (net no change; the steps are in the undo "
	              "history). Measurements are cached per preset file and probe, so a second search is fast. Results explain "
	              "the differences in words; presets that could not be measured are listed as metadata_only with the reason.",
	              obj ({{"reference", str ("WAV or AIFF file with the sound to match")},
	                    {"reference_from", {{"type", {"number", "string"}}, {"description", "Seconds in the file (75, \"1:15\")"}}},
	                    {"reference_to", {{"type", {"number", "string"}}, {"description", "Seconds in the file"}}},
	                    {"adjust", obj ({{"attack", oneOf ({"harder", "softer"}, "")},
	                                     {"decay", oneOf ({"shorter", "longer"}, "")},
	                                     {"brightness", oneOf ({"darker", "brighter"}, "")},
	                                     {"low_end", oneOf ({"less", "more"}, "")}})},
	                    {"query", str ("MediaBay text search (name, character, style)")},
	                    {"plugin", str ("Only presets of this instrument")},
	                    {"category", str ("Only this category (Piano, Bass, Synth Pad ...)")},
	                    {"limit", integer ("Candidates to measure (default 6, at most 12)")},
	                    {"probe_pitch", kPitch},
	                    {"wait_s", integer ("Seconds to wait for a sound that is still loading (default 15)")}},
	                   {"reference"}),
	              {false, false, false},
	              Handlers::find_similar_sounds,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"load_preset",
	              "Load an instrument sound or an effect preset",
	              "Load a preset from list_presets, as dropping it in Cubase does. An instrument preset replaces the "
	              "instrument of an instrument track with the preset's plug-in and sound. An effect preset puts its "
	              "plug-in with that setting into an insert slot of any track: the given slot (replacing what is "
	              "there) or the first free one. Not an undo step in Cubase: the result's recovery says how to take it back. "
	              "Replacing a loaded instrument or an occupied insert slot throws its settings away for good, so it is "
	              "refused unless discard: true.",
	              obj ({{"track", kTrack},
	                    {"preset", str ("The 'preset' value from list_presets")},
	                    {"slot", integer ("Effect presets: insert slot 1..16; default the first free slot")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "preset"}),
	              {false, true, false},
	              Handlers::load_preset,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_load_preset ()});

	t.push_back ({"sing_melody",
	              "Sing a melody with lyrics",
	              "Let Omnivocal, the singer that comes with Cubase, sing a line, to hear a melody and its words as a vocal demo: loads "
	              "it on the instrument track 'track' and writes the notes of a MIDI track (melody: track, optionally from/to) or the "
	              "given notes there, one syllable of lyrics per note. The line stays on the track as ordinary notes with lyrics and "
	              "replaces the notes it had in that range (one undo step, two when a part is created). lyrics: words split at spaces, a word into "
	              "syllables at hyphens (\"ne-ver\"); a lone \"-\" holds the syllable before over the next note, also across a "
	              "rest. Without lyrics the melody keeps the ones on its notes, else every note is sung on \"la\". One voice sings one "
	              "note at a time: overlapping notes are refused. Shape the voice with set_plugin_params (slot instrument: Singing "
	              "Style, Power, Air, Formant, vibrato). export_mix waits until the voice is ready (ready_in_s). Omnivocal is silent "
	              "until the user has accepted its terms of use once in its window. Another instrument on the track is replaced only "
	              "with discard: true.",
	              obj ({{"track", kTrack},
	                    {"melody", obj ({{"track", kTrack}, {"from", kPos}, {"to", kPos}}, {"track"})},
	                    {"notes", {{"type", "array"},
	                               {"items", obj ({{"start", kPos}, {"length", number ("Beats (1 = quarter note)")}, {"pitch", kPitch}, {"lyric", str ("The syllable sung on this note")}},
	                                              {"start", "length", "pitch"})}}},
	                    {"lyrics", str ("One syllable per note, in order: \"When the morn-ing comes\"")},
	                    {"language", oneOf ({"english", "japanese"}, "Language the lyrics are in (default english)")},
	                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::sing_melody,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_sing_melody ()});

		t.push_back ({"set_instrument",
	              "Load the instrument of an instrument track",
	              "Load a VST instrument (name or \"Category/Name\" from list_plugins kind instrument) into an instrument "
	              "track, or null to remove it. Not an undo step in Cubase. Replacing or removing a loaded instrument throws "
	              "its settings away for good, so it is refused unless discard: true; the same instrument again keeps it.",
	              obj ({{"track", kTrack}, {"plugin", {{"type", {"string", "null"}}, {"description", "Instrument name, or null"}}}, {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
	                   {"track", "plugin"}),
	              {false, true, true},
	              Handlers::set_instrument,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack | ToolContract::PreserveNotes},
	              Handlers::recover_set_instrument ()});

	t.push_back ({"get_plugin_params",
	              "Read effect parameters",
	              "Parameters of the effect in an insert slot, or of the instrument of an instrument track (slot \"instrument\"): index, name, value as Cubase shows it (with unit, e.g. "
	              "\"150.0 ms\", \"On\", \"-6.0 dB\") and normalized 0..1. Optional name filter. automated: true marks a parameter "
	              "with an automation lane: while the track reads automation (automation_read) it moves by itself during playback.",
	              obj ({{"track", kTrack}, {"slot", kFxSlot}, {"filter", str ("Substring of the parameter name")}},
	                   {"track", "slot"}),
	              {true, false, true},
	              Handlers::get_plugin_params,
	              false,
	              false,
	              {M::Never, F::None}});

	{
		json change = obj ({{"name", str ("Parameter name from get_plugin_params")},
		                    {"index", integer ("Parameter index (when names repeat)")},
		                    {"value", {{"type", {"string", "number", "boolean"}}, {"description", "Value in the plug-in's units, e.g. \"300 ms\", 300, \"On\", \"-3 dB\"; true/false for on/off"}}},
		                    {"normalized", number ("0..1")}});
		t.push_back ({"set_plugin_params",
	              "Set effect parameters",
	              "Set parameters of the effect in an insert slot or of an instrument (slot \"instrument\"), by name or index, either as a value in the plug-in's "
		              "own units (text, parsed by the plug-in) or normalized 0..1. Returns the resulting values. Not an undo "
		              "step in Cubase: the result's recovery holds the call that puts the old values back.",
	              obj ({{"track", kTrack}, {"slot", kFxSlot}, {"params", {{"type", "array"}, {"items", change}}}},
		                   {"track", "slot", "params"}),
	              {false, true, true},
	              Handlers::set_plugin_params,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack | ToolContract::PreserveNotes},
	              Handlers::recover_set_plugin_params ()});
	}

	t.push_back ({"capture_mix_setup",
	              "Save channel chains and sends as a mix setup",
	              "Capture the setup of selected channels as a versioned recipe, independent of this project's ids and of "
	              "any audio or MIDI: level, pan, output, insert plug-ins in slot order with bypass and every writable "
	              "parameter (value, unit, normalized, the plug-in's param_id), channel EQ, strip modules, sends "
	              "(destination by name, level, on, pre-fader) and side-chain state, plus what it depends on outside "
	              "itself (send destinations, outputs, side-chains) and its limits (hidden plug-in state is not in its "
	              "parameters). With 'name' it is saved locally (in the recipes folder, "
	              "overwrite: true to replace); without, it is returned. Reads only: nothing in the project changes.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 1}, {"maxItems", 32}, {"description", "Channels to capture"}}},
	                    {"name", str ("Save under this name (letters, digits, space, - and _)")},
	                    {"overwrite", boolean ("Replace a saved setup of the same name")},
	                    {"inline", boolean ("Also return the whole recipe when saving")}},
	                   {"tracks"}),
	              {false, false, true},
	              Handlers::capture_mix_setup,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"apply_mix_setup",
	              "Compare or apply a mix setup",
	              "Show what a mix setup (capture_mix_setup: a saved name or the recipe object) would change on other "
	              "channels, per explicit mapping [{from: a channel of the setup, to: a track here}]; with apply: true "
	              "run it. The plan, per channel and step: apply (with from -> to), same, skip (a missing plug-in, a "
	              "send whose FX channel or group does not exist here by name: a shared return is never created, "
	              "side-chains that depend on other tracks, instruments) or conflict (an occupied insert slot or strip "
	              "module, a send already going elsewhere: never silently replaced; replace_occupied with discard "
	              "replaces). include limits it to mixer, inserts, eq, strip, sends. The whole plan is resolved before "
	              "the first change (an unknown channel, an ambiguous or duplicate destination refuse the call). Applied "
	              "steps go through the setters with their own recovery and are verified by fresh reads; the answer "
	              "lists applied, verified, skipped and failed steps; a cancellation stops between steps and keeps the "
	              "applied ones in the recovery. Equal parameters are not proof of equal sound.",
	              obj ({{"recipe", {{"type", {"string", "object"}}, {"description", "A saved setup's name, or the recipe object"}}},
	                    {"mapping", {{"type", "array"}, {"items", obj ({{"from", str ("Channel key in the setup")}, {"to", kTrack}}, {"from", "to"})}}},
	                    {"include", {{"type", "array"}, {"items", oneOf ({"mixer", "inserts", "eq", "strip", "sends"}, "")}, {"description", "Default all"}}},
	                    {"replace_occupied", boolean ("Replace other plug-ins or modules in the same place (needs discard)")},
	                    {"discard", boolean ("Confirm that replaced plug-in settings are thrown away for good")},
	                    {"apply", boolean ("Run the plan (default: show it only)")}},
	                   {"recipe", "mapping"}),
	              {false, true, false},
	              Handlers::apply_mix_setup,
	              false,
	              false,
	              {M::Apply, F::None},
	              Handlers::recover_apply_mix_setup ()});

	t.push_back ({"get_channel_strip",
	              "Read a channel's EQ and dynamics",
	              "The channel strip of an audio, instrument or group track: the 4-band channel EQ (per band: on, type, "
	              "freq_hz, gain_db, q, inverted; bypass) and the strip modules by kind (gate, compressor, tools, "
	              "saturation, limiter) with the loaded module, the modules available for that slot, bypass, sidechain "
	              "(as get_inserts) and the module's parameters (as get_plugin_params; params: false leaves them out).",
	              obj ({{"track", kTrack}, {"params", boolean ("Include module parameters (default true)")}}, {"track"}),
	              {true, false, true},
	              Handlers::get_channel_strip,
	              false,
	              false,
	              {M::Never, F::None}});

	{
		const json normalized = {{"type", "number"}, {"minimum", 0}, {"maximum", 1}};
		json band = obj ({{"band", integer ("1 (low) .. 4 (high)")},
		                  {"on", boolean ("Band switched on")},
		                  {"type", str ("Filter type as get_channel_strip shows it for this band, e.g. \"Parametric II\", \"Low Shelf I\", \"High Pass II\"")},
		                  {"freq_hz", number ("20..20000")},
		                  {"gain_db", number ("-24..24")},
		                  {"q", number ("0.5..12")},
		                  {"inverted", boolean ("Inverted band (gain mirrored)")},
		                  {"_normalized", obj ({{"freq", normalized}, {"gain", normalized}, {"q", normalized}})}},
		                 {"band"});
		band["properties"]["_normalized"]["description"] = "Exact values from a recovery record; these override the rounded frequency, gain and Q.";
		t.push_back ({"set_channel_eq",
	              "Set the channel EQ",
	              "Set bands of a track's channel EQ; only the given fields change. A band is inaudible until on: true. "
		              "All values are checked before anything changes. bypass: true bypasses the whole EQ. Not an undo "
		              "step in Cubase: the result's recovery holds the call that puts the old values back. Returns the EQ.",
	              obj ({{"track", kTrack}, {"bands", {{"type", "array"}, {"items", band}}}, {"bypass", boolean ("Bypass the EQ")}},
		                   {"track"}),
	              {false, true, true},
	              Handlers::set_channel_eq,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_channel_eq ()});
	}
	{
		json change = obj ({{"name", str ("Parameter name from get_channel_strip")},
		                    {"index", integer ("Parameter index (when names repeat)")},
		                    {"value", {{"type", {"string", "number", "boolean"}}, {"description", "Value in the module's units, e.g. -20, \"10 ms\", \"On\""}}},
		                    {"normalized", number ("0..1")}});
		t.push_back ({"set_channel_strip",
	              "Gate, compressor, limiter ... of a channel",
	              "Load and set a channel-strip module of a track. module: a kind (gate, compressor, tools, saturation, "
		              "limiter) or a module name (\"Tube Compressor\" loads it in its slot). load: module name for the "
		              "kind's slot, or null to unload it. bypass: bypass the module, or all modules when no module is "
		              "given. params: [{name|index, value|normalized}] as set_plugin_params. Not an undo step in Cubase: the "
		              "result's recovery holds the call that puts the old values back. Replacing or unloading a loaded module "
		              "throws its settings away for good, so it is refused unless discard: true. Returns the module (with its "
		              "parameters or the changed ones).",
	              obj ({{"track", kTrack},
		                    {"module", str ("gate | compressor | tools | saturation | limiter, or a module name")},
		                    {"load", {{"type", {"string", "null"}}, {"description", "Module to load in that slot, or null to unload"}}},
		                    {"bypass", boolean ("Bypass the module (all modules without 'module')")},
		                    {"params", {{"type", "array"}, {"items", change}}},
		                    {"discard", boolean ("Confirm that settings which cannot be restored may be thrown away (see the description)")}},
		                   {"track"}),
	              {false, true, true},
	              Handlers::set_channel_strip,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_channel_strip ()});
	}

	t.push_back ({"get_sends",
	              "Read a track's sends",
	              "Used sends of a track's channel: slot, destination (FX channel or group), on, volume_db, pre_fader.",
	              obj ({{"track", kTrack}}, {"track"}),
	              {true, false, true},
	              Handlers::get_sends,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"set_send",
	              "Route and level a send",
	              "Set send 1-8 (1-4 in Cubase AI and LE) of a track: destination (name of an FX channel or group track, null to clear), volume_db, "
	              "on, pre_fader. Only the given fields change; new sends start switched off, so pass on: true. Not an undo "
	              "step in Cubase: the result's recovery holds the call that puts the old send back.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Send 1-8")},
	                    {"destination", {{"type", {"string", "null"}}, {"description", "FX channel or group track name"}}},
	                    {"volume_db", {{"type", {"number", "string"}}, {"description", "Send level in dB (at most +6)"}}},
	                    {"on", boolean ("Send active")},
	                    {"pre_fader", boolean ("Pre-fader send")}},
	                   {"track", "slot"}),
	              {false, true, true},
	              Handlers::set_send,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_send ()});

	t.push_back ({"set_sidechain",
	              "Feed a plug-in's side-chain",
	              "Switch the side-chain input of an insert plug-in (slot) or of a channel-strip module (module: gate, "
	              "compressor ...) on or off, and choose the tracks that feed it, e.g. a kick that ducks a bass through "
	              "the bass's compressor. Each source feeds it through one of its sends (the one already going there, "
	              "else the first free one), switched on at level_db (default 0 dB); sends of tracks no longer listed are "
	              "cleared, and switching the side-chain off clears all sends that fed it. The source tracks still play "
	              "through their own output as before. Fails for plug-ins without "
	              "a side-chain input. get_inserts / get_channel_strip show the state (sidechain: active, input, sources). "
	              "Not an undo step in Cubase: the result's recovery holds the calls that restore the side-chain and the "
	              "sources' send levels.",
	              obj ({{"track", kTrack},
	                    {"slot", integer ("Insert slot 1-16 of the plug-in")},
	                    {"module", str ("Channel-strip module instead of an insert: gate, compressor, ... or its name")},
	                    {"active", boolean ("Side-chain input on (default: on when sources are given)")},
	                    {"sources", {{"type", "array"}, {"items", kTrack}, {"description", "Tracks that feed the side-chain; [] = none"}}},
	                    {"level_db", number ("Send level of the sources in dB (default 0, at most +6)")},
	                    {"pre_fader", boolean ("Feed before the source's fader (the source's volume and mute do not change the side-chain level)")}},
	                   {"track"}),
	              {false, true, true},
	              Handlers::set_sidechain,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_set_sidechain ()});

	// --- automation ------------------------------------------------------
	const json kTarget = obj ({{"kind", oneOf ({"volume", "pan", "mute", "send", "plugin"}, "What is automated")},
	                           {"slot", integer ("send: send 1-8; plugin: insert slot 1-16")},
	                           {"destination", str ("send: the FX channel or group it must go to (a different one is refused as stale)")},
	                           {"plugin", str ("plugin: the plug-in that must be in the slot (or, without slot, finds it)")},
	                           {"param", str ("plugin: parameter name (exact, or a unique part of it)")},
	                           {"index", integer ("plugin: parameter index from get_plugin_params")},
	                           {"param_id", integer ("plugin: the plug-in's own parameter id (stable across sessions)")}},
	                          {"kind"});
	t.push_back ({"list_automation_targets",
	              "What can be automated on a track",
	              "The automation targets of a track's channel, with identity, unit, range and current value: the volume, pan "
	              "and mute lanes (whether the lane exists, its points, writable), the routed sends (slot, destination) and "
	              "the parameters of its insert plug-ins (slot, plug-in, index, param_id, unit; 'filter' narrows them, "
	              "'limit' per plug-in, default 24). Each entry's 'target' can be passed to get_automation, "
	              "write_automation and automation_gesture. For sends and plug-in parameters 'lane' and 'points' say whether "
	              "Cubase has a lane; writable says whether write_automation can create and write it.",
	              obj ({{"track", kTrack}, {"filter", str ("Substring of plug-in parameter names")}, {"limit", integer ("Parameters per plug-in (default 24)")}},
	                   {"track"}),
	              {true, false, true},
	              Handlers::list_automation_targets,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_automation",
	              "Read automation",
	              "Automation points of a track's volume (dB), pan (-100..100) or mute (true/false), optionally in [from, to), "
	              "with unit and range, whether automation read is on, and without a lane the static value the channel "
	              "plays. 'target' (from list_automation_targets) instead of 'param' reads the existing lane of a send "
	              "level (dB) or plug-in parameter (the plug-in's own text, e.g. \"On\", \"-3.0 dB\"), checked first "
	              "(stale, ambiguous).",
	              obj ({{"track", kTrack}, {"param", oneOf ({"volume", "pan", "mute"}, "default volume")}, {"target", kTarget}, {"from", kPos}, {"to", kPos}},
	                   {"track"}),
	              {true, false, true},
	              Handlers::get_automation,
	              false,
	              false,
	              {M::Never, F::None}});

	{
		json point = obj ({{"pos", kPos},
		                   {"start", number ("Beats after 'start'")},
		                   {"value", {{"type", {"number", "string", "boolean"}}, {"description", "volume: dB (\"-inf\"), pan: -100..100, mute: true/false"}}},
		                   {"normalized", number ("Instead of value: the lane's own value 0..1 (as get_automation reports it)")}});
		json ramp = obj ({{"pos", kPos},
		                  {"start", number ("Beats after 'start'")},
		                  {"length", number ("Beats (default 4)")},
		                  {"from_value", {{"type", {"number", "string", "boolean"}}}},
		                  {"to_value", {{"type", {"number", "string", "boolean"}}}},
		                  {"resolution", number ("Beats between points (default 0.25)")},
		                  {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "default linear")}},
		                 {"from_value", "to_value"});
		t.push_back ({"write_automation",
	              "Write automation",
	              "Write automation points and ramps (fades, swells, pan sweeps, filter sweeps) for a track's volume, pan or "
		              "mute, or with 'target' (from list_automation_targets) a send level (dB) or an insert plug-in parameter "
		              "('value' as the plug-in shows it, e.g. \"2.5 kHz\", \"On\", or 'normalized' 0..1), in one undo step. Positions: 'pos', or 'start' beats after the top-level 'start'. mode 'replace' first removes "
		              "the existing points between the first and last written point, or in [from, to) (from alone: to the "
		              "end); with keep_outside (default) guard points hold the old curve at the edges, so the curve outside "
		              "the range stays exactly as it was, also where it was moving. replace with from and to and no points "
		              "clears that range. dry_run: the preview (points removed and added, guards, read state), nothing "
		              "changes. On an empty lane the channel's current value is anchored at the project start, so the shape "
		              "only takes effect from its first point. Switches the track's automation read (R) on so playback "
		              "and export follow it (read: false switches it off). The lane is read back afterwards (verified). A "
		              "lane the call creates has no undo step of its own: reverting the call removes it again once it is "
		              "empty. A send or plug-in target is checked first (stale, ambiguous, read-only parameters are refused).",
	              obj ({{"track", kTrack},
		                    {"param", oneOf ({"volume", "pan", "mute"}, "default volume")},
		                    {"target", kTarget},
		                    {"start", kPos},
		                    {"mode", oneOf ({"add", "replace"}, "default add")},
		                    {"from", kPos},
		                    {"to", kPos},
		                    {"keep_outside", boolean ("replace: keep the curve outside the range exactly (guard points at the edges); default true")},
		                    {"points", {{"type", "array"}, {"items", point}}},
		                    {"ramps", {{"type", "array"}, {"items", ramp}}},
		                    {"read", boolean ("Track automation read (R): on by default")},
		                    {"dry_run", boolean ("Only preview the points that would be removed and added")},
		                    {"remove_lane", boolean ("Remove the parameter's whole lane with its points (one undo step), as "
		                                             "Cubase's Remove Parameter does; no points or ramps with it")}},
		                   {"track"}),
	              {false, true, false},
	              Handlers::write_automation,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::CanonicalTrack},
	              Handlers::recover_write_automation ()});
	}

	t.push_back ({"automation_gesture",
	              "Delay throw, reverb swell, filter rise",
	              "A production gesture over a musical range, as editable automation on top of the curve that is already "
	              "there: throw (a send into a delay opens for the selected word or event and closes right after it, so "
	              "only its echoes ring on), swell (a reverb send rises over the range and drops back), rise / fall (a "
	              "filter cutoff ramps to 'level' and returns to the existing curve at 'to' or 'hold_until', e.g. at the "
	              "drop), dip (the track's volume down by 'amount' dB for a passage, with short ramps). Range: from/to "
	              "(bars, \"bar.beat.sixteenth.tick\", markers), 'section', or 'event' (a part or audio event id, e.g. "
	              "the selected word from get_selection); positions follow tempo changes. Without 'target' the plausible "
	              "one is found (the send into a delay or reverb, a filter cutoff); several plausible targets or none are "
	              "an error that lists them. The answer is a preview: the points with values as the target shows them "
	              "(guards keep the curve outside), what it replaces, the value right after the end, and a listening "
	              "range with pre-roll and tail. apply: true writes it in one undo step and reads the value after the end "
	              "back. A send gesture also names the return channel's volume as an alternative (which affects every track "
	              "sending there).",
	              obj ({{"track", kTrack},
	                    {"gesture", oneOf ({"throw", "swell", "rise", "fall", "dip"}, "The gesture")},
	                    {"target", kTarget},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name as the range")},
	                    {"event", str ("A part or audio event id (prt_...) as the range, e.g. a selected word")},
	                    {"level", {{"type", {"number", "string"}}, {"description", "The value at the gesture's peak: dB for volume and sends, -100..100 for pan, 0..1 for a plug-in parameter"}}},
	                    {"amount", number ("Instead of level: an offset from the existing curve (dB for volume and sends)")},
	                    {"hold_until", kPos},
	                    {"attack", number ("Beats to open (default: throw 1/32, dip 1/8)")},
	                    {"release", number ("Beats to close after the range (default: throw 1/16, swell 1/8, rise/fall one tick)")},
	                    {"curve", oneOf ({"linear", "exponential", "logarithmic", "sine"}, "Ramp shape (default per gesture)")},
	                    {"resolution", number ("Beats between ramp points (default 0.25)")},
	                    {"pre_roll_bars", number ("Bars of pre-roll in the listening range (default 2)")},
	                    {"tail_bars", number ("Bars after the gesture in the listening range (default 2)")},
	                    {"apply", boolean ("Write it (one undo step); default: preview only")}},
	                   {"track", "gesture"}),
	              {false, true, false},
	              Handlers::automation_gesture,
	              false,
	              false,
	              {M::Apply, F::None},
	              Handlers::recover_automation_gesture ()});

	// --- markers -------------------------------------------------------
	t.push_back ({"get_markers",
	              "List markers and sections",
	              "Markers of the project, sorted by position: position markers (a point) and cycle markers (a range, used as "
	              "song sections such as Verse or Chorus). Their names work as positions elsewhere (\"marker:Chorus\", "
	              "\"marker:Chorus@end\") and cycle markers as 'section' in tools with from/to.",
	              obj (json::object ()),
	              {true, false, true},
	              Handlers::get_markers,
	              false,
	              false,
	              {M::Never, F::None}});

	{
		json add = obj ({{"name", str ("Marker name, e.g. \"Chorus 1\"")}, {"pos", kPos}, {"end", kPos}}, {"pos"});
		json upd = obj ({{"id", str ("Marker id from get_markers")}, {"name", str ("New name")}, {"pos", kPos}, {"end", kPos}}, {"id"});
		t.push_back ({"write_markers",
	              "Add, change or delete markers",
	              "Add markers (with 'end': a cycle marker = section), move/rename/resize existing ones by id, or delete "
		              "them, in one undo step. Moving a cycle marker without 'end' keeps its length. Creates the marker track "
		              "(own undo step) when the project has none.",
	              obj ({{"add", {{"type", "array"}, {"items", add}}},
		                    {"update", {{"type", "array"}, {"items", upd}}},
		                    {"delete", {{"type", "array"}, {"items", str ("Marker id")}}}}),
	              {false, true, false},
	              Handlers::write_markers,
	              false,
	              false,
	              {M::Default, F::None}});
	}

	t.push_back ({"edit_time",
	              "Insert, delete or clear time",
	              "Arrange sections across all tracks in one undo step. insert: insert empty time in [from, to) and move "
	              "everything after it back. delete: cut [from, to) out and close the gap. clear: remove the content of "
	              "[from, to) and keep the gap; parts crossing the borders are split.",
	              obj ({{"action", oneOf ({"insert", "delete", "clear"}, "What to do")}, {"from", kPos}, {"to", kPos}},
	                   {"action", "from", "to"}),
	              {false, true, false},
	              Handlers::edit_time,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"edit_arrangement",
	              "Move, copy, split or delete parts and audio events",
	              "Edit parts and audio events as a whole (ids from project_overview). move: the first to 'to', several ids "
	              "keep their distances. delete. copy: copies at 'to' (distances kept). With 'track', move and copy put them on "
	              "that track (MIDI parts on a MIDI or instrument track, audio events on an audio track; without 'to' at the "
	              "same time): the sound is then that track's, and 'overlaps' names what was there already. Parts moved to "
	              "another track get new ids. duplicate: 'times' copies back to "
	              "back right after the given block. split: at 'at'; both MIDI halves retain part properties, notes starting before 'at' stay left. "
	              "Audio events are split where the sound continues (clip offset follows) and keep volume and fades. The "
	              "result names the new ids and undo_steps for undo (MIDI splits take 2).",
	              obj ({{"op", oneOf ({"move", "copy", "duplicate", "split", "delete"}, "What to do")},
	                    {"ids", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Part / audio event ids"}}},
	                    {"to", kPos},
	                    {"track", {{"type", {"string", "integer"}}, {"description", "move, copy: the track to put them on (id, index or name)"}}},
	                    {"at", kPos},
	                    {"times", integer ("duplicate: number of copies (default 1)")}},
	                   {"op", "ids"}),
	              {false, true, false},
	              Handlers::edit_arrangement,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"set_tempo",
	              "Set the tempo of the song or a section",
	              "Tempo in bpm (30..300) from 'at' (default: song start) to 'until' (default: song end). Tempo changes "
	              "inside the range are removed; with 'until' the tempo that was there before resumes. Bars keep their "
	              "positions (notes and parts move in time with the tempo, audio events keep their bar). With ramp: true "
	              "the tempo changes gradually from the tempo change before 'at' to bpm at 'at' (an accelerando or "
	              "ritardando; linear over the beats, as Cubase plays it). One undo step. The result shows the tempo list.",
	              obj ({{"bpm", number ("Tempo in beats per minute")}, {"at", kPos}, {"until", kPos},
	                    {"ramp", boolean ("Reach bpm gradually from the tempo change before 'at' (default false: a jump)")}},
	                   {"bpm"}),
	              {false, true, false},
	              Handlers::set_tempo,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_set_tempo ()});

	t.push_back ({"set_time_signature",
	              "Set or remove a time signature change",
	              "Time signature from the bar 'at' (default 1) on, until the next change: numerator and denominator "
	              "(e.g. 3 and 4 for 3/4). remove: true deletes the change at that bar. Bars after it are renumbered; "
	              "events keep their time. One undo step. The result shows the time signature list.",
	              obj ({{"at", kPos},
	                    {"numerator", integer ("Beats per bar, 1..32")},
	                    {"denominator", integer ("Note value of a beat: 1, 2, 4, 8, 16 or 32")},
	                    {"remove", boolean ("Remove the time signature change at 'at'")}}),
	              {false, true, false},
	              Handlers::set_time_signature,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"update_events",
	              "Rename, trim, mute, volume, fades, pitch and time stretch of parts and audio events",
	              "Change parts and audio events (ids from project_overview, which also shows these values): name; start and "
	              "end trim them (audio events: start and end, the audio stays where it is in the project, so a later "
	              "start cuts the beginning off and an earlier one brings back audio cut before; MIDI parts: end); muted "
	              "(parts and audio events); volume_db (-inf..+6 dB, null = silent), fade_in and fade_out (audio "
	              "events; length in beats, or seconds as \"1.5s\", 0 removes the fade); transpose (semitones, -48..48) and "
	              "fine_tune (cents, -100..100) of audio events, as in the info line: real-time pitch shift, the length "
	              "stays (an omitted one of the two keeps its value); stretch (audio events: realtime time stretch "
	              "factor relative to the original audio, 0.1..10, 1 = original speed, 2 = twice as long, pitch unchanged; "
	              "the event's length, clip offset and fades scale with it, as with Cubase's 'Sizing applies time "
	              "stretch'). All changes are one undo step.",
	              obj ({{"changes",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"id", str ("Part / audio event id")},
	                             {"start", kPos},
	                             {"end", kPos},
	                             {"muted", boolean ("Mute or unmute")},
	                             {"volume_db", {{"type", {"number", "null"}}, {"description", "Event volume in dB (0 = unchanged level)"}}},
	                             {"fade_in", {{"type", {"number", "string"}}, {"description", "Fade-in length: beats, or \"1.5s\""}}},
	                             {"fade_out", {{"type", {"number", "string"}}, {"description", "Fade-out length: beats, or \"1.5s\""}}},
	                             {"transpose", integer ("Audio event pitch in semitones (-48..48, 0 = original)")},
	                             {"name", str ("New name of the part / audio event")},
	                             {"fine_tune", integer ("Audio event fine tuning in cents (-100..100)")},
	                             {"stretch", {{"type", "number"}, {"description", "Audio event time stretch factor (0.1..10, 1 = original speed)"}}}},
	                            {"id"})}}}},
	                   {"changes"}),
	              {false, true, false},
	              Handlers::update_events,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"import_audio",
	              "Import audio files",
	              "Create a new audio track with audio files (WAV/AIFF) placed at project positions. The result's recovery "
	              "says how to take it back.",
	              obj ({{"track_name", str ("Name of the new audio track")},
	                    {"files",
	                     {{"type", "array"},
	                      {"items",
	                       obj ({{"path", str ("Absolute path of a WAV or AIFF file")},
	                             {"pos", kPos},
	                             {"name", str ("Event name asked for; Cubase may name the event after its file (the result's track.events says the names it has)")}},
	                            {"path"})}}}},
	                   {"files"}),
	              {false, false, false},
	              Handlers::import_audio,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_import_audio ()});

	t.push_back ({"import_midi",
	              "Import a MIDI file",
	              "Read a Standard MIDI File (.mid, format 0 or 1) and write its notes, controllers, pitch bend, aftertouch and "
	              "program changes into the project, with the file's start at 'pos'. Each track of the file becomes a new track "
	              "with its name (a format 0 file: one per channel), or everything goes into one new part on the existing "
	              "'track'. The music is placed by beats, so it follows the project's tempo; tempo: true also writes the file's "
	              "tempo and time signatures into the project from 'pos' on (its last values stay in effect up to the project's "
	              "next change). New instrument tracks have no sound yet: load_preset gives them one. Lyric events (FF 05) at note starts become English syllables with hyphen joins. Unmatched, ambiguous or unsupported events are counted in lyrics_left_out. SysEx and markers "
	              "are left out. dry_run: what the file holds (tracks, channels, ranges, tempo), nothing is changed. A few undo "
	              "steps, whatever the size of the file; the result's recovery says how many.",
	              obj ({{"path", str ("Absolute path of the .mid file")},
	                    {"pos", kPos},
	                    {"file_tracks", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "Only these tracks of the file, numbered as dry_run lists them (default: all)"}}},
	                    {"track", kTrack},
	                    {"type", oneOf ({"instrument", "midi"}, "Kind of the new tracks (default instrument); not together with 'track'")},
	                    {"controllers", boolean ("false: only the notes (default true)")},
	                    {"lyrics", boolean ("Import lyric meta events (default true)")},
	                    {"tempo", boolean ("Also write the file's tempo and time signatures (default false)")},
	                    {"dry_run", boolean ("Only read the file and say what is in it")}},
	                   {"path"}),
	              {false, false, false},
	              Handlers::import_midi,
	              false,
	              false,
	              {M::Default, F::None}});

	t.push_back ({"export_midi",
	              "Export a MIDI file",
	              "Write notes, UTF-8 lyric meta events, controllers, pitch bend, aftertouch and program changes of MIDI and instrument tracks into a "
	              "Standard MIDI File (.mid, format 1): one track each with its name, plus the project's tempo and time "
	              "signatures. For another program, a notation editor or a musician. Muted parts and notes are left out; track "
	              "mutes, sounds and the mixer do not matter. from / to: only this passage, which then starts the file. Never "
	              "replaces a file. dry_run: what would be written. The project is not changed.",
	              obj ({{"path", str ("File name (it goes into the project folder) or absolute path; .mid is added when missing")},
	                    {"tracks", {{"type", "array"}, {"items", {{"type", {"string", "integer"}}}}, {"description", "Only these tracks: ids, names or indexes (default: all with MIDI parts)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"controllers", boolean ("false: only the notes (default true)")},
	                    {"dry_run", boolean ("Only say what would be written where")}},
	                   {"path"}),
	              {false, false, false},
	              Handlers::export_midi,
	              false,
	              false,
	              {M::Never, F::Midi}});

	t.push_back ({"save_project",
	              "Save the project or a copy",
	              "Save the open project as File > Save does, or write a copy of it. Only when the user asks for it or agreed to "
	              "it: a save replaces the earlier state in the project's file, and undo does not bring that back. copy: true "
	              "writes the project as it is now into a new file next to it (\"Song copy.cpr\", or the name in 'path') and leaves "
	              "the project's own file and its unsaved changes alone: a way back before bigger changes. A project that was "
	              "never saved needs 'path': a file name (it goes into the project folder) or an absolute path; it is open under "
	              "that name then. Never replaces any other file. dry_run: where the project is saved, whether it has unsaved "
	              "changes, and what the call would do.",
	              obj ({{"path", str ("File name or absolute path of the .cpr file, for the first save or a copy")},
	                    {"copy", boolean ("Write a copy next to the project instead of saving it")},
	                    {"dry_run", boolean ("Only say what would be saved where")}}),
	              {false, true, false},
	              Handlers::save_project,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::Save},
	              Handlers::recover_save_project ()});

	t.push_back ({"undo",
	              "Undo or redo",
	              "Undo the last edit steps in Cubase (or redo them with redo: true), e.g. to go back after listening.",
	              obj ({{"steps", integer ("Number of steps, 1..50, default 1")}, {"redo", boolean ("Redo instead of undo")}}),
	              {false, true, false},
	              Handlers::undo,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_undo ()});

	// --- listening -----------------------------------------------------
	t.push_back ({"export_mix",
	              "Render audio to listen",
	              "Render the project mix of [from, to) (default: between the locators) to an audio file and return its path, "
	              "so the result can be listened to. Reports project, host and file rates and converts to the known project rate if the host differs. The file is kept in the local render cache (the newest 50 "
	              "renders), not in the project folder. With 'tracks' only those tracks are rendered (a stem). With "
	              "'exclude_tracks' only those tracks are muted during the render (faster than soloing all other tracks and avoids "
	              "solo-restore overhead on large templates). With "
	              "arranger_chain (a chain name, or \"\" for the active one) it renders the chain as it plays: its sections "
	              "in order with their repeats (from and to are left out; a timeline says which section is where).",
	              obj ({{"from", kPos}, {"to", kPos}, {"tracks", kTracks}, {"exclude_tracks", kTracks}, {"format", oneOf ({"wav", "aiff"}, "default wav")},
	                    {"arranger_chain", str ("Render this arranger chain as it plays (\"\": the active chain)")}}),
	              {false, false, false},
	              Handlers::export_mix,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"analyze_audio",
	              "Measure how it sounds",
	              "Measure a rendered section so changes can be judged by numbers: loudness (integrated LUFS, short-term and "
	              "momentary maximum, loudness range), peak and true peak, RMS, crest factor, clipping, stereo correlation, "
	              "width and RMS per channel, level per frequency band (sub, bass, low_mid, mid, high_mid, presence, brilliance) and a loudness "
	              "timeline per bar, plus plain-language notes (silence, clipping, phase problems). Without 'file' it first "
	              "renders [from, to) of the mix (default: between the locators), like export_mix; with 'tracks' only those tracks. With 'compare_to' (an "
	              "earlier render of the same range) it adds the changes: loudness, peaks, bands, stereo, per-bar change_lu, "
	              "and difference_db, the level of what changed relative to the earlier render (identical: true if nothing "
	              "did). Typical loop: analyze_audio -> edit -> analyze_audio with compare_to = the previous file. With 'baseline' (from "
	              "measure_render_variation) each metric is judged against the normal variation of unchanged renders.",
	              obj ({{"file", str ("Audio file to measure (WAV or AIFF). Default: render the mix of [from, to) now")},
	                    {"revision", str ("With file: require this exact revision from export_mix or analyze_audio. Measures that recording, independent of later project edits.")},
	                    {"windows", {{"type", "array"}, {"minItems", 1}, {"maxItems", 32},
	                                 {"description", "Measure up to 32 intervals on one shared recording, in seconds from its start. Each has independent loudness gating. Total window length at most twice the recording."},
	                                 {"items", obj ({{"from_s", number ("Start inclusive")}, {"to_s", number ("End exclusive")}}, {"from_s", "to_s"})}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks},
	                    {"compare_to", str ("Earlier render (file path) to compare with, e.g. the 'file' of a previous analyze_audio")},
	                    {"baseline", str ("A measure_render_variation baseline of the same range and tracks: classifies each metric as within the normal "
	                                      "render variation, larger, or insufficient evidence")},
	                    {"timeline", oneOf ({"bars", "even", "none"}, "Loudness timeline per bar (default when the project range is known), in even pieces, or none")}}),
	              {false, false, false},
	              Handlers::analyze_audio,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"preview_audio",
	              "Show or play part of a render",
	              "An existing render (the 'file' of export_mix, analyze_audio, compare_tracks; nothing is rendered) as a short "
	              "audio excerpt (WAV, at most 30 s), a waveform or a spectrogram (PNG, at most 600 s) for clients that can "
	              "show images or play audio. The range is offset_s / length_s in seconds of the render, or from_bar / to_bar "
	              "when the render's bar lines are known. media: true attaches it as an MCP image or audio content block, which "
	              "then enters the chat context, and saves an audio excerpt as media.file, for clients that hear only files they open; without it only the text answer comes back: scope (mix or tracks), range, bar "
	              "lines, sample rate, loudness, peaks, loudest band and onsets of the excerpt, which every client can read. "
	              "revision pins the exact render (a replaced file is refused). Only renders of the open project.",
	              obj ({{"file", str ("A render from export_mix, analyze_audio or compare_tracks (in the local render cache)")},
	                    {"revision", str ("The render's revision (from export_mix): refuse if the file was replaced since")},
	                    {"kind", oneOf ({"audio", "waveform", "spectrogram"}, "default waveform")},
	                    {"offset_s", number ("Start in seconds from the start of the render (default 0)")},
	                    {"length_s", number ("Length in seconds (default: 10 s of audio, the whole render up to 600 s for images)")},
	                    {"from_bar", integer ("First bar (instead of offset_s), when the render's bars are known")},
	                    {"to_bar", integer ("Bar the excerpt ends at (exclusive)")},
	                    {"reference", str ("Instead of file: a reference recording the musician selected for the open project in the "
	                                       "MCP for Cubase editor (References), as its reference_id; offset_s / length_s in its own seconds, never bars")},
	                    {"audition", str ("Instead of file: an audition from audition_takes; with take, plays that take as the musician hears it "
	                                      "(the render pinned at prepare, at its matched level). While blind nothing names its source")},
	                    {"take", {{"description", "With audition: the take heard, a number (1 ...) or letter (A ...)"}}},
	                    {"segment", integer ("Arranger chain render: the timeline number of one piece (e.g. the second A of A-B-A); offset_s "
	                                         "and from_bar / to_bar then count inside it")},
	                    {"media", boolean ("Attach the media as an MCP content block (opt-in: it enters the chat context). Default false: text only")},
	                    {"result_mode", oneOf ({"mixed", "content_only"},
	                                           "How a media answer is sent. mixed (default): text, the media block and structuredContent. "
	                                           "content_only: compact text and the media block, no structuredContent, for a client that "
	                                           "keeps only one of the two and would drop the media. Needs media: true")},
	                    {"mono", boolean ("Audio: fold the channels to mono (half the size)")},
	                    {"width", integer ("Image width in pixels, 64 to 2000 (default 1000)")},
	                    {"height", integer ("Image height in pixels, 32 to 800 (default 240 waveform, 256 spectrogram)")}},
	                   {}),
	              {true, false, true},
	              Handlers::preview_audio,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"measure_render_variation",
	              "Measure normal render variation",
	              "How much unchanged renders of one passage differ, before a small difference is taken for an edit's effect. "
	              "Renders [from, to) (default between the locators; 'tracks' for stems) 'renders' times (the budget, 2 to 8, "
	              "nothing extra by default; progress per pass, cancellable) and reports, per metric (loudness, true peak, RMS, "
	              "crest, loudness range, stereo, every band, centroid), the raw values of each pass, min, max and spread, the "
	              "metrics that could not be measured, and whether the passes were sample-identical (a failing null test is "
	              "normal for sounds with random modulation). Or 'files': 2 to 16 existing renders of the same passage, nothing "
	              "rendered. Returns a baseline for analyze_audio, watch_sound and tune_to_target, kept across restarts (the "
	              "newest 20) with its project, range, tracks, plug-in routing and project state. A hand edit during the passes "
	              "invalidates it; later another project, range, tracks or plug-in routing make it inapplicable, and every "
	              "result that ignores a stored baseline says why. list: true shows the stored baselines and whether each "
	              "applies now. Changes nothing.",
	              obj ({{"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks},
	                    {"vocal", boolean ("Compare musical consistency of isolated monophonic takes. Automatic for a single Omnivocal track")},
	                    {"renders", integer ("Number of renders, 2 to 8 (3 or more give a usable spread). Required unless 'files'")},
	                    {"files", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "2 to 16 existing renders of the same unchanged passage"}}},
	                    {"list", boolean ("List the stored baselines (newest first) and whether each applies to the open project; renders nothing")}}),
	              {false, false, false},
	              Handlers::measure_render_variation,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"watch_sound",
	              "Compare a sound before and after a tweak",
	              "Keep a track's sound available while the user tweaks a plug-in by hand, then compare it with the result on the "
	              "same range. pin: renders the track over [from, to) (default between the locators) as 'before' and, with "
	              "'slot', reads the parameters of that insert plug-in ('params': name filters); says what the host can observe. "
	              "check: reads the parameters twice (no render): what changed in the plug-in's units and whether it has settled "
	              "(changes while Cubase plays may be automation and are not attributed to the user). capture: renders the same "
	              "range again and compares at matched loudness (bands, dynamics, stereo, null test; with a baseline, against "
	              "normal render variation); opaque plug-in state is compared by its sound. stop: ends the watch. Never reverts "
	              "anything; another open project stops the pin.",
	              obj ({{"action", oneOf ({"pin", "check", "capture", "stop", "list"}, "")},
	                    {"pin", str ("check, capture, stop: the pin id")},
	                    {"track", kTrack},
	                    {"slot", {{"type", {"integer", "string"}}, {"description", "pin: insert slot 1-16 of the plug-in, or \"instrument\" for the instrument of an instrument track, whose parameters to watch (optional: without it only the audio is compared)"}}},
	                    {"params", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "pin: parameter name filters (substrings); default all"}}},
	                    {"baseline", str ("pin: a measure_render_variation baseline of this track and range, to qualify small differences")},
	                    {"from", kPos},
	                    {"to", kPos}},
	                   {"action"}),
	              {false, false, false},
	              Handlers::watch_sound,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"audition_takes",
	              "Audition takes blind",
	              "Compare 2 to 8 existing renders of one passage (the original and alternatives) by ear. prepare: binds each take "
	              "to its exact render (file and revision), measures it, matches levels (every take turned down to the quietest, "
	              "never up, so nothing clips that did not), lists what limits the comparison (lengths, rates, silent takes) "
	              "and, blind (default), shuffles the takes once and hides names and metrics behind numbers (letters A, B, C "
	              "... in the editor). The musician plays and picks in the editor's Blind comparison window (synchronized, "
	              "level-matched, looped); status then shows the choice, its ranking and notes, and what it was. vote: a "
	              "preference (and feedback) against the exact take heard; refused once that take's file was re-rendered; "
	              "it does not reveal. round_of prepares another round of an audition (the same takes, every one in another place); "
	              "controls adds an identical copy or a level-only copy of a take, hidden among the takes. reveal: what each take "
	              "was, with its votes, the control checks and, for rounds, whether each voter preferred the same take in every "
	              "round; a blind audition is revealed only after the musician's pick in the editor (in any round of it). "
	              "status: the same "
	              "without revealing. list: the kept auditions. Kept across restarts. Plays nothing and changes nothing in "
	              "the project.",
	              obj ({{"action", oneOf ({"prepare", "vote", "reveal", "status", "list"}, "")},
	                    {"takes", {{"type", "array"},
	                               {"items", {{"type", {"object", "string"}},
	                                          {"description", "a render path, or {file, revision, label, candidate, proposal_revision}: label names it (default: the candidate, else the file name; e.g. "
	                                                          "\"original\"), candidate is a create_variations candidate id and proposal_revision the "
	                                                          "revision that proposal gave (to keep the chosen take with create_variations apply)"}}},
	                               {"description", "prepare: 2 to 8 renders of the same passage"}}},
	                    {"blind", boolean ("prepare: hide names and metrics until reveal (default true)")},
	                    {"level_match", boolean ("prepare: match loudness by playback gain (default true)")},
	                    {"anonymous", boolean ("prepare, blind: the answer names takes only by number and letter (no file, revision, "
	                                           "gain or metrics); preview_audio with audition and take plays one as the musician hears it")},
	                    {"round_of", str ("prepare: an earlier audition's id: the same takes and controls again, blind, in an order where no take "
	                                      "is where it was (another round, to see whether a preference follows the place)")},
	                    {"controls", {{"type", "array"},
	                                  {"items", obj ({{"kind", oneOf ({"copy", "gain"}, "copy: the identical audio; gain: the same audio quieter")},
	                                                  {"of", integer ("the take's number in takes (1 = first)")},
	                                                  {"gain_db", number ("gain: -12 to -0.1")}},
	                                                 {"kind", "of"})},
	                                  {"description", "prepare, blind: controls added as further takes, hidden until the reveal; takes and controls "
	                                                  "together at most 8"}}},
	                    {"audition", str ("vote, reveal, status: the audition id")},
	                    {"take", integer ("vote: the number of the take heard")},
	                    {"feedback", str ("vote: optional words about the choice")}},
	                   {"action"}),
	              {false, false, false},
	              Handlers::audition_takes,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"compare_reference",
	              "Compare with a reference track",
	              "Compare a section of the mix (render of [from, to), default between the locators, or 'file') with an "
	              "excerpt of a reference recording (reference: WAV or AIFF; reference_from / reference_to in seconds of "
	              "that file, e.g. its chorus). raw: loudness and true-peak difference and the gain that would match them. "
	              "level_matched: the tonal balance per band with the level difference taken out (matched_by_db, the median "
	              "band difference: a pure gain difference shows no tonal change, an EQ on one band shows only there), dynamics (crest factor, peak to loudness, loudness range) and stereo "
	              "(correlation, side to mid). limits says what the numbers cannot tell (no time alignment, short or "
	              "silent excerpts, different sample rates, mono). Positive = the mix has more. Reads the files only; "
	              "the project and the reference stay as they are.",
	              obj ({{"reference", str ("Reference audio file (WAV or AIFF)")},
	                    {"reference_from", {{"type", {"number", "string"}}, {"description", "Start in the reference file: seconds, \"75s\" or \"1:15\" (default 0)"}}},
	                    {"reference_to", {{"type", {"number", "string"}}, {"description", "End in the reference file (default: its end)"}}},
	                    {"file", str ("Mix file to compare instead of rendering [from, to)")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks}},
	                   {"reference"}),
	              {false, false, true},
	              Handlers::compare_reference,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"compare_structure",
	              "Compare the song form with a reference",
	              "Map the form of a reference recording and of the project, align their sections and compare what happens "
	              "at each transition, e.g. why the reference chorus feels bigger. Project sections are its cycle markers (the "
	              "render covers them, or [from, to)); or give 'file' with 'sections'. Reference sections are given "
	              "(reference_sections, seconds in the file) or inferred: boundaries where the band balance, the attacks per "
	              "second or the width change (never from loudness alone: a gain or fade is listed under level_changes), each "
	              "with a confidence and 'ambiguous' for a spread-out change; tempo given (reference_bpm, reference_first_bar "
	              "for a pickup) or inferred with a confidence, a section with a tempo of its own listed under tempo.changes; "
	              "roles (intro, verse, chorus...) and keys (of the file and of each section, from the audio's pitch content; "
	              "unknown for drums or noise) inferred and marked as such; aligned sections give their key relation (same, "
	              "relative, +N semitones). "
	              "Measured values (loudness, true peak, low end, top end, attacks per second, side to mid) are kept apart from "
	              "inferred ones. transitions: per boundary in the reference and its counterpart in the project, the changes "
	              "in level, low end, top end, rhythm and width, with times and bars, the likely instruments (or unknown) and "
	              "the differences. proposal (read-only): sections to shorten, lengthen, omit or repeat, the low-end entry, "
	              "tempo; in the project with the ranges, the parts at risk and the calls that would do it, none made. Both "
	              "files are only read.",
	              obj ({{"reference", str ("Reference audio file (WAV or AIFF); only read")},
	                    {"reference_sections", {{"type", "array"}, {"items", obj ({{"name", str ("e.g. Verse, Chorus")}, {"from", {{"type", {"number", "string"}}}}, {"to", {{"type", {"number", "string"}}}}}, {"from", "to"})},
	                                            {"description", "Sections you marked in the reference (seconds, \"75s\" or \"1:15\"): used instead of inferred boundaries"}}},
	                    {"reference_bpm", number ("Tempo of the reference, if known (else inferred)")},
	                    {"reference_beats_per_bar", number ("Beats per bar of the reference (default 4)")},
	                    {"reference_first_bar", {{"type", {"number", "string"}}, {"description", "Where bar 1 starts in the reference (seconds), e.g. after a pickup"}}},
	                    {"file", str ("A mix file to compare instead of rendering the project")},
	                    {"sections", {{"type", "array"}, {"items", obj ({{"name", str ("Section name")}, {"from", {{"type", {"number", "string"}}}}, {"to", {{"type", {"number", "string"}}}}}, {"from", "to"})},
	                                  {"description", "With 'file': its sections in seconds (else inferred)"}}},
	                    {"bpm", number ("With 'file': its tempo, if known")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tracks", kTracks}},
	                   {"reference"}),
	              {false, false, true},
	              Handlers::compare_structure,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"export_delivery",
	              "Export a delivery set of named versions",
	              "Render named versions of the same range (e.g. full mix, instrumental, backing track) with the same start, "
	              "end and tail, write them outside the render cache and check each written file. Each version is the whole "
	              "mix, 'tracks' (only these: solo) or 'without' (every audio and instrument track but these), optionally "
	              "with gain_db applied to the written file. Without confirm: a preview that changes and writes nothing: the "
	              "range, tail, the tracks each version plays by id, output names, and errors (ambiguous or unknown tracks, "
	              "existing files, duplicate names) or warnings (muted tracks, solo already on, MIDI tracks). With confirm: "
	              "one print per active Omnivocal track reused across versions with direct routing and a linear master, otherwise per-version renders (solo buttons restored after each, mutes, routing and locators untouched); per "
	              "version the expected and actual length, sample rate, channels, integrated loudness, true peak, silence "
	              "and clipping, verified or the problems; failures do not stop the set; a cancel keeps the files written "
	              "and a manifest (delivery.json) lists them. Each preview_audio object supplies the temporary cache file and revision for listening. encode: AAC, MP3 or Opus previews made by a local encoder in its own "
	              "process into previews/, decoded again and compared with the WAV (codec delay, padding, peak, true peak, "
	              "clipping, loudness change); a codec this Mac cannot encode is reported. alignment and session (whether "
	              "the project's content, mutes and solos are as before) end the result.",
	              obj ({{"versions", {{"type", "array"}, {"minItems", 1}, {"maxItems", 8},
	                                  {"items", obj ({{"name", str ("Version name, e.g. \"Instrumental\"; it becomes the file name")},
	                                                  {"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Only these tracks (soloed)"}}},
	                                                  {"without", {{"type", "array"}, {"items", kTrack}, {"description", "Every audio and instrument track except these"}}},
	                                                  {"gain_db", number ("Gain applied to the written file (-24..+12 dB); the file becomes 32-bit float")}},
	                                                 {"name"})},
	                                  {"description", "1 to 8 versions; none of tracks/without = the whole mix"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"tail_s", number ("Seconds rendered after 'to' for reverb and delay tails (0..60, default 0), the same for every version")},
	                    {"folder", str ("Output folder (absolute; default ~/Music/Cubase MCP Deliveries/<project>)")},
	                    {"overwrite", boolean ("Replace existing files of the same name (default false: refused)")},
	                    {"encode", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"aac", "mp3", "opus"}}}}, {"description", "Codec previews to make and check"}}},
	                    {"confirm", boolean ("Render and write (default false: preview only)")}},
	                   {"versions"}),
	              {false, false, false},
	              Handlers::export_delivery,
	              false,
	              false,
	              {M::Never, F::Delivery}});

	t.push_back ({"map_project_time",
	              "Convert many times to bars and beats",
	              "Convert up to 2000 times (onsets, releases, beat or bar lines from a recording or a clip) against one "
	              "snapshot of the project's tempo and time signatures, with ramps, a disabled tempo track (fixed tempo) "
	              "and meter changes as Cubase plays them. unit: seconds (default), samples (with sample_rate), beats "
	              "(quarter notes from the project start) or position. origin: where time 0 of seconds or samples lies "
	              "in the project (e.g. the start of a render). An item is a time or a note {start, end}; start and end "
	              "are converted separately, so the length in beats is right across tempo changes. Each result has "
	              "seconds, beats and pos (bar.beat.sixteenth.tick), plus beats_after with relative_to (ready for "
	              "write_notes: start = relative_to, notes[].start = beats_after, length = length_beats). Results keep "
	              "the input order; a bad item gets its own error. Arranger chain times are refused: map the segment's "
	              "project range. Read-only: no render, edit or undo step.",
	              obj ({{"items", {{"type", "array"}, {"minItems", 1}, {"maxItems", 2000},
	                               {"items", json::object ({{"description", "A time (number, or a position string with unit position), or {start, end}"}})},
	                               {"description", "Times or note pairs, in 'unit'"}}},
	                    {"unit", {{"type", "string"}, {"enum", {"seconds", "samples", "beats", "position"}}, {"description", "Unit of the items (default seconds)"}}},
	                    {"origin", {{"type", {"number", "string"}}, {"description", "Project position of time 0 for seconds or samples (default the project start)"}}},
	                    {"sample_rate", number ("For unit samples: the clip's sample rate")},
	                    {"relative_to", {{"type", {"number", "string"}}, {"description", "A position; each result adds beats_after it"}}}},
	                   {"items"}),
	              {true, false, true},
	              Handlers::map_project_time,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"render_contexts",
	              "Render listening views of one passage",
	              "Render up to six views of the same passage to hear them side by side: the whole mix, 'tracks' (only "
	              "these, soloed) and 'without' (mix-minus: every other audio and instrument track soloed). One project, "
	              "one range with the same pre-roll and tail for every view, checked before the first render (unknown or "
	              "ambiguous tracks, MIDI or folder tracks, empty passage, more than 60 s): nothing renders when one view "
	              "is wrong. One render per view through Cubase's engine, never waveform subtraction. Per view: its file "
	              "in the render cache and revision (for preview_audio), the tracks it plays by id, the route (solo or "
	              "solo of the complement), warnings (a muted source, solo already on). If the project, an edit, a mute "
	              "or a solo changes between views, the remaining views are not rendered and say why; a cancel keeps the "
	              "views already rendered. clip.passage_at_s is where 'from' starts in each file; aligned says whether "
	              "every file has the same length; session whether content, mutes, solos and locators are as before.",
	              obj ({{"views", {{"type", "array"}, {"minItems", 1}, {"maxItems", 6},
	                               {"items", obj ({{"name", str ("View name, e.g. \"Vocal alone\"")},
	                                               {"tracks", {{"type", "array"}, {"items", kTrack}, {"description", "Only these tracks (soloed)"}}},
	                                               {"without", {{"type", "array"}, {"items", kTrack}, {"description", "Every audio and instrument track except these (mix-minus)"}}}},
	                                              {"name"})},
	                               {"description", "1 to 6 views; none of tracks/without = the whole mix"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"pre_roll_s", number ("Seconds rendered before 'from' (0..8, default 0), the same for every view")},
	                    {"tail_s", number ("Seconds rendered after 'to' (0..10, default 0), the same for every view")}},
	                   {"views", "from", "to"}),
	              {false, false, true},
	              Handlers::render_contexts,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"check_delivery",
	              "Check delivery files and codec previews",
	              "Measure audio files meant for delivery without rendering: per file the sample rate, channels, length "
	              "(against expected_seconds), integrated loudness, true peak, silence and clipping, verified or the problems, "
	              "and whether they line up (same rate, channels and length). encode: AAC, MP3 or Opus previews made by "
	              "a local encoder in its own process, decoded again and compared with the source (codec delay, padding, coding "
	              "error, peak, true peak, samples over full scale, loudness change); a codec this Mac cannot encode is "
	              "reported as unavailable. The files are only read.",
	              obj ({{"files", {{"type", "array"}, {"minItems", 1}, {"maxItems", 16},
	                               {"items", {{"type", {"string", "object"}}, {"description", "A path, or {name, file}"}}},
	                               {"description", "WAV or AIFF files. For exact float32 WAV reconstruction give one object role mix and at least two role stem in summation order"}}},
	                    {"expected_seconds", number ("Expected length of every file")},
	                    {"encode", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"aac", "mp3", "opus"}}}}, {"description", "Codec previews to make and check"}}},
	                    {"preview_folder", str ("Where previews go (default local previews folder)")}},
	                   {"files"}),
	              {false, false, true},
	              Handlers::check_delivery,
	              false,
	              false,
	              {M::Never, F::Preview}});

	t.push_back ({"compare_tracks",
	              "Compare tracks by frequency",
	              "Render each of the given tracks on its own over [from, to) (default: between the locators) and compare "
	              "them: loudness and level per frequency band of each track, which track leads each band (bands more than 40 dB "
	              "below the loudest band are left out), and conflicts, "
	              "the bands where two or more tracks are both strong and close in level, so one may mask the other (a "
	              "starting point for EQ cuts, panning or arrangement changes). Each conflict says when the tracks sound in that "
	              "band at the same time (overlap seconds and fraction, the strongest ranges as positions to loop); tracks that "
	              "only take turns are listed under alternating instead. Each track sounds as in the mix (with its "
	              "effects, groups and sends); the solo buttons are restored after. One render per track.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 2}, {"maxItems", 12},
	                                {"description", "2 to 12 tracks (names, ids or indexes)"}}},
	                    {"from", kPos},
	                    {"to", kPos}},
	                   {"tracks"}),
	              {false, false, true},
	              Handlers::compare_tracks,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"review_mix",
	              "Find places in the mix worth listening to",
	              "Turn measurements into a short, ranked list of findings (at most 3 of a kind), each with a range to loop. "
	              "From the mix per bar (one render): clipping, stereo cancellation risk (with the level a mono fold "
	              "loses), level spikes and jumps between bars, a build-up of low end, 2-6 kHz (harshness) or 6-20 kHz "
	              "(sibilance), a low end that drops out, the image collapsing towards mono, and peak-to-RMS squashed; "
	              "all but clipping and cancellation compare a bar with the median of the reviewed range, not with a "
	              "norm. With 'tracks' (2 to 12, one render each, like compare_tracks): competition in a band where two "
	              "tracks sound at the same time, and the track behind a finding of the mix. Each finding keeps what was "
	              "measured (with units), how sure it is and why it may be wrong ('possible masking', not proof) apart "
	              "from the suggestion and says what to listen for; listen.call sets the locators around it "
	              "(pre_roll_bars, tail_bars: default 1). Where one track can be changed, 'experiment' is a "
	              "try_mix_experiment call limited to the passage (a dip; for competition the track turned down is the one "
	              "that is not 'focus', else the louder one), with a preview of the track, parameters and time scope; "
	              "'alternatives' may change the whole track (an EQ cut) and say so. 'checked' and 'not_checked' say what "
	              "was looked at. Changes nothing; ignoring a finding changes nothing.",
	              obj ({{"tracks", {{"type", "array"}, {"items", kTrack}, {"minItems", 2}, {"maxItems", 12}, {"description", "Tracks to compare with each other (optional)"}}},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"focus", kTrack},
	                    {"max_findings", integer ("1 to 20, default 6")},
	                    {"pre_roll_bars", integer ("Bars before a finding in its loop (default 1)")},
	                    {"tail_bars", integer ("Bars after it (default 1)")}}),
	              {false, false, true},
	              Handlers::review_mix,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"try_mix_experiment",
	              "Try a change on a passage, measured and reversible",
	              "An A/B experiment from a review_mix finding, measured on the mix of [from, to) before and after "
	              "(loudness change, difference_db, peak, crest, stereo correlation and, with 'band', that band's level). "
	              "kind dip (default): lower one track by 'amount' dB (default -2, -0.5 to -12) only in the passage with "
	              "volume automation (one undo step; the lane is kept outside the range). kind eq_cut: a cut of 'amount' "
	              "(default -3) at freq_hz (or the centre of 'band') on a channel EQ band, Parametric II, Q 1.4: a band "
	              "that is off; when all are on, the one doing least (smallest gain, bands 2 and 3 first, never a pass, cut or notch filter), or eq_band. A band in use is taken "
	              "over for the experiment: the preview says so and shows its setting, which revert_changes puts back "
	              "exactly. It changes the WHOLE track, so without confirm_whole_track: true it only "
	              "returns a preview and changes nothing. The answer has a loop to listen to and how to decide: keep it "
	              "(nothing to do) or revert_changes with the answer's change_set (the lane or EQ band goes back as it "
	              "was; a band changed by hand since is reported as a conflict and kept; inside begin_changes that is the "
	              "whole named set). A cancelled or failed after-render takes the change back. The numbers say what "
	              "changed, not whether it is better.",
	              obj ({{"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"kind", oneOf ({"dip", "eq_cut"}, "dip: level in the passage only (default); eq_cut: channel EQ, whole track")},
	                    {"amount", number ("Change in dB, -0.5 to -12 (default -2 for dip, -3 for eq_cut)")},
	                    {"band", oneOf ({"sub", "bass", "low_mid", "mid", "high_mid", "presence", "brilliance"}, "Band to report before and after (eq_cut: where to cut without freq_hz)")},
	                    {"freq_hz", number ("eq_cut: centre of the cut, 20 to 20000 Hz")},
	                    {"eq_band", integer ("eq_cut: the channel EQ band to use, 1-4 (default: a free band, else the one doing least)")},
	                    {"confirm_whole_track", boolean ("eq_cut: apply it although it changes the whole track (else a preview only)")}},
	                   {"track", "from", "to"}),
	              {false, false, false},
	              Handlers::try_mix_experiment,
	              false,
	              false,
	              {M::MixExperiment, F::None},
	              Handlers::recover_try_mix_experiment ()});

	t.push_back ({"tune_to_target",
	              "Tune a level to a measured target",
	              "Reach a measured outcome with one gain-like control, within a render budget: e.g. the bass 2 LU down in "
	              "the chorus, within 0.5 LU. control: the track's fader (default), a send level (kind send, slot) or an "
	              "insert plug-in parameter (kind plugin, slot, param / index / param_id; normalized). metric: loudness "
	              "(integrated LUFS) or a spectrum band (bass, low_mid ...); measure: the track on its own (default) or "
	              "the full mix; change (relative to the measured baseline) or target (absolute); tolerance (default 0.5); "
	              "range (default: ±12 dB around the current value, at most +6; 0..1 for a parameter). Checked before "
	              "anything changes: the parameter exists once and is writable, the fader is not driven by automation. "
	              "Then: a baseline render, bounded steps (each written, read back and measured with a new render), stop "
	              "on convergence, silence, budget, an unreachable target (range limit, saturation such as a limiter), "
	              "a response that is not monotone, cancellation, a hand move of the control or another project. Every "
	              "render counts against max_renders (default 6): the baseline, a repeat of it for the render spread and "
	              "compare_mix (the full mix before and after). render_spread: a stored measure_render_variation baseline "
	              "of the same passage and project state is reused for free (stored, the default: never an extra render; "
	              "without a matching baseline the spread stays unknown and the answer says so); auto renders the baseline "
	              "twice when no stored one matches and the budget still leaves 3 trials, and keeps it as a baseline. A tolerance below the spread is "
	              "reported and the result is then not called verified. The answer has the trace, the planned and used "
	              "renders, the best result, the final value read back and whether the target was verified. Not reached: the "
	              "control goes back (keep_best keeps the closest); cancelled or failed: it goes back if it still holds "
	              "what the trial wrote; a hand move is never overwritten. Not an undo step: the recovery puts the old "
	              "value back (revert_changes rejects the result).",
	              obj ({{"track", kTrack},
	                    {"dry_run", boolean ("Only the plan: the control, its range, what is measured and how many renders at most; nothing is rendered or changed")},
	                    {"control", obj ({{"kind", oneOf ({"volume", "send", "plugin"}, "default volume (the fader)")},
	                                      {"slot", integer ("send 1-8 or insert slot 1-16")},
	                                      {"param", str ("plugin: parameter name")},
	                                      {"index", integer ("plugin: parameter index")},
	                                      {"param_id", integer ("plugin: the plug-in's parameter id")}})},
	                    {"change", number ("Change of the measurement from the baseline (LU, or dB for a band), e.g. -2")},
	                    {"target", number ("Instead of change: the absolute measurement to reach (LUFS, or dB for a band)")},
	                    {"metric", str ("loudness (default) or a band: sub, bass, low_mid, mid, high_mid, presence, brilliance")},
	                    {"measure", oneOf ({"track", "mix"}, "default track: render the track on its own")},
	                    {"tolerance", number ("Default 0.5")},
	                    {"range", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "[lowest, highest] the control may take (its unit)"}}},
	                    {"max_renders", integer ("Every render counts (default 6, at most 16)")},
	                    {"render_spread", oneOf ({"auto", "stored", "measure", "off"},
	                                             "How the normal render variation is known. stored (default): a matching stored baseline, never an "
	                                             "extra render; auto: else one repeat render if the budget leaves 3 trials; measure: always one "
	                                             "repeat render; off")},
	                    {"repeat_baseline", boolean ("Older form: true = render_spread measure, false = off")},
	                    {"compare_mix", boolean ("Render the full mix before and after (two more renders)")},
	                    {"keep_best", boolean ("Keep the closest value when the target is not reached (default: put the control back)")},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name as the range")}},
	                   {"track"}),
	              {false, true, false},
	              Handlers::tune_to_target,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_tune_to_target ()});

	t.push_back ({"locators",
	              "Get or set the locators",
	              "Get the left and right locators, or set them when both 'left' and 'right' are given.",
	              obj ({{"left", kPos}, {"right", kPos}}),
	              {false, true, true},
	              Handlers::locators,
	              false,
	              false,
	              {M::Default, F::None},
	              Handlers::recover_locators ()});

	t.push_back ({"transport",
	              "Transport and play position",
	              "Start or stop playback, switch recording or cycle on or off, move the project cursor (locate: to 'at'), "
	              "or just read where the cursor is (position). Every answer includes the cursor position. The locators are "
	              "left as they were.",
	              obj ({{"action", oneOf ({"play", "stop", "record", "cycle", "locate", "position"}, "What to do")},
	                    {"state", boolean ("For record/cycle: on (default) or off")},
	                    {"at", kPos}},
	                   {"action"}),
	              {false, false, false},
	              Handlers::transport,
	              false,
	              false,
	              {M::Transport, F::None},
	              Handlers::recover_transport ()});

	// --- Cubase commands -----------------------------------------------
	t.push_back ({"run_command",
	              "Run a Cubase command",
	              "Execute any Cubase command from the Key Commands catalogue (English internal names, see list_commands), "
	              "e.g. {category: 'Edit', name: 'Split At Cursor'} or {category: 'MIDI', name: 'Quantize'}. Commands act on "
	              "the current selection and cursor like the menu item, in the Cubase window that has the focus, like a key "
	              "command (the result names it as window: after a project is opened the Pool may have it, and Select All "
	              "then selects in the Pool; while Cubase is not the active app, its front window, and Cubase stays in the "
	              "background). in: 'project' first gives the focus to the project window, for commands on "
	              "parts, tracks and the arrangement; leave it out for a command meant for an editor you opened. Commands "
	              "that open dialogs wait for the user. check_only reports whether the command is currently available "
	              "without running it.",
	              obj ({{"category", str ("Command category")}, {"name", str ("Command name")}, {"check_only", boolean ("Only check")},
	                    {"in", {{"type", "string"}, {"enum", {"focused", "project"}}, {"description", "Window the command acts in: the focused one (default) or the project window"}}}},
	                   {"category", "name"}),
	              {false, true, false},
	              Handlers::run_command,
	              false,
	              false,
	              {M::Default, F::None, ToolContract::Command},
	              Handlers::recover_run_command ()});

	t.push_back ({"list_commands",
	              "Search Cubase commands",
	              "Search the Key Commands catalogue (category + name) for run_command.",
	              obj ({{"filter", str ("Case-insensitive substring, e.g. 'split' or 'quantize'")}, {"limit", integer ("Default 100")}}),
	              {true, false, true},
	              Handlers::list_commands,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"cubase_status",
	              "Connection status",
	              "Version of the extension, whether it is connected to Cubase, which Cubase build and edition runs and the "
	              "edition's limits (insert slots and sends per channel, tracks per type; Cubase Elements has 8 insert slots), how the Cubase "
	              "internals used so far were found in it (exact, moved to another vtable slot, similar code, or missing), and "
	              "per feature whether it is verified, untested, partial or unavailable on this build (details: diagnostics).",
	              obj (json::object ()),
	              {true, false, true},
	              Handlers::cubase_status,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Diagnostic | ToolContract::Passive}});

	t.push_back ({"diagnostics",
	              "Diagnostic report",
	              "A report to attach to a bug or compatibility report: extension, Cubase and macOS versions, which features "
	              "are verified, untested, partial or unavailable on this Cubase build (with the reason and what to do), how the Cubase "
	              "internals were found, and how often each tool was called and failed. It contains no project or track "
	              "names, file paths, musical content, tool arguments or error texts. Show it to the user before they share "
	              "it. Changes nothing.",
	              obj (json::object ()),
	              {true, false, true},
	              Handlers::diagnostics,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Diagnostic | ToolContract::Passive}});

	// --- debug (reverse engineering) -----------------------------------
#ifndef _WIN32
	t.push_back ({"debug_runloop",
	              "Main run loop mode (debug)",
	              "Reverse-engineering aid, runs off the main thread: the main run loop's current mode and, with probe, "
	              "whether a timer in that mode (and in the common modes) runs within 2 s.",
	              obj ({{"probe", {{"type", "boolean"}}}}),
	              {true, false, false},
	              Handlers::debug_runloop,
	              true,
	              false,
	              {M::Never, F::None}});
	t.push_back ({"debug_windows",
	              "Cubase's windows (debug)",
	              "Reverse-engineering aid: Cubase's windows front to back (number, title, class, key, main, size); with "
	              "make_key, makes that window key first.",
	              obj ({{"make_key", {{"type", "integer"}}}}),
	              {false, false, false},
	              Handlers::debug_windows,
	              true,
	              false,
	              {M::Never, F::None}});
	t.push_back ({"debug_inspect",
	              "Inspect host objects (debug)",
	              "Reverse-engineering aid: inspect live Cubase objects. action describe(handle) | qi(handle, iids[]) | "
	              "vtable(handle, first, count) | call(handle, slot, args[], ret) | call(function, handle|'none', args[], ret) | "
	              "adopt(address) | read(address, size) | write(address, hex) | create(cid) | project | children(handle, count) | "
	              "watch(handle) / unwatch(handle) (IUpdateHandler dependency) | events(count) (updates received since the last read). "
	              "Roots: context, host, plugin, handler. call args: numbers, '#N', "
	              "'str:..', 'str16:..', 'buf:N', 'uid:XXXXXXXX-...', 'hex:0a1b..', 'f:1.0' (double), 'f32:1.0' (float); ret: u64|i32|double|float|obj|void. Calls are guarded against crashes "
	              "but can corrupt Cubase's state.",
	              obj ({{"action", oneOf ({"describe", "qi", "vtable", "call", "adopt", "read", "write", "create", "project", "children", "watch", "unwatch", "events"}, "")},
	                    {"handle", {{"type", "string"}}},
	                    {"iids", {{"type", "array"}, {"items", {{"type", "string"}}}}},
	                    {"first", {{"type", "integer"}}},
	                    {"count", {{"type", "integer"}}},
	                    {"slot", {{"type", "integer"}}},
	                    {"args", {{"type", "array"}}},
	                    {"ret", {{"type", "string"}}},
	                    {"address", {{"type", "string"}}},
	                    {"size", {{"type", "integer"}}},
	                    {"hex", {{"type", "string"}}},
	                    {"cid", {{"type", "string"}}},
	                    {"function", str ("Static (unslid) code address in the Cubase executable; this = handle (or 'none')")},
	                    {"force", boolean ("Allow release/destructor slots")}},
	                   {"action"}),
	              {false, true, false},
	              Handlers::debug_inspect,
	              true,
	              false,
	              {M::Never, F::None}});
#endif

	t.push_back ({"review_passage",
	              "Review a new recording or an edited passage (opt-in)",
	              "Opt in to a review of one passage of one track for this client: action arm (track, from/to or section; "
	              "analyses: timing, harmony, levels; settle_s) captures the parts there by id and content. check (wait_s up "
	              "to 600 to wait for it) follows Cubase's events: playback that only ended, the assistant's own edits, "
	              "renders, other tracks and duplicate events after a reconnection are ignored; after the user's stop or edit "
	              "it waits until the track settles, then confirms fresh, changed and removed parts by id and content and "
	              "says where they came from (recording, edit or uncertain, with why). Only the confirmed passage is "
	              "analyzed: timing outliers and the bar that drifts most (MIDI notes, or the attacks of an audio track, "
	              "with insufficient evidence named), chords with alternatives, levels, and a loop with a bar of context "
	              "as a locators call that is not made. A delivered review is not repeated; watching ends on a project "
	              "switch, a deleted track, a pause or disarm. status shows it. Observational: nothing is ever changed.",
	              obj ({{"action", oneOf ({"arm", "check", "status", "disarm"}, "arm a passage, check it, show or stop the review")},
	                    {"track", kTrack},
	                    {"from", kPos},
	                    {"to", kPos},
	                    {"section", str ("A cycle marker's name instead of from/to")},
	                    {"analyses", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"timing", "harmony", "levels"}}}},
	                                  {"description", "What a review analyzes (default timing and harmony; levels renders the track)"}}},
	                    {"settle_s", number ("Quiet time after the last change before reviewing (0.5..30, default 1.5)")},
	                    {"wait_s", number ("check: wait up to this long for a change to review (0..600, default 0)")}},
	                   {"action"}),
	              {false, false, false},
	              Handlers::review_passage,
	              false,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"get_events",
	              "What happened in Cubase",
	              "A log of what happened in Cubase, not the project's parts or audio events (those are in project_overview). "
	              "Events in Cubase that you did not cause: the user edited the project by hand (tracks, parts, notes, "
	              "markers, tempo; with the change sets it may conflict with), moved faders, mute/solo, inserts, sends, the EQ or strip modules, started or "
	              "stopped playback, opened or closed a project, changed the selection; another MCP client changed something or finished a render. Without cursor: the latest "
	              "events; with the cursor of an earlier answer: what came after it. Every other tool result already "
	              "lists what happened since your previous call (since_your_last_call). Changes nothing.",
	              obj ({{"cursor", str ("From an earlier get_events or wait_for_event answer: only what came after it")},
	                    {"types", {{"type", "array"},
	                               {"items", {{"type", "string"}, {"enum", {"project.edited", "project.opened", "project.closed", "selection.changed", "mixer.changed", "transport.started", "transport.stopped", "render.finished"}}}},
	                               {"description", "Only these event types (default: all)"}}},
	                    {"limit", integer ("Most events to return (default 20, at most 200)")}}),
	              {true, false, true},
	              Handlers::get_events,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Passive}});

	t.push_back ({"wait_for_event",
	              "Wait for the user",
	              "Wait until something happens in Cubase that you did not cause: the user edits the project, changes the "
	              "mixer, selects something, starts or stops playback, opens another project; another client changes something or finishes a render. Use it when "
	              "the user says they will do something in Cubase first (\"I'll select the notes\", \"tell me when I've "
	              "recorded the take\"). Returns the event(s) and a cursor, or timed_out. Waiting changes nothing and can "
	              "be cancelled.",
	              obj ({{"types", {{"type", "array"},
	                               {"items", {{"type", "string"}, {"enum", {"project.edited", "project.opened", "project.closed", "selection.changed", "mixer.changed", "transport.started", "transport.stopped", "render.finished"}}}},
	                               {"description", "Only these event types (default: all)"}}},
	                    {"cursor", str ("Wait for what comes after this cursor (from get_events or an earlier wait); default: from now")},
	                    {"timeout_s", number ("Longest wait in seconds (default 120, at most 600)")}}),
	              {true, false, false},
	              Handlers::wait_for_event,
	              false,
	              false,
	              {M::Never, F::None, ToolContract::Passive}});

	t.push_back ({"debug_event",
	              "Record an event (debug)",
	              "Puts an event into the event journal as if Cubase or another client had caused it (tests of event delivery).",
	              obj ({{"name", str ("Event type")}, {"data", {{"type", "object"}}}, {"origin", str ("\"user\" (default) or a client label")},
	                    {"connection", str ("Which instance of that client (default: the last one that called)")}}, {"name"}),
	              {false, false, false},
	              Handlers::debug_event,
	              true,
	              false,
	              {M::Never, F::None}});

	t.push_back ({"raw_request",
	              "Raw project plug-in request (debug)",
	              "Send a raw JSON request to Cubase's project plug-in service (command: CreateTracks | ExportMix | Transport | "
	              "Locators | GetMusicalTrack). payload_version is added automatically.",
	              obj ({{"payload", {{"type", "object"}}}, {"timeout_s", number ("Default 60")}}, {"payload"}),
	              {false, true, false},
	              Handlers::raw_request,
	              true,
	              false,
	              {M::Never, F::None}});
	static const json kSection = {{"type", "string"},
	                              {"description", "Cycle marker name: its range instead of from/to"}};
	for (auto& x : t)
	{
		if (x.debug || !x.input.contains ("properties"))
			continue;
		auto& pr = x.input["properties"];
		if (Workflows::batchTools.count (x.name))
		{
			pr["tracks"] = targets;
			auto& required = x.input["required"];
			required.erase (std::remove (required.begin (), required.end (), json ("track")), required.end ());
			x.description += x.name == "update_track" ? " Outside layout mode give track or tracks." : " Give track or tracks.";
			x.description += " Batches stop on the first failure and report per-track recovery.";
			if (x.name == "update_track")
			{
				pr["prefix"] = str ("Prepend to each track name");
				pr["suffix"] = str ("Append to each track name");
			}
		}
		if ((pr.contains ("from") && pr.contains ("to")) || (pr.contains ("left") && pr.contains ("right")))
		{
			pr["section"] = kSection;
			// a section stands for the range: the range ends are no longer required by the schema
			// (checkArgs asks for one of the two)
			if (x.input.contains ("required"))
			{
				json req = json::array ();
				for (auto& r : x.input["required"])
					if (r != "from" && r != "to" && r != "left" && r != "right")
						req.push_back (r);
					else
						x.rangeRequired = true;
				x.input["required"] = req;
			}
		}
	}
	return t;
}

const std::vector<Tool>& tools ()
{
    static const std::vector<Tool> definitions = [] {
        auto definitions = makeTools ();
        std::set<std::string> names;
        for (const auto& tool : definitions)
            if (!names.insert (tool.name).second) throw std::logic_error ("Duplicate tool definition: " + tool.name);
        return definitions;
    } ();
    return definitions;
}
const Recovery* recoveryFor (const std::string& name)
{
    for (const auto& tool : tools ())
        if (tool.name == name) return tool.recovery ? &*tool.recovery : nullptr;
    return nullptr;
}

}
