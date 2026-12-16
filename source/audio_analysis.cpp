// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#include "audio_analysis.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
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
	explicit File (const std::string& p) : f (fopen (p.c_str (), "rb")) {}
	~File ()
	{
		if (f)
			fclose (f);
	}
};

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
	fm.bigEndian = aiff;
	uint64_t ds64Data = 0;
	int bits = 0;
	unsigned char ch[8];
	while (fread (ch, 1, 8, f) == 8)
	{
		uint32_t size = riff ? le32 (ch + 4) : be32 (ch + 4);
		long pos = ftell (f);
		if (riff && !memcmp (ch, "ds64", 4))
		{
			unsigned char b[16];
			if (fread (b, 1, 16, f) == 16)
				ds64Data = (uint64_t)le32 (b + 8) | ((uint64_t)le32 (b + 12) << 32);
		}
		else if (riff && !memcmp (ch, "fmt ", 4))
		{
			unsigned char b[40] = {};
			if (fread (b, 1, std::min<uint32_t> (size, 40), f) < 16)
				break;
			int tag = le16 (b);
			fm.channels = le16 (b + 2);
			fm.rate = le32 (b + 4);
			int blockAlign = le16 (b + 12);
			bits = le16 (b + 14);
			if (tag == 0xFFFE && size >= 26)
			{
				fm.mask = le32 (b + 20); // dwChannelMask after cbSize and wValidBitsPerSample
				tag = le16 (b + 24);     // WAVE_FORMAT_EXTENSIBLE: sub format GUID starts with the format tag
			}
			if (fm.channels <= 0)
				break;
			fm.bytes = blockAlign / fm.channels;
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
		if (fseek (f, pos + (long)size + (size & 1), SEEK_SET) != 0)
			break;
	}
	if (!fm.haveFmt || !fm.haveData)
		throw std::runtime_error ("no audio data found in " + path);
	if (fm.channels < 1 || fm.channels > 64 || fm.rate < 1000 || fm.rate > 1e6)
		throw std::runtime_error ("implausible audio format in " + path);
	if (fm.enc == Enc::Float ? (fm.bytes != 4 && fm.bytes != 8) : (fm.bytes < 1 || fm.bytes > 4))
		throw std::runtime_error ("unsupported sample size (" + std::to_string (bits) + " bit) in " + path);
	if (fm.dataSize > kMaxDataBytes)
		throw std::runtime_error ("audio file too large to analyze (more than 2 GiB of samples)");
	return fm;
}

} // namespace

Buffer read (const std::string& path)
{
	File file (path);
	if (!file.f)
		throw std::runtime_error ("cannot open " + path);
	Format fm = parseHeader (file.f, path);

	size_t frame = (size_t)fm.bytes * fm.channels;
	// the header's data size is a claim: never allocate more than the file holds
	if (fseek (file.f, 0, SEEK_END) == 0)
	{
		long end = ftell (file.f);
		size_t avail = end > (long)fm.dataOffset ? (size_t)(end - (long)fm.dataOffset) : 0;
		if (fm.dataSize > avail)
			fm.dataSize = avail;
	}
	size_t frames = fm.dataSize / frame;
	if (frames * fm.channels > ((size_t)1 << 29)) // 2 GiB of decoded samples
		throw std::runtime_error ("audio file too long to analyze (more than 2 GiB of decoded samples)");
	std::vector<unsigned char> raw (frames * frame);
	if (fseek (file.f, (long)fm.dataOffset, SEEK_SET) != 0)
		throw std::runtime_error ("cannot read " + path);
	frames = fread (raw.data (), 1, raw.size (), file.f) / frame; // tolerate truncated files

	Buffer b;
	b.sampleRate = fm.rate;
	b.channels.assign (fm.channels, std::vector<float> (frames));
	// a mask names one speaker per channel (lowest bit first); one with too few bits says nothing usable
	if (fm.mask && __builtin_popcount (fm.mask) >= fm.channels)
		b.channelMask = fm.mask;
	const double intScale = 1.0 / std::ldexp (1.0, 8 * fm.bytes - 1);
	if (fm.enc != Enc::Float) // the largest positive integer is one step below 1.0: 32767/32768 is full scale in 16 bit
		b.clipLevel = 1.0 - 1.5 / std::ldexp (1.0, std::min (8 * fm.bytes, 24) - 1);
	for (size_t i = 0; i < frames; ++i)
	{
		for (int c = 0; c < fm.channels; ++c)
		{
			const unsigned char* p = raw.data () + i * frame + (size_t)c * fm.bytes;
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
	constexpr int L = 4, T = 12, N = L * T; // 4 phases of 12 taps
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
		c["identical"] = maxDiff < 1e-5 && before.frames () == after.frames ();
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
	size_t n = 2048;
	while (n < 65536 && n < 0.09 * b.sampleRate)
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

} // namespace CubaseMcp::Audio
