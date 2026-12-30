// SPDX-License-Identifier: Apache-2.0
#include "editor_player.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#elif defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#endif
namespace CubaseMcp::Editor {
namespace {
struct Wave {
    std::ifstream file;
    uint64_t start = 0;
    uint32_t rate = 0, frames = 0;
    unsigned format = 0, channels = 0, bytes = 0;
    uint32_t number (int n) {
        uint32_t out = 0;
        for (int i = 0; i < n; ++i) { int b = file.get (); if (b < 0) throw std::runtime_error ("Truncated WAV"); out |= uint32_t (b) << (i * 8); }
        return out;
    }
    explicit Wave (const std::string& path) : file (std::filesystem::u8path (path), std::ios::binary) {
        auto length = std::filesystem::file_size (std::filesystem::u8path (path));
        if (number (4) != 0x46464952) throw std::runtime_error ("RIFF WAV required");
        number (4); if (number (4) != 0x45564157) throw std::runtime_error ("WAV required");
        while (uint64_t (file.tellg ()) + 8 <= length) {
            auto id = number (4), size = number (4); auto pos = uint64_t (file.tellg ());
            if (size > length - pos) throw std::runtime_error ("Truncated WAV chunk");
            if (id == 0x20746d66 && size >= 16) {
                format = number (2); channels = number (2); rate = number (4); number (4); number (2); auto bits = number (2); bytes = bits / 8;
                if (bits % 8) throw std::runtime_error ("Unsupported WAV sample format");
                if (format == 65534 && size >= 40) { file.seekg (8, std::ios::cur); format = number (2); }
            }
            if (id == 0x61746164 && channels >= 1 && channels <= 2 && rate >= 8000 && rate <= 384000 &&
                ((format == 3 && bytes == 4) || (format == 1 && bytes >= 2 && bytes <= 4))) {
                start = pos; frames = size / (channels * bytes); if (frames) return;
            }
            file.seekg (std::streamoff (pos + size + (size & 1)));
        }
        throw std::runtime_error ("A mono or stereo WAV render is required");
    }
    void read (int16_t* out, uint32_t frame, unsigned count, double gain) {
        file.clear (); file.seekg (std::streamoff (start + uint64_t (frame) * channels * bytes));
        for (unsigned i = 0; i < count; ++i) {
            int16_t mono = 0;
            for (unsigned ch = 0; ch < channels; ++ch) {
                auto raw = number (bytes); double sample;
                if (format == 3) { float f; std::memcpy (&f, &raw, 4); sample = std::isfinite (f) ? f : 0; }
                else sample = double (int32_t (raw << (32 - bytes * 8))) / 2147483648.;
                mono = int16_t (std::lround (std::clamp (sample * gain, -1., 1.) * 32767));
                out[2 * i + ch] = mono;
            }
            if (channels == 1) out[2 * i + 1] = mono;
        }
    }
};
}
struct Player::Impl {
    std::vector<Wave> waves;
    std::vector<double> gains;
    uint32_t rate = 0, length = 0, position = 0, start = 0, end = 0;
    int take = 0;
    bool match = true, playing = false, done = false;
    std::string failure;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    Impl (const std::vector<std::string>& paths, const std::vector<double>& db) {
        if (paths.size () < 2 || paths.size () > 26 || db.size () != paths.size ()) throw std::runtime_error ("Invalid comparison");
        for (auto& path : paths) waves.emplace_back (path);
        rate = waves.front ().rate; length = waves.front ().frames;
        for (auto& w : waves) { if (w.rate != rate) throw std::runtime_error ("Sample rates differ"); length = std::min (length, w.frames); }
        for (auto d : db) { if (!std::isfinite (d)) throw std::runtime_error ("Invalid gain"); gains.push_back (std::pow (10., std::min (0., d) / 20)); }
        end = length;
        worker = std::thread ([this] { output (); });
    }
    ~Impl () { { std::lock_guard<std::mutex> lock (mutex); done = true; wake.notify_all (); } if (worker.joinable ()) worker.join (); }
    void fill (int16_t* data, unsigned count) {
        unsigned offset = 0;
        while (offset < count) {
            if (position < start || position >= end) position = start;
            auto n = std::min (count - offset, end - position);
            waves[take].read (data + 2 * offset, position, n, match ? gains[take] : 1);
            offset += n; position += n;
        }
    }
    void output () {
#ifdef _WIN32
        HWAVEOUT device = nullptr; HANDLE event = CreateEventW (nullptr, FALSE, FALSE, nullptr);
        WAVEFORMATEX fmt {WAVE_FORMAT_PCM, 2, rate, rate * 4, 4, 16, 0};
        std::array<std::array<int16_t, 1024>, 3> samples {};
        WAVEHDR buffers[3] {}; bool prepared[3] {};
        auto check = [] (MMRESULT r) { if (r != MMSYSERR_NOERROR) throw std::runtime_error ("Audio output unavailable (" + std::to_string (r) + ")"); };
        try {
            check (waveOutOpen (&device, WAVE_MAPPER, &fmt, DWORD_PTR (event), 0, CALLBACK_EVENT));
            for (int i = 0; i < 3; ++i) { buffers[i].lpData = reinterpret_cast<char*> (samples[i].data ()); buffers[i].dwBufferLength = sizeof samples[i]; check (waveOutPrepareHeader (device, &buffers[i], sizeof (WAVEHDR))); prepared[i] = true; }
            int i = 0;
            std::unique_lock<std::mutex> lock (mutex);
            while (!done) {
                if (!playing) { check (waveOutPause (device)); wake.wait (lock, [&] { return done || playing; }); if (done) break; check (waveOutRestart (device)); }
                if (buffers[i].dwFlags & WHDR_INQUEUE) { lock.unlock (); WaitForSingleObject (event, 30); lock.lock (); continue; }
                fill (samples[i].data (), 512); check (waveOutWrite (device, &buffers[i], sizeof (WAVEHDR))); i = (i + 1) % 3;
            }
        } catch (const std::exception& e) { std::lock_guard<std::mutex> lock (mutex); failure = e.what (); playing = false; }
        if (device) { waveOutReset (device); for (int i = 0; i < 3; ++i) if (prepared[i]) waveOutUnprepareHeader (device, &buffers[i], sizeof (WAVEHDR)); waveOutClose (device); }
        if (event) CloseHandle (event);
#elif defined(__APPLE__)
        AudioQueueRef queue = nullptr;
        AudioStreamBasicDescription fmt {double (rate), kAudioFormatLinearPCM, kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked, 4, 1, 4, 2, 16, 0};
        auto callback = [] (void* data, AudioQueueRef q, AudioQueueBufferRef buffer) {
            auto self = static_cast<Impl*> (data); std::lock_guard<std::mutex> lock (self->mutex);
            if (self->done) return;
            try { self->fill (static_cast<int16_t*> (buffer->mAudioData), 512); buffer->mAudioDataByteSize = 2048; if (AudioQueueEnqueueBuffer (q, buffer, 0, nullptr)) throw std::runtime_error ("Audio queue failed"); }
            catch (const std::exception& e) { self->failure = e.what (); self->playing = false; }
        };
        try {
            if (AudioQueueNewOutput (&fmt, callback, this, nullptr, nullptr, 0, &queue)) throw std::runtime_error ("Audio output unavailable");
            for (int i = 0; i < 3; ++i) { AudioQueueBufferRef b; if (AudioQueueAllocateBuffer (queue, 2048, &b)) throw std::runtime_error ("Audio buffer unavailable"); callback (this, queue, b); }
            std::unique_lock<std::mutex> lock (mutex); bool started = false;
            while (!done) {
                wake.wait (lock, [&] { return done || playing != started; }); if (done) break;
                started = playing; lock.unlock (); auto result = started ? AudioQueueStart (queue, nullptr) : AudioQueuePause (queue); lock.lock ();
                if (result) throw std::runtime_error ("Audio output failed");
            }
        } catch (const std::exception& e) { std::lock_guard<std::mutex> lock (mutex); failure = e.what (); playing = false; }
        if (queue) AudioQueueDispose (queue, true);
#else
        std::lock_guard<std::mutex> lock (mutex); failure = "Audio output requires Windows or macOS";
#endif
    }
};
Player::Player (const std::vector<std::string>& paths, const std::vector<double>& gains) : impl (std::make_unique<Impl> (paths, gains)) {}
Player::~Player () = default;
void Player::command (const std::string& action, int take, bool match, double seconds) {
    std::lock_guard<std::mutex> lock (impl->mutex); auto& p = *impl;
    if (!p.failure.empty ()) throw std::runtime_error (p.failure);
    if (take < 0 || take >= int (p.waves.size ())) throw std::runtime_error ("Invalid take");
    p.take = take; p.match = match;
    if (action == "play") p.playing = true;
    if (action == "stop") p.playing = false;
    if (action == "seek") { if (!std::isfinite (seconds) || seconds < 0 || seconds >= double (p.length) / p.rate) throw std::runtime_error ("Position outside comparison"); p.position = uint32_t (seconds * p.rate); }
    if (action == "loop-in" && p.position < p.end) p.start = p.position;
    if (action == "loop-out" && p.position > p.start) p.end = p.position;
    if (action == "loop-full") { p.start = 0; p.end = p.length; }
    p.wake.notify_all ();
}
}
