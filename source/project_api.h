// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Musical project API on top of Cubase's internal project model (see docs/internals.md for the interface analysis).
// Exposes tracks, parts and notes in musical terms (bars/beats, note names); every change is one
// named undo step in Cubase. Internal interfaces, vtable slots and object lifetimes stay in here.
#pragma once

#include "midi_file.h"
#include "time_map.h"
#include "recovery_snapshot.h"
#include <optional>
#include <atomic>

#include "nlohmann/json.hpp"
#include "pluginterfaces/base/funknown.h"
#include <string>
#include <vector>

namespace CubaseMcp::ProjectApi {

/** Number of undo steps this extension has recorded in Cubase's history so far; the difference across a call is
 *  the number of steps that call added (also when it failed half-way). */
int undoStepsRecorded ();

/** The Cubase edition that runs ("pro", "elements" ..., "" or "unknown" when not known), set by the tool layer before
 *  each call: its slot and track limits (edition.h) bound the insert slots, sends and add_track. */
void setEdition (const std::string& edition);

nlohmann::json overview (const TimeMap& tm, bool includeSelection = false);
/** start and end (seconds, not rounded) of every part and audio event by id */
std::map<std::string, std::pair<double, double>> eventSpans ();
nlohmann::json getNotes (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json getSelection (const nlohmann::json& args, const TimeMap& tm);
/** Only inside a guarded main-thread command precondition. Does not visit parts or editor windows. */
nlohmann::json selectedTracksForCommand ();
nlohmann::json createPart (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json listPresets (const nlohmann::json& args);
nlohmann::json loadPreset (const nlohmann::json& args);
nlohmann::json writeNotes (const nlohmann::json& args, const TimeMap& tm);
/** {"ok": true} when writeNotes can write the lyrics of these notes in this Cubase, else {"error"}; changes nothing */
nlohmann::json checkLyrics (const nlohmann::json& notes, const std::string& language);
nlohmann::json editNotes (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json addTrack (const nlohmann::json& args);
nlohmann::json trackLayout ();
nlohmann::json selectTrackIds (const nlohmann::json& refs, const std::string& project);
void verifyActivationTargets (const nlohmann::json& request);
nlohmann::json updateTrack (const nlohmann::json& args);
/** A copy of an audio, MIDI or instrument track right below it: parts (or parts: false), automation, channel, plug-ins,
 *  sound. One undo step, two without the parts. */
nlohmann::json duplicateTrack (const nlohmann::json& args);
nlohmann::json editTime (const nlohmann::json& args, const TimeMap& tm);
/** Parts and audio events as a whole: move ([{id, to}]) and delete, one undo step each. */
nlohmann::json moveEvents (const nlohmann::json& moves, const TimeMap& tm);
nlohmann::json deleteEvents (const nlohmann::json& ids);
/** Copies of MIDI parts and audio events: [{id, to}], on their own tracks or (track not null) all on that one; move: the
 *  originals go in the same undo step. The result names what was on that track there before ('overlaps'). */
nlohmann::json copyParts (const nlohmann::json& copies, const nlohmann::json& track, bool move, const TimeMap& tm);
/** split MIDI parts and audio events at a position (seconds) */
nlohmann::json splitParts (const nlohmann::json& ids, double at, const TimeMap& tm);
/** mute parts and audio events; volume (dB) and fades of audio events: [{id, muted, volume_db, fade_in, fade_out}] */
nlohmann::json audioTakes (const nlohmann::json& args);
enum class AudioOperation { Comp, Audition, Clip, Regions };
nlohmann::json audioComp (const nlohmann::json& args, AudioOperation op, const std::atomic<bool>* cancelled = nullptr);
nlohmann::json restoreAudition (const nlohmann::json& args, const nlohmann::json& temporary);
nlohmann::json updateEvents (const nlohmann::json& changes, const TimeMap& tm);
/** positions (seconds) of the tempo events that ramp from the event before (GetMusicalTrack does not say) */
std::vector<double> tempoRampTimes ();
/** the tempo when the project's tempo track is switched off (fixed tempo), else nothing */
std::optional<double> fixedTempo ();
/** A single tempo and meter read in one host turn, or no result if the full service is needed. */
std::optional<TimeMap> constantTiming ();
/** tempo from 'at' (default: song start) to 'until' (default: song end), one undo step */
nlohmann::json setTempo (const nlohmann::json& args, const TimeMap& tm);
/** time signature from the bar 'at' on, or remove: true; one undo step */
/** One edit that puts a tempo map (beats, bpm; jumps) into [first point, endBeat): tempo changes inside go, the next
 *  one after it stays. The tempo track must be on. */
nlohmann::json setTempoMap (const std::vector<MidiFile::Tempo>& points, double endBeat, const TimeMap& tm);
nlohmann::json setTimeSignature (const nlohmann::json& args, const TimeMap& tm);
/** Tracks of a MIDI file into the project, their beat 0 at startBeat: each on a new track (targetType "instrument" or
 *  "midi"), or all in one new part on the existing track 'target' (refused where a part already is). check: only say
 *  whether it can work. Undo steps: new tracks, parts, content. */
nlohmann::json importMidi (const std::vector<MidiFile::Track>& tracks, const nlohmann::json& target, const std::string& targetType,
                           double startBeat, const TimeMap& tm, bool check);
/** Notes and controllers of MIDI and instrument tracks (null: all that have some) as they play, from 'from' to 'to'
 *  (positions; null: bar 1, the end), with tempo and time signatures. 'report' gets what is in it and what is not. */
MidiFile::File exportMidi (const nlohmann::json& tracks, const nlohmann::json& from, const nlohmann::json& to, bool controllers,
                           const TimeMap& tm, nlohmann::json& report);
/** The project's file: path (null: never saved), folder (the project folder), modified, other_version (the file was
 *  written by another Cubase version, so Cubase's own save asks first), dialog_open. Reads only. */
nlohmann::json projectFile ();
/** Writes the project as Cubase does: in place (target empty), to its first file, or a copy beside it that leaves the
 *  project's path and its unsaved state alone. The caller has checked the target (save_plan.h). */
nlohmann::json saveProject (const std::string& target, bool copy);
nlohmann::json getControllers (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json writeControllers (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json quantizeNotes (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json humanizeNotes (const nlohmann::json& args, const TimeMap& tm);
/** span (seconds) of an audio track's audio events within [from, to): {from_s, to_s, track} */
nlohmann::json audioSpan (const nlohmann::json& args, const TimeMap& tm);
/** slice the audio events of a track just before the given attacks (project seconds, rise dB) and move the slices to
 *  the grid; one undo step (dry_run: only the plan) */
nlohmann::json quantizeAudio (const nlohmann::json& args, const TimeMap& tm, const std::vector<std::pair<double, double>>& onsets);
nlohmann::json configureImportedAudio (const nlohmann::json& track, int channels);
nlohmann::json getMixer (const nlohmann::json& args);
nlohmann::json setMixer (const nlohmann::json& args);
/** Record enable, monitoring and input of the tracks, metronome and count-in: read and set (recording_setup.h). */
nlohmann::json getRecordingSetup (const nlohmann::json& args);
nlohmann::json setRecordingSetup (const nlohmann::json& args);
/** Make exactly these tracks audible (solo them, release every other solo) for a render of their part of the mix.
 *  Returns the solo state before, for restoreSolo. Throws for tracks without an audio channel. */
nlohmann::json soloOnly (const nlohmann::json& tracks, nlohmann::json& recovery);
nlohmann::json restoreSolo (const nlohmann::json& previous);
/** Mute only these excluded tracks before a mix render without touching any solo state.
 *  Returns the mute state before, for restoreMute. Throws for buses or tracks without a mute control. */
nlohmann::json muteExcluded (const nlohmann::json& tracks, nlohmann::json& recovery);
nlohmann::json restoreMute (const nlohmann::json& previous);
/** Where plug-in parameter names came from so far (cubase_status): the plug-in via VST3, Cubase's copy, none. */
nlohmann::json parameterNameSources ();
nlohmann::json listPlugins (const nlohmann::json& args);
nlohmann::json getInserts (const nlohmann::json& args);
nlohmann::json setInsert (const nlohmann::json& args);
nlohmann::json setInstrument (const nlohmann::json& args);
nlohmann::json getPluginParams (const nlohmann::json& args);
nlohmann::json setPluginParams (const nlohmann::json& args);
/** channel strip: EQ bands and the strip modules (gate, compressor, tools, saturation, limiter) */
nlohmann::json getChannelStrip (const nlohmann::json& args);
nlohmann::json setChannelEq (const nlohmann::json& args);
/** after a render: end the EQ registrations set_channel_eq made to wake the EQ (see project_api.cpp) */
void releaseEqUsers ();
nlohmann::json setChannelStrip (const nlohmann::json& args);
nlohmann::json getSends (const nlohmann::json& args);
/** Inserts (plug-in, bypass), active sends, channel EQ and channel strip modules (with their parameter values) of
 *  every channel, by track id, in one pass (events). */
nlohmann::json channelState ();
/** One channel for a bounded automatic read; no pointers survive the UI turn. */
nlohmann::json watchCaptureStatus ();
nlohmann::json watchTracksPage (const nlohmann::json& path, size_t offset);
nlohmann::json watchChannel (const nlohmann::json& track, int phase);
nlohmann::json setSend (const nlohmann::json& args);
/** side-chain input of an insert plug-in (slot) or channel-strip module (module): switch it on or off and choose the
 *  tracks that feed it (each through one of its sends) */
nlohmann::json setSidechain (const nlohmann::json& args);
/** What can be automated on a track (issue #57): volume, pan and mute lanes (writable), routed sends and insert
 *  plug-in parameters with their identity and current value (targets only: their lanes are not reachable yet). */
nlohmann::json automationTargets (const nlohmann::json& args);
nlohmann::json getAutomation (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json writeAutomation (const nlohmann::json& args, const TimeMap& tm);
/** A production gesture (throw, swell, rise, fall, dip) over a range, on top of the curve already there (issue #58):
 *  a preview of the points, or with apply: true one undo step on a volume or pan lane. */
nlohmann::json automationGesture (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json getMarkers (const TimeMap& tm);
nlohmann::json writeMarkers (const nlohmann::json& args, const TimeMap& tm);
/** chord track events (issue #67): {track, events: [{id, t, key, bass, structure}]} */
nlohmann::json chordEvents ();
/** arranger track sections (issue #69): {track, sections: [{id, name, start, end}]} (seconds) */
nlohmann::json arrangerSections ();
/** remove sections by id and add new ones ({name, start, end} seconds) in one undo step; creates the arranger track */
nlohmann::json writeArrangerSections (const nlohmann::json& args);
/** arranger chains (issue #69): create (or copy_from), replace entries [{section id, repeats}], rename, delete, activate,
 *  arranger_mode, through the arranger editor's own operations (one undo step each: undo_steps). The tool resolves and
 *  checks everything first; arrangerSections() also lists the chains, the active chain and arranger_mode. */
nlohmann::json writeArrangerChain (const nlohmann::json& args);
/** Follow Chord Track (issue #67), Cubase's mode numbers: 0 off, 1 chords, 2 scales, 3 root notes, 4 chords and scales,
 *  5 voicings, 6 single voice (voice 0..3 soprano, alto, tenor, bass). chordFollowers: every MIDI/instrument track that
 *  follows ({followers}); chordFollow: one track's setting; both only read (nothing is created). setChordFollow ({track,
 *  mode, voice}) changes the Inspector setting as Cubase's chord pads do; Cubase transposes the notes when a track
 *  starts following (an undo step of Cubase's own; the setting itself is not in the history) and when it changes modes
 *  (recomputed from its reference notes, no undo step). Off keeps the notes as they are. */
nlohmann::json chordFollowers ();
nlohmann::json chordFollow (const nlohmann::json& track);
nlohmann::json setChordFollow (const nlohmann::json& args); // returns undo_mark: Cubase's history before the change
/** steps Cubase's history gained since an undo_mark (-1: the mark is not behind the current step); countUndoSteps adds
 *  steps Cubase made on its own for a call to this extension's count */
nlohmann::json undoStepsSinceMark (const nlohmann::json& track, const std::string& mark);
void countUndoSteps (int n);
/** a step of this extension's that the same call took back with Cubase's undo: no longer in the history */
void uncountUndoStep ();

/** Expression maps and articulations (issue #68). expressionMaps: the project's maps ({maps: [{name, articulations}],
 *  tracks: [{track, track_id, map}]}); trackExpressionMap: one track's map with its articulations ({name, kind attribute
 *  or direction, group, short}). setExpressionMap ({track, map name or null}): the Inspector's choice, not an undo step
 *  (previous, changed, verified); with from_instrument it first makes a map from the articulations the track's
 *  instrument offers (as the Inspector's "create from instrument", not an undo step; map then names it, created).
 *  deleteExpressionMap ({map}): takes a map no track uses out of the pool (not an undo step). getArticulations ({track, from, to}): notes with attributes and the directions of
 *  the track. setArticulations ({track, notes [{note, articulations}], directions [{pos, articulation}],
 *  remove_directions [ids]}): one undo step. Names are the map's (description or short text, any case). */
nlohmann::json expressionMaps ();
nlohmann::json trackExpressionMap (const nlohmann::json& track);
nlohmann::json setExpressionMap (const nlohmann::json& args);
nlohmann::json deleteExpressionMap (const nlohmann::json& args);
nlohmann::json getArticulations (const nlohmann::json& args, const TimeMap& tm);
nlohmann::json setArticulations (const nlohmann::json& args, const TimeMap& tm);
/** remove chord events by id and add new ones ({t, key, bass, structure}) in one undo step; creates the chord track */
nlohmann::json writeChords (const nlohmann::json& args);
/** Range of a marker by name (case-insensitive): cycle marker -> [start, end), position marker -> start == end. */
bool findMarker (const std::string& name, double& startSeconds, double& endSeconds);

/** MIDI note number <-> name (Cubase convention: C3 = 60). */
std::string noteName (int pitch);
std::string trackId (const nlohmann::json& selector);
nlohmann::json trackRows (const nlohmann::json& selectors = nullptr);
nlohmann::json trackIds ();                // ids of the open project's tracks, in order (cheap: no parts)
nlohmann::json nativeExport (const std::string& project, int rate, double start, double duration, const std::string& target);
nlohmann::json projectBrief (bool includeProjectCount = false); // active project metadata, optionally the number of open projects
std::string projectId ();                 // the open project (changes when another project is active)
nlohmann::json recoveryChannels (const std::map<std::string, bool>& targets);
std::string fingerprint (const TimeMap& tm, bool stable = false, RecoverySnapshot::Notes* expected = nullptr); // content hash: tracks, parts, notes, markers, tempo, signatures
                                                                 // stable: without session ids (the same after a restart)
nlohmann::json digest (const TimeMap& tm);   // per-track hashes, markers, tempo: what changed between two digests
/** The active project's object identity (the key Cubase's update handler uses), or nullptr without a project. */
/** the active project's root object (nullptr: none) and its id; with retain the caller gets a reference (release
 *  it with releaseIdentity), so the object, and its address, stay valid after the project is closed */
Steinberg::FUnknown* projectIdentity (std::string* id, bool retain = false);
/** drops a reference taken with projectIdentity (retain) on the main thread; returns the remaining count */
uint32_t releaseIdentity (Steinberg::FUnknown* ident);

/** Whether Cubase's transport runs (playing or recording): 1 or 0; -1 when it cannot be read on this build. */
int transportRunning ();
double gridBeats (const nlohmann::json& g); // "1/16", "1/8T", "1/8." or beats
int parsePitch (const nlohmann::json& v); // number or "C3", "F#2", "Bb4"; throws on bad input

} // namespace CubaseMcp::ProjectApi
