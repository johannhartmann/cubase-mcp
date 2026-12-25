// SPDX-License-Identifier: Apache-2.0
#include "time_map.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
using json = nlohmann::json;
namespace CubaseMcp::ProjectApi {
namespace {
double timingNumber (const json& event, const char* key)
{
	if (!event.contains (key)) throw std::runtime_error (std::string ("Missing timing value: ") + key);
	const auto& value = event.at (key);
	double number = 0;
	if (value.is_number ()) number = value.get<double> ();
	else if (value.is_string ())
	{
		size_t used = 0;
		auto text = value.get<std::string> ();
		try { number = std::stod (text, &used); }
		catch (const std::exception&) { throw std::runtime_error (std::string ("Invalid timing value: ") + key); }
		if (used != text.size ()) throw std::runtime_error (std::string ("Invalid timing value: ") + key);
	}
	else throw std::runtime_error (std::string ("Invalid timing value: ") + key);
	if (!std::isfinite (number)) throw std::runtime_error (std::string ("Non-finite timing value: ") + key);
	return number;
}
}
TimeMap TimeMap::fromCubase (const json& tempoResp, const json& sigResp)
{
	TimeMap m;
	auto events = [] (const json& r, const char* name) {
		json ev = json::array ();
		if (!r.is_object () || !r.contains ("response") || !r["response"].is_object () ||
		    !r["response"].contains ("track") || !r["response"]["track"].is_array ())
			throw std::runtime_error (std::string ("Cannot read project timing: missing ") + name + " track");
		for (const auto& track : r["response"]["track"])
		{
			if (!track.is_object () || !track.contains ("events") || !track["events"].is_array ())
				throw std::runtime_error (std::string ("Cannot read project timing: invalid ") + name + " events");
			for (const auto& event : track["events"]) ev.push_back (event);
		}
		if (ev.empty ()) throw std::runtime_error (std::string ("Cannot read project timing: empty ") + name + " track");
		return ev;
	};
	for (auto& e : events (tempoResp, "tempo"))
	{
		double bpm = timingNumber (e, "tempo");
		if (!(bpm > 0))
			throw std::runtime_error ("Invalid project tempo: BPM must be positive");
		m.tempi.push_back ({timingNumber (e, "start_time"), bpm, 0, e.value ("ramp", false) == true});
	}
	std::sort (m.tempi.begin (), m.tempi.end (), [] (auto& a, auto& b) { return a.sec < b.sec; });
	if (m.tempi.front ().sec > 0)
		throw std::runtime_error ("Cannot read project timing: tempo at project start is unknown");
	m.tempi.front ().ramp = false;
	for (size_t i = 1; i < m.tempi.size (); ++i)
	{
		auto& a = m.tempi[i - 1];
		auto& b = m.tempi[i];
		double T = b.sec - a.sec, d = b.bpm - a.bpm;
		// a ramp changes the tempo linearly over the beats: t(x) = 60 B / d * ln (1 + d x / (B bpm0)), so the
		// segment spans B = T d / (60 ln (bpm1 / bpm0)) beats
		b.beat = a.beat + (b.ramp && std::fabs (d) > 1e-9 ? T * d / (60.0 * std::log (b.bpm / a.bpm)) : T * a.bpm / 60.0);
	}

	for (auto& e : events (sigResp, "time signature"))
	{
		double numerator = timingNumber (e, "numerator"), denominator = timingNumber (e, "denominator");
		if (numerator <= 0 || denominator <= 0 || numerator > 1024 || denominator > 1024 ||
		    std::floor (numerator) != numerator || std::floor (denominator) != denominator)
			throw std::runtime_error ("Invalid project time signature");
		int n = (int)numerator, d = (int)denominator;
		// Signature anchors and formatted positions must use the same tick
		// grid. A tempo ramp can put the anchor a fraction of a tick late.
		double beat = m.secondsToBeats (timingNumber (e, "start_time"));
		m.sigs.push_back ({std::round (beat * 480.0) / 480.0, n, d, 0});
	}
	std::sort (m.sigs.begin (), m.sigs.end (), [] (auto& a, auto& b) { return a.beat < b.beat; });
	if (m.sigs.front ().beat > 1e-9)
		throw std::runtime_error ("Cannot read project timing: signature at project start is unknown");
	for (size_t i = 1; i < m.sigs.size (); ++i)
	{
		double len = m.sigs[i - 1].num * 4.0 / m.sigs[i - 1].den;
		m.sigs[i].bar = std::round (m.sigs[i - 1].bar + (m.sigs[i].beat - m.sigs[i - 1].beat) / len);
	}
	return m;
}

double TimeMap::secondsToBeats (double s) const
{
	size_t i = 0;
	for (size_t k = 0; k < tempi.size (); ++k)
		if (tempi[k].sec <= s)
			i = k;
	const Tempo& t = tempi[i];
	if (i + 1 < tempi.size () && tempi[i + 1].ramp && s >= t.sec)
	{
		const Tempo& n = tempi[i + 1];
		double d = n.bpm - t.bpm, B = n.beat - t.beat;
		if (std::fabs (d) > 1e-9 && B > 0)
			return t.beat + B * t.bpm / d * (std::exp ((s - t.sec) * d / (60.0 * B)) - 1.0);
	}
	return t.beat + (s - t.sec) * t.bpm / 60.0;
}

double TimeMap::beatsToSeconds (double b) const
{
	size_t i = 0;
	for (size_t k = 0; k < tempi.size (); ++k)
		if (tempi[k].beat <= b)
			i = k;
	const Tempo& t = tempi[i];
	if (i + 1 < tempi.size () && tempi[i + 1].ramp && b >= t.beat)
	{
		const Tempo& n = tempi[i + 1];
		double d = n.bpm - t.bpm, B = n.beat - t.beat;
		if (std::fabs (d) > 1e-9 && B > 0)
			return t.sec + 60.0 * B / d * std::log (1.0 + d * (b - t.beat) / (B * t.bpm));
	}
	return t.sec + (b - t.beat) * 60.0 / t.bpm;
}

const TimeMap::Sig& TimeMap::sigAtBeats (double b) const
{
	const Sig* s = &sigs.front ();
	for (auto& x : sigs)
		if (x.beat <= b + 1e-9)
			s = &x;
	return *s;
}

double TimeMap::barLengthBeats (double beats) const
{
	auto& s = sigAtBeats (beats);
	return s.num * 4.0 / s.den;
}

double TimeMap::barStartBeats (double beats) const
{
	auto& s = sigAtBeats (beats);
	double len = s.num * 4.0 / s.den;
	return s.beat + std::floor ((beats - s.beat) / len + 1e-9) * len;
}

std::string TimeMap::format (double seconds) const
{
	// to the nearest tick (1/480 beat) first: Cubase stores tempi as floats (100 bpm reads 99.999992), so a
	// position on a bar line can come back a hair early and would print as the last tick of the bar before
	double b = std::round (secondsToBeats (seconds) * 480.0) / 480.0;
	auto& s = sigAtBeats (b);
	double len = s.num * 4.0 / s.den;
	double rel = b - s.beat;
	double barsIn = std::floor (rel / len + 1e-9);
	double rem = rel - barsIn * len;
	double unit = 4.0 / s.den;
	double beatIdx = std::floor (rem / unit + 1e-9);
	double rem2 = rem - beatIdx * unit;
	double six = std::floor (rem2 / 0.25 + 1e-9);
	int ticks = (int)std::lround ((rem2 - six * 0.25) / 0.25 * 120.0);
	if (ticks >= 120)
		ticks = 119;
	char buf[64];
	snprintf (buf, sizeof (buf), "%d.%d.%d.%d", (int)(s.bar + barsIn) + 1, (int)beatIdx + 1, (int)six + 1, ticks);
	return buf;
}

double TimeMap::barToBeats (double bar, double beat, double sixteenth, double tick) const
{
	double b0 = bar - 1.0; // 0-based bar
	const Sig* s = &sigs.front ();
	for (auto& x : sigs)
		if (x.bar <= b0 + 1e-9)
			s = &x;
	double len = s->num * 4.0 / s->den;
	return s->beat + (b0 - s->bar) * len + (beat - 1) * (4.0 / s->den) + (sixteenth - 1) * 0.25 + tick / 480.0;
}

/** a position in seconds, finite and within about eleven days of the project start (beyond that it is a mistake) */
double TimeMap::parsePosition (const json& v) const
{
	double t = parsePositionRaw (v);
	if (!std::isfinite (t) || std::fabs (t) > 1e6)
		throw std::runtime_error ("position out of range: " + v.dump (-1, ' ', false, json::error_handler_t::replace));
	return t;
}

double TimeMap::parsePositionRaw (const json& v) const
{
	if (v.is_number ())
		return beatsToSeconds (barToBeats (v.get<double> ()));
	if (!v.is_string ())
		throw std::runtime_error ("position must be a bar number, \"bar.beat.sixteenth.tick\" or \"<seconds>s\"");
	std::string s = v.get<std::string> ();
	s.erase (std::remove (s.begin (), s.end (), ' '), s.end ());
	if (s.empty ())
		throw std::runtime_error ("empty position");
	if (s.back () == 's')
		return std::stod (s.substr (0, s.size () - 1));
	double parts[4] = {1, 1, 1, 0};
	int n = 0;
	size_t start = 0;
	while (n < 4)
	{
		size_t dot = s.find ('.', start);
		std::string p = s.substr (start, dot == std::string::npos ? std::string::npos : dot - start);
		if (p.empty ())
			throw std::runtime_error ("bad position '" + s + "'");
		parts[n++] = std::stod (p);
		if (dot == std::string::npos)
			break;
		start = dot + 1;
	}
	if (n >= 2)
	{ // "2.5" is bar 2 beat 5, not half-way through bar 2: a beat the bar does not have is a mistake, not a carry
		const Sig* g = &sigs.front ();
		for (auto& x : sigs)
			if (x.bar <= parts[0] - 1.0 + 1e-9)
				g = &x;
		double sixteenths = std::max (1.0, 16.0 / g->den);
		auto bad = [&] (const std::string& what) {
			throw std::runtime_error ("bad position '" + s + "': " + what + " (bar.beat.sixteenth.tick, counted from 1, tick 0-119; " +
			                          "a fraction of a bar is a number, e.g. 2.5)");
		};
		if (parts[1] < 1 || parts[1] >= g->num + 1)
			bad ("bar " + std::to_string ((int)parts[0]) + " has beats 1-" + std::to_string (g->num) + " (" + std::to_string (g->num) + "/" + std::to_string (g->den) + ")");
		if (n >= 3 && (parts[2] < 1 || parts[2] >= sixteenths + 1))
			bad ("a beat has sixteenths 1-" + std::to_string ((int)sixteenths));
		if (n >= 4 && (parts[3] < 0 || parts[3] >= 120))
			bad ("tick out of range");
	}
	return beatsToSeconds (barToBeats (parts[0], parts[1], parts[2], parts[3]));
}

/** The tempo and time signatures from a beat on into a file whose notes and end are set. Returns the number of ramps. */
int TimeMap::writeTo (MidiFile::File& f, double fromB) const
{
	const double endB = fromB + f.end;
	int ramps = 0;
	for (size_t i = 0; i < tempi.size (); ++i)
	{
		const bool last = i + 1 == tempi.size ();
		const double a = i ? std::max (fromB, tempi[i].beat) : fromB, b = last ? std::max (endB, a + 1) : std::min (endB, tempi[i + 1].beat);
		if (b <= a + 1e-9 || (i && tempi[i].beat >= endB))
			continue;
		if (last || !tempi[i + 1].ramp)
		{
			f.tempi.push_back ({a - fromB, tempi[i].bpm});
			continue;
		}
		++ramps; // a MIDI file has no ramps: steps of a sixteenth that take exactly as long
		const int steps = (int)std::clamp (std::ceil ((b - a) * 4 - 1e-6), 1.0, 4096.0);
		for (int k = 0; k < steps; ++k)
		{
			const double x = a + (b - a) * k / steps, y = a + (b - a) * (k + 1) / steps;
			f.tempi.push_back ({x - fromB, 60.0 * (y - x) / (beatsToSeconds (y) - beatsToSeconds (x))});
		}
	}
	if (f.tempi.empty () || f.tempi.front ().beat > 1e-9)
	{ // a range of no length (only controllers at its start): the file still starts with the tempo there
		const double e = 1e-3;
		f.tempi.insert (f.tempi.begin (), {0.0, 60.0 * e / (beatsToSeconds (fromB + e) - beatsToSeconds (fromB))});
	}
	const auto& first = sigAtBeats (fromB);
	f.signatures.push_back ({0, first.num, first.den});
	for (auto& g : sigs)
		if (g.beat > fromB + 1e-9 && g.beat < endB)
			f.signatures.push_back ({g.beat - fromB, g.num, g.den});
	return ramps;
}

json TimeMap::describe () const
{
	json t = json::array (), g = json::array ();
	for (auto& x : tempi)
	{
		json e = {{"at", format (x.sec)}, {"bpm", x.bpm}};
		if (x.ramp)
			e["ramp"] = true; // the tempo changes gradually from the event before to this one
		t.push_back (e);
	}
	for (auto& x : sigs)
		g.push_back ({{"bar", (int)x.bar + 1}, {"signature", std::to_string (x.num) + "/" + std::to_string (x.den)}});
	return {{"tempo", t}, {"time_signature", g}};
}

}
