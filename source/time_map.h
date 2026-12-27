// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "midi_file.h"
#include "nlohmann/json.hpp"
#include <string>
#include <vector>

namespace CubaseMcp::ProjectApi {
/** Tempo + time signature map: converts seconds <-> quarter-note beats <-> bar positions. */
class TimeMap
{
public:
	/** responses of the GetMusicalTrack service for "Tempo" and "Bar Signature" (must contain readable tempo and signature events). */
	static TimeMap fromCubase (const nlohmann::json& tempoResponse, const nlohmann::json& signatureResponse);

	double secondsToBeats (double s) const;
	double beatsToSeconds (double b) const;
	/** "bar.beat.sixteenth.tick" (1-based bar/beat/sixteenth, ticks 0..119 per sixteenth, like Cubase) */
	std::string format (double seconds) const;
	// Native selection boundaries, independent of transport locators.
	nlohmann::json selectionRange (double start, double end) const;
	/** bar 1-based, fractional allowed; beat 1-based in signature units; sixteenth 1-based; tick 0..119 */
	double barToBeats (double bar, double beat = 1, double sixteenth = 1, double tick = 0) const;
	/** Position: number = bar (1-based, fractional), "b.b.s.t" string, or "<seconds>s". Throws on bad input. */
	double parsePosition (const nlohmann::json& v) const;
	double parsePositionRaw (const nlohmann::json& v) const; // without the range check
	/** quarter notes per bar at a position */
	double barLengthBeats (double beats) const;
	/** start of the bar containing the position (beats) */
	double barStartBeats (double beats) const;
	nlohmann::json describe () const;
	int writeTo (MidiFile::File& f, double fromBeat) const; // tempo and time signatures from there on

private:
	TimeMap () = default;
	struct Tempo { double sec, bpm, beat; bool ramp = false; }; // ramp: from the event before to this one, linear in beats
	struct Sig { double beat; int num, den; double bar; };
	std::vector<Tempo> tempi;
	std::vector<Sig> sigs;
	const Sig& sigAtBeats (double b) const;
};

}
