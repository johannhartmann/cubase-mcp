// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Offline analysis of rendered audio files: loudness (ITU-R BS.1770 / EBU R128), peaks, spectrum,
// stereo image, a loudness timeline, and A/B comparison of two renders. No Cubase dependency.
#pragma once

#include "nlohmann/json.hpp"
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

/** How a sound behaves (issue #56), independent of its level: measured on the loudest attack of a buffer.
 *  attack: from the start of the attack to 90 % of its peak; decay: from the peak until the level is 20 dB below
 *  it (capped at the end of the buffer: 'sustained' when it never falls that far); brightness: the spectral
 *  centroid around the peak (Hz); low: the share of energy below 250 Hz (dB, 0 = all of it). */
struct SoundDescriptors
{
	bool valid = false;  // false: silence
	double attackMs = 0, decayS = 0, centroidHz = 0, lowDb = 0;
	bool sustained = false;
};
SoundDescriptors describeSound (const Buffer& b);
/** distance of a candidate from a target (0 = alike; about 1 = clearly different in one respect), and the
 *  differences in words, the largest first */
double soundDistance (const SoundDescriptors& target, const SoundDescriptors& c, std::vector<std::string>* why = nullptr);

} // namespace CubaseMcp::Audio
