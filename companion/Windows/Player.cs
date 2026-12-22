// SPDX-License-Identifier: Apache-2.0
using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using static CubaseCompanion.Core;

namespace CubaseCompanion
{
    // One output clock for all takes. Stream only the selected source(s) at
    // the same frame offset, even after a switch, a seek or a custom loop.
    internal sealed class Wave : IDisposable
    {
        readonly FileStream file;
        readonly long start;
        readonly int format, bytes, channels;
        public readonly int Rate, Frames;
        public Wave(string path)
        {
            file = File.OpenRead(path);
            try
            {
                var r = new BinaryReader(file);
                if (r.ReadUInt32() != 0x46464952) throw new InvalidDataException("RIFF");
                r.ReadUInt32();
                if (r.ReadUInt32() != 0x45564157) throw new InvalidDataException("WAVE");
                while (file.Position + 8 <= file.Length)
                {
                    uint id = r.ReadUInt32(), size = r.ReadUInt32();
                    long next = file.Position + size;
                    if (next > file.Length) throw new InvalidDataException();
                    if (id == 0x20746d66 && size >= 16)
                    {
                        format = r.ReadUInt16(); channels = r.ReadUInt16(); Rate = r.ReadInt32();
                        r.ReadUInt32(); r.ReadUInt16(); bytes = r.ReadUInt16() / 8;
                        if (format == 65534 && size >= 40) { file.Position += 8; format = r.ReadUInt16(); }
                    }
                    if (id == 0x61746164 && channels >= 1 && channels <= 2 && Rate >= 8000 && Rate <= 384000 &&
                        ((format == 3 && bytes == 4) || (format == 1 && bytes >= 2 && bytes <= 4)))
                    {
                        start = file.Position; Frames = checked((int)(size / (channels * bytes))); if (Frames > 0) return;
                    }
                    file.Position = next + (size & 1);
                }
                throw new InvalidDataException(T("A mono or stereo WAV render is required.", "Mono- oder Stereo-WAV benötigt."));
            }
            catch { file.Dispose(); throw; }
        }
        readonly byte[] data = new byte[8192];
        public void Add(float[] output, int offset, int frame, int length, double gain)
        {
            file.Position = start + (long)frame * channels * bytes;
            int n = length * channels * bytes, read = 0;
            while (read < n)
            {
                int got = file.Read(data, read, n - read);
                if (got == 0) throw new EndOfStreamException();
                read += got;
            }
            for (int i = 0; i < length * 2; i++)
            {
                int k = (channels == 1 ? i / 2 : i) * bytes;
                double sample = format == 3 ? BitConverter.ToSingle(data, k) :
                    bytes == 2 ? BitConverter.ToInt16(data, k) / 32768.0 :
                    bytes == 3 ? ((data[k] << 8) | (data[k + 1] << 16) | (data[k + 2] << 24)) / 2147483648.0 :
                    BitConverter.ToInt32(data, k) / 2147483648.0;
                output[offset * 2 + i] += (float)(sample * gain);
            }
        }
        public void Dispose() => file.Dispose();
    }

    internal sealed class Player : IDisposable
    {
        readonly Wave[] waves;
        readonly double[] gains;
        public volatile int Take, Position, Start, End;
        public volatile bool Match = true, Playing;
        volatile bool done;
        public volatile Exception Failure;
        readonly int rate;
        public readonly int Length;
        public double Seconds(int frames) => frames / (double)rate;
        Thread worker;

        public Player(string[] paths, double[] db)
        {
            waves = new Wave[paths.Length]; gains = db.Select(d => Math.Pow(10, Math.Min(0, d) / 20)).ToArray();
            try
            {
                for (int i = 0; i < paths.Length; i++) waves[i] = new Wave(paths[i]);
                rate = waves[0].Rate;
                if (waves.Any(w => w.Rate != rate)) throw new InvalidDataException(T("Sample rates differ.", "Die Abtastraten unterscheiden sich."));
                Length = End = waves.Min(w => w.Frames);
            }
            catch { Dispose(); throw; }
        }
        public bool Trimmed => waves.Any(w => w.Frames != Length);
        public void Play()
        {
            if (worker == null) { worker = new Thread(Output) { IsBackground = true }; worker.Start(); }
            Playing = !Playing;
        }
        readonly float[] mix = new float[2048];
        internal void Fill(short[] dest)
        {
            Array.Clear(mix, 0, mix.Length);
            int i = 0, take = Take;
            while (i < dest.Length / 2)
            {
                int pos = Position, from = Start, to = End;
                if (to <= from) break;
                if (pos < from || pos >= to) pos = from;
                int count = Math.Min(to - pos, dest.Length / 2 - i);
                if (take < 0)
                {
                    waves[1].Add(mix, i, pos, count, Match ? gains[1] : 1);
                    waves[0].Add(mix, i, pos, count, Match ? -gains[0] : -1);
                }
                else waves[take].Add(mix, i, pos, count, Match ? gains[take] : 1);
                Position = pos + count; i += count;
            }
            for (i = 0; i < dest.Length; i++) dest[i] = (short)Math.Round(Math.Min(1, Math.Max(-1, mix[i])) * 32767);
        }

        [StructLayout(LayoutKind.Sequential, Pack = 2)]
        struct Format { public ushort tag, channels; public int rate, avg; public ushort align, bits, extra; }
        [DllImport("winmm.dll")] static extern int waveOutOpen(out IntPtr h, int device, ref Format f, IntPtr cb, IntPtr user, int flags);
        [DllImport("winmm.dll")] static extern int waveOutPrepareHeader(IntPtr h, IntPtr p, int size);
        [DllImport("winmm.dll")] static extern int waveOutWrite(IntPtr h, IntPtr p, int size);
        [DllImport("winmm.dll")] static extern int waveOutUnprepareHeader(IntPtr h, IntPtr p, int size);
        [DllImport("winmm.dll")] static extern int waveOutReset(IntPtr h);
        [DllImport("winmm.dll")] static extern int waveOutClose(IntPtr h);
        // WAVEHDR on x64: lpData, length, recorded, user, flags, loops, next, reserved.
        const int Header = 48, Flags = 24;
        void Output()
        {
            IntPtr h = IntPtr.Zero;
            var buffers = new IntPtr[3];
            var samples = new short[1024];
            var f = new Format { tag = 1, channels = 2, rate = rate, avg = rate * 4, align = 4, bits = 16 };
            void Check(int result) { if (result != 0) throw new IOException(T("Audio output unavailable.", "Audioausgabe nicht verfügbar.") + " (" + result + ")"); }
            try
            {
                Check(waveOutOpen(out h, -1, ref f, IntPtr.Zero, IntPtr.Zero, 0));
                for (int i = 0; i < buffers.Length; i++)
                {
                    var p = buffers[i] = Marshal.AllocHGlobal(Header + samples.Length * 2);
                    for (int offset = 0; offset < Header; offset += 4) Marshal.WriteInt32(p, offset, 0);
                    Marshal.WriteIntPtr(p, p + Header);
                    Marshal.WriteInt32(p, 8, samples.Length * 2);
                    Check(waveOutPrepareHeader(h, p, Header));
                }
                int index = 0;
                while (!done)
                {
                    var p = buffers[index];
                    if (!Playing || (Marshal.ReadInt32(p, Flags) & 16) != 0) { Thread.Sleep(3); continue; }
                    Fill(samples); Marshal.Copy(samples, 0, p + Header, samples.Length); Check(waveOutWrite(h, p, Header));
                    index = (index + 1) % buffers.Length;
                }
            }
            catch (Exception e) { Failure = e; Playing = false; }
            finally
            {
                if (h != IntPtr.Zero) waveOutReset(h);
                foreach (var p in buffers) if (p != IntPtr.Zero) { waveOutUnprepareHeader(h, p, Header); Marshal.FreeHGlobal(p); }
                if (h != IntPtr.Zero) waveOutClose(h);
            }
        }
        public void Dispose() { done = true; worker?.Join(); foreach (var wave in waves) wave?.Dispose(); }
    }
}
