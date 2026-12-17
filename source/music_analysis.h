// SPDX-License-Identifier: Apache-2.0
// Musical analysis of MIDI notes: chords, keys, timing and groove. Pure functions on notes in beats (quarter
// notes); positions, tracks and Cubase stay with the caller. Everything here is an estimate and says how sure it is.
#pragma once

#include <functional>
#include <map>
#include <array>
#include <string>
#include <vector>

namespace CubaseMcp::Music {

struct Note
{
	int pitch = 60;
	double start = 0, end = 0; // beats
	int velocity = 100;
	int channel = 1;           // 1-16
};

std::string pitchClassName (int pc); // 0 = C ... 11 = B (C# Eb F# Ab Bb)

//--- harmony ------------------------------------------------------------------------------------
struct Chord
{
	bool known = false;          // false: not enough evidence (see why)
	std::string why;             // for known = false
	std::string name;            // "Am7/C"
	int root = -1, bass = -1;    // pitch classes
	std::string quality;         // "maj", "min", "7", ...
	double confidence = 0;       // 0..1
	double explained = 0;        // share of the sounding notes that are chord tones
	std::vector<std::string> alternatives; // other readings that fit nearly as well
};

/** The chord sounding in [from, to): notes weighted by how long they sound there and how loud they are. */
Chord chordIn (const std::vector<Note>& notes, double from, double to);

struct Key
{
	std::string name; // "A minor"
	int tonic = 0;
	bool minor = false;
	double score = 0; // correlation with the key profile, -1..1
};

/** All 24 keys, best first (Krumhansl-Kessler profiles against the duration-weighted pitch classes in [from, to)). */
std::vector<Key> keysIn (const std::vector<Note>& notes, double from, double to);

/** All 24 keys, best first, for a pitch-class profile (12 weights from C; e.g. the chroma of audio, issue #65). */
std::vector<Key> keysOfProfile (const std::array<double, 12>& pitchClasses);

/** Enough pitched material in [from, to) to say anything about the key? Empty = yes, else the reason. */
std::string keyEvidence (const std::vector<Note>& notes, double from, double to);

/** Two keys with the same signature (C major / A minor). */
bool relativeKeys (const Key& a, const Key& b);

/** Notes that are drum hits rather than pitches: MIDI channel 10, or short hits on few repeated pitches.
 *  Empty = pitched, else the reason. */
std::string unpitched (const std::vector<Note>& notes);

//--- timing and groove ---------------------------------------------------------------------------
struct Hit
{
	double beat = 0;  // beats from the project start
	int velocity = 0; // 1-127, 0 = not known (audio)
};

/** where bars start: the bar that contains a beat (tempo does not matter, meter does) */
using BarStart = std::function<double (double beat)>;

struct GrooveSlot
{
	int slot = 0;          // grid step within the bar (0 = downbeat)
	double offset = 0;     // mean distance from the grid in beats (+ = late)
	double spread = 0;     // standard deviation of that distance
	int hits = 0;
	double velocity = 0;   // mean velocity (0 = not known)
};

struct Groove
{
	double grid = 0.25;
	int hits = 0;
	std::vector<GrooveSlot> slots;           // only slots that have hits
	std::map<long long, double> exact;        // grid position (in 1/960 beat) -> offset of the hit there
	double meanOffset = 0, spread = 0;       // over all hits, beats
	double swingPercent = 50;                // second of each pair of grid steps: 50 = straight, 66.7 = triplet swing
	bool swingKnown = false;
	double confidence = 0;                   // 0..1
	std::string why;                         // when confidence is 0
};

/** The timing and accent pattern of hits relative to a grid. */
Groove extractGroove (const std::vector<Hit>& hits, double grid, const BarStart& barStart);

/** Grid position and slot of a beat. */
double gridPosition (double beat, double grid, const BarStart& barStart, int* slot = nullptr);

/** Where a note starting at 'beat' goes when it follows the groove with strength 0..1: the hit on the same grid
 *  position if the groove has one, else the slot's mean offset. NaN when the groove knows nothing about it. */
double grooveTarget (double beat, const Groove& g, double strength, const BarStart& barStart, bool* exact = nullptr);

/** The groove of 'hits' for notes at 'targets' when no grid is given: 1/16, or 1/8 when that gives more of the
 *  targets a groove to follow (a swung source's off-beat 8th falls between sixteenths). g.grid says which. */
Groove grooveForTargets (const std::vector<Hit>& hits, const std::vector<double>& targets, const BarStart& barStart);

} // namespace CubaseMcp::Music
