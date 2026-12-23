// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Reads Standard MIDI Files (.mid, also in a RIFF "RMID" wrapper) for import_midi and writes them for export_midi.
// No Cubase, no Apple dependencies. A file to read is untrusted input: every length is checked against what is there, and what cannot be read is refused.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CubaseMcp {
namespace MidiFile {

constexpr size_t kMaxFileBytes = 16u << 20;
constexpr size_t kMaxFileTracks = 1024;   // track chunks read from one file
constexpr size_t kMaxFileEvents = 500000; // notes and controller events read from one file (an import takes far fewer)

struct Note { double beat = 0, length = 0; int pitch = 60, velocity = 100, channel = 0; bool unended = false; }; // beats: quarter notes from the file's start
enum class CtlType { CC, PitchBend, Aftertouch, PolyPressure, Program };
struct Ctl
{
	double beat = 0;
	CtlType type = CtlType::CC;
	int controller = 0; // CC number, or the pitch of a poly pressure
	int value = 0;      // pitch bend -8192..8191, otherwise 0..127
	int channel = 0;    // 0..15
};
struct Tempo { double beat = 0, bpm = 120; };
struct Signature { double beat = 0; int num = 4, den = 4; };

// Compare both ends of a half-open range at the same precision. Cubase
// round-trips musical positions through floating-point seconds.
constexpr double kPositionSlackS = 1e-4;
inline bool inRange (double at, double first, double end)
{
	return at >= first - kPositionSlackS && at < end - kPositionSlackS;
}

struct Track
{
	int index = 0; // as the preview and 'file_tracks' count them, from 1
	std::string name;
	std::vector<Note> notes; // by start
	std::vector<Ctl> ctls;   // in the file's order (bank select before its program change)
	double end = 0;          // end of the last note or controller, beats
	int unended = 0;         // notes without a note-off, closed at the end of their track
	std::set<int> channels;  // 0..15
	std::vector<std::pair<double, std::string>> lyrics; // beat, UTF-8 syllable (once per onset)
};

struct File
{
	int format = 0, ppq = 480;
	std::vector<Track> tracks; // only those with notes or controllers
	std::vector<Tempo> tempi;
	std::vector<Signature> signatures;
	int lyricsSkipped = 0;
	int sysex = 0;             // SysEx messages left out
	double end = 0;
};

/** Text of a meta event as valid UTF-8 without control characters: files carry UTF-8 or Latin-1. */
inline std::string cleanText (const std::string& in, size_t limit = 120)
{
	auto valid = [&] {
		for (size_t i = 0; i < in.size ();)
		{
			unsigned char c = (unsigned char)in[i];
			int n = c < 0x80 ? 0 : (c >= 0xC2 && c <= 0xDF) ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
			if (n < 0 || i + (size_t)n >= in.size ())
				return false;
			for (int k = 1; k <= n; ++k)
				if (((unsigned char)in[i + k] & 0xC0) != 0x80)
					return false;
			if (n > 1)
			{ // overlong forms, surrogates and beyond U+10FFFF
				unsigned char d = (unsigned char)in[i + 1];
				if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d > 0x9F) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d > 0x8F))
					return false;
			}
			i += (size_t)n + 1;
		}
		return true;
	};
	const bool utf8 = valid ();
	std::string out;
	for (char ch : in)
	{
		unsigned char c = (unsigned char)ch;
		if (c < 0x20 || c == 0x7F)
			continue;
		if (utf8 || c < 0x80)
			out += ch;
		else if (c >= 0xA0)
		{
			out += (char)(0xC0 | (c >> 6));
			out += (char)(0x80 | (c & 0x3F));
		}
	}
	size_t a = out.find_first_not_of (' '), b = out.find_last_not_of (' ');
	out = a == std::string::npos ? "" : out.substr (a, b - a + 1);
	if (out.size () > limit)
	{
		size_t n = limit;
		while (n && ((unsigned char)out[n] & 0xC0) == 0x80)
			--n;
		out.resize (n);
	}
	return out;
}

class Reader
{
public:
	Reader (const uint8_t* d, size_t n) : p (d), end (d + n) {}
	size_t left () const { return (size_t)(end - p); }
	uint8_t byte ()
	{
		if (p == end)
			throw std::runtime_error ("damaged MIDI file: it ends in the middle of an event");
		return *p++;
	}
	uint8_t data ()
	{
		uint8_t b = byte ();
		if (b & 0x80)
			throw std::runtime_error ("damaged MIDI file: a status byte where data belongs");
		return b;
	}
	uint32_t be (int n)
	{
		uint32_t v = 0;
		while (n--)
			v = (v << 8) | byte ();
		return v;
	}
	uint32_t varlen ()
	{
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i)
		{
			uint8_t b = byte ();
			v = (v << 7) | (b & 0x7F);
			if (!(b & 0x80))
				return v;
		}
		throw std::runtime_error ("damaged MIDI file: bad length value");
	}
	const uint8_t* take (size_t n)
	{
		if (n > left ())
			throw std::runtime_error ("damaged MIDI file: a block is longer than the file");
		const uint8_t* r = p;
		p += n;
		return r;
	}

private:
	const uint8_t *p, *end;
};

/** Parse a whole file. Throws std::runtime_error with a reason a user understands. */
inline File parse (const uint8_t* data, size_t size)
{
	if (size >= 12 && !memcmp (data, "RIFF", 4) && !memcmp (data + 8, "RMID", 4))
	{ // the MIDI file is the wrapper's "data" chunk
		Reader r (data + 12, size - 12);
		for (;;)
		{
			if (r.left () < 8)
				throw std::runtime_error ("damaged MIDI file: RIFF wrapper without MIDI data");
			const uint8_t* h = r.take (8);
			size_t n = h[4] | (h[5] << 8) | (h[6] << 16) | ((size_t)h[7] << 24);
			const uint8_t* body = r.take (n);
			if (!memcmp (h, "data", 4))
			{
				if (n >= 4 && !memcmp (body, "RIFF", 4))
					throw std::runtime_error ("damaged MIDI file: nested RIFF wrapper");
				return parse (body, n);
			}
			if ((n & 1) && r.left ())
				r.take (1);
		}
	}
	if (size < 14 || memcmp (data, "MThd", 4))
		throw std::runtime_error ("not a Standard MIDI File");
	Reader r (data + 4, size - 4);
	const uint32_t hlen = r.be (4);
	if (hlen < 6)
		throw std::runtime_error ("damaged MIDI file: bad header");
	File f;
	f.format = (int)r.be (2);
	r.be (2); // the number of tracks: the chunks that are there count
	const uint32_t division = r.be (2);
	r.take (hlen - 6);
	if (f.format > 1)
		throw std::runtime_error ("MIDI file format " + std::to_string (f.format) + " (independent patterns) is not supported; save it as format 0 or 1");
	if (division & 0x8000)
		throw std::runtime_error ("this MIDI file counts in film frames (SMPTE), not in beats; export it with beats (PPQ)");
	if (division == 0)
		throw std::runtime_error ("damaged MIDI file: no time resolution");
	f.ppq = (int)division;
	const double ppq = division;

	std::map<double, double> tempi;
	std::map<double, std::pair<int, int>> sigs;
	std::vector<Track> raw;
	bool any = false;
	size_t events = 0; // notes and controllers of all tracks: bounded while reading, not only after
	while (r.left () >= 8)
	{
		const uint8_t* id = r.take (4);
		size_t n = r.be (4);
		if (n > r.left ())
			n = r.left (); // some programs write a wrong length for the last track: what is there is read
		const uint8_t* body = r.take (n);
		if (memcmp (id, "MTrk", 4))
			continue; // unknown chunks are skipped, as the standard asks
		any = true;
		if (raw.size () >= kMaxFileTracks)
			throw std::runtime_error ("the MIDI file has more than " + std::to_string (kMaxFileTracks) + " tracks; that many are not imported");
		Reader t (body, n);
		Track tr;
		uint64_t tick = 0;
		uint8_t status = 0;
		std::map<int, std::deque<size_t>> open; // channel << 7 | pitch -> sounding notes, oldest first
		std::vector<uint64_t> startTick;
		bool ended = false;
		while (!ended && t.left ())
		{
			tick += t.varlen ();
			const double beat = (double)tick / ppq;
			uint8_t b = t.byte ();
			if (b == 0xFF)
			{
				const uint8_t type = t.byte ();
				const size_t len = t.varlen ();
				const uint8_t* m = t.take (len);
				if (type == 0x2F)
					ended = true;
				else if (type == 0x03 && tr.name.empty ())
					tr.name = cleanText (std::string ((const char*)m, len));
				else if (type == 0x05)
				{
					if (++events > kMaxFileEvents)
						throw std::runtime_error ("too many MIDI events including lyrics");
					auto word = cleanText (std::string ((const char*)m, len), 202);
					if (word.find_first_not_of ('-') == std::string::npos || word.find (' ') != std::string::npos ||
					    word.size () > 200 + size_t (word.back () == '-'))
						++f.lyricsSkipped;
					else
						tr.lyrics.emplace_back (beat, std::move (word));
				}
				else if (type == 0x51 && len >= 3)
				{
					const uint32_t us = ((uint32_t)m[0] << 16) | (m[1] << 8) | m[2];
					if (us)
						tempi[beat] = 60000000.0 / us;
				}
				else if (type == 0x58 && len >= 2)
				{
					if (m[0] < 1 || m[1] > 5)
						continue; // not a time signature
					sigs[beat] = {m[0], 1 << m[1]};
				}
				continue;
			}
			if (b == 0xF0 || b == 0xF7)
			{
				t.take (t.varlen ());
				++f.sysex;
				continue;
			}
			if (b > 0xEF)
				throw std::runtime_error ("damaged MIDI file: unexpected status byte");
			uint8_t d1;
			if (b & 0x80)
				status = b, d1 = t.data ();
			else if (status)
				d1 = b; // running status
			else
				throw std::runtime_error ("damaged MIDI file: data without a status byte");
			if (++events > kMaxFileEvents)
				throw std::runtime_error ("the MIDI file has more than " + std::to_string (kMaxFileEvents) + " notes and controller events; that many are not imported");
			const int kind = status & 0xF0, ch = status & 0x0F;
			const uint8_t d2 = kind == 0xC0 || kind == 0xD0 ? 0 : t.data ();
			const int key = (ch << 7) | d1;
			if (kind == 0x90 && d2)
			{
				Note x;
				x.beat = beat, x.pitch = d1, x.velocity = d2, x.channel = ch;
				open[key].push_back (tr.notes.size ());
				startTick.push_back (tick);
				tr.notes.push_back (x);
			}
			else if (kind == 0x80 || kind == 0x90)
			{
				auto& o = open[key];
				if (!o.empty ())
				{
					tr.notes[o.front ()].length = (double)std::max<uint64_t> (1, tick - startTick[o.front ()]) / ppq;
					o.pop_front ();
				}
			}
			else
			{
				Ctl c;
				c.beat = beat, c.channel = ch;
				switch (kind)
				{
					case 0xA0: c.type = CtlType::PolyPressure, c.controller = d1, c.value = d2; break;
					case 0xB0: c.type = CtlType::CC, c.controller = d1, c.value = d2; break;
					case 0xC0: c.type = CtlType::Program, c.value = d1; break;
					case 0xD0: c.type = CtlType::Aftertouch, c.value = d1; break;
					default: c.type = CtlType::PitchBend, c.value = ((d2 << 7) | d1) - 8192; break;
				}
				tr.ctls.push_back (c);
			}
		}
		for (auto& [key, o] : open)
			for (size_t i : o)
			{
				tr.notes[i].length = (double)std::max<uint64_t> (1, tick - startTick[i]) / ppq;
				tr.notes[i].unended = true;
			}
		raw.push_back (std::move (tr));
	}
	if (!any)
		throw std::runtime_error ("damaged MIDI file: no tracks");

	for (auto& [b, v] : tempi)
		f.tempi.push_back ({b, v});
	for (auto& [b, v] : sigs)
		f.signatures.push_back ({b, v.first, v.second});

	auto add = [&] (Track&& t) {
		if (t.notes.empty () && t.ctls.empty ())
			return; // a conductor track: its tempo and time signatures are kept above
		for (auto& n : t.notes)
			t.end = std::max (t.end, n.beat + n.length), t.channels.insert (n.channel), t.unended += n.unended;
		for (auto& c : t.ctls)
			t.end = std::max (t.end, c.beat), t.channels.insert (c.channel);
		t.index = (int)f.tracks.size () + 1;
		f.end = std::max (f.end, t.end);
		f.tracks.push_back (std::move (t));
	};
	for (auto& t : raw)
	{
		std::set<int> chans;
		for (auto& n : t.notes)
			chans.insert (n.channel);
		for (auto& c : t.ctls)
			chans.insert (c.channel);
		// Lyric events have no channel. Resolve by tick after reading all note-ons,
		// before splitting format 0. Never duplicate a syllable across channels.
		const bool split = f.format == 0 && chans.size () > 1;
		std::map<int, decltype (t.lyrics)> byChannel;
		if (!t.lyrics.empty ())
		{
			std::map<double, int> onsets;
			for (auto& n : t.notes)
			{
				auto entry = onsets.emplace (n.beat, n.channel);
				if (split && entry.first->second != n.channel)
					entry.first->second = -1;
			}
			for (auto& l : t.lyrics)
			{
				auto it = onsets.find (l.first);
				if (it == onsets.end () || it->second < 0)
					++f.lyricsSkipped;
				else
				{
					byChannel[split ? it->second : 0].push_back (std::move (l));
					onsets.erase (it);
				}
			}
			t.lyrics = split ? decltype (t.lyrics) {} : std::move (byChannel[0]);
		}
		if (split)
		{ // format 0 keeps every instrument in one track, told apart by channel
			for (int ch : chans)
			{
				Track x;
				x.lyrics = std::move (byChannel[ch]);
				x.name = (t.name.empty () ? "" : t.name + " ") + std::string ("Ch ") + std::to_string (ch + 1);
				for (auto& n : t.notes)
					if (n.channel == ch)
						x.notes.push_back (n);
				for (auto& c : t.ctls)
					if (c.channel == ch)
						x.ctls.push_back (c);
				add (std::move (x));
			}
		}
		else
			add (std::move (t));
	}
	return f;
}

/** The tempo map to write for an import: the standard's 120 bpm up to a first change that comes later, and no
 *  repeated values. Empty when the file has no tempo at all. */
inline std::vector<Tempo> tempoPlan (const File& f)
{
	std::vector<Tempo> out;
	if (f.tempi.empty ())
		return out;
	if (f.tempi.front ().beat > 1e-9)
		out.push_back ({0, 120});
	for (auto& t : f.tempi)
		if (out.empty () || out.back ().bpm != t.bpm)
			out.push_back (t);
	return out;
}

/** The time signatures to write, with the standard's 4/4 up to a first change that comes later. A change that is not
 *  on a bar line of the file's own signatures cannot stand in Cubase: refused. Empty when the file has none. */
inline std::vector<Signature> signaturePlan (const File& f)
{
	std::vector<Signature> out;
	if (f.signatures.empty ())
		return out;
	if (f.signatures.front ().beat > 1e-9)
		out.push_back ({0, 4, 4});
	for (auto& s : f.signatures)
	{
		if (!out.empty ())
		{
			const double bars = (s.beat - out.back ().beat) / (out.back ().num * 4.0 / out.back ().den);
			if (std::fabs (bars - std::round (bars)) > 1e-6)
				throw std::runtime_error ("the file changes the time signature in the middle of a bar, which Cubase cannot hold; import it without 'tempo'");
			if (out.back ().num == s.num && out.back ().den == s.den)
				continue;
		}
		out.push_back (s);
	}
	return out;
}

constexpr int kWritePpq = 480; // Cubase's own resolution

/** A format 1 file at 480 ticks per quarter note: a conductor track with the name, tempo and time signatures, then one
 *  track per Track with its notes and controllers. Each track ends at f.end at the earliest. */
inline std::string write (const File& f, const std::string& name)
{
	using Event = std::pair<std::pair<uint64_t, int>, std::string>; // (tick, order within the tick), bytes
	auto be = [] (uint64_t v, int n) { std::string s; while (n--) s += (char)((v >> (8 * n)) & 0xFF); return s; };
	auto varlen = [] (uint64_t v) {
		if (v >= (1u << 28))
			throw std::runtime_error ("the range is too long for a MIDI file");
		std::string s (1, (char)(v & 0x7F));
		while (v >>= 7)
			s.insert (s.begin (), (char)(0x80 | (v & 0x7F)));
		return s;
	};
	auto tickOf = [] (double beat) { return (uint64_t)std::llround (std::max (0.0, beat) * kWritePpq); };
	auto meta = [&] (int type, const std::string& d) { return std::string ("\xFF") + (char)type + varlen (d.size ()) + d; };
	if (f.tracks.size () + 1 > 0xFFFF)
		throw std::runtime_error ("a MIDI file holds at most 65534 tracks: export fewer tracks");
	std::string out = "MThd" + be (6, 4) + be (1, 2) + be (f.tracks.size () + 1, 2) + be (kWritePpq, 2);
	auto chunk = [&] (const std::string& title, std::vector<Event>& ev) {
		std::stable_sort (ev.begin (), ev.end (), [] (const Event& a, const Event& b) { return a.first < b.first; });
		std::string body = varlen (0) + meta (0x03, cleanText (title));
		uint64_t at = 0;
		for (auto& [when, bytes] : ev)
			body += varlen (when.first - at) + bytes, at = when.first;
		body += varlen (std::max (at, tickOf (f.end)) - at) + meta (0x2F, "");
		out += "MTrk" + be (body.size (), 4) + body;
		if (out.size () > kMaxFileBytes) // stop as soon as it is too large, not after building all of it
			throw std::runtime_error ("the MIDI file would be larger than 16 MB: export fewer tracks or a shorter range");
	};
	std::vector<Event> ev;
	for (auto& s : f.signatures)
	{
		int power = 0;
		while ((1 << power) < s.den)
			++power;
		ev.push_back ({{tickOf (s.beat), 0}, meta (0x58, std::string ({(char)s.num, (char)power, 24, 8}))});
	}
	for (auto& t : f.tempi)
		ev.push_back ({{tickOf (t.beat), 1}, meta (0x51, be ((uint64_t)std::clamp (60000000.0 / t.bpm + 0.5, 1.0, 16777215.0), 3))});
	chunk (name, ev);
	for (auto& t : f.tracks)
	{
		ev.clear ();
		for (auto& c : t.ctls)
		{
			std::string b;
			switch (c.type)
			{
				case CtlType::PolyPressure: b = {(char)(0xA0 | c.channel), (char)(c.controller & 0x7F), (char)(c.value & 0x7F)}; break;
				case CtlType::CC: b = {(char)(0xB0 | c.channel), (char)(c.controller & 0x7F), (char)(c.value & 0x7F)}; break;
				case CtlType::Program: b = {(char)(0xC0 | c.channel), (char)(c.value & 0x7F)}; break;
				case CtlType::Aftertouch: b = {(char)(0xD0 | c.channel), (char)(c.value & 0x7F)}; break;
				case CtlType::PitchBend:
				{
					const int v = std::clamp (c.value, -8192, 8191) + 8192;
					b = {(char)(0xE0 | c.channel), (char)(v & 0x7F), (char)(v >> 7)};
					break;
				}
			}
			ev.push_back ({{tickOf (c.beat), 1}, b});
		}
		for (const auto& lyric : t.lyrics)
			ev.push_back ({{tickOf (lyric.first), 1}, meta (0x05, lyric.second)});
		for (auto& n : t.notes)
		{ // within a tick: ends, controllers and lyrics, then starts
			const uint64_t a = tickOf (n.beat), b = std::max (a + 1, tickOf (n.beat + n.length));
			ev.push_back ({{a, 2}, {(char)(0x90 | n.channel), (char)(n.pitch & 0x7F), (char)std::clamp (n.velocity, 1, 127)}});
			ev.push_back ({{b, 0}, {(char)(0x80 | n.channel), (char)(n.pitch & 0x7F), 64}});
		}
		chunk (t.name, ev);
	}
	if (out.size () > kMaxFileBytes)
		throw std::runtime_error ("the MIDI file would be larger than 16 MB: export fewer tracks or a shorter range");
	return out;
}

/** Notes that start while one of the same pitch and channel still sounds: a MIDI file cannot say which of the two an
 *  end belongs to. */
inline int overlaps (const Track& t)
{
	std::vector<const Note*> v;
	for (auto& n : t.notes)
		v.push_back (&n);
	std::sort (v.begin (), v.end (), [] (auto a, auto b) { return a->beat < b->beat; });
	std::map<int, double> until;
	int count = 0;
	for (auto n : v)
	{
		double& u = until[(n->channel << 7) | n->pitch];
		count += n->beat < u - 0.5 / kWritePpq;
		u = std::max (u, n->beat + n->length);
	}
	return count;
}

} // namespace MidiFile
} // namespace CubaseMcp
