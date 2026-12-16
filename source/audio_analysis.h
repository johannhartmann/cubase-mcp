// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Offline analysis of rendered audio files: loudness (ITU-R BS.1770 / EBU R128), peaks, spectrum,
// stereo image, a loudness timeline, and A/B comparison of two renders. No Cubase dependency.
#pragma once

#include "nlohmann/json.hpp"
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace CubaseMcp::Audio {

struct Buffer
{
	double sampleRate = 0;
	std::vector<std::vector<float>> channels; // [channel][frame], full scale = 1.0
	double clipLevel = 0.99997;              // a sample at or above this is at full scale (by the file's format)
	uint32_t channelMask = 0;                // WAVE_FORMAT_EXTENSIBLE speaker bits in channel order (0: not given)
	size_t frames () const { return channels.empty () ? 0 : channels[0].size (); }
	double seconds () const { return sampleRate > 0 ? frames () / sampleRate : 0; }
};

/** Reads WAV (PCM 8-32 bit, float 32/64, extensible, RF64) and AIFF/AIFC (PCM, sowt, fl32/fl64). Throws. */
Buffer read (const std::string& path);

/** A stretch of the file for the loudness timeline (seconds from the file start). */
struct Segment
{
	double from, to;
	std::string label;
};

/** Measures a buffer. Values that are -inf (silence) are null. */
nlohmann::json analyze (const Buffer& b, const std::vector<Segment>& timeline = {});

/** Changes from 'before' to 'after' (after minus before), including the level of the difference signal.
    The timeline of 'after' (if any) gets a change_lu per segment. */
nlohmann::json compare (const Buffer& before, const nlohmann::json& beforeResult, const Buffer& after,
                        nlohmann::json& afterResult, const std::vector<Segment>& timeline = {});

/** [from, to) seconds of a buffer (clamped to its length). */
Buffer slice (const Buffer& b, double from, double to);

/** A mix against a reference excerpt (issue #18): raw loudness and peak differences, then, with the reference
    matched to the mix's loudness, the tonal balance per band, dynamics and stereo, and what limits the comparison. */
nlohmann::json compareReference (const Buffer& mix, const nlohmann::json& mixResult, const Buffer& ref, const nlohmann::json& refResult);

/** Equal segments for a file without musical positions: about 'count' pieces of at least 0.5 s. */
std::vector<Segment> evenSegments (double seconds, int count = 16);

/** A transient (attack) found in a buffer: seconds from the file start, and how much the level jumped (dB). */
struct Onset
{
	double at, riseDb;
};

/** Attacks in a buffer: level jumps of short (2 ms) blocks against the level just before, peak-picked, at least
    'minGap' seconds apart, then placed on the first sample of the attack. sensitivity 0..1 (0.5 = an 8 dB jump). */
std::vector<Onset> onsets (const Buffer& b, double sensitivity = 0.5, double minGap = 0.05);

/** Band levels over time (issue #47): frames of about 93 ms at a 46 ms hop, Hann-windowed, channels averaged, in
 *  the bands of analyze's spectrum. level[frame][band] in dBFS (power of the band, -inf for none). */
struct BandFrames
{
	double hopSeconds = 0;                 // frame k starts at k * hopSeconds
	std::vector<std::string> bands;        // names, as in analyze's spectrum
	std::vector<std::vector<double>> level; // [frame][band] dB
};
BandFrames bandFrames (const Buffer& b);

/** Where two tracks are both sounding in a band at the same time (issue #47). A track is active in a band in a
 *  frame when the band is at least kOverlapFloorDb (-60 dBFS) and within kOverlapRangeDb (30 dB) of the track's own
 *  loudest frame in that band; silence and the faint tails below that do not count. The overlap fraction is the
 *  time both are active divided by the time at least one is (the union of their active time). */
constexpr double kOverlapFloorDb = -60.0, kOverlapRangeDb = 30.0;
struct OverlapRange
{
	double from, to;     // seconds from the start of the renders
	double strengthDb;   // the quieter track's mean band level in the range (the stronger, the likelier it masks)
};
struct Overlap
{
	double seconds = 0, activeSeconds = 0, fraction = 0;
	std::vector<OverlapRange> ranges; // the strongest first, at most maxRanges
};
Overlap bandOverlap (const BandFrames& a, const BandFrames& b, const std::string& band, size_t maxRanges = 5);

/** Song form from audio (issue #65). A file is cut into blocks (bars when the bar lines are known, else 2 s), each
 *  described by gain-independent features: the band balance (each band relative to the block's total), attacks per
 *  second and the stereo width (side to mid). A boundary is where the blocks before and after differ (novelty);
 *  loudness alone never makes one (gain, automation and fades only move the level, they are reported apart). */
struct FormSection
{
	double from = 0, to = 0;    // seconds in the file
	std::string name;           // given (user, markers) or inferred ("A", "B": sections that sound alike share a letter)
	std::string source;         // "user", "markers" or "inferred"
	double confidence = 1;      // of the boundary at 'from' (1 for given boundaries and the file start)
	bool ambiguous = false;     // the change is spread out (a crossfade, a build-up): somewhere in [ambiguousFrom, ambiguousTo)
	double ambiguousFrom = 0, ambiguousTo = 0;
	double firstBar = 0, bars = 0; // bar number of 'from' (1-based, fractional) and length in bars; 0 = unknown
	bool repeat = false;        // split from a longer section that repeats itself (no change of sound at 'from')
	// measured
	double loudness = NAN;      // integrated LUFS (NAN: silent)
	double peak = NAN;          // true peak dBTP
	double lowEndDb = -60;      // sub + bass relative to the section's total power (dB, floor -60)
	double highDb = -60;        // high_mid + presence + brilliance relative to the total
	double density = 0;         // attacks per second
	double widthDb = NAN;       // side to mid (NAN: mono or silent)
	std::vector<double> shape;  // every band relative to the total (dB, floor -60)
	// inferred
	std::string group, role;
	double roleConfidence = 0;
};
struct Form
{
	double seconds = 0;
	double bpm = 0, tempoConfidence = 0;
	std::string tempoSource;    // "given", "inferred", "project" or "none"
	double beatsPerBar = 4, downbeat = 0;
	std::string downbeatSource; // "given", "first attack", "project"
	bool barGrid = false;       // blocks are bars (else 2 s)
	std::vector<FormSection> sections;
	nlohmann::json levelChanges = nlohmann::json::array (); // level steps without a change of sound
	nlohmann::json limits = nlohmann::json::array ();
	std::function<std::string (double)> position; // seconds in the file -> project position (when known)
};
struct FormOptions
{
	double bpm = 0, beatsPerBar = 4, downbeat = -1; // given tempo and a bar line (seconds); 0 / -1: infer
	std::vector<double> barStarts;                  // bar lines (seconds in the file) from a project's time map
	double barNumber0 = 1;                          // the bar number of barStarts[0]
	std::vector<Segment> sections;                  // given sections: their boundaries are used as they are
	std::string sectionSource = "user";
	std::function<std::string (double)> position;
};
Form form (const Buffer& b, const FormOptions& o = {});
nlohmann::json formJson (const Form& f);
/** Aligns the sections of a reference with the project's (by names when both have them, else by sound, gaps for
 *  sections one of them lacks) and compares the transitions: level, low end, rhythmic density and width, each as a
 *  change across the boundary, so a pure gain difference between the files cancels. Adds a read-only proposal
 *  (section lengths, omissions, repetitions, low-end entry, tempo) by project section index. */
nlohmann::json compareForms (const Form& ref, const Form& mix);
/** Before comparing: an inferred section that sounds like a shorter section of the other file and is a whole multiple of
 *  its length (a chorus played twice) is split into those repetitions, so "chorus, chorus" can align with "chorus,
 *  verse, chorus". Only with bar grids on both sides. */
void matchRepeats (Form& a, Form& b);

/** Delivery checks (issue #66). writeFloatWav writes a 32-bit float WAV (RF64 above 4 GB); throws. */
void writeFloatWav (const std::string& path, const Buffer& b);
/** Every sample times the gain (dB). */
Buffer withGain (const Buffer& b, double db);
/** A decoded codec preview against its PCM source: the codec delay found by cross-correlation (samples the decoded
 *  file is late; negative: early), the length difference (padding), and after alignment the level of the coding error,
 *  sample peak, true peak, samples at or over full scale and the loudness change. */
nlohmann::json compareDecoded (const Buffer& source, const nlohmann::json& sourceResult, const Buffer& decoded);

} // namespace CubaseMcp::Audio
