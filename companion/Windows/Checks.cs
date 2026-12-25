// SPDX-License-Identifier: Apache-2.0
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Diagnostics;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;
using J = System.Collections.Generic.Dictionary<string, object>;
using static CubaseCompanion.Core;
using System.Windows.Media.Imaging;

namespace CubaseCompanion
{
    internal partial class App
    {
        // Read-only live probe, or offline smoke test with its own data directory.
        int Check(string mode, string report)
        {
            var results = new List<string>();
            Action<string> log = s => { results.Add(s); File.WriteAllLines(report, results); };
            try
            {
                if (mode == "--live-check")
                {
                    var task = Probe();
                    task.ContinueWith(_ => Dispatcher.BeginInvoke(new Action(() => Dispatcher.InvokeShutdown())));
                    Dispatcher.Run();
                    log(task.GetAwaiter().GetResult());
                    return 0;
                }
                var path = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(report)), Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(path); Home = path;
                var p = new J { { "default", "observe" }, { "other", true } };
                string key = EnsureKey(p, Client); Save("access.json", p); p = Policy();
                p["paused"] = true; Save("access.json", p);
                if (!Policy().Yes("other") || !Policy().Yes("paused") || Policy().Obj("keys").S(Client) != key) throw new InvalidDataException();
                log("Policy round trip OK");
                var f = Path.Combine(path, "test.wav");
                using (var b = new BinaryWriter(File.Create(f)))
                {
                    b.Write(0x46464952); b.Write(2084); b.Write(0x45564157); b.Write(0x20746d66); b.Write(16); b.Write(0x10001);
                    b.Write(44100); b.Write(88200); b.Write(0x100002); b.Write(0x61746164); b.Write(2048);
                    for (int i = 0; i < 1024; i++) b.Write((short)(i + 8000));
                }
                using (var player = new Player(new[] { f, f }, new[] { 0.0, 0.0 }))
                {
                    var block = new short[1024]; player.Fill(block);
                    if (block[0] != 8000 || player.Position != 512) throw new InvalidDataException();
                    player.Take = 1; player.Fill(block); if (block[0] != 8512) throw new InvalidDataException();
                    player.Take = -1; player.Fill(block); if (block.Any(v => v != 0)) throw new InvalidDataException();
                }
                var a = new J{{"id","aud_test"},{"created",DateTime.Now.ToString("s")},{"order",new object[]{1,0}},
                    {"takes",new object[]{new J{{"file",f}},new J{{"file",f}}}}};
                if (!Waiting(a)) throw new InvalidDataException();
                a["created"] = DateTime.Now.AddHours(-13).ToString("s"); if (Waiting(a)) throw new InvalidDataException();
                a["created"] = DateTime.Now.ToString("s"); string rev = Revision(f);
                File.AppendAllText(f, "x"); if (rev == Revision(f)) throw new InvalidDataException();
                File.Delete(f); if (Waiting(a)) throw new InvalidDataException();
                log("Synchronized audio, revision, stale and missing takes OK");
                var choice = Parse(@"{""take"":2,""ranking"":[2,1],""notes"":""Piano""}");
                var metrics = new J { { "peak", 0.30000000000000004 }, { "rho", 0.9400000000000001 } };
                if (!ChoiceText(choice).Contains("B › A") || !ChoiceText(choice).Contains("Piano") ||
                    !Ranking("B A", 2, 2).SequenceEqual(new[] { 2, 1 }) || !Ranking("2 > 1", 2, 2).SequenceEqual(new[] { 2, 1 }) ||
                    Metric(metrics, "peak") != 0.3.ToString("0.0") || Metric(metrics, "rho", "0.00") != 0.94.ToString("0.00") ||
                    Metric(metrics, "missing") != "–") throw new InvalidDataException();
                foreach (string invalid in new[] { "B B", "B C", "1 2" })
                {
                    try { Ranking(invalid, 2, 2); throw new InvalidDataException(); }
                    catch (FormatException) { }
                }
                log("Blind choice, ranking and audio metrics OK");
                CheckComparisons();
                log("Comparison history, keep and revert scope OK");
                running = true; status = Parse(Encode(new { version = AppVersion, connected = true, project = new { id = "demo", name = "Demo Song" } }));
                apps = Parse(Encode(new { desktop = "connected", chatgpt = "connected", antigravity = "available", gemini = "unavailable" }));
                changes = new[] { Parse(Encode(new { client = "claude-code 2", name = "Chorus", started = "2026-01-01T10:09:00", records = new[] { new { title = "Write notes", summary = "display text", scope = new { tracks = new[] { "Demo Keys from=unparsed 🎹" }, from = "9.1.1.0", to = "17.1.1.0" } } } })) };
                if (!Scope(changes[0]).Contains("9–16") || !Scope(changes[0]).Contains("Demo Keys from=unparsed 🎹")) throw new InvalidDataException();
                policy = new J { { "default", "assist" } };
                foreach (bool de in new[] { true, false })
                {
                    German = de; dark = !de; lastView = "";
                    body = Page(18); Render();
                    CaptureImage(body, 418, 520, report + (de ? ".de" : ".en") + ".png");
                    nav = Page(); content = Page(18); for (int i = 0; i < 5; i++) { Select(i); CaptureImage(content, 530, 600, report + (de ? ".de" : ".en") + i + ".png"); }
                }
                log("German and English views OK " + AppVersion);
                return 0;
            }
            catch (Exception e) { log(e.ToString()); return 1; }
        }
        static void CheckComparisons()
        {
            J Edit(int seq, string client = "Test", string state = "finished") => Parse(Encode(new {
                project = "p", change_set = "cs_" + seq, started = "2026-01-01T10:00:00",
                status = state, client, records = new[] { new { seq } }
            }));
            var chorus = Parse(Encode(new { project = "p", created = "2026-01-01T09:00:00" }));
            var bass = Parse(Encode(new { project = "p", created = "2026-01-01T10:00:00", existing = new[] { "cs_1" } }));
            var comparisons = new[] { bass, chorus };
            var edits = new[] { Edit(1), Edit(2), Edit(3), Edit(4, Client), Edit(5, state: "open"), Edit(6, state: "reverted") };
            var included = Freeze(bass, edits);
            if (included.Length != 2 || !SameEdit(included[0], Edit(3)) || !SameEdit(included[1], Edit(2)) ||
                ForChange(comparisons, Edit(1)) != chorus || ForChange(comparisons, Edit(3)) != bass) throw new InvalidDataException();
            bass["B"] = new J(); bass["included"] = included;
            if (ForChange(comparisons, Edit(7)) != null || ForChange(comparisons, Edit(3)) != bass ||
                SameEdit(included[0], Edit(3, state: "reverted"))) throw new InvalidDataException();
            bass["kept"] = true;
            if (ForChange(comparisons, Edit(3)) != null) throw new InvalidDataException();
        }
        void CaptureImage(FrameworkElement p, int width, int height, string file)
        {
            var frame = new Border { Child = p, Background = Bg };
            frame.Measure(new Size(width, height)); frame.Arrange(new Rect(0, 0, width, height)); frame.UpdateLayout();
            var bmp = new RenderTargetBitmap(width, height, 96, 96, PixelFormats.Pbgra32);
            bmp.Render(frame);
            var png = new PngBitmapEncoder(); png.Frames.Add(BitmapFrame.Create(bmp));
            using (var output = File.Create(file)) png.Save(output);
            frame.Child = null;
        }
    }
}
