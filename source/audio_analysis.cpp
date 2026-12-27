// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "audio_analysis.h"
#include "music_analysis.h"

#include <algorithm>
#include <bitset>
#include <cctype>
#include <map>
#include <cmath>
#include <complex>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

using json = nlohmann::json;

namespace CubaseMcp::Audio {

//------------------------------------------------------------------------
// Reading
//------------------------------------------------------------------------
namespace {

uint32_t le32 (const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
uint16_t le16 (const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t be32 (const unsigned char* p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
uint16_t be16 (const unsigned char* p) { return (uint16_t)((p[0] << 8) | p[1]); }

enum class Enc { Int, UInt8, Float };

struct Format
{
	int channels = 0, bytes = 0; // bytes per sample
	bool wave = false;
	double rate = 0;
	Enc enc = Enc::Int;
	bool bigEndian = false;
	uint32_t mask = 0; // dwChannelMask of WAVE_FORMAT_EXTENSIBLE
	uint64_t dataOffset = 0, dataSize = 0;
	bool haveFmt = false, haveData = false;
};

constexpr uint64_t kMaxDataBytes = 1ull << 31; // 2 GiB of sample data

double extended80 (const unsigned char* b)
{
	int exp = ((b[0] & 0x7F) << 8) | b[1];
	uint64_t mant = 0;
	for (int i = 0; i < 8; ++i)
		mant = (mant << 8) | b[2 + i];
	return ldexp ((double)mant, exp - 16383 - 63);
}

struct File
{
	FILE* f;
#ifdef _WIN32
	explicit File (const std::string& p) : f (_wfopen (std::filesystem::u8path (p).c_str (), L"rb")) {}
#else
	explicit File (const std::string& p) : f (fopen (p.c_str (), "rb")) {}
#endif
	~File ()
	{
		if (f)
			fclose (f);
	}
};

int64_t tellFile (FILE* f) {
#ifdef _WIN32
    return _ftelli64 (f);
#else
    return ftello (f);
#endif
}
int seekFile (FILE* f, int64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64 (f, offset, origin);
#else
    return fseeko (f, offset, origin);
#endif
}

Format parseHeader (FILE* f, const std::string& path)
{
	unsigned char hdr[12];
	if (fread (hdr, 1, 12, f) != 12)
		throw std::runtime_error ("not an audio file: " + path);
	bool riff = !memcmp (hdr, "RIFF", 4) || !memcmp (hdr, "RF64", 4);
	bool aiff = !memcmp (hdr, "FORM", 4) && (!memcmp (hdr + 8, "AIFF", 4) || !memcmp (hdr + 8, "AIFC", 4));
	bool aifc = aiff && !memcmp (hdr + 8, "AIFC", 4);
	if (!(riff && !memcmp (hdr + 8, "WAVE", 4)) && !aiff)
		throw std::runtime_error ("unsupported file type (WAV or AIFF expected): " + path);

	Format fm;
	fm.wave = riff;
	fm.bigEndian = aiff;
	uint64_t ds64Data = 0;
	int bits = 0;
	unsigned char ch[8];
	while (fread (ch, 1, 8, f) == 8)
	{
		uint32_t size = riff ? le32 (ch + 4) : be32 (ch + 4);
		int64_t pos = tellFile (f);
		if (riff && !memcmp (ch, "ds64", 4))
		{
			unsigned char b[16];
			if (fread (b, 1, 16, f) == 16)
				ds64Data = (uint64_t)le32 (b + 8) | ((uint64_t)le32 (b + 12) << 32);
		}
		else if (riff && !memcmp (ch, "fmt ", 4))
		{
			unsigned char b[40] = {};
			const auto need = std::min<uint32_t> (size, 40);
			if (need < 16 || fread (b, 1, need, f) != need)
				break;
			int tag = le16 (b);
			fm.channels = le16 (b + 2);
			fm.rate = le32 (b + 4);
			int blockAlign = le16 (b + 12);
			bits = le16 (b + 14);
			if (tag == 0xFFFE)
			{
				static const unsigned char suffix[] = {0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
				if (size < 40 || le16 (b + 16) < 22 || memcmp (b + 26, suffix, sizeof (suffix)))
					throw std::runtime_error ("invalid extensible WAV subformat");
				fm.mask = le32 (b + 20); // dwChannelMask after cbSize and wValidBitsPerSample
				tag = le16 (b + 24);     // WAVE_FORMAT_EXTENSIBLE: sub format GUID starts with the format tag
			}
			if (fm.channels <= 0)
				break;
			fm.bytes = blockAlign / fm.channels;
			if (blockAlign % fm.channels || (tag == 3 && bits != fm.bytes * 8))
				throw std::runtime_error ("inconsistent WAV sample size");
			if (tag == 1)
				fm.enc = (fm.bytes == 1) ? Enc::UInt8 : Enc::Int;
			else if (tag == 3)
				fm.enc = Enc::Float;
			else
				throw std::runtime_error ("unsupported WAV encoding (format tag " + std::to_string (tag) + ")");
			fm.haveFmt = true;
		}
		else if (riff && !memcmp (ch, "data", 4))
		{
			fm.dataOffset = pos;
			fm.dataSize = (size == 0xFFFFFFFF && ds64Data) ? ds64Data : size;
			fm.haveData = true;
			if (fm.haveFmt)
				break;
		}
		else if (aiff && !memcmp (ch, "COMM", 4))
		{
			unsigned char b[22] = {};
			if (fread (b, 1, std::min<uint32_t> (size, 22), f) < 18)
				break;
			fm.channels = be16 (b);
			bits = be16 (b + 6);
			fm.rate = extended80 (b + 8);
			fm.bytes = (bits + 7) / 8;
			fm.enc = Enc::Int;
			if (aifc && size >= 22)
			{
				std::string comp ((const char*)b + 18, 4);
				if (comp == "sowt")
					fm.bigEndian = false;
				else if (comp == "fl32" || comp == "FL32")
					fm.enc = Enc::Float, fm.bytes = 4;
				else if (comp == "fl64" || comp == "FL64")
					fm.enc = Enc::Float, fm.bytes = 8;
				else if (comp != "NONE" && comp != "twos")
					throw std::runtime_error ("unsupported AIFC compression '" + comp + "'");
			}
			fm.haveFmt = true;
		}
		else if (aiff && !memcmp (ch, "SSND", 4))
		{
			unsigned char b[8];
			if (fread (b, 1, 8, f) != 8)
				break;
			fm.dataOffset = pos + 8 + be32 (b);
			fm.dataSize = size >= 8 + be32 (b) ? size - 8 - be32 (b) : 0;
			fm.haveData = true;
		}
		if (seekFile (f, pos + (int64_t)size + (size & 1), SEEK_SET) != 0)
			break;
	}
	if (!fm.haveFmt || !fm.haveData)
		throw std::runtime_error ("no audio data found in " + path);
	if (fm.channels < 1 || fm.channels > 64 || fm.rate < 1000 || fm.rate > 1e6)
		throw std::runtime_error ("implausible audio format in " + path);
	if (fm.enc == Enc::Float ? (fm.bytes != 4 && fm.bytes != 8) : (fm.bytes < 1 || fm.bytes > 4))
		throw std::runtime_error ("unsupported sample size (" + std::to_string (bits) + " bit) in " + path);

	return fm;
}

uint64_t availableFrames (FILE* file, const Format& fm) {
    if (seekFile (file, 0, SEEK_END) != 0) throw std::runtime_error ("cannot determine audio file size");
    const auto end = tellFile (file);
    if (end < 0) throw std::runtime_error ("cannot determine audio file size");
    const uint64_t available = uint64_t (end) > fm.dataOffset ? uint64_t (end) - fm.dataOffset : 0;
    return std::min (fm.dataSize, available) / (uint64_t (fm.bytes) * fm.channels);
}
} // namespace

uint64_t fileFrames (const std::string& path) {
    File file (path);
    if (!file.f) throw std::runtime_error ("cannot open " + path);
    return availableFrames (file.f, parseHeader (file.f, path));
}

FileFormat fileFormat (const std::string& path)
{
	File file (path);
	if (!file.f)
		throw std::runtime_error ("cannot open " + path);
	const auto fm = parseHeader (file.f, path);
	const char* type = fm.enc == Enc::Float ? "float" : fm.enc == Enc::UInt8 ? "uint" : "int";
	return {fm.rate, type + std::to_string (fm.bytes * 8), fm.wave};
}

void sumAligned (Buffer& mix, const Buffer& stem)
{
	if (mix.sampleRate != stem.sampleRate || mix.frames () != stem.frames () || mix.channels.size () != stem.channels.size ())
		throw std::runtime_error ("delivery stems differ in length, channels or sample rate");
	for (size_t c = 0; c < mix.channels.size (); ++c)
		for (size_t i = 0; i < mix.frames (); ++i)
			mix.channels[c][i] += stem.channels[c][i];
}

Buffer read (const std::string& path)
{
	File file (path);
	if (!file.f)
		throw std::runtime_error ("cannot open " + path);
	Format fm = parseHeader (file.f, path);

	size_t frame = (size_t)fm.bytes * fm.channels;
    const size_t frames = size_t (availableFrames (file.f, fm));
    if (uint64_t (frames) * fm.channels > (uint64_t (1) << 29) || uint64_t (frames) * frame > kMaxDataBytes)
        throw std::runtime_error ("audio file too long to analyze (more than 2 GiB of samples)");
    if (seekFile (file.f, int64_t (fm.dataOffset), SEEK_SET) != 0)
        throw std::runtime_error ("cannot read " + path);
    // Decode in bounded blocks; do not retain another complete encoded copy.
    const size_t blockFrames = 4096;
    std::vector<unsigned char> raw (blockFrames * frame);

	Buffer b;
	b.sampleRate = fm.rate;
	b.channels.assign (fm.channels, std::vector<float> (frames));
	// a mask names one speaker per channel (lowest bit first); one with too few bits says nothing usable
	if (fm.mask && static_cast<int> (std::bitset<32> (fm.mask).count ()) >= fm.channels)
		b.channelMask = fm.mask;
	const double intScale = 1.0 / std::ldexp (1.0, 8 * fm.bytes - 1);
	if (fm.enc != Enc::Float) // the largest positive integer is one step below 1.0: 32767/32768 is full scale in 16 bit
		b.clipLevel = 1.0 - 1.5 / std::ldexp (1.0, std::min (8 * fm.bytes, 24) - 1);
    size_t decoded = 0;
    for (size_t base = 0; base < frames; base += blockFrames) {
        const size_t count = fread (raw.data (), frame, std::min (blockFrames, frames - base), file.f);
        for (size_t j = 0; j < count; ++j) {
            const size_t i = base + j;
            for (int c = 0; c < fm.channels; ++c)
            {
                const unsigned char* p = raw.data () + j * frame + (size_t)c * fm.bytes;
                unsigned char s[8];
                for (int k = 0; k < fm.bytes; ++k) // to little endian
                    s[k] = fm.bigEndian ? p[fm.bytes - 1 - k] : p[k];
                double v;
                if (fm.enc == Enc::UInt8)
                    v = (s[0] - 128) / 128.0;
                else if (fm.enc == Enc::Float)
                {
                    if (fm.bytes == 4)
                    {
                        float x;
                        memcpy (&x, s, 4);
                        v = x;
                    }
                    else
                        memcpy (&v, s, 8);
                }
                else
                {
                    int64_t x = 0;
                    for (int k = 0; k < fm.bytes; ++k)
                        x |= (int64_t)s[k] << (8 * k);
                    int shift = 64 - 8 * fm.bytes;
                    x = (int64_t)((uint64_t)x << shift) >> shift; // sign extend
                    v = x * intScale;
                }
                b.channels[c][i] = (float)v;
            }
        }
        decoded += count;
        if (count < std::min (blockFrames, frames - base)) break;
    }
    for (auto& channel : b.channels) channel.resize (decoded);
	return b;
}

//------------------------------------------------------------------------
// Analysis
//------------------------------------------------------------------------
namespace {

constexpr double kTiny = 1e-20;

/** dB value rounded to 0.1, or null for silence */
json db (double power, double offset = 0)
{
	if (!(power > kTiny))
		return nullptr;
	return std::round ((10.0 * std::log10 (power) + offset) * 10.0) / 10.0;
}
json dbAmp (double amp) { return db (amp * amp); }
double round2 (double v) { return std::round (v * 100.0) / 100.0; }

/** loudness of a mean-square energy (already K-weighted and channel-weighted) */
double lufs (double energy) { return -0.691 + 10.0 * std::log10 (std::max (energy, kTiny)); }

struct Biquad
{
	double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
	double operator() (double x)
	{
		double y = b0 * x + z1;
		z1 = b1 * x - a1 * y + z2;
		z2 = b2 * x - a2 * y;
		return y;
	}
};

/** BS.1770 K-weighting (pre-filter + RLB high-pass) for any sample rate */
std::pair<Biquad, Biquad> kWeighting (double rate)
{
	double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
	double K = std::tan (M_PI * f0 / rate);
	double Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
	double a0 = 1.0 + K / Q + K * K;
	Biquad pre {(Vh + Vb * K / Q + K * K) / a0, 2.0 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0,
	            2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
	f0 = 38.13547087602444, Q = 0.5003270373238773;
	K = std::tan (M_PI * f0 / rate);
	a0 = 1.0 + K / Q + K * K;
	Biquad rlb {1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
	return {pre, rlb};
}

/** The speaker bit (SPEAKER_* of WAVE_FORMAT_EXTENSIBLE) of channel c, 0 if the file names none. */
uint32_t speakerOf (uint32_t mask, size_t c)
{
	for (uint32_t bit = 1; mask && bit; bit <<= 1)
		if (mask & bit)
		{
			if (c == 0)
				return bit;
			--c;
		}
	return 0;
}

/** BS.1770-4 channel weights: LFE ignored, surround channels (60..120 degrees off centre) 1.41, the rest 1.0.
    With a channel mask by speaker: side left/right are the surrounds, back left/right only when the file has no
    side channels (5.1 written as FL FR FC LFE BL BR); back channels of 7.1 (135..150 degrees), back centre and
    height channels count 1.0. Without a mask: 5 or 6 channels in the usual order L R C (LFE) Ls Rs. */
double channelWeight (const Buffer& b, size_t c)
{
	const size_t n = b.channels.size ();
	if (b.channelMask)
	{
		constexpr uint32_t LFE = 0x8, BL = 0x10, BR = 0x20, SL = 0x200, SR = 0x400; // SPEAKER_*
		uint32_t sp = speakerOf (b.channelMask, c);
		if (sp == LFE)
			return 0.0;
		if (sp == SL || sp == SR)
			return 1.41;
		if ((sp == BL || sp == BR) && !(b.channelMask & (SL | SR)))
			return 1.41;
		return 1.0;
	}
	if (n == 6 || n == 5)
	{
		if (n == 6 && c == 3)
			return 0.0;
		if (c >= n - 2)
			return 1.41;
	}
	return 1.0;
}

/** Peak after 4x oversampling (ITU-R BS.1770-4 annex 2 style true peak). */
double truePeak (const std::vector<float>& x)
{
	static constexpr int L = 4, T = 12, N = L * T; // 4 phases of 12 taps
	static const std::vector<double> h = [] {
		std::vector<double> h (N);
		for (int n = 0; n < N; ++n)
		{
			double t = (n - (N - 1) / 2.0) / L;
			double sinc = t == 0 ? 1.0 : std::sin (M_PI * t) / (M_PI * t);
			double w = 0.42 - 0.5 * std::cos (2 * M_PI * (n + 0.5) / N) + 0.08 * std::cos (4 * M_PI * (n + 0.5) / N);
			h[n] = sinc * w;
		}
		for (int p = 0; p < L; ++p) // unity gain per phase
		{
			double s = 0;
			for (int k = 0; k < T; ++k)
				s += h[k * L + p];
			for (int k = 0; k < T; ++k)
				h[k * L + p] /= s;
		}
		return h;
	}();
	double peak = 0;
	for (float v : x)
		peak = std::max (peak, (double)std::fabs (v));
	const size_t n = x.size ();
	for (size_t i = 0; i < n; ++i)
		for (int p = 0; p < L; ++p)
		{
			double s = 0;
			for (int k = 0; k < T; ++k)
			{
				size_t j = i + T / 2 - k; // centre the filter on sample i
				if (j < n)
					s += x[j] * h[k * L + p];
			}
			peak = std::max (peak, std::fabs (s));
		}
	return peak;
}

void fft (std::vector<std::complex<double>>& a)
{
	const size_t n = a.size ();
	for (size_t i = 1, j = 0; i < n; ++i)
	{
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
			std::swap (a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1)
	{
		std::complex<double> wl = std::polar (1.0, -2 * M_PI / len);
		for (size_t i = 0; i < n; i += len)
		{
			std::complex<double> w (1);
			for (size_t k = 0; k < len / 2; ++k, w *= wl)
			{
				auto u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
			}
		}
	}
}

struct Band
{
	const char* name;
	double lo, hi;
};
const Band kBands[] = {{"sub", 20, 60},           {"bass", 60, 250},          {"low_mid", 250, 500},
                       {"mid", 500, 2000},         {"high_mid", 2000, 4000},   {"presence", 4000, 6000},
                       {"brilliance", 6000, 20000}};

/** Welch power spectrum averaged over channels; P[k] sums to the mean square of the signal. */
std::vector<double> powerSpectrum (const Buffer& b, size_t& fftSize)
{
	size_t n = 4096; // about 85 ms at any rate: the bins stay narrow enough for the sub band at 96 and 192 kHz
	while (n < 65536 && n < 0.085 * b.sampleRate)
		n <<= 1;
	while (n > 256 && n > b.frames ())
		n >>= 1;
	fftSize = n;
	std::vector<double> P (n / 2 + 1, 0.0), w (n);
	double wPow = 0;
	for (size_t i = 0; i < n; ++i)
	{
		w[i] = 0.5 - 0.5 * std::cos (2 * M_PI * i / n);
		wPow += w[i] * w[i];
	}
	wPow /= n;
	size_t frames = 0;
	std::vector<std::complex<double>> a (n);
	for (auto& ch : b.channels)
	{
		for (size_t start = 0; start + n <= std::max (ch.size (), n); start += n / 2)
		{
			for (size_t i = 0; i < n; ++i)
				a[i] = (start + i < ch.size () ? ch[start + i] : 0.0f) * w[i];
			fft (a);
			for (size_t k = 0; k <= n / 2; ++k)
				P[k] += std::norm (a[k]) * ((k == 0 || k == n / 2) ? 1.0 : 2.0) / ((double)n * n * wPow);
			++frames;
			if (ch.size () < n)
				break;
		}
	}
	for (auto& p : P)
		p /= std::max<size_t> (frames, 1);
	return P;
}

double percentile (std::vector<double> v, double q)
{
	std::sort (v.begin (), v.end ());
	double idx = q * (v.size () - 1);
	size_t i = (size_t)idx;
	return i + 1 < v.size () ? v[i] + (v[i + 1] - v[i]) * (idx - i) : v[i];
}

/** K-weighted, channel-weighted energy sums per 100 ms hop and per timeline segment, plus segment peaks. */
struct Energies
{
	size_t hop = 0;
	std::vector<double> hops; // sum of weighted squares per hop
	std::vector<double> seg, segPeak;
	std::vector<size_t> segLen;
	double total = 0; // sum over all frames
};

Energies kEnergies (const Buffer& b, const std::vector<Segment>& segs)
{
	Energies e;
	const size_t n = b.frames ();
	e.hop = std::max<size_t> (1, (size_t)std::lround (b.sampleRate * 0.1));
	e.hops.assign (n / e.hop, 0.0);
	e.seg.assign (segs.size (), 0.0);
	e.segPeak.assign (segs.size (), 0.0);
	e.segLen.assign (segs.size (), 0);
	std::vector<std::pair<size_t, size_t>> range;
	for (auto& s : segs)
	{
		size_t a = (size_t)std::max (0.0, std::floor (s.from * b.sampleRate));
		size_t z = (size_t)std::max (0.0, std::floor (s.to * b.sampleRate));
		range.push_back ({std::min (a, n), std::min (z, n)});
	}
	size_t firstCounted = 0; // segment lengths in frames are counted on the first channel that is measured
	while (firstCounted + 1 < b.channels.size () && channelWeight (b, firstCounted) == 0)
		++firstCounted;
	for (size_t c = 0; c < b.channels.size (); ++c)
	{
		double G = channelWeight (b, c);
		if (G == 0)
			continue;
		auto [pre, rlb] = kWeighting (b.sampleRate);
		const auto& x = b.channels[c];
		size_t s = 0;
		for (size_t i = 0; i < n; ++i)
		{
			double z = rlb (pre (x[i]));
			double en = G * z * z;
			e.total += en;
			size_t h = i / e.hop;
			if (h < e.hops.size ())
				e.hops[h] += en;
			while (s < range.size () && i >= range[s].second)
				++s;
			for (size_t k = s; k < range.size () && range[k].first <= i; ++k)
				if (i < range[k].second)
				{
					e.seg[k] += en;
					e.segPeak[k] = std::max (e.segPeak[k], (double)std::fabs (x[i]));
					if (c == firstCounted)
						e.segLen[k]++;
				}
		}
	}
	return e;
}

} // namespace

std::vector<Segment> evenSegments (double seconds, int count)
{
	std::vector<Segment> s;
	if (seconds <= 0)
		return s;
	double step = std::max (0.5, seconds / std::max (1, count));
	for (double t = 0; t < seconds - 1e-9; t += step)
	{
		char buf[32];
		snprintf (buf, sizeof buf, "%.1fs", t);
		s.push_back ({t, std::min (seconds, t + step), buf});
	}
	return s;
}

json analyze (const Buffer& b, const std::vector<Segment>& timeline)
{
	const size_t n = b.frames (), nch = b.channels.size ();
	json r;
	r["sample_rate"] = b.sampleRate;
	r["channels"] = nch;
	r["length_s"] = std::round (b.seconds () * 1000.0) / 1000.0;
	if (n == 0)
		throw std::runtime_error ("the file contains no samples");

	// --- levels ------------------------------------------------------------
	double peak = 0, sumSq = 0, tp = 0;
	size_t clipped = 0;
	for (auto& ch : b.channels)
	{
		for (float v : ch)
		{
			double a = std::fabs (v);
			peak = std::max (peak, a);
			sumSq += (double)v * v;
			if (a >= b.clipLevel) // at full scale for this format (both signs)
				++clipped;
		}
		tp = std::max (tp, truePeak (ch));
	}
	double meanSq = sumSq / ((double)n * nch);
	bool silent = peak < 1e-5; // below -100 dBFS
	r["level"] = {{"peak_dbfs", dbAmp (peak)},
	              {"true_peak_dbtp", dbAmp (tp)},
	              {"rms_dbfs", db (meanSq)},
	              {"crest_db", silent ? json (nullptr) : json (std::round (10.0 * std::log10 (peak * peak / meanSq) * 10.0) / 10.0)},
	              {"clipped_samples", clipped}};

	// --- loudness (BS.1770-4 / EBU R128) -------------------------------------
	Energies e = kEnergies (b, timeline);
	const double hopLen = (double)e.hop;
	std::vector<double> blocks; // 400 ms, 75 % overlap: energies
	for (size_t i = 0; i + 4 <= e.hops.size (); ++i)
		blocks.push_back ((e.hops[i] + e.hops[i + 1] + e.hops[i + 2] + e.hops[i + 3]) / (4 * hopLen));
	if (blocks.empty ()) // shorter than 400 ms: one block over everything
		blocks.push_back (e.total / n);
	auto gatedMean = [] (const std::vector<double>& en, double relGateLU, double& absGated) {
		double sum = 0;
		size_t cnt = 0;
		for (double v : en)
			if (lufs (v) > -70.0)
				sum += v, ++cnt;
		if (!cnt)
			return -1.0;
		absGated = sum / cnt;
		double gate = lufs (absGated) + relGateLU;
		sum = 0, cnt = 0;
		for (double v : en)
			if (lufs (v) > -70.0 && lufs (v) > gate)
				sum += v, ++cnt;
		return cnt ? sum / cnt : -1.0;
	};
	double absMean = 0;
	double integrated = gatedMean (blocks, -10.0, absMean);
	double momentaryMax = *std::max_element (blocks.begin (), blocks.end ());

	std::vector<double> shortTerm; // 3 s windows every 100 ms
	for (size_t i = 0; i + 30 <= e.hops.size (); ++i)
	{
		double s = 0;
		for (size_t k = 0; k < 30; ++k)
			s += e.hops[i + k];
		shortTerm.push_back (s / (30 * hopLen));
	}
	json range = nullptr;
	if (!shortTerm.empty ())
	{
		double stAbs = 0;
		double gate = 0;
		std::vector<double> vals;
		if (gatedMean (shortTerm, -20.0, stAbs) >= 0)
		{
			gate = lufs (stAbs) - 20.0;
			for (double v : shortTerm)
				if (lufs (v) > -70.0 && lufs (v) > gate)
					vals.push_back (lufs (v));
		}
		if (vals.size () >= 2)
			range = std::round ((percentile (vals, 0.95) - percentile (vals, 0.10)) * 10.0) / 10.0;
	}
	auto lu = [] (double energy) { return energy < 0 || lufs (energy) <= -70.0 ? json (nullptr) : json (std::round (lufs (energy) * 10.0) / 10.0); };
	r["loudness"] = {{"integrated_lufs", lu (integrated)},
	                 {"short_term_max_lufs", shortTerm.empty () ? json (nullptr) : lu (*std::max_element (shortTerm.begin (), shortTerm.end ()))},
	                 {"momentary_max_lufs", lu (momentaryMax)},
	                 {"range_lu", range}};

	// --- stereo --------------------------------------------------------------
	if (nch == 2)
	{
		double ll = 0, rr = 0, lr = 0;
		const auto &L = b.channels[0], &R = b.channels[1];
		for (size_t i = 0; i < n; ++i)
			ll += (double)L[i] * L[i], rr += (double)R[i] * R[i], lr += (double)L[i] * R[i];
		double mid = (ll + rr + 2 * lr) / 4, side = (ll + rr - 2 * lr) / 4;
		r["stereo"] = {{"correlation", (ll > kTiny && rr > kTiny) ? json (round2 (lr / std::sqrt (ll * rr))) : json (nullptr)},
		               {"side_to_mid_db", (mid > kTiny && side > kTiny) ? db (side / mid) : json (nullptr)},
		               {"balance_db", (ll > kTiny && rr > kTiny) ? db (ll / rr) : json (nullptr)},
		               // per channel, so a one-sided signal (hard pan) still says which side: null = silent channel
		               {"rms_dbfs_left", ll > kTiny ? db (ll / n) : json (nullptr)},
		               {"rms_dbfs_right", rr > kTiny ? db (rr / n) : json (nullptr)}};
	}

	// --- spectrum ------------------------------------------------------------
	size_t fftSize = 0;
	auto P = powerSpectrum (b, fftSize);
	const double binHz = b.sampleRate / fftSize;
	json bands = json::array ();
	double cen = 0, cenW = 0;
	for (auto& band : kBands)
	{
		double hi = std::min (band.hi, b.sampleRate / 2);
		if (band.lo >= hi)
			continue;
		double s = 0;
		for (size_t k = 1; k < P.size (); ++k)
		{
			double f = k * binHz;
			if (f >= band.lo && f < hi)
				s += P[k];
		}
		bands.push_back ({{"band", band.name}, {"hz", {band.lo, hi}}, {"level_db", db (s)}});
	}
	for (size_t k = 1; k < P.size (); ++k)
		if (k * binHz >= 20)
			cen += k * binHz * P[k], cenW += P[k];
	r["spectrum"] = {{"bands", bands}, {"centroid_hz", cenW > kTiny ? json (std::lround (cen / cenW)) : json (nullptr)}};

	// --- timeline --------------------------------------------------------------
	if (!timeline.empty ())
	{
		json tl = json::array ();
		for (size_t k = 0; k < timeline.size (); ++k)
		{
			double en = e.segLen[k] ? e.seg[k] / e.segLen[k] : 0;
			tl.push_back ({{"at", timeline[k].label},
			               {"loudness_lufs", e.segLen[k] && lufs (en) > -70.0 ? json (std::round (lufs (en) * 10.0) / 10.0) : json (nullptr)},
			               {"peak_dbfs", dbAmp (e.segPeak[k])}});
		}
		r["timeline"] = tl;
	}

	// --- plain-language findings -------------------------------------------------
	json notes = json::array ();
	if (silent)
		notes.push_back ("The audio is silent (peak below -100 dBFS). Do the tracks in this range have instruments or audio, and are they unmuted?");
	else
	{
		if (clipped > 0 && tp > 1.0)
			notes.push_back ("Clipping: " + std::to_string (clipped) + " samples at full scale, true peak above 0 dBTP.");
		else if (clipped > 0)
			notes.push_back ("Clipping: " + std::to_string (clipped) + " samples at full scale.");
		else if (tp > 1.0)
			notes.push_back ("True peak above 0 dBTP (inter-sample peaks): it clips after conversion or lossy encoding.");
		else if (tp > std::pow (10.0, -1.0 / 20))
			notes.push_back ("True peak above -1 dBTP: may clip after lossy encoding.");
		if (nch == 2 && r["stereo"]["correlation"].is_number () && r["stereo"]["correlation"].get<double> () < 0)
			notes.push_back ("Negative stereo correlation: phase problems, the mix may lose content in mono.");
		if (peak < std::pow (10.0, -40.0 / 20))
			notes.push_back ("Very quiet: peak below -40 dBFS.");
	}
	r["notes"] = notes;
	r["silent"] = silent;
	return r;
}

json compare (const Buffer& before, const json& a, const Buffer& after, json& b, const std::vector<Segment>& segments)
{
	auto delta = [] (const json& x, const json& y) -> json {
		if (!x.is_number () || !y.is_number ())
			return nullptr;
		return std::round ((y.get<double> () - x.get<double> ()) * 10.0) / 10.0;
	};
	json c;
	c["length_s"] = delta (a["length_s"], b["length_s"]);
	c["loudness_lu"] = delta (a["loudness"]["integrated_lufs"], b["loudness"]["integrated_lufs"]);
	c["range_lu"] = delta (a["loudness"]["range_lu"], b["loudness"]["range_lu"]);
	c["true_peak_db"] = delta (a["level"]["true_peak_dbtp"], b["level"]["true_peak_dbtp"]);
	c["rms_db"] = delta (a["level"]["rms_dbfs"], b["level"]["rms_dbfs"]);
	c["crest_db"] = delta (a["level"]["crest_db"], b["level"]["crest_db"]);
	if (a.contains ("stereo") && b.contains ("stereo"))
	{
		c["correlation"] = (a["stereo"]["correlation"].is_number () && b["stereo"]["correlation"].is_number ())
		                       ? json (round2 (b["stereo"]["correlation"].get<double> () - a["stereo"]["correlation"].get<double> ()))
		                       : json (nullptr);
		c["side_to_mid_db"] = delta (a["stereo"]["side_to_mid_db"], b["stereo"]["side_to_mid_db"]);
	}
	json bands = json::object ();
	for (auto& bb : b["spectrum"]["bands"])
		for (auto& ab : a["spectrum"]["bands"])
			if (ab["band"] == bb["band"])
				bands[bb["band"].get<std::string> ()] = delta (ab["level_db"], bb["level_db"]);
	c["bands_db"] = bands;
	c["centroid_hz"] = (a["spectrum"]["centroid_hz"].is_number () && b["spectrum"]["centroid_hz"].is_number ())
	                       ? json (b["spectrum"]["centroid_hz"].get<long> () - a["spectrum"]["centroid_hz"].get<long> ())
	                       : json (nullptr);

	// difference signal, sample-aligned from the start
	if (before.sampleRate == after.sampleRate && before.channels.size () == after.channels.size ())
	{
		size_t n = std::min (before.frames (), after.frames ());
		double diff = 0, ref = 0, maxDiff = 0;
		for (size_t ch = 0; ch < before.channels.size (); ++ch)
			for (size_t i = 0; i < n; ++i)
			{
				double d = (double)after.channels[ch][i] - before.channels[ch][i];
				diff += d * d;
				ref += (double)before.channels[ch][i] * before.channels[ch][i];
				maxDiff = std::max (maxDiff, std::fabs (d));
			}
		c["identical"] = maxDiff == 0 && before.frames () == after.frames ();
		c["difference_db"] = (diff > kTiny && ref > kTiny) ? db (diff / ref) : json (nullptr);
	}
	else
		c["difference_db"] = nullptr, c["identical"] = false;

	// per segment: change in loudness against the same stretch of 'before'
	if (!segments.empty () && b.contains ("timeline") && before.sampleRate > 0)
	{
		Energies e = kEnergies (before, segments);
		for (size_t k = 0; k < segments.size () && k < b["timeline"].size (); ++k)
		{
			auto& t = b["timeline"][k];
			json was = (e.segLen[k] && lufs (e.seg[k] / e.segLen[k]) > -70.0)
			               ? json (std::round (lufs (e.seg[k] / e.segLen[k]) * 10.0) / 10.0)
			               : json (nullptr);
			t["change_lu"] = delta (was, t["loudness_lufs"]);
		}
	}
	return c;
}

std::vector<Onset> onsets (const Buffer& b, double sensitivity, double minGap)
{
	std::vector<Onset> out;
	size_t n = b.frames ();
	if (n == 0 || b.sampleRate <= 0)
		return out;
	// mono, pre-emphasized so attacks stand out against sustained low end
	std::vector<float> x (n, 0.f);
	for (auto& ch : b.channels)
		for (size_t i = 0; i < n; ++i)
			x[i] += ch[i];
	float prev = 0.f;
	for (size_t i = 0; i < n; ++i)
	{
		float v = x[i];
		x[i] = v - 0.95f * prev;
		prev = v;
	}
	const size_t hop = std::max<size_t> (1, (size_t)std::lround (b.sampleRate * 0.002));
	size_t blocks = n / hop;
	std::vector<double> db (blocks);
	double peakDb = -200;
	for (size_t k = 0; k < blocks; ++k)
	{
		double e = 0;
		for (size_t i = k * hop; i < (k + 1) * hop; ++i)
			e += (double)x[i] * x[i];
		db[k] = 10.0 * std::log10 (e / hop + 1e-20);
		peakDb = std::max (peakDb, db[k]);
	}
	double floorDb = std::max (peakDb - 45.0, -70.0);
	double threshold = 12.0 - 8.0 * std::clamp (sensitivity, 0.0, 1.0); // dB jump: 12 (0) .. 4 (1)
	const int lookBack = 15, skip = 2;                                    // level before: 30 ms, ending 4 ms back
	std::vector<double> rise (blocks, -200);
	for (size_t k = 0; k < blocks; ++k)
	{
		double before = -120; // silence before the start
		for (int j = (int)k - lookBack; j <= (int)k - skip; ++j)
			if (j >= 0)
				before = std::max (before, db[j]);
		double now = db[k];
		if (k + 1 < blocks)
			now = std::max (now, db[k + 1]);
		if (now > floorDb)
			rise[k] = now - std::max (before, floorDb - 10.0);
	}
	const int localWin = 5; // a peak of the jump within +-10 ms
	double lastAt = -1e9;
	for (size_t k = 0; k < blocks; ++k)
	{
		if (rise[k] < threshold)
			continue;
		bool isPeak = true;
		for (int j = std::max (0, (int)k - localWin); j <= std::min ((int)blocks - 1, (int)k + localWin) && isPeak; ++j)
			if (rise[j] > rise[k] || (rise[j] == rise[k] && j < (int)k))
				isPeak = false;
		if (!isPeak)
			continue;
		// first sample of the attack: from 4 ms before the block, the first sample reaching a fifth of the peak
		// of the next 10 ms
		size_t s0 = k * hop >= 2 * hop ? k * hop - 2 * hop : 0;
		size_t s1 = std::min (n, (k + 1) * hop + (size_t)(b.sampleRate * 0.01));
		float pk = 0.f;
		for (size_t i = s0; i < s1; ++i)
			pk = std::max (pk, std::fabs (x[i]));
		size_t first = k * hop;
		for (size_t i = s0; i < s1; ++i)
			if (std::fabs (x[i]) >= 0.2f * pk)
			{
				first = i;
				break;
			}
		double at = first / b.sampleRate;
		if (at - lastAt < minGap)
			continue;
		out.push_back ({at, rise[k]});
		lastAt = at;
	}
	return out;
}

Buffer slice (const Buffer& b, double from, double to)
{
	Buffer out;
	out.sampleRate = b.sampleRate;
	out.clipLevel = b.clipLevel;
	out.channelMask = b.channelMask;
	size_t n = b.frames ();
	size_t a = (size_t)std::clamp (from * b.sampleRate, 0.0, (double)n);
	size_t e = (size_t)std::clamp (to * b.sampleRate, (double)a, (double)n);
	for (auto& ch : b.channels)
		out.channels.emplace_back (ch.begin () + (long)a, ch.begin () + (long)e);
	return out;
}

json compareReference (const Buffer& mix, const json& m, const Buffer& ref, const json& r)
{
	auto num = [] (const json& v) { return v.is_number () ? v.get<double> () : std::nan (""); };
	auto r1 = [] (double x) { return std::isnan (x) ? json (nullptr) : json (std::round (x * 10.0) / 10.0); };
	auto r2 = [] (double x) { return std::isnan (x) ? json (nullptr) : json (std::round (x * 100.0) / 100.0); };
	json out;
	json limits = json::array ();
	double lm = num (m["loudness"]["integrated_lufs"]), lr = num (r["loudness"]["integrated_lufs"]);
	if (std::isnan (lm) || std::isnan (lr))
	{
		out["comparable"] = false;
		out["why"] = std::isnan (lm) ? "the mix excerpt is silent" : "the reference excerpt is silent";
		return out;
	}
	out["comparable"] = true;
	// --- raw: as they are -----------------------------------------------------------------------
	out["raw"] = {{"mix_lufs", r1 (lm)},
	              {"reference_lufs", r1 (lr)},
	              {"loudness_lu", r1 (lm - lr)},
	              {"mix_true_peak_dbtp", m["level"]["true_peak_dbtp"]},
	              {"reference_true_peak_dbtp", r["level"]["true_peak_dbtp"]},
	              {"true_peak_db", r1 (num (m["level"]["true_peak_dbtp"]) - num (r["level"]["true_peak_dbtp"]))},
	              {"gain_to_match_db", r1 (lr - lm)}};
	// --- tonal balance: band against band, after taking out the level difference. The offset is the median of
	// the band differences: a pure gain change moves every band alike and vanishes, an EQ on one band moves only it.
	std::map<std::string, double> lvM, lvR;
	for (auto& x : m["spectrum"]["bands"])
		if (x["level_db"].is_number ())
			lvM[x["band"].get<std::string> ()] = x["level_db"].get<double> ();
	for (auto& x : r["spectrum"]["bands"])
		if (x["level_db"].is_number ())
			lvR[x["band"].get<std::string> ()] = x["level_db"].get<double> ();
	double topM = -1e9, topR = -1e9;
	for (auto& [k, v] : lvM)
		topM = std::max (topM, v);
	for (auto& [k, v] : lvR)
		topR = std::max (topR, v);
	std::vector<std::string> names;
	std::vector<double> raw;
	for (auto& x : m["spectrum"]["bands"])
	{
		std::string name = x["band"].get<std::string> ();
		// bands far below the rest of both files say little (noise floor, an empty top octave)
		if (!lvM.count (name) || !lvR.count (name) || (lvM[name] < topM - 50 && lvR[name] < topR - 50))
			continue;
		bool sameEdges = false; // a band cut at one file's Nyquist frequency is not the same band in the other
		for (auto& y : r["spectrum"]["bands"])
			if (y["band"] == name)
				sameEdges = y["hz"] == x["hz"];
		if (!sameEdges)
			continue;
		names.push_back (name);
		raw.push_back (lvM[name] - lvR[name]);
	}
	double offset = 0;
	if (!raw.empty ())
	{
		auto sorted = raw;
		std::sort (sorted.begin (), sorted.end ());
		size_t n = sorted.size ();
		offset = n % 2 ? sorted[n / 2] : (sorted[n / 2 - 1] + sorted[n / 2]) / 2;
	}
	json bands = json::array ();
	std::string most;
	double mostAbs = 0;
	for (size_t i = 0; i < names.size (); ++i)
	{
		double d = raw[i] - offset;
		json hz;
		for (auto& x : m["spectrum"]["bands"])
			if (x["band"] == names[i])
				hz = x["hz"];
		bands.push_back ({{"band", names[i]}, {"hz", hz}, {"difference_db", r1 (d)}});
		if (std::fabs (d) > mostAbs)
			mostAbs = std::fabs (d), most = names[i];
	}
	json tonal = {{"bands", bands}, {"matched_by_db", r1 (offset)}, {"centroid_hz", {{"mix", m["spectrum"]["centroid_hz"]}, {"reference", r["spectrum"]["centroid_hz"]}}}};
	if (!most.empty () && mostAbs >= 1.5)
		tonal["largest"] = most;
	out["level_matched"] = {{"tonal_balance", tonal}};
	// --- dynamics: independent of gain by construction ------------------------------------------------
	double plrM = num (m["level"]["true_peak_dbtp"]) - lm, plrR = num (r["level"]["true_peak_dbtp"]) - lr;
	double stM = num (m["loudness"]["short_term_max_lufs"]) - lm, stR = num (r["loudness"]["short_term_max_lufs"]) - lr;
	out["level_matched"]["dynamics"] = {
	    {"crest_db", {{"mix", m["level"]["crest_db"]}, {"reference", r["level"]["crest_db"]}, {"difference", r1 (num (m["level"]["crest_db"]) - num (r["level"]["crest_db"]))}}},
	    {"peak_to_loudness_db", {{"mix", r1 (plrM)}, {"reference", r1 (plrR)}, {"difference", r1 (plrM - plrR)}}},
	    {"loudness_range_lu", {{"mix", m["loudness"]["range_lu"]}, {"reference", r["loudness"]["range_lu"]}, {"difference", r1 (num (m["loudness"]["range_lu"]) - num (r["loudness"]["range_lu"]))}}},
	    {"short_term_above_integrated_lu", {{"mix", r1 (stM)}, {"reference", r1 (stR)}, {"difference", r1 (stM - stR)}}}};
	// --- stereo -------------------------------------------------------------------------------------
	if (m.contains ("stereo") && r.contains ("stereo"))
		out["level_matched"]["stereo"] = {
		    {"correlation", {{"mix", m["stereo"]["correlation"]}, {"reference", r["stereo"]["correlation"]}, {"difference", r2 (num (m["stereo"]["correlation"]) - num (r["stereo"]["correlation"]))}}},
		    {"side_to_mid_db", {{"mix", m["stereo"]["side_to_mid_db"]}, {"reference", r["stereo"]["side_to_mid_db"]}, {"difference", r1 (num (m["stereo"]["side_to_mid_db"]) - num (r["stereo"]["side_to_mid_db"]))}}}};
	else
		limits.push_back ("one of the two is mono: no stereo comparison");
	// --- what limits it ------------------------------------------------------------------------------
	limits.push_back ("averages over each excerpt; the excerpts are not aligned in time, so they should be the same kind of section (chorus against chorus)");
	if (mix.sampleRate != ref.sampleRate)
		limits.push_back ("different sample rates (" + std::to_string ((int)mix.sampleRate) + " / " + std::to_string ((int)ref.sampleRate) +
		                  " Hz): each is measured at its own rate; bands above the lower Nyquist frequency are left out");
	for (auto [buf, what] : {std::pair<const Buffer*, const char*> {&mix, "mix"}, {&ref, "reference"}})
	{
		if (buf->seconds () < 3)
			limits.push_back (std::string ("the ") + what + " excerpt is shorter than 3 s: loudness range and short-term values are not meaningful");
		else if (buf->seconds () < 10)
			limits.push_back (std::string ("the ") + what + " excerpt is shorter than 10 s: tonal balance follows the few notes in it");
	}
	if (std::fabs (mix.seconds () - ref.seconds ()) > std::max (mix.seconds (), ref.seconds ()) * 0.5)
		limits.push_back ("the excerpts differ a lot in length");
	if (num (r["level"]["clipped_samples"]) > 0)
		limits.push_back ("the reference has clipped samples");
	out["limits"] = limits;
	return out;
}

BandFrames bandFrames (const Buffer& b)
{
	BandFrames out;
	for (auto& band : kBands)
		out.bands.push_back (band.name);
	if (b.sampleRate <= 0 || b.channels.empty ())
		return out;
	size_t n = 2048; // about 85-93 ms at 44.1 to 192 kHz (4096 at 44.1 and 48 kHz)
	while (n < 65536 && n * 2 <= 0.1 * b.sampleRate)
		n <<= 1;
	const size_t hop = n / 2;
	out.hopSeconds = hop / b.sampleRate;
	std::vector<double> w (n);
	double wPow = 0;
	for (size_t i = 0; i < n; ++i)
	{
		w[i] = 0.5 - 0.5 * std::cos (2 * M_PI * i / n);
		wPow += w[i] * w[i];
	}
	wPow /= n;
	const size_t frames = b.frames ();
	std::vector<std::complex<double>> a (n);
	for (size_t start = 0; start < frames; start += hop)
	{
		std::vector<double> power (std::size (kBands), 0.0);
		for (auto& ch : b.channels)
		{
			for (size_t i = 0; i < n; ++i)
				a[i] = (start + i < ch.size () ? ch[start + i] : 0.0f) * w[i];
			fft (a);
			for (size_t k = 1; k <= n / 2; ++k)
			{
				double hz = k * b.sampleRate / n;
				double p = std::norm (a[k]) * (k == n / 2 ? 1.0 : 2.0) / ((double)n * n * wPow);
				for (size_t j = 0; j < std::size (kBands); ++j)
					if (hz >= kBands[j].lo && hz < kBands[j].hi)
						power[j] += p;
			}
		}
		std::vector<double> db;
		for (double p : power)
			db.push_back (p > 0 ? 10 * std::log10 (p / b.channels.size ()) : -INFINITY);
		out.level.push_back (db);
	}
	return out;
}

SoundDescriptors describeSound (const Buffer& b)
{
	SoundDescriptors d;
	if (b.sampleRate <= 0 || b.channels.empty () || b.frames () == 0)
		return d;
	// a 5 ms envelope (mean square over the channels)
	const size_t hop = std::max<size_t> (1, (size_t)(0.005 * b.sampleRate));
	std::vector<double> env;
	for (size_t s = 0; s < b.frames (); s += hop)
	{
		double sum = 0;
		size_t n = 0;
		for (auto& ch : b.channels)
			for (size_t i = s; i < std::min (b.frames (), s + hop); ++i)
				sum += (double)ch[i] * ch[i], ++n;
		env.push_back (n ? sum / n : 0);
	}
	size_t peak = std::max_element (env.begin (), env.end ()) - env.begin ();
	if (env[peak] < 1e-10) // below -100 dBFS: silence
		return d;
	d.valid = true;
	// the attack starts where the level was last 30 dB below the peak before it
	size_t start = peak;
	while (start > 0 && env[start - 1] > env[peak] * 1e-3)
		--start;
	size_t at90 = start;
	while (at90 < peak && env[at90] < env[peak] * 0.81) // 90 % amplitude = 81 % power
		++at90;
	d.attackMs = std::round ((at90 - start) * hop / b.sampleRate * 1000 * 10) / 10;
	size_t end = peak;
	while (end < env.size () && env[end] > env[peak] * 0.01) // -20 dB
		++end;
	d.sustained = end >= env.size ();
	d.decayS = std::round ((end - peak) * hop / b.sampleRate * 1000) / 1000;
	// spectrum of up to 200 ms from the peak: brightness and the low share, independent of the level
	size_t from = peak * hop, n = 4096;
	while (n > 256 && n > b.frames ())
		n >>= 1;
	if (from + n > b.frames ())
		from = b.frames () > n ? b.frames () - n : 0;
	std::vector<std::complex<double>> a (n);
	std::vector<double> P (n / 2 + 1, 0.0);
	for (auto& ch : b.channels)
	{
		for (size_t i = 0; i < n; ++i)
			a[i] = (from + i < ch.size () ? ch[from + i] : 0.0f) * (0.5 - 0.5 * std::cos (2 * M_PI * i / n));
		fft (a);
		for (size_t k = 0; k <= n / 2; ++k)
			P[k] += std::norm (a[k]);
	}
	double tot = 0, cen = 0, low = 0;
	for (size_t k = 1; k <= n / 2; ++k)
	{
		double hz = k * b.sampleRate / n;
		if (hz < 20)
			continue;
		tot += P[k];
		cen += P[k] * hz;
		if (hz < 250)
			low += P[k];
	}
	d.centroidHz = tot > 0 ? std::round (cen / tot) : 0;
	d.lowDb = tot > 0 && low > 0 ? std::round (10 * std::log10 (low / tot) * 10) / 10 : -60;
	return d;
}

double soundDistance (const SoundDescriptors& t, const SoundDescriptors& c, std::vector<std::string>* why)
{
	if (!t.valid || !c.valid)
		return INFINITY;
	struct Part
	{
		double d;
		std::string text;
	};
	std::vector<Part> parts;
	auto fmt = [] (double v, const char* unit) {
		char b[48];
		snprintf (b, sizeof b, v >= 100 ? "%.0f %s" : "%.2g %s", v, unit);
		return std::string (b);
	};
	// ratios on a log scale: twice as long, twice as bright is "1"
	double att = std::log2 (std::max (1.0, c.attackMs) / std::max (1.0, t.attackMs)) / 2;
	double dec = std::log2 (std::max (0.02, c.decayS) / std::max (0.02, t.decayS));
	double cen = std::log2 (std::max (50.0, c.centroidHz) / std::max (50.0, t.centroidHz));
	double low = (c.lowDb - t.lowDb) / 12;
	parts.push_back ({att, att > 0 ? "softer attack (" + fmt (c.attackMs, "ms") + " vs " + fmt (t.attackMs, "ms") + ")"
	                                : "harder attack (" + fmt (c.attackMs, "ms") + " vs " + fmt (t.attackMs, "ms") + ")"});
	parts.push_back ({dec, (dec > 0 ? "longer decay (" : "shorter decay (") + fmt (c.decayS, "s") + (c.sustained ? "+" : "") + " vs " + fmt (t.decayS, "s") + ")"});
	parts.push_back ({cen, (cen > 0 ? "brighter (" : "darker (") + fmt (c.centroidHz, "Hz") + " vs " + fmt (t.centroidHz, "Hz") + " centre of the spectrum)"});
	parts.push_back ({low, (low > 0 ? "more low end (" : "less low end (") + fmt (c.lowDb, "dB") + " vs " + fmt (t.lowDb, "dB") + " below 250 Hz)"});
	double sum = 0;
	for (auto& p : parts)
		sum += p.d * p.d;
	if (why)
	{
		std::sort (parts.begin (), parts.end (), [] (const Part& a, const Part& b) { return std::fabs (a.d) > std::fabs (b.d); });
		for (auto& p : parts)
			if (std::fabs (p.d) >= 0.25)
				why->push_back (p.text);
	}
	return std::round (std::sqrt (sum) * 100) / 100;
}

Overlap bandOverlap (const BandFrames& a, const BandFrames& b, const std::string& band, size_t maxRanges)
{
	Overlap o;
	auto idx = std::find (a.bands.begin (), a.bands.end (), band);
	if (idx == a.bands.end () || a.hopSeconds <= 0)
		return o;
	size_t j = idx - a.bands.begin ();
	auto peak = [&] (const BandFrames& f) {
		double p = -INFINITY;
		for (auto& fr : f.level)
			p = std::max (p, fr[j]);
		return p;
	};
	double pa = peak (a), pb = peak (b);
	auto active = [&] (const BandFrames& f, double pk, size_t k) {
		return k < f.level.size () && std::isfinite (f.level[k][j]) && f.level[k][j] >= kOverlapFloorDb && f.level[k][j] >= pk - kOverlapRangeDb;
	};
	size_t frames = std::max (a.level.size (), b.level.size ());
	size_t both = 0, either = 0;
	std::vector<OverlapRange> ranges;
	bool open = false;
	double sum = 0;
	size_t count = 0;
	for (size_t k = 0; k <= frames; ++k)
	{
		bool x = k < frames && active (a, pa, k), y = k < frames && active (b, pb, k);
		either += x || y;
		if (x && y)
		{
			++both;
			if (!open)
				ranges.push_back ({k * a.hopSeconds, 0, 0}), open = true, sum = 0, count = 0;
			sum += std::min (a.level[k][j], b.level[k][j]);
			++count;
		}
		else if (open)
		{
			ranges.back ().to = k * a.hopSeconds;
			ranges.back ().strengthDb = std::round (sum / count * 10) / 10;
			open = false;
		}
	}
	o.seconds = std::round (both * a.hopSeconds * 100) / 100;
	o.activeSeconds = std::round (either * a.hopSeconds * 100) / 100;
	o.fraction = either ? std::round ((double)both / either * 100) / 100 : 0;
	std::sort (ranges.begin (), ranges.end (), [] (const OverlapRange& l, const OverlapRange& r) {
		double sl = l.strengthDb + 10 * std::log10 (std::max (1e-3, l.to - l.from)), sr = r.strengthDb + 10 * std::log10 (std::max (1e-3, r.to - r.from));
		return sl > sr;
	});
	if (ranges.size () > maxRanges)
		ranges.resize (maxRanges);
	o.ranges = ranges;
	return o;
}

//------------------------------------------------------------------------
// Previews (issue #62)
//------------------------------------------------------------------------
namespace {

void cancelPoint (const CancelCheck& cancelled)
{
	if (cancelled && cancelled ())
		throw std::runtime_error ("cancelled");
}

void put16 (std::string& s, uint16_t v) { s.push_back ((char)(v & 0xFF)), s.push_back ((char)(v >> 8)); }
void put32 (std::string& s, uint32_t v) { for (int i = 0; i < 4; ++i) s.push_back ((char)((v >> (8 * i)) & 0xFF)); }
void put32be (std::string& s, uint32_t v) { for (int i = 3; i >= 0; --i) s.push_back ((char)((v >> (8 * i)) & 0xFF)); }

uint32_t crc32 (const std::string& s, size_t from = 0)
{
	static uint32_t table[256];
	static bool made = false;
	if (!made)
	{
		for (uint32_t n = 0; n < 256; ++n)
		{
			uint32_t c = n;
			for (int k = 0; k < 8; ++k)
				c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[n] = c;
		}
		made = true;
	}
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = from; i < s.size (); ++i)
		c = table[(c ^ (unsigned char)s[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

/** deflate with the fixed Huffman code: literals and runs (distance 1), which is what filtered palette images are */
struct Bits
{
	std::string out;
	uint32_t acc = 0;
	int n = 0;
	void put (uint32_t v, int bits)
	{
		for (int i = 0; i < bits; ++i)
		{
			acc |= ((v >> i) & 1u) << n;
			if (++n == 8)
				out.push_back ((char)acc), acc = 0, n = 0;
		}
	}
	void huff (uint32_t code, int len) // Huffman codes go most significant bit first
	{
		for (int i = len - 1; i >= 0; --i)
			put ((code >> i) & 1u, 1);
	}
	void literal (int v)
	{
		if (v < 144)
			huff (0x30 + v, 8);
		else if (v < 256)
			huff (0x190 + v - 144, 9);
		else if (v < 280)
			huff (v - 256, 7);
		else
			huff (0xC0 + v - 280, 8);
	}
	void run (int len) // 3..258, distance 1
	{
		static const int base[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
		static const int extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
		int i = 28;
		while (base[i] > len)
			--i;
		literal (257 + i);
		put ((uint32_t)(len - base[i]), extra[i]);
		huff (0, 5); // distance code 0: distance 1
	}
	void flush ()
	{
		if (n)
			out.push_back ((char)acc), acc = 0, n = 0;
	}
};

std::string zlibCompress (const std::string& data)
{
	Bits b;
	b.out = "\x78\x01";
	b.put (1, 1); // last block
	b.put (1, 2); // fixed Huffman
	for (size_t i = 0; i < data.size ();)
	{
		size_t r = 0;
		if (i > 0)
			while (r < 258 && i + r < data.size () && data[i + r] == data[i - 1])
				++r;
		if (r >= 3)
			b.run ((int)r), i += r;
		else
			b.literal ((unsigned char)data[i]), ++i;
	}
	b.literal (256);
	b.flush ();
	uint32_t a = 1, c = 0;
	for (unsigned char ch : data)
		a = (a + ch) % 65521, c = (c + a) % 65521;
	put32be (b.out, (c << 16) | a);
	return b.out;
}

void chunk (std::string& png, const char* type, const std::string& data)
{
	put32be (png, (uint32_t)data.size ());
	size_t at = png.size ();
	png += type;
	png += data;
	put32be (png, crc32 (png, at));
}

/** one channel per lane: mono folds every channel, more than two channels fold too */
std::vector<std::vector<float>> lanes (const Buffer& b, bool mono)
{
	if (b.channels.empty ())
		return {};
	if (!mono && b.channels.size () <= 2)
		return b.channels;
	std::vector<float> m (b.frames (), 0.0f);
	for (auto& ch : b.channels)
		for (size_t i = 0; i < m.size (); ++i)
			m[i] += ch[i] / (float)b.channels.size ();
	return {m};
}

} // namespace

std::string base64 (const std::string& in)
{
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve ((in.size () + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < in.size (); i += 3)
	{
		uint32_t n = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
		for (int k = 3; k >= 0; --k)
			out.push_back (t[(n >> (6 * k)) & 63]);
	}
	if (i < in.size ())
	{
		uint32_t n = (unsigned char)in[i] << 16;
		if (i + 1 < in.size ())
			n |= (unsigned char)in[i + 1] << 8;
		out.push_back (t[(n >> 18) & 63]);
		out.push_back (t[(n >> 12) & 63]);
		out.push_back (i + 1 < in.size () ? t[(n >> 6) & 63] : '=');
		out.push_back ('=');
	}
	return out;
}

std::string wav16 (const Buffer& b, bool mono)
{
	auto ch = lanes (b, mono);
	const uint16_t nch = (uint16_t)ch.size ();
	const size_t n = b.frames ();
	const uint32_t rate = (uint32_t)std::lround (b.sampleRate);
	std::string s;
	s.reserve (44 + n * nch * 2);
	s += "RIFF";
	put32 (s, (uint32_t)(36 + n * nch * 2));
	s += "WAVEfmt ";
	put32 (s, 16);
	put16 (s, 1);
	put16 (s, nch);
	put32 (s, rate);
	put32 (s, rate * nch * 2);
	put16 (s, (uint16_t)(nch * 2));
	put16 (s, 16);
	s += "data";
	put32 (s, (uint32_t)(n * nch * 2));
	for (size_t i = 0; i < n; ++i)
		for (auto& c : ch)
		{
			long v = std::lround (std::clamp ((double)c[i], -1.0, 1.0) * 32767.0);
			put16 (s, (uint16_t)(int16_t)v);
		}
	return s;
}

std::string png (int w, int h, const std::vector<uint8_t>& px, const std::vector<uint32_t>& pal)
{
	if (w <= 0 || h <= 0 || px.size () != (size_t)w * h || pal.empty () || pal.size () > 256)
		throw std::runtime_error ("png: bad image");
	std::string raw;
	raw.reserve ((size_t)(w + 1) * h);
	for (int y = 0; y < h; ++y)
	{ // filter None or Up, whichever leaves fewer changes from byte to byte (long runs compress)
		const uint8_t* row = &px[(size_t)y * w];
		const uint8_t* up = y ? &px[(size_t)(y - 1) * w] : nullptr;
		size_t breaksNone = 0, breaksUp = 0;
		for (int x = 1; x < w; ++x)
		{
			breaksNone += row[x] != row[x - 1];
			if (up)
				breaksUp += (uint8_t)(row[x] - up[x]) != (uint8_t)(row[x - 1] - up[x - 1]);
		}
		bool useUp = up && breaksUp < breaksNone;
		raw.push_back (useUp ? 2 : 0);
		for (int x = 0; x < w; ++x)
			raw.push_back ((char)(useUp ? (uint8_t)(row[x] - up[x]) : row[x]));
	}
	std::string out = "\x89PNG\r\n\x1a\n";
	std::string ihdr;
	put32be (ihdr, (uint32_t)w);
	put32be (ihdr, (uint32_t)h);
	ihdr += std::string ("\x08\x03\x00\x00\x00", 5);
	chunk (out, "IHDR", ihdr);
	std::string plte;
	for (uint32_t c : pal)
		plte.push_back ((char)((c >> 16) & 0xFF)), plte.push_back ((char)((c >> 8) & 0xFF)), plte.push_back ((char)(c & 0xFF));
	chunk (out, "PLTE", plte);
	chunk (out, "IDAT", zlibCompress (raw));
	chunk (out, "IEND", "");
	return out;
}

std::string waveformPng (const Buffer& b, int w, int h, const std::vector<Marker>& bars, const CancelCheck& cancelled)
{
	w = std::clamp (w, 16, 4096);
	h = std::clamp (h, 16, 2048);
	enum : uint8_t { Bg, Axis, Bar, Peak, Rms, Clip, Separator };
	const std::vector<uint32_t> pal = {0xFFFFFF, 0xD4D4D4, 0xA6A6BA, 0x7C9CD6, 0x1F4A8C, 0xD03030, 0x808080};
	std::vector<uint8_t> px ((size_t)w * h, Bg);
	auto lane = lanes (b, false);
	const size_t n = b.frames ();
	const int nl = std::max<int> (1, (int)lane.size ());
	const double secs = b.seconds ();
	auto vline = [&] (int x, int y0, int y1, uint8_t c) {
		for (int y = std::max (0, y0); y <= std::min (h - 1, y1); ++y)
			px[(size_t)y * w + x] = c;
	};
	for (auto& m : bars)
		if (secs > 0 && m.at >= 0 && m.at < secs)
			vline (std::clamp ((int)(m.at / secs * w), 0, w - 1), 0, h - 1, Bar);
	for (int l = 0; l < nl; ++l)
	{
		const int top = l * h / nl, bottom = (l + 1) * h / nl - 1, lh = bottom - top + 1;
		auto yOf = [&] (double v) { return top + (int)std::lround ((1.0 - std::clamp (v, -1.0, 1.0)) / 2.0 * (lh - 1)); };
		for (int x = 0; x < w; ++x)
			if (px[(size_t)yOf (0) * w + x] == Bg)
				px[(size_t)yOf (0) * w + x] = Axis;
		if (l > 0)
			for (int x = 0; x < w; ++x)
				px[(size_t)top * w + x] = Separator;
		if (lane.empty () || n == 0)
			continue;
		const auto& ch = lane[(size_t)l];
		for (int x = 0; x < w; ++x)
		{
			if ((x & 63) == 0)
				cancelPoint (cancelled);
			size_t a = (size_t)((double)x * n / w), e = std::max (a + 1, (size_t)((double)(x + 1) * n / w));
			e = std::min (e, n);
			if (a >= n)
				break;
			float lo = ch[a], hi = ch[a];
			double sq = 0;
			for (size_t i = a; i < e; ++i)
				lo = std::min (lo, ch[i]), hi = std::max (hi, ch[i]), sq += (double)ch[i] * ch[i];
			double rms = std::sqrt (sq / (double)(e - a));
			if (std::max (std::fabs (lo), std::fabs (hi)) < 1e-5)
				continue; // below -100 dBFS: the axis shows it
			bool clip = std::max (std::fabs (lo), std::fabs (hi)) >= b.clipLevel;
			vline (x, yOf (hi), yOf (lo), clip ? Clip : Peak);
			vline (x, yOf (std::min<double> (rms, hi)), yOf (std::max<double> (-rms, lo)), clip ? Clip : Rms);
		}
	}
	return png (w, h, px, pal);
}

std::string spectrogramPng (const Buffer& b, int w, int h, const std::vector<Marker>& bars, SpectrogramInfo& info, const CancelCheck& cancelled)
{
	w = std::clamp (w, 16, 4096);
	h = std::clamp (h, 16, 2048);
	const size_t n = b.frames ();
	if (n == 0 || b.sampleRate <= 0)
		throw std::runtime_error ("the excerpt contains no samples");
	auto mono = lanes (b, true)[0];
	size_t N = 2048;
	while (N < 16384 && N < 2048.0 * b.sampleRate / 48000.0 * 0.75)
		N <<= 1;
	while (N > 512 && N > 2048.0 * b.sampleRate / 48000.0 * 1.5)
		N >>= 1;
	info.fftSize = (int)N;
	info.fromHz = 20;
	info.toHz = std::min (20000.0, b.sampleRate / 2);
	info.floorDb = -100;
	info.topDb = 0;
	info.columnSeconds = b.seconds () / w;
	const double binHz = b.sampleRate / N, ratio = info.toHz / info.fromHz;
	// palette: 0..253 dark to bright (black, violet, red, orange, yellow, white), 254 bar ticks
	std::vector<uint32_t> pal;
	const double stops[][4] = {{0, 0, 0, 0}, {0.25, 60, 15, 110}, {0.5, 180, 40, 90}, {0.7, 240, 110, 30}, {0.88, 250, 210, 60}, {1, 255, 255, 235}};
	for (int i = 0; i < 254; ++i)
	{
		double t = i / 253.0;
		int s = 0;
		while (s < 4 && t > stops[s + 1][0])
			++s;
		double f = (t - stops[s][0]) / (stops[s + 1][0] - stops[s][0]);
		uint32_t rgb = 0;
		for (int c = 1; c <= 3; ++c)
			rgb = (rgb << 8) | (uint32_t)std::lround (stops[s][c] + f * (stops[s + 1][c] - stops[s][c]));
		pal.push_back (rgb);
	}
	pal.push_back (0x40E0FF);
	std::vector<double> win (N);
	for (size_t i = 0; i < N; ++i)
		win[i] = 0.5 - 0.5 * std::cos (2 * M_PI * i / N);
	// row r (0 = top): the band [lo, hi) of the logarithmic axis; the loudest bin in it (the nearest bin if narrower)
	std::vector<std::pair<size_t, size_t>> rows ((size_t)h);
	for (int r = 0; r < h; ++r)
	{
		int i = h - 1 - r;
		double lo = info.fromHz * std::pow (ratio, (double)i / h), hi = info.fromHz * std::pow (ratio, (double)(i + 1) / h);
		size_t k0 = (size_t)std::ceil (lo / binHz), k1 = (size_t)std::floor (hi / binHz);
		if (k1 < k0)
			k0 = k1 = (size_t)std::lround (std::sqrt (lo * hi) / binHz);
		rows[(size_t)r] = {std::min (k0, N / 2), std::min (k1, N / 2)};
	}
	std::vector<uint8_t> px ((size_t)w * h, 0);
	std::vector<std::complex<double>> a (N);
	std::vector<double> mag (N / 2 + 1);
	for (int x = 0; x < w; ++x)
	{
		if ((x & 31) == 0)
			cancelPoint (cancelled);
		long centre = (long)(((double)x + 0.5) * n / w), start = centre - (long)N / 2;
		for (size_t i = 0; i < N; ++i)
		{
			long s = start + (long)i;
			a[i] = (s >= 0 && s < (long)n ? mono[(size_t)s] : 0.0f) * win[i];
		}
		fft (a);
		for (size_t k = 0; k <= N / 2; ++k)
			mag[k] = std::norm (a[k]);
		for (int r = 0; r < h; ++r)
		{
			double p = 0;
			for (size_t k = rows[(size_t)r].first; k <= rows[(size_t)r].second; ++k)
				p = std::max (p, mag[k]);
			// a full-scale sine peaks at (N/4)^2 with a Hann window: that is 0 dB
			double d = 10.0 * std::log10 (std::max (p, kTiny) / ((double)N * N / 16.0));
			double t = std::clamp ((d - info.floorDb) / (info.topDb - info.floorDb), 0.0, 1.0);
			px[(size_t)r * w + x] = (uint8_t)std::lround (t * 253);
		}
	}
	const double secs = b.seconds ();
	for (auto& m : bars)
		if (secs > 0 && m.at >= 0 && m.at < secs)
		{
			int x = std::clamp ((int)(m.at / secs * w), 0, w - 1);
			for (int y = 0; y < std::min (h, 6); ++y)
				px[(size_t)y * w + x] = 254;
		}
	return png (w, h, px, pal);
}

//------------------------------------------------------------------------
// Normal render variation (issue #54)
//------------------------------------------------------------------------
namespace {

/** a metric's value in an analysis: a number, or nothing (missing, null = silent or not measurable) */
std::optional<double> metricValue (const json& an, const MetricDef& d)
{
	if (d.pointer.rfind ("band:", 0) == 0)
	{
		std::string name = d.pointer.substr (5);
		if (an.contains ("spectrum") && an["spectrum"].contains ("bands"))
			for (auto& b : an["spectrum"]["bands"])
				if (b.value ("band", "") == name && b.contains ("level_db") && b["level_db"].is_number ())
					return b["level_db"].get<double> ();
		return std::nullopt;
	}
	json::json_pointer p (d.pointer);
	if (!an.contains (p) || !an[p].is_number ())
		return std::nullopt;
	return an[p].get<double> ();
}

double roundTo (double v, double step)
{ // by the inverse, so 0.3 prints as 0.3 (30 * 0.01 does not)
	if (step >= 1)
		return std::round (v / step) * step;
	double inv = std::round (1.0 / step);
	return std::round (v * inv) / inv;
}

} // namespace

std::vector<MetricDef> variationMetrics (const json& an)
{
	std::vector<MetricDef> m = {
	    {"integrated_lufs", "/loudness/integrated_lufs", "LUFS", 0.1},
	    {"short_term_max_lufs", "/loudness/short_term_max_lufs", "LUFS", 0.1},
	    {"momentary_max_lufs", "/loudness/momentary_max_lufs", "LUFS", 0.1},
	    {"loudness_range_lu", "/loudness/range_lu", "LU", 0.1},
	    {"peak_dbfs", "/level/peak_dbfs", "dBFS", 0.1},
	    {"true_peak_dbtp", "/level/true_peak_dbtp", "dBTP", 0.1},
	    {"rms_dbfs", "/level/rms_dbfs", "dBFS", 0.1},
	    {"crest_db", "/level/crest_db", "dB", 0.1},
	    {"stereo_correlation", "/stereo/correlation", "", 0.01},
	    {"side_to_mid_db", "/stereo/side_to_mid_db", "dB", 0.1},
	    {"balance_db", "/stereo/balance_db", "dB", 0.1},
	    {"centroid_hz", "/spectrum/centroid_hz", "Hz", 1},
	};
	if (an.contains ("spectrum") && an["spectrum"].contains ("bands"))
		for (auto& b : an["spectrum"]["bands"])
			m.push_back ({"band_" + b.value ("band", std::string ("?")) + "_db", "band:" + b.value ("band", std::string ("?")), "dB", 0.1});
	return m;
}

// A solo voice only. Track energy in 10 ms bins, estimate periodicity on
// overlapping 40 ms windows. Unvoiced frames are missing, never zero cents.
VocalContour vocalContour (const Buffer& b, const std::function<void ()>& cancel)
{
	VocalContour out;
	out.rate = b.sampleRate;
	out.frames = b.frames ();
	out.channels = b.channels.size ();
	if (out.rate < 6000 || !out.channels)
		return out;
	std::vector<double> x (240);
	for (size_t block = 0; ; ++block)
	{
		if (cancel && block % 100 == 0) cancel ();
		const auto pos = [&] (size_t i) { return (size_t)std::llround ((block * 60 + i) * out.rate / 6000); };
		if (pos (240) > out.frames) break;
		double power = 0, mean = 0;
		for (size_t i = 0; i < x.size (); ++i)
		{
			double sum = 0;
			size_t start = pos (i), end = pos (i + 1);
			for (size_t j = start; j < end; ++j)
				for (const auto& channel : b.channels) sum += channel[j];
			x[i] = sum / ((end - start) * out.channels);
			mean += x[i];
			if (i >= 90 && i < 150) power += x[i] * x[i];
		}
		out.level.push_back (std::sqrt (power / 60));
		out.pitch.push_back (0);
		if (block % 2 || out.level.back () < .001) continue;
		for (auto& sample : x) sample -= mean / x.size ();
		double score[83] = {};
		for (int lag = 5; lag <= 82; ++lag)
		{
			double energy = 0, cross = 0;
			for (int j = 0; j < 158; ++j)
			{
				double u = x[j], v = x[j + lag];
				energy += u * u + v * v;
				cross += u * v;
			}
			if (energy > 0) score[lag] = 2 * cross / energy;
		}
		int best = 0;
		for (int d = 6; d <= 80; ++d)
			if (score[d] > .75 && score[d] > score[d-1] && score[d] >= score[d+1] && score[d] > score[best] + .14)
				best = d;
		if (best)
		{
			double l = score[best-1], m = score[best], r = score[best+1];
			out.pitch.back () = 6000 / (best + .5 * (l - r) / (l + r - 2*m));
		}
	}
	return out;
}

json vocalConsistency (const std::vector<VocalContour>& takes, const json& metrics)
{
	json report = {{"status", "insufficient_evidence"}, {"pairs", json::array ()},
	               {"scope", "Solo voice. Acoustic screening only. Listen for diction, phrasing and possible octave errors."},
	               {"review_limits", {{"pitch_median_cents", 35}, {"pitch_p95_cents", 100}, {"envelope_similarity_min", .95},
	                                  {"absolute_lag_ms", 20}, {"joint_voiced_fraction_min", .7}, {"local_level_p95_db", 3}, {"loudness_lu", 1}, {"centroid_percent", 10}}}};
	if (takes.size () < 2) return report;
	bool insufficient = takes.size () < 3, review = false;
	for (size_t a = 0; a < takes.size (); ++a)
		for (size_t b = a + 1; b < takes.size (); ++b)
		{
			const auto& x = takes[a];
			const auto& y = takes[b];
			if (x.rate != y.rate || x.channels != y.channels || x.frames != y.frames || x.level.size () != y.level.size ())
			{
				report["reason"] = "Different rates, channel counts or frame counts";
				return report;
			}
			std::vector<double> cents, levels;
			double xx = 0, xy = 0, yy = 0, worst = 0;
			size_t voiced = 0, worstAt = 0;
			for (size_t i = 0; i < x.level.size (); ++i)
			{
				double u = x.level[i], v = y.level[i];
				xx += u*u; xy += u*v; yy += v*v;
				if (x.pitch[i] || y.pitch[i]) ++voiced;
				if (x.pitch[i] && y.pitch[i])
					cents.push_back (1200 * std::abs (std::log2 (x.pitch[i] / y.pitch[i])));
				if (std::max (u,v) > .005)
				{
					double delta = std::abs (20 * std::log10 (std::max (u,.0001) / std::max (v,.0001)));
					levels.push_back (delta);
					if (delta > worst) worst = delta, worstAt = i;
				}
			}
			json pair = {{"passes", {a+1,b+1}}, {"joint_voiced_frames", cents.size ()}, {"union_voiced_frames", voiced}};
			if (cents.size () < 20 || levels.empty () || !(xx*yy > 0))
				insufficient = true;
			else
			{
				std::sort (cents.begin (), cents.end ());
				std::sort (levels.begin (), levels.end ());
				// Estimate a global timing offset without shifting the audio.
				double similarity = xy / std::sqrt (xx*yy), best = similarity;
				int lag = 0;
				for (int step = -10; step <= 10; ++step)
				{
					double cross = 0;
					for (size_t j = (size_t)std::max (0,-step); j + std::max (0,step) < x.level.size (); ++j)
						cross += x.level[j] * y.level[j + step];
					if (cross / std::sqrt (xx*yy) > best + 1e-8)
						best = cross / std::sqrt (xx*yy), lag = step;
				}
				pair["envelope_lag_ms"] = lag * 10;
				if (std::abs (lag) > 2) review = true;
				double median = cents[cents.size ()/2],
				       p95 = cents[(cents.size ()-1)*95/100], level = levels[(levels.size ()-1)*95/100];
				pair.update (json {{"envelope_similarity", similarity}, {"pitch_median_cents", median},
				                   {"pitch_p95_cents", p95}, {"local_level_p95_db", level},
				                   {"largest_level_difference_s", .02 + .01*worstAt}});
				if (cents.size () < .7*voiced || median > 35 || p95 > 100 || similarity < .95 || level > 3) review = true;
			}
			report["pairs"].push_back (pair);
		}
	if (!metrics.contains ("integrated_lufs") || !metrics.contains ("centroid_hz"))
		insufficient = true;
	else
	{
		double lu = metrics.at ("integrated_lufs").at ("spread");
		auto& hz = metrics.at ("centroid_hz");
		double colour = 100 * hz.at ("spread").get<double> () / std::max (1., hz.at ("mean").get<double> ());
		report["loudness_spread_lu"] = lu;
		report["centroid_spread_percent"] = colour;
		if (lu > 1 || colour > 10) review = true;
	}
	if (insufficient) report["reason"] = "Need three comparable passes, measurable loudness and spectrum, and 20 jointly pitched frames per pair";
	else report["status"] = review ? "review" : "consistent";
	return report;
}

json variation (const std::vector<json>& passes, const std::vector<json>& nullTests)
{
	json out = {{"passes", passes.size ()}, {"metrics", json::object ()}, {"unavailable", json::object ()}};
	if (passes.empty ())
		return out;
	std::vector<MetricDef> defs;
	std::set<std::string> seen;
	for (auto& p : passes)
		for (auto& d : variationMetrics (p))
			if (seen.insert (d.name).second)
				defs.push_back (d);
	for (auto& d : defs)
	{
		json values = json::array ();
		std::vector<int> missing;
		double lo = INFINITY, hi = -INFINITY, sum = 0;
		for (size_t i = 0; i < passes.size (); ++i)
		{
			auto v = metricValue (passes[i], d);
			if (!v)
			{
				values.push_back (nullptr);
				missing.push_back ((int)i + 1);
				continue;
			}
			values.push_back (*v);
			lo = std::min (lo, *v), hi = std::max (hi, *v), sum += *v;
		}
		if (!missing.empty ())
		{
			std::string which;
			for (int k : missing)
				which += (which.empty () ? "" : ", ") + std::to_string (k);
			bool none = missing.size () == passes.size ();
			std::string why = d.name.rfind ("stereo", 0) == 0 || d.name == "side_to_mid_db" || d.name == "balance_db"
			                      ? "not stereo, or a silent channel"
			                      : "silent, too short or not measurable";
			out["unavailable"][d.name] = {{"values", values},
			                              {"reason", (none ? std::string ("in no pass") : "in pass " + which) + ": " + why}};
			continue;
		}
		size_t k = passes.size ();
		out["metrics"][d.name] = {{"unit", d.unit},
		                          {"values", values},
		                          {"min", lo},
		                          {"max", hi},
		                          {"spread", roundTo (hi - lo, d.resolution * 0.1)},
		                          {"mean", roundTo (sum / k, d.resolution * 0.1)},
		                          {"resolution", d.resolution}};
	}
	if (!nullTests.empty ())
	{
		bool identical = true;
		json diffs = json::array ();
		for (auto& t : nullTests)
		{
			identical = identical && t.value ("identical", false);
			diffs.push_back (t.contains ("difference_db") ? t["difference_db"] : json (nullptr));
		}
		out["null_test"] = {{"identical", identical},
		                    {"difference_db", diffs},
		                    {"note", "Exact samples are a technical diagnostic. Use musical consistency for independent vocal performances."}};
	}
	json notes = json::array ();
	if (passes.size () < 3)
		notes.push_back ("Fewer than 3 passes: the spread is a lower bound; differences outside it count as insufficient evidence.");
	notes.push_back ("The spread is what unchanged renders of exactly this range, these tracks and this routing do; another sound, "
	                 "range or metric needs its own baseline.");
	out["notes"] = notes;
	out["enough_passes"] = passes.size () >= 3;
	return out;
}

json classify (const json& base, const json& an)
{
	const int passes = base.value ("passes", 0);
	json out = {{"passes", passes}, {"metrics", json::object ()}};
	json summary = {{"within_spread", json::array ()}, {"larger_than_spread", json::array ()}, {"insufficient", json::array ()}, {"unavailable", json::array ()}};
	std::map<std::string, MetricDef> defs;
	for (auto& d : variationMetrics (an))
		defs[d.name] = d;
	if (base.contains ("unavailable"))
		for (auto& [name, v] : base["unavailable"].items ())
			out["metrics"][name] = {{"verdict", "unavailable"}, {"why", "not measured in the baseline: " + v.value ("reason", std::string ())}},
			summary["unavailable"].push_back (name);
	if (base.contains ("metrics"))
		for (auto& [name, m] : base["metrics"].items ())
		{
			auto d = defs.find (name);
			std::optional<double> v;
			if (d != defs.end ())
				v = metricValue (an, d->second);
			if (!v)
			{
				out["metrics"][name] = {{"verdict", "unavailable"}, {"why", "not measured in the new render (silent, too short, mono or other bands)"}};
				summary["unavailable"].push_back (name);
				continue;
			}
			const double lo = m["min"], hi = m["max"], spread = m["spread"], res = m.value ("resolution", 0.1);
			double outside = *v < lo - res ? lo - *v : (*v > hi + res ? *v - hi : 0.0);
			std::string verdict;
			if (outside == 0.0)
				verdict = "within_spread";
			else if (passes >= 3 && outside > std::max (spread, res) + 1e-9)
				verdict = "larger_than_spread";
			else
				verdict = "insufficient";
			const double mean = m.value ("mean", (lo + hi) / 2);
			out["metrics"][name] = {{"value", *v},
			                        {"change_from_mean", roundTo (*v - mean, res * 0.1)},
			                        {"baseline_min", lo},
			                        {"baseline_max", hi},
			                        {"spread", spread},
			                        {"verdict", verdict}};
			summary[verdict].push_back (name);
		}
	out["summary"] = summary;
	json notes = json::array ();
	if (passes < 3)
		notes.push_back ("The baseline has fewer than 3 passes: a value outside it is insufficient evidence, not a measured change.");
	notes.push_back ("larger_than_spread means the measurement very likely changed beyond normal render variation; it does not say "
	                 "whether the result sounds better.");
	if (base.contains ("null_test") && !base["null_test"].value ("identical", true))
		notes.push_back ("This sound is not sample-identical from render to render: a failing null test (difference_db) says nothing "
		                 "about the edit.");
	out["notes"] = notes;
	return out;
}

} // namespace CubaseMcp::Audio

//------------------------------------------------------------------------
// Song form (issue #65)
//------------------------------------------------------------------------
namespace CubaseMcp::Audio {

namespace {

constexpr double kShapeFloor = -40.0; // a band more than 40 dB below the total counts as absent
constexpr double kNovelty = 1.0;      // a boundary needs at least this much change of sound

struct Features
{
	std::vector<double> shape; // dB relative to the total, floored
	double density = 0;        // attacks per second
	double width = -30;        // side to mid dB (-30: mono or silent)
	double level = -120;       // dB (power), only for level steps, never for boundaries
};

double featureDistance (const Features& a, const Features& b)
{
	double s = 0;
	size_t n = std::min (a.shape.size (), b.shape.size ());
	for (size_t j = 0; j < n; ++j)
		s += (a.shape[j] - b.shape[j]) * (a.shape[j] - b.shape[j]);
	double dShape = n ? std::sqrt (s / n) / 4.0 : 0;
	double dDens = std::fabs (std::log2 ((a.density + 1.0) / (b.density + 1.0))); // +1: a hit more or less in a sparse bar is no change
	double dWidth = std::fabs (a.width - b.width) / 6.0;
	return std::sqrt (dShape * dShape + dDens * dDens + dWidth * dWidth);
}

Features meanOf (const std::vector<Features>& f, size_t from, size_t to)
{
	Features m;
	m.shape.assign (f.empty () ? 0 : f[0].shape.size (), 0.0);
	size_t n = 0;
	double pow = 0;
	for (size_t k = from; k < to && k < f.size (); ++k, ++n)
	{
		for (size_t j = 0; j < m.shape.size (); ++j)
			m.shape[j] += f[k].shape[j];
		m.density += f[k].density;
		m.width += f[k].width;
		pow += std::pow (10.0, f[k].level / 10);
	}
	if (!n)
		return m;
	for (auto& v : m.shape)
		v /= n;
	m.density /= n;
	m.width = (m.width + 30.0) / n; // m.width started at -30
	m.level = 10 * std::log10 (pow / n + 1e-30);
	return m;
}

/** side to mid in dB of [a, e) frames; NAN for mono or silence */
double widthDb (const Buffer& b, size_t a, size_t e)
{
	if (b.channels.size () != 2)
		return NAN;
	double ll = 0, rr = 0, lr = 0;
	for (size_t i = a; i < e && i < b.frames (); ++i)
	{
		double l = b.channels[0][i], r = b.channels[1][i];
		ll += l * l, rr += r * r, lr += l * r;
	}
	double mid = (ll + rr + 2 * lr) / 4, side = (ll + rr - 2 * lr) / 4;
	if (mid < 1e-12 && side < 1e-12)
		return NAN;
	return std::clamp (10 * std::log10 ((side + 1e-12) / (mid + 1e-12)), -30.0, 10.0);
}

struct TempoGuess
{
	double bpm = 0, confidence = 0;
};

/** One tempo for the whole file from the attacks: autocorrelation of the attack strength (10 ms resolution), with
 *  the second multiple of the period as support, 60-180 BPM, a mild preference for 80-160. */
TempoGuess guessTempo (const std::vector<Onset>& on, double seconds)
{
	const double res = 0.01;
	if (on.size () < 8 || seconds < 4)
		return {};
	size_t n = (size_t)(seconds / res) + 2;
	std::vector<double> e (n, 0.0), s (n, 0.0);
	for (auto& o : on)
	{
		size_t i = (size_t)std::lround (o.at / res);
		if (i < n)
			e[i] += std::min (o.riseDb, 30.0);
	}
	for (size_t i = 0; i < n; ++i)
		s[i] = e[i] + 0.5 * ((i ? e[i - 1] : 0) + (i + 1 < n ? e[i + 1] : 0));
	auto ac = [&] (size_t lag) {
		double sum = 0;
		for (size_t i = 0; i + lag < n; ++i)
			sum += s[i] * s[i + lag];
		return sum / (double)(n - lag);
	};
	double r0 = ac (0);
	if (r0 <= 0)
		return {};
	const size_t lo = (size_t)(60.0 / 180 / res), hi = (size_t)(60.0 / 60 / res);
	std::vector<double> r (2 * hi + 3, 0.0);
	for (size_t L = lo - 1; L < r.size () && L < n; ++L)
		r[L] = ac (L) / r0;
	double best = -1, mean = 0;
	size_t bestL = 0;
	for (size_t L = lo; L <= hi; ++L)
	{
		mean += r[L];
		double bpm = 60.0 / (L * res);
		double pref = std::exp (-0.5 * std::pow (std::log2 (bpm / 115.0) / 0.9, 2));
		double score = (r[L] + 0.5 * r[2 * L]) * (0.7 + 0.3 * pref);
		if (score > best)
			best = score, bestL = L;
	}
	mean /= (hi - lo + 1);
	if (!bestL)
		return {};
	double L = bestL; // parabolic refinement
	double y0 = r[bestL - 1], y1 = r[bestL], y2 = r[bestL + 1];
	double den = y0 - 2 * y1 + y2;
	if (std::fabs (den) > 1e-12)
		L += std::clamp (0.5 * (y0 - y2) / den, -0.5, 0.5);
	TempoGuess g;
	g.bpm = std::round (60.0 / (L * res) * 10) / 10;
	g.confidence = std::round (std::clamp ((r[bestL] - mean) / std::max (1e-9, 1 - mean), 0.0, 1.0) * 100) / 100;
	return g;
}

std::string normalName (std::string s)
{
	std::string out;
	for (char c : s)
		if (std::isalpha ((unsigned char)c))
			out += (char)std::tolower ((unsigned char)c);
	if (out == "refrain" || out == "hook")
		return "chorus";
	if (out == "strophe")
		return "verse";
	if (out == "prechorus" || out == "build" || out == "buildup")
		return "pre-chorus";
	if (out == "break" || out == "breakdown" || out == "middleeight")
		return "bridge";
	return out;
}

Features sectionFeatures (const FormSection& s)
{
	Features f;
	f.shape = s.shape;
	f.density = s.density;
	f.width = std::isnan (s.widthDb) ? -30 : s.widthDb;
	f.level = std::isnan (s.loudness) ? -120 : s.loudness;
	return f;
}

double r1 (double x) { return std::round (x * 10) / 10; }
double r2f (double x) { return std::round (x * 100) / 100; }
json numOrNull (double x, int digits = 1)
{
	if (std::isnan (x) || std::isinf (x))
		return nullptr;
	return digits == 2 ? r2f (x) : r1 (x);
}

} // namespace

Form form (const Buffer& b, const FormOptions& o)
{
	Form f;
	f.seconds = b.seconds ();
	f.position = o.position;
	if (b.frames () == 0 || b.sampleRate <= 0)
		throw std::runtime_error ("the file contains no samples");
	const double sr = b.sampleRate;
	auto on = onsets (b, 0.5, 0.05);

	// --- tempo and bar lines -----------------------------------------------------------------------
	std::vector<double> bars, barNo, barLen; // bar lines in seconds (ascending), their numbers and nominal lengths
	if (!o.barStarts.empty ())
	{
		bars = o.barStarts;
		for (size_t i = 0; i < bars.size (); ++i)
		{
			barNo.push_back (o.barNumber0 + (double)i);
			barLen.push_back (i + 1 < bars.size () ? bars[i + 1] - bars[i] : (i ? bars[i] - bars[i - 1] : f.seconds));
		}
		if (!bars.empty () && bars[0] > 0.05) // the file starts inside a bar
		{
			bars.insert (bars.begin (), 0.0);
			barNo.insert (barNo.begin (), o.barNumber0 - o.barStarts[0] / barLen[0]);
			barLen.insert (barLen.begin (), barLen[0]);
		}
		f.tempoSource = "project";
		f.downbeatSource = "project";
		f.tempoConfidence = 1;
	}
	else
	{
		TempoGuess g;
		if (o.bpm > 0)
			g = {o.bpm, 1.0}, f.tempoSource = "given";
		else
		{
			g = guessTempo (on, f.seconds);
			f.tempoSource = g.bpm > 0 ? "inferred" : "none";
		}
		f.bpm = g.bpm;
		f.tempoConfidence = g.confidence;
		f.beatsPerBar = o.beatsPerBar > 0 ? o.beatsPerBar : 4;
		if (g.bpm > 0 && (o.bpm > 0 || g.confidence >= 0.35))
		{
			double len = 60.0 / g.bpm * f.beatsPerBar;
			if (o.downbeat >= 0)
				f.downbeat = o.downbeat, f.downbeatSource = "given";
			else
				f.downbeat = on.empty () ? 0 : on.front ().at, f.downbeatSource = "first attack";
			double first = f.downbeat - std::floor (f.downbeat / len + 1e-9) * len; // earliest bar line >= 0
			double firstNo = 1 - std::round ((f.downbeat - first) / len);
			if (first > 0.05) // a pickup before the first bar line
				bars.push_back (0), barNo.push_back (firstNo - first / len), barLen.push_back (len);
			for (double t = first; t < f.seconds - 1e-6; t += len)
				bars.push_back (t), barNo.push_back (firstNo++), barLen.push_back (len);
		}
		else if (g.bpm > 0)
			f.limits.push_back ("the tempo is uncertain (confidence " + std::to_string ((int)std::lround (g.confidence * 100)) +
			                    "%): sections are measured in seconds, not bars; give reference_bpm for bar positions");
		else
			f.limits.push_back ("too few clear attacks for a tempo: sections are measured in seconds, not bars");
	}
	f.barGrid = bars.size () >= 2;
	auto barAt = [&] (double t) -> double {
		if (bars.size () < 2)
			return 0;
		size_t i = std::upper_bound (bars.begin (), bars.end (), t + 1e-6) - bars.begin ();
		i = i ? i - 1 : 0;
		return barNo[i] + (t - bars[i]) / barLen[i];
	};

	// --- blocks ------------------------------------------------------------------------------------------
	std::vector<std::pair<double, double>> blocks;
	if (f.barGrid)
	{
		for (size_t i = 0; i < bars.size (); ++i)
		{
			double a = bars[i], e = i + 1 < bars.size () ? bars[i + 1] : f.seconds;
			if (e > f.seconds)
				e = f.seconds;
			if (e - a > 1e-3)
				blocks.push_back ({a, e});
		}
	}
	else
		for (double t = 0; t < f.seconds - 1e-6; t += 2.0)
			blocks.push_back ({t, std::min (f.seconds, t + 2.0)});
	if (blocks.size () > 1 && blocks.back ().second - blocks.back ().first < 0.5)
	{
		blocks[blocks.size () - 2].second = blocks.back ().second;
		blocks.pop_back ();
	}
	BandFrames bf = bandFrames (b);
	std::vector<Features> feats;
	for (auto& [a, e] : blocks)
	{
		std::vector<double> pw (bf.bands.size (), 0.0);
		size_t cnt = 0;
		for (size_t k = 0; k < bf.level.size (); ++k)
		{
			// frames inside the block only: one frame across a boundary leaks the next section's attack into this one
			double s0 = k * bf.hopSeconds, s1 = s0 + 2 * bf.hopSeconds;
			if (s0 >= a - 1e-9 && s1 <= e + 1e-9)
			{
				for (size_t j = 0; j < pw.size (); ++j)
					pw[j] += std::isfinite (bf.level[k][j]) ? std::pow (10.0, bf.level[k][j] / 10) : 0;
				++cnt;
			}
		}
		if (!cnt && !bf.level.empty ())
		{
			size_t k = std::min (bf.level.size () - 1, (size_t)(a / std::max (1e-9, bf.hopSeconds)));
			for (size_t j = 0; j < pw.size (); ++j)
				pw[j] = std::isfinite (bf.level[k][j]) ? std::pow (10.0, bf.level[k][j] / 10) : 0;
			cnt = 1;
		}
		double total = 0;
		for (double p : pw)
			total += p;
		Features ft;
		ft.level = 10 * std::log10 (total / std::max<size_t> (cnt, 1) + 1e-30);
		bool silent = ft.level < -80;
		for (double p : pw)
			ft.shape.push_back (silent ? kShapeFloor : std::max (kShapeFloor, 10 * std::log10 ((p + 1e-30) / (total + 1e-30))));
		size_t hits = 0;
		for (auto& x : on)
			hits += x.at >= a && x.at < e;
		ft.density = hits / std::max (1e-3, e - a);
		double w = widthDb (b, (size_t)(a * sr), (size_t)(e * sr));
		ft.width = std::isnan (w) ? -30 : w;
		feats.push_back (ft);
	}

	// --- boundaries ------------------------------------------------------------------------------------------
	std::vector<double> cuts;          // seconds
	std::vector<double> conf;          // per cut
	std::vector<std::pair<double, double>> spread; // ambiguous ranges (from == to: sharp)
	const size_t n = feats.size ();
	const size_t w = 2;
	std::vector<double> nov (n + 1, 0.0), lev (n + 1, 0.0);
	for (size_t k = 1; k < n; ++k)
	{
		size_t a0 = k >= w ? k - w : 0, e1 = std::min (n, k + w);
		auto before = meanOf (feats, a0, k), after = meanOf (feats, k, e1);
		nov[k] = featureDistance (before, after);
		lev[k] = after.level - before.level;
	}
	if (o.sections.empty ())
	{
		std::vector<size_t> cand;
		for (size_t k = 1; k < n; ++k)
		{
			if (nov[k] < kNovelty)
				continue;
			bool peak = true;
			for (size_t j = k >= w ? k - w : 1; j <= std::min (n - 1, k + w) && peak; ++j)
				if (j != k && (nov[j] > nov[k] || (nov[j] == nov[k] && j < k)))
					peak = false;
			if (peak)
				cand.push_back (k);
		}
		std::sort (cand.begin (), cand.end (), [&] (size_t x, size_t y) { return nov[x] > nov[y]; });
		std::vector<size_t> taken;
		const double minLen = 4.0;
		for (size_t k : cand)
		{
			double t = blocks[k].first;
			bool ok = t >= minLen - 1e-6 && f.seconds - t >= minLen - 1e-6;
			for (size_t j : taken)
				ok = ok && std::fabs (blocks[j].first - t) >= minLen - 1e-6 && (k > j ? k - j : j - k) >= 2;
			if (ok)
				taken.push_back (k);
		}
		std::sort (taken.begin (), taken.end ());
		for (size_t k : taken)
		{
			size_t l = k, r = k;
			while (l > 1 && nov[l - 1] >= 0.8 * nov[k])
				--l;
			while (r + 1 < n && nov[r + 1] >= 0.8 * nov[k])
				++r;
			double c = std::clamp (nov[k] / (3 * kNovelty), 0.2, 1.0);
			if (l != r)
				c *= 0.6;
			cuts.push_back (blocks[k].first);
			conf.push_back (std::round (c * 100) / 100);
			spread.push_back ({blocks[l].first, l != r ? blocks[r].first : blocks[l].first});
		}
	}
	// level steps that are no change of sound: gain, automation, fades. The blocks just before against the blocks just
	// after (as for the boundaries: music changes a little from bar to bar, a single block against the next is noise),
	// at the largest step of its neighbourhood, also when the sections were given
	for (size_t k = 1; k < n; ++k)
	{
		double step = lev[k];
		if (std::fabs (step) < 3 || nov[k] >= kNovelty)
			continue;
		bool peak = true;
		for (size_t j = k >= w ? k - w : 1; j <= std::min (n - 1, k + w) && peak; ++j)
			if (j != k && nov[j] < kNovelty && (std::fabs (lev[j]) > std::fabs (step) || (std::fabs (lev[j]) == std::fabs (step) && j < k)))
				peak = false;
		if (!peak)
			continue;
		bool nearCut = false;
		for (double c : cuts)
			nearCut = nearCut || std::fabs (c - blocks[k].first) < (blocks[k].second - blocks[k].first) + 1e-6;
		if (nearCut)
			continue;
		json lc = {{"at_s", r2f (blocks[k].first)}, {"change_db", r1 (step)},
		           {"note", "the level changes but the sound does not (gain, automation or a fade): not a section boundary"}};
		if (f.barGrid)
			lc["bar"] = r2f (barAt (blocks[k].first));
		if (o.position)
			lc["pos"] = o.position (blocks[k].first);
		f.levelChanges.push_back (lc);
	}

	// --- sections -----------------------------------------------------------------------------------------------
	std::vector<Segment> segs = o.sections;
	if (segs.empty ())
	{
		double a = 0;
		for (size_t i = 0; i <= cuts.size (); ++i)
		{
			double e = i < cuts.size () ? cuts[i] : f.seconds;
			segs.push_back ({a, e, ""});
			a = e;
		}
	}
	for (size_t i = 0; i < segs.size (); ++i)
	{
		FormSection s;
		s.from = std::clamp (segs[i].from, 0.0, f.seconds);
		s.to = std::clamp (segs[i].to, s.from, f.seconds);
		if (s.to - s.from < 0.05)
			continue;
		s.name = segs[i].label;
		s.source = o.sections.empty () ? "inferred" : o.sectionSource;
		if (o.sections.empty () && i > 0)
		{
			s.confidence = conf[i - 1];
			if (spread[i - 1].second > spread[i - 1].first)
				s.ambiguous = true, s.ambiguousFrom = spread[i - 1].first, s.ambiguousTo = spread[i - 1].second;
		}
		if (f.barGrid)
		{
			s.firstBar = barAt (s.from);
			s.bars = barAt (s.to - 1e-6) - s.firstBar;
			if (s.to >= f.seconds - 1e-6) // the end of the file: count to the end
				s.bars = barAt (f.seconds) - s.firstBar;
			s.bars = std::round (s.bars * 100) / 100;
		}
		Buffer part = slice (b, s.from, s.to);
		json m = analyze (part);
		auto& L = m["loudness"]["integrated_lufs"];
		s.loudness = L.is_number () ? L.get<double> () : NAN;
		auto& tp = m["level"]["true_peak_dbtp"];
		s.peak = tp.is_number () ? tp.get<double> () : NAN;
		if (m.contains ("stereo") && m["stereo"]["side_to_mid_db"].is_number ())
			s.widthDb = std::clamp (m["stereo"]["side_to_mid_db"].get<double> (), -30.0, 10.0);
		else if (m.contains ("stereo") && !m.value ("silent", false))
			s.widthDb = -30; // identical channels: mono
		double total = 0, low = 0, high = 0;
		std::vector<double> pw;
		for (auto& band : m["spectrum"]["bands"])
		{
			double p = band["level_db"].is_number () ? std::pow (10.0, band["level_db"].get<double> () / 10) : 0;
			pw.push_back (p);
			total += p;
			std::string nm = band["band"];
			if (nm == "sub" || nm == "bass")
				low += p;
			if (nm == "high_mid" || nm == "presence" || nm == "brilliance")
				high += p;
		}
		while (pw.size () < bf.bands.size ())
			pw.push_back (0);
		bool silent = m.value ("silent", false) || total <= 0;
		for (double p : pw)
			s.shape.push_back (silent ? kShapeFloor : std::max (kShapeFloor, 10 * std::log10 ((p + 1e-30) / (total + 1e-30))));
		s.lowEndDb = silent ? kShapeFloor : std::max (kShapeFloor, 10 * std::log10 ((low + 1e-30) / total));
		s.highDb = silent ? kShapeFloor : std::max (kShapeFloor, 10 * std::log10 ((high + 1e-30) / total));
		size_t hits = 0;
		for (auto& x : on)
			hits += x.at >= s.from && x.at < s.to;
		s.density = hits / std::max (1e-3, s.to - s.from);
		f.sections.push_back (s);
	}

	// a boundary must separate sections that sound different: merge neighbours that sound alike (inferred only)
	if (o.sections.empty ())
		for (size_t i = 1; i < f.sections.size ();)
		{
			auto &x = f.sections[i - 1], &y = f.sections[i];
			if (featureDistance (sectionFeatures (x), sectionFeatures (y)) >= kNovelty)
			{
				++i;
				continue;
			}
			Buffer part = slice (b, x.from, y.to);
			FormSection merged = x;
			merged.to = y.to;
			json m = analyze (part);
			auto& L = m["loudness"]["integrated_lufs"];
			merged.loudness = L.is_number () ? L.get<double> () : NAN;
			auto& tp = m["level"]["true_peak_dbtp"];
			merged.peak = tp.is_number () ? tp.get<double> () : NAN;
			double dx = x.to - x.from, dy = y.to - y.from;
			merged.density = (x.density * dx + y.density * dy) / (dx + dy);
			if (f.barGrid)
				merged.bars = std::round ((x.bars + y.bars) * 100) / 100;
			f.sections[i - 1] = merged;
			f.sections.erase (f.sections.begin () + (long)i);
		}

	// --- groups (sections that sound alike) and roles ---------------------------------------------------------
	std::vector<size_t> rep; // first section of each group
	for (auto& s : f.sections)
	{
		size_t g = rep.size ();
		for (size_t k = 0; k < rep.size (); ++k)
			if (featureDistance (sectionFeatures (f.sections[rep[k]]), sectionFeatures (s)) < kNovelty)
			{
				g = k;
				break;
			}
		if (g == rep.size ())
			rep.push_back (&s - &f.sections[0]);
		s.group = std::string (1, (char)('A' + std::min<size_t> (g, 25)));
	}
	bool named = !o.sections.empty ();
	for (auto& s : f.sections)
		named = named && !normalName (s.name).empty ();
	if (named)
		for (auto& s : f.sections)
			s.role = normalName (s.name), s.roleConfidence = 1;
	else if (!f.sections.empty ())
	{
		std::map<std::string, std::vector<size_t>> members;
		for (size_t i = 0; i < f.sections.size (); ++i)
			members[f.sections[i].group].push_back (i);
		auto energy = [&] (const FormSection& s) { return (std::isnan (s.loudness) ? -120 : s.loudness) + 3 * std::log2 (s.density + 0.5); };
		std::string chorus; // the most energetic group, repeated ones first; not one that only opens and closes the song
		double best = -1e9;
		for (auto& [g, idx] : members)
		{
			bool edgesOnly = true;
			for (size_t i : idx)
				edgesOnly = edgesOnly && (i == 0 || i + 1 == f.sections.size ());
			if (edgesOnly && members.size () > 1)
				continue;
			double e = 0;
			for (size_t i : idx)
				e += energy (f.sections[i]);
			e = e / idx.size () + (idx.size () >= 2 ? 3 : 0);
			if (e > best)
				best = e, chorus = g;
		}
		bool repeated = !chorus.empty () && members[chorus].size () >= 2;
		size_t firstChorus = f.sections.size ();
		for (size_t i = 0; i < f.sections.size () && firstChorus == f.sections.size (); ++i)
			if (f.sections[i].group == chorus)
				firstChorus = i;
		std::vector<double> louds;
		for (auto& s : f.sections)
			louds.push_back (std::isnan (s.loudness) ? -120 : s.loudness);
		std::sort (louds.begin (), louds.end ());
		double median = louds[louds.size () / 2];
		for (size_t i = 0; i < f.sections.size (); ++i)
		{
			auto& s = f.sections[i];
			bool once = members[s.group].size () == 1;
			double l = std::isnan (s.loudness) ? -120 : s.loudness;
			if (s.group == chorus && f.sections.size () > 1)
				s.role = "chorus", s.roleConfidence = repeated ? 0.5 : 0.3;
			else if (i == 0 && f.sections.size () > 2 && (once || l <= median - 2))
				s.role = "intro", s.roleConfidence = l <= median - 2 ? 0.5 : 0.3;
			else if (i + 1 == f.sections.size () && f.sections.size () > 2 && (once || s.group == f.sections[0].group))
				s.role = "outro", s.roleConfidence = 0.4;
			else if (!once)
				s.role = "verse", s.roleConfidence = 0.4;
			else if (i > 0 && i < firstChorus)
				s.role = "verse", s.roleConfidence = 0.3;
			else if (i > 0 && i + 1 < f.sections.size ())
				s.role = "bridge", s.roleConfidence = 0.3;
			else
				s.role = "unknown", s.roleConfidence = 0;
		}
		if (members.size () == 1) // everything sounds alike: no roles to tell apart
			for (auto& s : f.sections)
				s.role = "unknown", s.roleConfidence = 0;
	}
	if (f.sections.size () <= 1 && o.sections.empty ())
		f.limits.push_back ("no change of sound large enough for a section boundary: one section");
	f.limits.push_back ("roles and boundaries come from the mixed audio: likely, not certain; a pure level change never makes a boundary");
	return f;
}

SectionKey keyOf (const Buffer& b)
{
	SectionKey k;
	const double sr = b.sampleRate;
	if (b.frames () == 0 || sr <= 0)
	{
		k.why = "no samples";
		return k;
	}
	// a long window: semitones are only a few Hz apart in the bass (2.9 Hz bins at any rate)
	size_t n = 4096;
	while (n < 65536 && n < sr / 3)
		n <<= 1;
	std::vector<double> w (n);
	for (size_t i = 0; i < n; ++i)
		w[i] = 0.5 - 0.5 * std::cos (2 * M_PI * i / n);
	std::vector<float> mono (b.frames (), 0.0f);
	for (auto& ch : b.channels)
		for (size_t i = 0; i < ch.size () && i < mono.size (); ++i)
			mono[i] += ch[i] / (float)b.channels.size ();
	std::array<double, 12> pc {};
	double total = 0;
	std::vector<std::complex<double>> a (n);
	const size_t k0 = (size_t)std::ceil (80.0 * n / sr), k1 = std::min (n / 2, (size_t)(5000.0 * n / sr));
	for (size_t start = 0; start == 0 || start + n <= mono.size (); start += n / 2)
	{
		for (size_t i = 0; i < n; ++i)
			a[i] = (start + i < mono.size () ? mono[start + i] : 0.0f) * w[i];
		fft (a);
		for (size_t q = std::max<size_t> (k0, 1); q <= k1; ++q)
		{
			double mag = std::abs (a[q]);
			double midi = 69 + 12 * std::log2 (q * sr / n / 440.0);
			double d = midi - std::round (midi);
			int c = ((int)std::lround (midi) % 12 + 12) % 12;
			double wt = mag * std::max (0.0, 1 - 2 * std::fabs (d)); // near a semitone counts fully, between two not at all
			pc[(size_t)c] += wt;
			total += mag;
		}
		if (mono.size () < n)
			break;
	}
	double sum = 0, mx = 0;
	for (double x : pc)
		sum += x, mx = std::max (mx, x);
	if (total <= 1e-9 || sum <= 1e-12)
	{
		k.why = "silent";
		return k;
	}
	// pitched material puts its energy on a few pitch classes; noise and drums spread it evenly
	double peak = mx / (sum / 12);
	auto keys = Music::keysOfProfile (pc);
	k.score = keys[0].score;
	if (peak < 1.6 || keys[0].score < 0.5)
	{
		k.why = "no clear pitch content (drums, noise or too short): the best fit " + keys[0].name + " scores only " +
		        std::to_string ((int)std::lround (keys[0].score * 100)) + "%";
		return k;
	}
	k.known = true;
	k.name = keys[0].name, k.tonic = keys[0].tonic, k.minor = keys[0].minor;
	double gap = keys[0].score - keys[1].score;
	if (gap < 0.05 || (Music::relativeKeys (keys[0], keys[1]) && gap < 0.15))
		k.ambiguous = true, k.second = keys[1].name;
	return k;
}

namespace {

json keyJson (const SectionKey& k)
{
	if (!k.known)
		return {{"known", false}, {"why", k.why}};
	json j = {{"known", true}, {"key", k.name}, {"score", r2f (k.score)}, {"inferred", true}};
	if (k.ambiguous)
		j["ambiguous"] = true, j["or"] = k.second;
	return j;
}

/** "same", "relative", or the transposition from a to b ("+2 semitones"); empty when one is unknown. */
std::string keyRelation (const SectionKey& a, const SectionKey& b)
{
	if (!a.known || !b.known)
		return "";
	if (a.tonic == b.tonic && a.minor == b.minor)
		return "same";
	if (a.minor != b.minor)
	{
		Music::Key x {a.name, a.tonic, a.minor, 0}, y {b.name, b.tonic, b.minor, 0};
		if (Music::relativeKeys (x, y))
			return "relative (same notes, other tonic)";
		if (a.tonic == b.tonic)
			return "parallel (same tonic, other mode)";
		return "different";
	}
	int d = ((b.tonic - a.tonic) % 12 + 12) % 12;
	if (d > 6)
		d -= 12;
	return (d > 0 ? "+" : "") + std::to_string (d) + " semitones";
}

} // namespace

void measureKeysAndTempo (Form& f, const Buffer& b)
{
	f.key = keyOf (b);
	f.tempoChanges = json::array ();
	const bool ownTempo = f.tempoSource == "inferred" || f.tempoSource == "given";
	for (size_t i = 0; i < f.sections.size (); ++i)
	{
		auto& s = f.sections[i];
		Buffer part = slice (b, s.from, s.to);
		s.key = keyOf (part);
		s.bpm = s.bpmConfidence = 0;
		if (!ownTempo || f.bpm <= 0 || s.to - s.from < 8)
			continue;
		TempoGuess g = guessTempo (onsets (part, 0.5, 0.05), s.to - s.from);
		if (g.bpm <= 0 || g.confidence < 0.35)
			continue;
		double r = g.bpm / f.bpm; // half or double time is the same tempo, counted differently
		for (double m : {0.5, 2.0, 1.0 / 3, 3.0, 2.0 / 3, 1.5})
			if (std::fabs (r / m - 1) < 0.03)
				r = 1;
		s.bpm = std::fabs (r - 1) < 0.03 ? f.bpm : g.bpm;
		s.bpmConfidence = g.confidence;
		if (std::fabs (s.bpm / f.bpm - 1) >= 0.03)
			f.tempoChanges.push_back ({{"section", i}, {"from_s", r2f (s.from)}, {"bpm", r1 (s.bpm)}, {"file_bpm", r1 (f.bpm)},
			                           {"confidence", r2f (g.confidence)}});
	}
	if (!f.tempoChanges.empty ())
		f.limits.push_back ("the tempo changes (see tempo.changes): bars and bar numbers follow the file's main tempo, so "
		                    "they are estimates in the sections with another tempo; give the sections in seconds to be exact");
}

json formJson (const Form& f)
{
	json tempo = {{"source", f.tempoSource}};
	if (f.bpm > 0)
		tempo["bpm"] = f.bpm, tempo["confidence"] = f.tempoConfidence, tempo["beats_per_bar"] = f.beatsPerBar;
	if (!f.downbeatSource.empty () && f.tempoSource != "project")
		tempo["first_bar_line_s"] = r2f (f.downbeat), tempo["bar_line_from"] = f.downbeatSource;
	json secs = json::array ();
	for (size_t i = 0; i < f.sections.size (); ++i)
	{
		auto& s = f.sections[i];
		json j = {{"index", i}, {"from_s", r2f (s.from)}, {"to_s", r2f (s.to)}, {"seconds", r1 (s.to - s.from)}};
		if (!s.name.empty ())
			j["name"] = s.name;
		if (f.position)
			j["from"] = f.position (s.from), j["to"] = f.position (s.to);
		if (f.barGrid)
			j["bar"] = r2f (s.firstBar), j["bars"] = r2f (s.bars);
		json bnd = {{"source", s.source}};
		if (s.source == "inferred" && i > 0)
			bnd["confidence"] = s.confidence;
		if (s.repeat)
			bnd["repeat"] = true, bnd["why"] = "no change of sound here: a repetition, split to the length of the other file's matching section";
		if (s.ambiguous)
			bnd["ambiguous"] = true, bnd["between_s"] = {r2f (s.ambiguousFrom), r2f (s.ambiguousTo)},
			bnd["why"] = "the change is spread over several bars (a crossfade or build-up): the boundary may be anywhere in this range";
		j["boundary"] = bnd;
		j["measured"] = {{"loudness_lufs", numOrNull (s.loudness)}, {"true_peak_dbtp", numOrNull (s.peak)},
		                 {"low_end_db", r1 (s.lowEndDb)}, {"top_end_db", r1 (s.highDb)}, {"attacks_per_s", r2f (s.density)},
		                 {"side_to_mid_db", numOrNull (s.widthDb)},
		                 {"plr_db", std::isfinite (s.peak) && std::isfinite (s.loudness) ? json (r1 (s.peak - s.loudness)) : json (nullptr)}};
		json inf = {{"sounds_like", s.group}, {"role", s.role.empty () ? "unknown" : s.role}};
		if (s.source == "inferred" || s.roleConfidence < 1)
			inf["confidence"] = s.roleConfidence;
		if (s.key.known || !s.key.why.empty ())
			inf["key"] = keyJson (s.key);
		if (s.bpm > 0)
			inf["bpm"] = r1 (s.bpm), inf["bpm_confidence"] = r2f (s.bpmConfidence);
		j["inferred"] = inf;
		secs.push_back (j);
	}
	if (!f.tempoChanges.empty ())
		tempo["changes"] = f.tempoChanges;
	json out = {{"seconds", r1 (f.seconds)}, {"tempo", tempo}, {"sections", secs}, {"level_changes", f.levelChanges}, {"limits", f.limits}};
	if (f.key.known || !f.key.why.empty ())
		out["key"] = keyJson (f.key);
	return out;
}

void matchRepeats (Form& a, Form& b)
{
	auto split = [] (Form& x, const Form& y) {
		if (!x.barGrid || !y.barGrid)
			return;
		std::vector<FormSection> out;
		for (auto& s : x.sections)
		{
			double unit = 0;
			for (auto& t : y.sections)
				if (t.bars >= 1 && featureDistance (sectionFeatures (s), sectionFeatures (t)) < kNovelty && (unit == 0 || t.bars < unit))
					unit = std::round (t.bars);
			double k = unit >= 1 ? std::round (s.bars / unit) : 0;
			if (s.source != "inferred" || k < 2 || std::fabs (s.bars - k * unit) > 0.05)
			{
				out.push_back (s);
				continue;
			}
			double len = (s.to - s.from) / k;
			for (int i = 0; i < (int)k; ++i)
			{
				FormSection p = s;
				p.from = s.from + i * len;
				p.to = i + 1 == (int)k ? s.to : s.from + (i + 1) * len;
				p.firstBar = s.firstBar + i * unit;
				p.bars = unit;
				if (i > 0)
					p.repeat = true, p.confidence = 0.3, p.ambiguous = false;
				out.push_back (p);
			}
		}
		x.sections = out;
	};
	split (a, b);
	split (b, a);
}

json compareForms (const Form& ref, const Form& mix)
{
	const auto &R = ref.sections, &M = mix.sections;
	json out;
	if (R.empty () || M.empty ())
		return {{"comparable", false}, {"why", R.empty () ? "the reference has no sections" : "the project has no sections"}};
	bool byName = true;
	for (auto& s : R)
		byName = byName && s.source != "inferred" && !normalName (s.name).empty ();
	for (auto& s : M)
		byName = byName && s.source != "inferred" && !normalName (s.name).empty ();
	// --- alignment: ordered, with gaps (a section one of them lacks) ---------------------------------------------
	const size_t nr = R.size (), nm = M.size ();
	auto cost = [&] (size_t i, size_t j) {
		if (byName)
			return normalName (R[i].name) == normalName (M[j].name) ? 0.0 : 2.0;
		double d = std::min (featureDistance (sectionFeatures (R[i]), sectionFeatures (M[j])), 4.0) / 4.0;
		if (!R[i].role.empty () && !M[j].role.empty () && R[i].role != "unknown" && M[j].role != "unknown" && R[i].role != M[j].role)
			d += 0.4;
		return d;
	};
	const double gap = byName ? 1.0 : 0.6;
	std::vector<std::vector<double>> D (nr + 1, std::vector<double> (nm + 1, 0.0));
	std::vector<std::vector<int>> how (nr + 1, std::vector<int> (nm + 1, 0)); // 0 match, 1 ref only, 2 mix only
	for (size_t i = 1; i <= nr; ++i)
		D[i][0] = i * gap, how[i][0] = 1;
	for (size_t j = 1; j <= nm; ++j)
		D[0][j] = j * gap, how[0][j] = 2;
	for (size_t i = 1; i <= nr; ++i)
		for (size_t j = 1; j <= nm; ++j)
		{
			double m = D[i - 1][j - 1] + cost (i - 1, j - 1), a = D[i - 1][j] + gap, b = D[i][j - 1] + gap;
			D[i][j] = std::min ({m, a, b});
			how[i][j] = D[i][j] == m ? 0 : D[i][j] == a ? 1 : 2;
		}
	std::vector<std::pair<int, int>> pairs;
	for (size_t i = nr, j = nm; i || j;)
	{
		int h = how[i][j];
		if (h == 0)
			pairs.push_back ({(int)--i, (int)--j});
		else if (h == 1)
			pairs.push_back ({(int)--i, -1});
		else
			pairs.push_back ({-1, (int)--j});
	}
	std::reverse (pairs.begin (), pairs.end ());
	std::vector<int> mixOf (nr, -1), refOf (nm, -1);
	for (auto [i, j] : pairs)
		if (i >= 0 && j >= 0)
			mixOf[i] = j, refOf[j] = i;

	auto label = [] (const Form& f, size_t i) {
		auto& s = f.sections[i];
		std::string n = s.name.empty () ? s.role + " (" + s.group + ")" : s.name;
		return n;
	};
	auto where = [] (const Form& f, size_t i) {
		auto& s = f.sections[i];
		json j = {{"index", i}, {"name", s.name.empty () ? json (nullptr) : json (s.name)}, {"from_s", r2f (s.from)}};
		if (f.position)
			j["pos"] = f.position (s.from);
		if (f.barGrid)
			j["bar"] = r2f (s.firstBar), j["bars"] = r2f (s.bars);
		j["sounds_like"] = s.group;
		j["role"] = s.role;
		return j;
	};
	json align = json::array ();
	for (auto [i, j] : pairs)
	{
		json a = {{"reference", i >= 0 ? where (ref, i) : json (nullptr)}, {"project", j >= 0 ? where (mix, j) : json (nullptr)}};
		if (i >= 0 && j >= 0)
		{
			a["matched_by"] = byName ? "name" : "sound", a["cost"] = r2f (cost (i, j));
			std::string rel = keyRelation (ref.sections[(size_t)i].key, mix.sections[(size_t)j].key);
			if (!rel.empty ())
				a["key"] = {{"reference", ref.sections[(size_t)i].key.name}, {"project", mix.sections[(size_t)j].key.name}, {"relation", rel}};
		}
		else
			a["note"] = i >= 0 ? "the project has no counterpart" : "the reference has no counterpart";
		align.push_back (a);
	}
	out["comparable"] = true;
	out["alignment"] = align;
	out["aligned_by"] = byName ? "section names" : "sound (band balance, attacks, width) and inferred roles";

	// --- transitions ------------------------------------------------------------------------------------------
	auto loud = [] (const FormSection& s) { return std::isnan (s.loudness) ? -70.0 : s.loudness; };
	auto wid = [] (const FormSection& s) { return std::isnan (s.widthDb) ? -30.0 : s.widthDb; };
	// dynamics: true peak over loudness (PLR), a difference of two levels, so a gain change cancels
	auto plr = [] (const FormSection& s) { return std::isfinite (s.peak) && std::isfinite (s.loudness) ? s.peak - s.loudness : NAN; };
	struct Delta
	{
		double level, low, top, dens, width, dyn; // dyn: NAN when a side is silent
	};
	auto delta = [&] (const FormSection& a, const FormSection& b) {
		return Delta {loud (b) - loud (a), b.lowEndDb - a.lowEndDb, b.highDb - a.highDb, std::log2 ((b.density + 0.5) / (a.density + 0.5)), wid (b) - wid (a),
		              plr (b) - plr (a)};
	};
	auto roles = [] (const Delta& d, const FormSection& b) {
		json r = json::array ();
		if (d.low >= 10 && b.lowEndDb > -20)
			r.push_back ("low end enters (bass or kick)");
		else if (d.low <= -10)
			r.push_back ("low end drops out");
		if (d.dens >= 0.6)
			r.push_back ("busier rhythm (drums or percussion likely)");
		else if (d.dens <= -0.6)
			r.push_back ("sparser rhythm");
		if (d.top >= 10)
			r.push_back ("top end enters (cymbals, hats or bright parts)");
		if (d.width >= 4)
			r.push_back ("wider (doubled or stereo parts likely)");
		if (d.dyn <= -3)
			r.push_back ("denser dynamics (less peak above the loudness: more parts or more compression)");
		else if (d.dyn >= 3)
			r.push_back ("more open dynamics (more peak above the loudness: fewer parts or sharper hits)");
		if (r.empty ())
			r.push_back ("unknown: no band, rhythm or width change large enough to attribute");
		return r;
	};
	auto deltaJson = [&] (const Form& f, size_t a, size_t b) {
		Delta d = delta (f.sections[a], f.sections[b]);
		json j = {{"at_s", r2f (f.sections[b].from)}, {"level_lu", r1 (d.level)}, {"low_end_db", r1 (d.low)}, {"top_end_db", r1 (d.top)},
		          {"attack_rate_x", r2f (std::pow (2.0, d.dens))}, {"width_db", r1 (d.width)},
		          {"plr_db", std::isfinite (d.dyn) ? json (r1 (d.dyn)) : json (nullptr)}, {"likely", roles (d, f.sections[b])}};
		if (f.position)
			j["pos"] = f.position (f.sections[b].from);
		if (f.barGrid)
			j["bar"] = r2f (f.sections[b].firstBar);
		return j;
	};
	json trans = json::array ();
	for (size_t i = 0; i + 1 < nr; ++i)
	{
		int a = mixOf[i], b = mixOf[i + 1];
		json t = {{"from", label (ref, i)}, {"to", label (ref, i + 1)}, {"reference", deltaJson (ref, i, i + 1)}};
		if (a < 0 || b < 0)
		{
			t["project"] = nullptr;
			t["note"] = "one of the two sections has no counterpart in the project";
			trans.push_back (t);
			continue;
		}
		if (b != a + 1)
			t["note"] = "not next to each other in the project";
		t["project"] = deltaJson (mix, a, b);
		Delta dr = delta (R[i], R[i + 1]), dm = delta (M[a], M[b]);
		json diff = json::array ();
		char buf[200];
		if (std::fabs (dr.level - dm.level) >= 2)
		{
			snprintf (buf, sizeof buf, "level: the reference changes by %+.1f LU here, the project by %+.1f LU", dr.level, dm.level);
			diff.push_back (buf);
		}
		if (std::fabs (dr.low - dm.low) >= 6)
		{
			snprintf (buf, sizeof buf, "low end: %+.0f dB in the reference, %+.0f dB in the project", dr.low, dm.low);
			diff.push_back (buf);
		}
		if (std::fabs (dr.dens - dm.dens) >= 0.5)
		{
			snprintf (buf, sizeof buf, "rhythm: attacks x%.2f in the reference, x%.2f in the project", std::pow (2.0, dr.dens), std::pow (2.0, dm.dens));
			diff.push_back (buf);
		}
		if (std::fabs (dr.width - dm.width) >= 3)
		{
			snprintf (buf, sizeof buf, "width: %+.1f dB side to mid in the reference, %+.1f dB in the project", dr.width, dm.width);
			diff.push_back (buf);
		}
		if (std::fabs (dr.top - dm.top) >= 6)
		{
			snprintf (buf, sizeof buf, "top end: %+.0f dB in the reference, %+.0f dB in the project", dr.top, dm.top);
			diff.push_back (buf);
		}
		{ // a modulation in one of them only
			std::string kr = keyRelation (ref.sections[i].key, ref.sections[i + 1].key);
			std::string km = keyRelation (mix.sections[(size_t)a].key, mix.sections[(size_t)b].key);
			if (!kr.empty () && !km.empty () && (kr == "same") != (km == "same"))
			{
				std::string d = "key: the reference goes " + ref.sections[i].key.name + " -> " + ref.sections[i + 1].key.name +
				                ", the project " + mix.sections[(size_t)a].key.name + " -> " + mix.sections[(size_t)b].key.name;
				diff.push_back (d);
			}
		}
		if (std::isfinite (dr.dyn) && std::isfinite (dm.dyn) && std::fabs (dr.dyn - dm.dyn) >= 3)
		{
			snprintf (buf, sizeof buf, "dynamics: peak over loudness changes by %+.1f dB in the reference, %+.1f dB in the project", dr.dyn, dm.dyn);
			diff.push_back (buf);
		}
		t["differences"] = diff;
		trans.push_back (t);
	}
	out["transitions"] = trans;

	// --- proposal (read-only): by project section index -----------------------------------------------------------
	json prop = json::array ();
	bool barsKnown = ref.barGrid && mix.barGrid;
	for (size_t i = 0; i < nr; ++i)
	{
		int j = mixOf[i];
		if (j < 0)
			continue;
		if (barsKnown)
		{
			double br = std::round (R[i].bars), bm = std::round (M[j].bars);
			if (br >= 1 && bm >= 1 && br != bm)
				prop.push_back ({{"kind", br < bm ? "shorten" : "lengthen"}, {"project_section", j}, {"reference_section", i},
				                 {"project_bars", bm}, {"reference_bars", br},
				                 {"why", label (mix, j) + " is " + std::to_string ((int)bm) + " bars, the reference's " + label (ref, i) + " " + std::to_string ((int)br)}});
		}
		else
		{
			double sr = R[i].to - R[i].from, sm = M[j].to - M[j].from;
			if (std::fabs (sr - sm) > std::max (2.0, 0.15 * sm))
				prop.push_back ({{"kind", sr < sm ? "shorten" : "lengthen"}, {"project_section", j}, {"reference_section", i},
				                 {"project_seconds", r1 (sm)}, {"reference_seconds", r1 (sr)},
				                 {"why", "lengths in seconds (the reference's bars are unknown)"}});
		}
	}
	for (size_t j = 0; j < nm; ++j)
		if (refOf[j] < 0)
			prop.push_back ({{"kind", "omit"}, {"project_section", j}, {"why", "the reference has no counterpart for " + label (mix, j)}});
	for (size_t i = 0; i < nr; ++i)
		if (mixOf[i] < 0)
		{
			// the project section that sounds most like it, and where it would go: before the next matched one
			int like = -1;
			double bestD = 1e9;
			for (size_t j = 0; j < nm; ++j)
			{
				double d = byName ? (normalName (M[j].name) == normalName (R[i].name) ? 0 : 1e6) : featureDistance (sectionFeatures (R[i]), sectionFeatures (M[j]));
				if (d < bestD)
					bestD = d, like = (int)j;
			}
			int before = -1;
			for (size_t k = i + 1; k < nr && before < 0; ++k)
				before = mixOf[k];
			json p = {{"kind", "repeat"}, {"reference_section", i}, {"insert_before_project_section", before >= 0 ? json (before) : json ("end")},
			          {"why", "the reference has " + label (ref, i) + " here and the project does not"}};
			if (like >= 0 && bestD < 1e5)
				p["repeat_project_section"] = like;
			else
				p["repeat_project_section"] = nullptr, p["note"] = "no project section sounds like it: new material would be needed";
			prop.push_back (p);
		}
	// low end entry: the first section with low end, aligned
	auto lowEntry = [] (const std::vector<FormSection>& s) {
		for (size_t i = 0; i < s.size (); ++i)
			if (s[i].lowEndDb > -20)
				return (int)i;
		return -1;
	};
	int lr = lowEntry (R), lm = lowEntry (M);
	if (lr >= 0 && lm >= 0)
	{
		int target = mixOf[lr];
		for (int k = lr; target < 0 && k < (int)nr; ++k)
			target = mixOf[k];
		if (target > lm)
			prop.push_back ({{"kind", "delay_low_end"}, {"from_project_section", lm}, {"until_project_section", target},
			                 {"why", "the low end enters with " + label (ref, lr) + " in the reference, with " + label (mix, lm) + " in the project"}});
		else if (target >= 0 && target < lm)
			prop.push_back ({{"kind", "earlier_low_end"}, {"from_project_section", target}, {"until_project_section", lm},
			                 {"why", "the low end enters with " + label (ref, lr) + " in the reference, only with " + label (mix, lm) + " in the project"}});
	}
	if (ref.bpm > 0 && ref.tempoConfidence >= 0.35 && mix.bpm > 0 && std::fabs (ref.bpm / mix.bpm - 1) > 0.03)
	{
		char buf[200];
		snprintf (buf, sizeof buf, "the reference runs at about %.1f BPM, the project at %.1f: compare bars, not seconds", ref.bpm, mix.bpm);
		prop.push_back ({{"kind", "tempo"}, {"why", buf}});
	}
	// the first chorus: arrives earlier or later (in bars when known)
	for (size_t i = 0; i < nr; ++i)
		if (R[i].role == "chorus" && mixOf[i] >= 0)
		{
			auto& m = M[mixOf[i]];
			double dr = barsKnown ? R[i].firstBar - R[0].firstBar : R[i].from, dm = barsKnown ? m.firstBar - M[0].firstBar : m.from;
			out["first_chorus"] = {{"reference", r1 (dr)}, {"project", r1 (dm)}, {"unit", barsKnown ? "bars after the start" : "seconds after the start"}};
			break;
		}
	if (nr <= 1)
	{ // a reference with one section has no form to follow (a gain step or a fade is no section): nothing to omit,
	  // lengthen or repeat after it
		json kept = json::array ();
		for (auto& p : prop)
			if (p.value ("kind", "") != "omit" && p.value ("kind", "") != "repeat" && p.value ("kind", "") != "shorten" &&
			    p.value ("kind", "") != "lengthen")
				kept.push_back (p);
		prop = kept;
		out["proposal_note"] = "the reference shows one section only: no form to follow, so no section is omitted, lengthened "
		                       "or repeated after it (give reference_sections if it has a form this analysis missed)";
	}
	out["proposal"] = prop;
	json limits = json::array ();
	if (!barsKnown)
		limits.push_back ("bar counts need a tempo on both sides; lengths are compared in seconds");
	limits.push_back ("transitions compare changes across each boundary, so a level difference between the two files cancels out");
	out["limits"] = limits;
	return out;
}

} // namespace CubaseMcp::Audio

//------------------------------------------------------------------------
// Delivery checks (issue #66)
//------------------------------------------------------------------------
namespace CubaseMcp::Audio {

// AIFF stores signed PCM in network order and the sample rate as an 80-bit extended number.
void writeAiff24 (const std::string& path, const Buffer& b)
{
	const uint64_t channels = b.channels.size (), frames = b.frames ();
	if (!channels || channels > 32767 || !frames || frames > (0xffffffffULL - 47) / (3 * channels) ||
	    !(b.sampleRate >= 1 && b.sampleRate <= 1000000))
		throw std::runtime_error ("audio exceeds AIFF size or format limits");
	for (const auto& ch : b.channels)
		if (ch.size () != frames)
			throw std::runtime_error ("AIFF channels have unequal lengths");
	const uint64_t bytes = frames * channels * 3, pad = bytes & 1;
	std::ofstream out;
	out.exceptions (std::ios::failbit | std::ios::badbit);
	out.open (std::filesystem::u8path (path), std::ios::binary);
	auto put = [&] (uint64_t value, int width) {
		while (width)
			out.put (static_cast<char> (value >> (8 * --width)));
	};
	out.write ("FORM", 4);
	put (46 + bytes + pad, 4);
	out.write ("AIFFCOMM", 8);
	put (18, 4);
	put (channels, 2);
	put (frames, 4);
	put (24, 2);
	int exp = 0;
	double mantissa = std::frexp (b.sampleRate, &exp);
	put (exp + 16382, 2);
	put (static_cast<uint64_t> (std::ldexp (mantissa, 64)), 8);
	out.write ("SSND", 4);
	put (8 + bytes, 4);
	put (0, 8);
	for (size_t i = 0; i < frames; ++i)
		for (const auto& ch : b.channels)
		{
			if (!std::isfinite (ch[i]) || std::fabs (ch[i]) > 1)
				throw std::runtime_error ("AIFF PCM cannot represent this peak; reduce the level before exporting");
			put (std::min (8388607L, std::lround (ch[i] * 8388608.0)), 3);
		}
	if (pad)
		put (0, 1);
	out.close ();
}

void writeFloatWav (const std::string& path, const Buffer& b)
{
	const uint16_t nch = (uint16_t)b.channels.size ();
	if (!nch || b.sampleRate <= 0)
		throw std::runtime_error ("nothing to write");
	const uint64_t frames = b.frames (), data = frames * nch * 4;
	const bool rf64 = data + 100 > 0xFFFFFFFFull;
#ifdef _WIN32
	FILE* f = _wfopen (std::filesystem::u8path (path).c_str (), L"wb");
#else
	FILE* f = fopen (path.c_str (), "wb");
#endif
	if (!f)
		throw std::runtime_error ("cannot write " + path);
	auto u32 = [&] (uint32_t v) { unsigned char c[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)}; fwrite (c, 1, 4, f); };
	auto u16 = [&] (uint16_t v) { unsigned char c[2] = {(unsigned char)v, (unsigned char)(v >> 8)}; fwrite (c, 1, 2, f); };
	auto u64 = [&] (uint64_t v) { u32 ((uint32_t)v); u32 ((uint32_t)(v >> 32)); };
	fwrite (rf64 ? "RF64" : "RIFF", 1, 4, f);
	u32 (rf64 ? 0xFFFFFFFFu : (uint32_t)(4 + 8 + 16 + 8 + data));
	fwrite ("WAVE", 1, 4, f);
	if (rf64)
	{
		fwrite ("ds64", 1, 4, f);
		u32 (28);
		u64 (4 + 8 + 28 + 8 + 16 + 8 + data);
		u64 (data);
		u64 (frames);
		u32 (0);
	}
	fwrite ("fmt ", 1, 4, f);
	u32 (16);
	u16 (3); // IEEE float
	u16 (nch);
	u32 ((uint32_t)b.sampleRate);
	u32 ((uint32_t)b.sampleRate * nch * 4);
	u16 (nch * 4);
	u16 (32);
	fwrite ("data", 1, 4, f);
	u32 (rf64 ? 0xFFFFFFFFu : (uint32_t)data);
	std::vector<float> buf;
	const size_t chunk = 65536;
	for (size_t i = 0; i < frames; i += chunk)
	{
		size_t n = std::min<size_t> (chunk, frames - i);
		buf.resize (n * nch);
		for (size_t k = 0; k < n; ++k)
			for (size_t c = 0; c < nch; ++c)
				buf[k * nch + c] = b.channels[c][i + k];
		if (fwrite (buf.data (), sizeof (float), buf.size (), f) != buf.size ())
		{
			fclose (f);
			throw std::runtime_error ("cannot write " + path + " (disk full?)");
		}
	}
	if (fclose (f) != 0)
		throw std::runtime_error ("cannot write " + path);
}

Buffer withGain (const Buffer& b, double db)
{
	Buffer out = b;
	const float g = (float)std::pow (10.0, db / 20);
	for (auto& ch : out.channels)
		for (auto& v : ch)
			v *= g;
	return out;
}

json compareDecoded (const Buffer& src, const json& sr, const Buffer& dec)
{
	json out;
	if (dec.frames () == 0)
		return {{"ok", false}, {"why", "the decoded file has no samples"}};
	if (dec.sampleRate != src.sampleRate)
		out["sample_rate_changed"] = {{"source", src.sampleRate}, {"decoded", dec.sampleRate}};
	auto mono = [] (const Buffer& b, size_t from, size_t n) {
		std::vector<double> m (n, 0.0);
		for (auto& ch : b.channels)
			for (size_t i = 0; i < n && from + i < ch.size (); ++i)
				m[i] += ch[from + i];
		return m;
	};
	// --- codec delay: cross-correlation of about 5 s from the first sound, lags up to +-8192 samples ------------
	long lag = 0;
	double corr = 0;
	if (dec.sampleRate == src.sampleRate)
	{
		size_t start = 0;
		for (size_t i = 0; i < src.frames () && !start; ++i)
			for (auto& ch : src.channels)
				if (std::fabs (ch[i]) > 1e-3)
				{
					start = i;
					break;
				}
		const long maxLag = 8192;
		size_t n = 1;
		while (n < std::min<size_t> (src.frames () - std::min (start, src.frames ()), 262144))
			n <<= 1;
		size_t N = 1;
		while (N < n + 2 * (size_t)maxLag)
			N <<= 1;
		auto a = mono (src, start, std::min (n, src.frames () - std::min (start, src.frames ())));
		size_t decFrom = start > (size_t)maxLag ? start - maxLag : 0;
		auto d = mono (dec, decFrom, std::min<size_t> (N, dec.frames () > decFrom ? dec.frames () - decFrom : 0));
		std::vector<std::complex<double>> A (N), D (N);
		for (size_t i = 0; i < a.size (); ++i)
			A[i] = a[i];
		for (size_t i = 0; i < d.size () && i < N; ++i)
			D[i] = d[i];
		fft (A);
		fft (D);
		for (size_t i = 0; i < N; ++i)
			D[i] = std::conj (A[i]) * D[i];
		// inverse FFT by conjugation
		for (auto& x : D)
			x = std::conj (x);
		fft (D);
		double best = -1e300, ea = 0;
		for (double v : a)
			ea += v * v;
		long off = (long)start - (long)decFrom; // decoded index of the source start, at zero lag
		std::vector<double> c (2 * maxLag + 1, -1e300);
		for (long L = -maxLag; L <= maxLag; ++L)
		{
			long k = off + L;
			if (k <= -(long)N || k >= (long)N)
				continue;
			c[(size_t)(L + maxLag)] = D[(size_t)(k < 0 ? k + (long)N : k)].real () / N;
			best = std::max (best, c[(size_t)(L + maxLag)]);
		}
		// periodic material correlates almost as well a period away: the smallest delay within 1 % of the best
		long ties = 0;
		for (long d = 0; d <= maxLag; ++d)
		{
			for (long L : {d, -d})
				if (c[(size_t)(L + maxLag)] >= best - 0.01 * std::fabs (best))
				{
					if (!ties)
						lag = L;
					++ties;
				}
		}
		if (ties > 2)
			out["delay_note"] = "the material repeats itself: several delays fit about as well; the smallest is given";
		double ed = 0;
		for (size_t i = 0; i < a.size (); ++i)
		{
			long j = (long)(start + i) + lag - (long)decFrom;
			if (j >= 0 && j < (long)d.size ())
				ed += d[(size_t)j] * d[(size_t)j];
		}
		corr = (ea > 0 && ed > 0) ? best / std::sqrt (ea * ed) : 0;
		out["delay_samples"] = lag;
		out["delay_ms"] = std::round (lag / src.sampleRate * 10000) / 10;
		out["match"] = std::round (corr * 1000) / 1000;
	}
	out["length_difference_samples"] = (long)dec.frames () - (long)src.frames ();
	// --- after alignment: the coding error ------------------------------------------------------------------
	if (dec.sampleRate == src.sampleRate && dec.channels.size () == src.channels.size ())
	{
		double err = 0, ref = 0;
		for (size_t c = 0; c < src.channels.size (); ++c)
			for (size_t i = 0; i < src.frames (); ++i)
			{
				long j = (long)i + lag;
				double x = src.channels[c][i], y = (j >= 0 && j < (long)dec.frames ()) ? dec.channels[c][(size_t)j] : 0.0;
				err += (y - x) * (y - x);
				ref += x * x;
			}
		out["coding_error_db"] = ref > 0 && err > 0 ? json (std::round (10 * std::log10 (err / ref) * 10) / 10) : json (nullptr);
	}
	Buffer d2 = dec;
	d2.clipLevel = 1.0; // a float decode keeps overs: count samples at or beyond full scale
	json dr = analyze (d2);
	auto num = [] (const json& v) { return v.is_number () ? v.get<double> () : NAN; };
	double tpS = num (sr["level"]["true_peak_dbtp"]), tpD = num (dr["level"]["true_peak_dbtp"]);
	double pkD = num (dr["level"]["peak_dbfs"]);
	double lS = num (sr["loudness"]["integrated_lufs"]), lD = num (dr["loudness"]["integrated_lufs"]);
	long clipped = dr["level"]["clipped_samples"].get<long> ();
	out["decoded"] = {{"peak_dbfs", dr["level"]["peak_dbfs"]}, {"true_peak_dbtp", dr["level"]["true_peak_dbtp"]},
	                  {"integrated_lufs", dr["loudness"]["integrated_lufs"]}, {"samples_at_or_over_full_scale", clipped}};
	out["true_peak_change_db"] = std::isnan (tpS) || std::isnan (tpD) ? json (nullptr) : json (std::round ((tpD - tpS) * 10) / 10);
	out["loudness_change_lu"] = std::isnan (lS) || std::isnan (lD) ? json (nullptr) : json (std::round ((lD - lS) * 10) / 10);
	bool clips = clipped > 0 || (!std::isnan (pkD) && pkD >= 0.0);
	out["clips"] = clips;
	json notes = json::array ();
	if (clips)
		notes.push_back ("the decoded preview reaches or exceeds full scale (" + std::to_string (clipped) +
		                 " samples): it clips in a fixed-point player; lower the level or use a true-peak limit around -1 dBTP");
	else if (!std::isnan (tpD) && tpD > 0)
		notes.push_back ("decoded true peak above 0 dBTP: it may clip after the player's conversion");
	if (dec.sampleRate == src.sampleRate && corr < 0.5)
		notes.push_back ("the decoded audio does not match its source well (match " + std::to_string ((int)std::lround (corr * 100)) +
		                 "%): delay and error values are unreliable");
	out["notes"] = notes;
	return out;
}


std::vector<SegmentStats> segmentStats (const Buffer& b, const std::vector<Segment>& segments)
{
	std::vector<SegmentStats> out;
	const size_t nch = b.channels.size (), n = b.frames ();
	for (auto& sg : segments)
	{
		SegmentStats st;
		size_t i0 = (size_t)std::clamp (sg.from * b.sampleRate, 0.0, (double)n), i1 = (size_t)std::clamp (sg.to * b.sampleRate, 0.0, (double)n);
		double peak = 0, ll = 0, rr = 0, lr = 0, sum = 0;
		for (size_t c = 0; c < nch; ++c)
			for (size_t i = i0; i < i1; ++i)
			{
				double a = std::fabs ((double)b.channels[c][i]);
				peak = std::max (peak, a);
				sum += a * a;
				if (a >= b.clipLevel)
					++st.clipped;
			}
		if (peak > 0)
			st.peakDb = 20.0 * std::log10 (peak);
		if (i1 > i0 && nch && sum > 0)
			st.rmsDb = 10.0 * std::log10 (sum / ((i1 - i0) * nch));
		if (nch == 2)
		{
			const auto &L = b.channels[0], &R = b.channels[1];
			for (size_t i = i0; i < i1; ++i)
				ll += (double)L[i] * L[i], rr += (double)R[i] * R[i], lr += (double)L[i] * R[i];
			const double tiny = 1e-12;
			if (ll > tiny && rr > tiny)
				st.correlation = lr / std::sqrt (ll * rr);
			double mid = (ll + rr + 2 * lr) / 4, side = (ll + rr - 2 * lr) / 4;
			if (mid > tiny && side > tiny)
				st.sideToMidDb = 10.0 * std::log10 (side / mid);
			else if (mid > tiny)
				st.sideToMidDb = -INFINITY;
		}
		out.push_back (st);
	}
	return out;
}

std::vector<std::vector<double>> segmentBands (const BandFrames& f, const std::vector<Segment>& segments)
{
	std::vector<std::vector<double>> out;
	for (auto& sg : segments)
	{
		std::vector<double> sum (f.bands.size (), 0.0);
		size_t n = 0;
		// frames that lie inside the segment (a frame is two hops long), so a bar does not hear the next one; a segment
		// shorter than a frame takes the frames that start in it
		auto add = [&] (bool whole) {
			if (f.hopSeconds <= 0)
				return;
			for (size_t k = (size_t)std::max (0.0, std::ceil (sg.from / f.hopSeconds - 1e-9)); k < f.level.size () && k * f.hopSeconds < sg.to - 1e-9; ++k)
			{
				if (whole && (k + 2) * f.hopSeconds > sg.to + 1e-9)
					break;
				++n;
				for (size_t j = 0; j < sum.size () && j < f.level[k].size (); ++j)
					if (std::isfinite (f.level[k][j]))
						sum[j] += std::pow (10.0, f.level[k][j] / 10.0);
			}
		};
		add (true);
		if (!n)
			add (false);
		std::vector<double> db;
		for (double p : sum)
			db.push_back (n && p > 0 ? 10.0 * std::log10 (p / n) : -INFINITY);
		out.push_back (db);
	}
	return out;
}

bool bandRange (const std::string& band, double& lo, double& hi)
{
	for (auto& b : kBands)
		if (band == b.name)
		{
			lo = b.lo, hi = b.hi;
			return true;
		}
	return false;
}

} // namespace CubaseMcp::Audio
