// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Offline analysis of rendered audio files: loudness (ITU-R BS.1770 / EBU R128), peaks, spectrum,
// stereo image, a loudness timeline, and A/B comparison of two renders. No Cubase dependency.
#pragma once

#include "nlohmann/json.hpp"
#include <cstdint>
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
/** Validated sample count without allocating or decoding sample data. */
uint64_t fileFrames (const std::string& path);
struct FileFormat
{
	double rate;
	std::string sampleFormat;
	bool wave;
	bool floatWave32 () const { return wave && sampleFormat == "float32"; }
};
FileFormat fileFormat (const std::string& path);
inline double fileRate (const std::string& path) { return fileFormat (path).rate; }
void sumAligned (Buffer& mix, const Buffer& stem);
struct VocalContour
{
	double rate = 0;
	size_t frames = 0, channels = 0;
	std::vector<double> level, pitch;
};
VocalContour vocalContour (const Buffer& b, const std::function<void ()>& cancel = {});
nlohmann::json vocalConsistency (const std::vector<VocalContour>& takes, const nlohmann::json& metrics);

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

/** Band levels over time (issue #47): frames of about 85-93 ms at half that hop, Hann-windowed, channels averaged, in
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

//------------------------------------------------------------------------
// Previews for MCP clients (issue #62): an excerpt as 16-bit WAV, a waveform or a spectrogram as PNG. Pure
// functions on a buffer; they encode only what they are given (the caller bounds range, size and resolution).
//------------------------------------------------------------------------

/** A bar line to draw: seconds from the buffer start. */
struct Marker
{
	double at;
	std::string label;
};

/** Returns true when the caller wants the work stopped (a cancelled request); checked between columns. */
using CancelCheck = std::function<bool ()>;

/** A 16-bit PCM WAV of the buffer (mono: the channels averaged). Samples beyond full scale are clipped. */
std::string wav16 (const Buffer& b, bool mono = false);

/** Waveform as a PNG: one lane per channel (at most 2; mono folds), min/max per pixel column with the RMS inside,
 *  columns that reach full scale in red, bar lines in grey. width 16..4096, height 16..2048. Throws "cancelled". */
std::string waveformPng (const Buffer& b, int width, int height, const std::vector<Marker>& bars = {}, const CancelCheck& cancelled = {});

/** What a spectrogram shows. */
struct SpectrogramInfo
{
	double fromHz = 0, toHz = 0;   // logarithmic frequency axis, bottom to top
	double floorDb = 0, topDb = 0; // colour scale: floorDb (black) .. topDb (white); 0 dB = a full-scale sine
	int fftSize = 0;
	double columnSeconds = 0;      // time per pixel column
};
/** Spectrogram as a PNG (channels averaged): time left to right, 20 Hz .. min(20 kHz, Nyquist) bottom to top on a
 *  logarithmic axis, level in a dark-to-bright palette from -100 dBFS to 0 dBFS, bar ticks along the top. */
std::string spectrogramPng (const Buffer& b, int width, int height, const std::vector<Marker>& bars, SpectrogramInfo& info,
                            const CancelCheck& cancelled = {});

/** A PNG of palette indices (8 bit, colour type 3), compressed with fixed-Huffman deflate (runs only). */
std::string png (int width, int height, const std::vector<uint8_t>& pixels, const std::vector<uint32_t>& paletteRgb);

std::string base64 (const std::string& bytes);

//------------------------------------------------------------------------
// Normal render variation (issue #54): how much the measurements of unchanged renders of one passage scatter, and
// whether a later measurement lies within that scatter. Pure: works on analyze () results.
//------------------------------------------------------------------------

/** The metrics taken from an analyze () result: name, JSON pointer, unit and the resolution analyze rounds to. */
struct MetricDef
{
	std::string name, pointer, unit;
	double resolution;
};
/** Loudness, levels, stereo and the band levels, as present in this result (bands come from its spectrum). */
std::vector<MetricDef> variationMetrics (const nlohmann::json& analysis);

/** Spread per metric over the passes: raw values (null where unavailable), min, max, spread (max - min), mean.
 *  A metric missing or null in any pass is listed under "unavailable" with the passes that lacked it.
 *  'null_test': whether the renders were sample-identical (pass these from compare () of pass 1 against each other
 *  pass: identical flags and difference_db), so a failing null test is known to be normal for this sound. */
nlohmann::json variation (const std::vector<nlohmann::json>& analyses, const std::vector<nlohmann::json>& nullTests = {});

/** How a new measurement relates to a variation () baseline, per metric:
 *   within_spread       inside [min, max] widened by the resolution: no evidence of a change;
 *   larger_than_spread  outside by more than max(spread, resolution) (and at least 3 passes): very likely a real
 *                       change (not necessarily a better one);
 *   insufficient        fewer than 3 passes, or just outside the spread (between the two);
 *   unavailable         the metric is missing in the baseline or in the new measurement. */
nlohmann::json classify (const nlohmann::json& baseline, const nlohmann::json& analysis);

/** A key inferred from audio: the chroma (spectral energy folded onto the 12 pitch classes) against the
 *  Krumhansl-Kessler key profiles. Unknown when the material has no clear pitch content (drums, noise, silence). */
struct SectionKey
{
	bool known = false;
	std::string name, why;      // "A major"; why unknown
	int tonic = 0;
	bool minor = false;
	double score = 0;           // correlation with the key profile
	bool ambiguous = false;     // a second key fits almost as well
	std::string second;         // that key
};
SectionKey keyOf (const Buffer& b);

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
	SectionKey key;             // from the chroma (measureKeysAndTempo)
	double bpm = 0, bpmConfidence = 0; // the section's own tempo (inferred tempo only; 0 = not measured)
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
	SectionKey key;             // of the whole file
	nlohmann::json tempoChanges = nlohmann::json::array (); // sections whose own tempo differs from the file's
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
/** Keys of the file and of each section; with an inferred or given tempo also each section's own tempo, listing
 *  sections that differ from the file's (tempo changes). Run after the sections are final (after matchRepeats). */
void measureKeysAndTempo (Form& f, const Buffer& b);

/** Delivery checks (issue #66). writeFloatWav writes a 32-bit float WAV (RF64 above 4 GB); throws. */
void writeAiff24 (const std::string& path, const Buffer& b);
void writeFloatWav (const std::string& path, const Buffer& b);
/** Every sample times the gain (dB). */
Buffer withGain (const Buffer& b, double db);
/** A decoded codec preview against its PCM source: the codec delay found by cross-correlation (samples the decoded
 *  file is late; negative: early), the length difference (padding), and after alignment the level of the coding error,
 *  sample peak, true peak, samples at or over full scale and the loudness change. */
nlohmann::json compareDecoded (const Buffer& source, const nlohmann::json& sourceResult, const Buffer& decoded);

/** Per segment (issue #59): sample peak, samples at full scale and, for stereo, the correlation and side-to-mid
 *  ratio, so a finding can say where it happens. NaN where a value does not exist (silence, mono). */
struct SegmentStats
{
	double peakDb = -INFINITY;
	long clipped = 0;
	double correlation = NAN, sideToMidDb = NAN, rmsDb = -INFINITY;
};
std::vector<SegmentStats> segmentStats (const Buffer& b, const std::vector<Segment>& segments);

/** Per segment, the mean power of each band (dBFS, -inf for none) over the bandFrames frames that lie inside it (two hops long)
 *  (issue #59: where a band builds up). [segment][band], in the order of f.bands. */
std::vector<std::vector<double>> segmentBands (const BandFrames& f, const std::vector<Segment>& segments);

/** The [lo, hi) Hz of one of analyze's spectrum bands; false for an unknown name. */
bool bandRange (const std::string& band, double& lo, double& hi);

} // namespace CubaseMcp::Audio
