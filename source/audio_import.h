// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann

#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace AudioImport {
struct File
{
	FILE* f;
#ifdef _WIN32
	explicit File (const std::string& p) : f (_wfopen (std::filesystem::u8path (p).c_str (), L"rb")) {}
#else
	explicit File (const std::string& p) : f (fopen (p.c_str (), "rb")) {}
#endif
	File (const File&) = delete;
	File& operator= (const File&) = delete;
	~File ()
	{
		if (f)
			fclose (f);
	}
};

// Audio file length (seconds) from WAV/RF64/AIFF headers; < 0 if unknown.
//------------------------------------------------------------------------
inline uint32_t le32 (const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
inline uint16_t le16 (const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t be32 (const unsigned char* p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

inline double seconds (FILE* f, int& channels)
{
	channels = 0;
	if (!f)
		return -1;
	unsigned char hdr[12];
	double result = -1;
	if (fread (hdr, 1, 12, f) == 12)
	{
		bool riff = !memcmp (hdr, "RIFF", 4) || !memcmp (hdr, "RF64", 4);
		riff = riff && !memcmp (hdr + 8, "WAVE", 4);
		bool aiff = !memcmp (hdr, "FORM", 4) && (!memcmp (hdr + 8, "AIFF", 4) || !memcmp (hdr + 8, "AIFC", 4));
		uint64_t ds64Data = 0;
		uint32_t byteRate = 0;
		unsigned char ch[8];
		while ((riff || aiff) && result < 0 && fread (ch, 1, 8, f) == 8)
		{
			uint32_t size = riff ? le32 (ch + 4) : be32 (ch + 4);
			long next = ftell (f) + (long)size + (size & 1);
			if (riff && !memcmp (ch, "ds64", 4))
			{
				unsigned char b[16];
				if (fread (b, 1, 16, f) == 16)
					ds64Data = (uint64_t)le32 (b + 8) | ((uint64_t)le32 (b + 12) << 32);
			}
			else if (riff && !memcmp (ch, "fmt ", 4))
			{
				unsigned char b[16];
				if (size >= 16 && fread (b, 1, 16, f) == 16)
				{
					channels = le16 (b + 2);
					byteRate = le32 (b + 8);
				}
			}
			else if (riff && !memcmp (ch, "data", 4) && byteRate)
			{
				uint64_t dataSize = (size == 0xFFFFFFFF && ds64Data) ? ds64Data : size;
				result = (double)dataSize / byteRate;
			}
			else if (aiff && !memcmp (ch, "COMM", 4))
			{
				unsigned char b[18];
				if (size >= 18 && fread (b, 1, 18, f) == 18)
				{
					channels = (b[0] << 8) | b[1];
					uint32_t frames = be32 (b + 2);
					// 80-bit IEEE extended sample rate
					int exp = ((b[8] & 0x7F) << 8) | b[9];
					uint64_t mant = 0;
					for (int i = 0; i < 8; ++i)
						mant = (mant << 8) | b[10 + i];
					double rate = ldexp ((double)mant, exp - 16383 - 63);
					if (rate > 0)
						result = frames / rate;
				}
			}
			if (fseek (f, next, SEEK_SET) != 0)
				break;
		}
	}
	return result;
}
inline double seconds (const std::string& path, int& channels)
{
	File file (path);
	return seconds (file.f, channels);
}
} // namespace AudioImport
