// SPDX-License-Identifier: Apache-2.0
#include "music_analysis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

namespace CubaseMcp::Music {

std::string pitchClassName (int pc)
{
	static const char* n[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
	return n[((pc % 12) + 12) % 12];
}

namespace {

using Hist = std::array<double, 12>;

double overlap (const Note& n, double from, double to) { return std::max (0.0, std::min (n.end, to) - std::max (n.start, from)); }

/** pitch-class weights in [from, to): sounding time x loudness */
Hist histogram (const std::vector<Note>& notes, double from, double to, double* total = nullptr)
{
	Hist h {};
	double t = 0;
	for (auto& n : notes)
	{
		double o = overlap (n, from, to);
		if (o <= 0)
			continue;
		double w = o * (0.5 + std::clamp (n.velocity, 1, 127) / 254.0);
		h[(size_t)(n.pitch % 12)] += w;
		t += w;
	}
	if (total)
		*total = t;
	return h;
}

struct Template
{
	const char* quality;
	const char* suffix;
	std::vector<int> tones; // intervals above the root; [0] root, then third, fifth, seventh
};

const std::vector<Template>& templates ()
{
	static const std::vector<Template> t = {
	    {"maj", "", {0, 4, 7}},         {"min", "m", {0, 3, 7}},           {"dim", "dim", {0, 3, 6}},
	    {"aug", "aug", {0, 4, 8}},      {"sus4", "sus4", {0, 5, 7}},       {"sus2", "sus2", {0, 2, 7}},
	    {"7", "7", {0, 4, 7, 10}},      {"maj7", "maj7", {0, 4, 7, 11}},   {"m7", "m7", {0, 3, 7, 10}},
	    {"m7b5", "m7b5", {0, 3, 6, 10}}, {"dim7", "dim7", {0, 3, 6, 9}},   {"6", "6", {0, 4, 7, 9}},
	    {"m6", "m6", {0, 3, 7, 9}},
	};
	return t;
}

struct Scored
{
	double score = -1e9, explained = 0;
	int root = 0;
	const Template* t = nullptr;
};

Scored score (const Hist& w, int bassPc, int root, const Template& t)
{
	double in = 0, out = 0, missing = 0;
	std::set<int> tones;
	for (int iv : t.tones)
		tones.insert ((root + iv) % 12);
	for (int pc = 0; pc < 12; ++pc)
		(tones.count (pc) ? in : out) += w[(size_t)pc];
	for (size_t i = 0; i < t.tones.size (); ++i)
	{
		double have = w[(size_t)((root + t.tones[i]) % 12)];
		if (have < 0.04)
			missing += (i == 2 && t.tones.size () == 3) ? 0.04 : 0.16; // a missing fifth is common, a missing third is not
	}
	double s = in - 0.7 * out - missing - 0.02 * (double)(t.tones.size () - 3);
	if (bassPc == root)
		s += 0.06;
	// a seventh or sixth chord must have the added tone clearly, else the triad is the better reading
	return {s, in, root, &t};
}

std::string chordName (int root, const Template& t, int bass)
{
	std::string n = pitchClassName (root) + t.suffix;
	if (bass >= 0 && bass != root)
		n += "/" + pitchClassName (bass);
	return n;
}

// Krumhansl-Kessler key profiles
const double kMajor[12] = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
const double kMinor[12] = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};

double correlation (const Hist& h, const double* profile, int tonic)
{
	double mh = 0, mp = 0;
	for (int i = 0; i < 12; ++i)
	{
		mh += h[(size_t)i];
		mp += profile[i];
	}
	mh /= 12;
	mp /= 12;
	double num = 0, dh = 0, dp = 0;
	for (int i = 0; i < 12; ++i)
	{
		double x = h[(size_t)((i + tonic) % 12)] - mh, y = profile[i] - mp;
		num += x * y;
		dh += x * x;
		dp += y * y;
	}
	return dh > 0 && dp > 0 ? num / std::sqrt (dh * dp) : 0;
}

} // namespace

Chord chordIn (const std::vector<Note>& notes, double from, double to)
{
	Chord c;
	double total = 0;
	Hist w = histogram (notes, from, to, &total);
	if (total <= 1e-9)
	{
		c.why = "no notes sound here";
		return c;
	}
	for (auto& x : w)
		x /= total;
	int distinct = 0;
	for (auto x : w)
		distinct += x >= 0.05;
	// the bass: the lowest note that sounds for a real part of the window (passing low notes do not count)
	int bassPitch = 999;
	for (auto& n : notes)
	{
		double o = overlap (n, from, to);
		if (o >= std::min (0.25 * (to - from), 0.5 * (n.end - n.start)) && o > 0)
			bassPitch = std::min (bassPitch, n.pitch);
	}
	int bassPc = bassPitch < 999 ? bassPitch % 12 : -1;
	if (distinct < 3)
	{
		c.why = distinct == 1 ? "only one pitch class sounds (a single note or octaves)"
		                      : "only two pitch classes sound: an interval, not enough for a chord";
		return c;
	}
	std::vector<Scored> all;
	for (auto& t : templates ())
		for (int r = 0; r < 12; ++r)
			all.push_back (score (w, bassPc, r, t));
	std::sort (all.begin (), all.end (), [] (auto& a, auto& b) { return a.score > b.score; });
	const Scored& best = all[0];
	c.known = true;
	c.root = best.root;
	c.bass = bassPc;
	c.quality = best.t->quality;
	c.name = chordName (best.root, *best.t, bassPc);
	c.explained = std::round (best.explained * 100) / 100;
	double second = all.size () > 1 ? all[1].score : best.score - 1;
	double margin = std::clamp ((best.score - second) * 4.0, 0.0, 0.5);
	c.confidence = std::round (std::clamp (best.explained * (0.5 + margin), 0.0, 1.0) * 100) / 100;
	std::set<std::string> seen {c.name};
	for (size_t i = 1; i < all.size () && c.alternatives.size () < 3; ++i)
	{
		if (best.score - all[i].score > 0.1)
			break;
		std::string n = chordName (all[i].root, *all[i].t, bassPc);
		if (seen.insert (n).second)
			c.alternatives.push_back (n);
	}
	return c;
}

std::string keyEvidence (const std::vector<Note>& notes, double from, double to)
{
	double total = 0;
	Hist h = histogram (notes, from, to, &total);
	int distinct = 0;
	for (auto x : h)
		distinct += total > 0 && x / total >= 0.02;
	double beats = 0;
	for (auto& n : notes)
		beats += overlap (n, from, to);
	if (distinct < 4)
		return "only " + std::to_string (distinct) + " pitch classes: too few to tell a key";
	if (beats < 4)
		return "less than one bar of sounding notes: too little to tell a key";
	return "";
}

std::vector<Key> keysIn (const std::vector<Note>& notes, double from, double to)
{
	return keysOfProfile (histogram (notes, from, to));
}

std::vector<Key> keysOfProfile (const std::array<double, 12>& h)
{
	std::vector<Key> keys;
	for (int t = 0; t < 12; ++t)
	{
		keys.push_back ({pitchClassName (t) + " major", t, false, correlation (h, kMajor, t)});
		keys.push_back ({pitchClassName (t) + " minor", t, true, correlation (h, kMinor, t)});
	}
	std::stable_sort (keys.begin (), keys.end (), [] (auto& a, auto& b) { return a.score > b.score; });
	for (auto& k : keys)
		k.score = std::round (k.score * 1000) / 1000;
	return keys;
}

bool relativeKeys (const Key& a, const Key& b)
{
	if (a.minor == b.minor)
		return false;
	const Key& maj = a.minor ? b : a;
	const Key& min = a.minor ? a : b;
	return (maj.tonic + 9) % 12 == min.tonic;
}

std::string unpitched (const std::vector<Note>& notes)
{
	if (notes.empty ())
		return "";
	int ch10 = 0;
	std::vector<double> lens;
	std::map<int, int> pitches;
	for (auto& n : notes)
	{
		ch10 += n.channel == 10;
		lens.push_back (n.end - n.start);
		++pitches[n.pitch];
	}
	if (ch10 * 10 >= (int)notes.size () * 9)
		return "MIDI channel 10 (drums)";
	std::nth_element (lens.begin (), lens.begin () + (long)lens.size () / 2, lens.end ());
	double median = lens[lens.size () / 2];
	int inDrumMap = 0;
	for (auto& [p, k] : pitches)
		inDrumMap += (p >= 35 && p <= 81) ? k : 0;
	// a drum pattern: short hits on few pitches, the core kit pitches (kick, snare, hi-hat in the GM map) among
	// them, and hits that land together (kick with hi-hat); a staccato bass line has none of the last two
	int core = 0;
	for (int p : {35, 36, 38, 40, 42, 44, 46})
		core += pitches.count (p) ? 1 : 0;
	std::map<long long, std::set<int>> onsets;
	for (auto& n : notes)
		onsets[std::llround (n.start * 48)].insert (n.pitch);
	int together = 0;
	for (auto& [t, ps] : onsets)
		together += ps.size () > 1;
	if (notes.size () >= 8 && median <= 0.15 && pitches.size () <= 8 && inDrumMap * 10 >= (int)notes.size () * 9 && core >= 2 &&
	    together * 5 >= (int)onsets.size ())
		return "short hits on a few repeated drum-map pitches, several at once (drum pattern)";
	return "";
}

double gridPosition (double beat, double grid, const BarStart& barStart, int* slot)
{
	double bar = barStart (beat + 1e-9);
	double k = std::round ((beat - bar) / grid);
	double pos = bar + k * grid;
	// the next bar line is a grid point too (odd meters, grids that do not divide the bar): the nearer one wins
	double next = barStart (beat + grid + 1e-9);
	if (next > bar + 1e-9 && (std::fabs (next - beat) < std::fabs (pos - beat) || pos > next + 1e-9))
		pos = next;
	if (slot)
	{
		double b2 = barStart (pos + 1e-9); // rounding up can land on the next bar's downbeat
		*slot = (int)std::lround ((pos - b2) / grid);
	}
	return pos;
}

static long long key (double pos) { return std::llround (pos * 960.0); }

Groove extractGroove (const std::vector<Hit>& hits, double grid, const BarStart& barStart)
{
	Groove g;
	g.grid = grid;
	std::map<int, std::vector<std::pair<double, int>>> bySlot;
	double sum = 0, sum2 = 0;
	for (auto& h : hits)
	{
		int slot = 0;
		double pos = gridPosition (h.beat, grid, barStart, &slot);
		double off = h.beat - pos;
		auto k = key (pos);
		if (g.exact.count (k)) // two hits on one grid position (a chord, a flam): the earlier one counts
			g.exact[k] = std::min (g.exact[k], off);
		else
			g.exact[k] = off;
		bySlot[slot].push_back ({off, h.velocity});
		sum += off;
		sum2 += off * off;
		++g.hits;
	}
	if (g.hits == 0)
	{
		g.why = "no hits";
		return g;
	}
	g.meanOffset = sum / g.hits;
	g.spread = std::sqrt (std::max (0.0, sum2 / g.hits - g.meanOffset * g.meanOffset));
	double meanSpread = 0;
	for (auto& [slot, v] : bySlot)
	{
		GrooveSlot s;
		s.slot = slot;
		s.hits = (int)v.size ();
		double a = 0, a2 = 0, vel = 0;
		int velN = 0;
		for (auto& [o, ve] : v)
		{
			a += o;
			a2 += o * o;
			if (ve > 0)
				vel += ve, ++velN;
		}
		s.offset = a / s.hits;
		s.spread = std::sqrt (std::max (0.0, a2 / s.hits - s.offset * s.offset));
		s.velocity = velN ? vel / velN : 0;
		meanSpread += s.spread * s.hits;
		g.slots.push_back (s);
	}
	meanSpread /= g.hits;
	// swing: how late the second step of each pair is against the first
	double even = 0, odd = 0;
	int ne = 0, no = 0;
	for (auto& s : g.slots)
		(s.slot % 2 ? odd : even) += s.offset * s.hits, (s.slot % 2 ? no : ne) += s.hits;
	if (ne >= 2 && no >= 2)
	{
		double delay = odd / no - even / ne;
		g.swingPercent = std::round ((grid + delay) / (2 * grid) * 1000) / 10;
		g.swingKnown = true;
	}
	// confidence: enough hits, and hits on the same slot agree with each other
	double amount = std::min (1.0, g.hits / 16.0);
	double agree = std::clamp (1.0 - meanSpread / (grid / 4), 0.0, 1.0);
	g.confidence = g.hits < 4 ? 0 : std::round (amount * (0.3 + 0.7 * agree) * 100) / 100;
	if (g.hits < 4)
		g.why = "fewer than four hits";
	return g;
}

double grooveTarget (double beat, const Groove& g, double strength, const BarStart& barStart, bool* exact)
{
	int slot = 0;
	double pos = gridPosition (beat, g.grid, barStart, &slot);
	double off = std::nan ("");
	auto it = g.exact.find (key (pos));
	if (exact)
		*exact = it != g.exact.end ();
	if (it != g.exact.end ())
		off = it->second;
	else
		for (auto& s : g.slots)
			if (s.slot == slot)
				off = s.offset;
	if (std::isnan (off))
		return off;
	return beat + std::clamp (strength, 0.0, 1.0) * ((pos + off) - beat);
}

Groove grooveForTargets (const std::vector<Hit>& hits, const std::vector<double>& targets, const BarStart& barStart)
{
	auto covered = [&] (const Groove& g) {
		int n = 0;
		for (double t : targets)
			n += !std::isnan (grooveTarget (t, g, 1.0, barStart));
		return n;
	};
	Groove g = extractGroove (hits, 0.25, barStart);
	Groove g8 = extractGroove (hits, 0.5, barStart);
	if (g8.confidence > 0 && (g.confidence <= 0 || covered (g8) > covered (g)))
		return g8;
	return g;
}

} // namespace CubaseMcp::Music
