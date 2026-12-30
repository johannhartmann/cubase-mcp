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
                EditPolicy(j => j["default"] = "assist");
                if (Policy().S("default") != "assist" || Policy().Obj("keys").S(Client) != key || !Policy().Yes("other")) throw new InvalidDataException();
                using (var guard = new FileStream(Path.Combine(Home, "access.json.lock"), FileMode.Open, FileAccess.ReadWrite, FileShare.None)) {
                    bool blocked = false;
                    try { EditPolicy(j => j["default"] = "full"); } catch (IOException) { blocked = true; }
                    if (!blocked || Policy().S("default") != "assist") throw new InvalidDataException("Policy lock ignored");
                }
                if (SettingsPage(new[] {"--settings", "assistants"}) != 0 || SettingsPage(new[] {"--settings", "troubleshooting"}) != 4 ||
                    SettingsPage(new[] {"--settings"}) != -2 || SettingsPage(new[] {"--settings", "unknown"}) != -2 || SettingsPage(new string[0]) != -1)
                    throw new InvalidDataException("Editor navigation arguments");
                log("Policy round trip, concurrent editor lock and navigation arguments OK");
                var framework = (System.Runtime.Versioning.TargetFrameworkAttribute)Attribute.GetCustomAttribute(
                    typeof(Core).Assembly, typeof(System.Runtime.Versioning.TargetFrameworkAttribute));
                if (framework?.FrameworkName != ".NETFramework,Version=v4.8" ||
                    System.Net.ServicePointManager.SecurityProtocol != System.Net.SecurityProtocolType.SystemDefault)
                    throw new InvalidDataException("Companion must use .NET 4.8 and OS-selected TLS protocols.");
                log("Runtime target and OS-selected TLS protocols OK");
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
                }
                if (mode == "--audio-check")
                {
                    // Exercise the real output driver with effectively silent samples.
                    using (var player = new Player(new[] { f }, new[] { -120.0 }))
                    {
                        player.Play(); System.Threading.Thread.Sleep(200);
                        if (player.Failure != null || player.Position == 0) throw new IOException("Output did not start", player.Failure);
                        player.Play(); System.Threading.Thread.Sleep(100);
                        int position = player.Position;
                        using (var process = Process.GetCurrentProcess())
                        {
                            var before = process.TotalProcessorTime;
                            System.Threading.Thread.Sleep(1000); process.Refresh();
                            var cpu = (process.TotalProcessorTime - before).TotalMilliseconds;
                            if (player.Position != position || cpu > 100) throw new IOException("Paused output advanced or stayed busy: " + cpu + " ms CPU");
                            log("Paused audio: stable position, " + cpu.ToString("F1") + " ms CPU / 1 s");
                        }
                        player.Play(); System.Threading.Thread.Sleep(100);
                        if (player.Failure != null || !player.Playing) throw new IOException("Output did not resume", player.Failure);
                        player.Play();
                    }
                    log("Driver playback, pause, resume and shutdown OK");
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
                if (!ChoiceText(choice).Contains("B › A") || !ChoiceText(choice).Contains("Piano") ||
                    !Ranking("B A", 2, 2).SequenceEqual(new[] { 2, 1 }) || !Ranking("2 > 1", 2, 2).SequenceEqual(new[] { 2, 1 })) throw new InvalidDataException();
                foreach (string invalid in new[] { "B B", "B C", "1 2" })
                {
                    try { Ranking(invalid, 2, 2); throw new InvalidDataException(); }
                    catch (FormatException) { }
                }
                log("Blind choice and ranking OK");
                CheckRecoveryIdentity();
                log("Recovery rejects changed records and projects OK");
                running = true; status = Parse(Encode(new { version = AppVersion, connected = true, project = new { id = "demo", name = "Demo Song" } }));
                apps = Parse(Encode(new { desktop = "connected", chatgpt = "connected", antigravity = "available", gemini = "unavailable" }));
                changes = new[] { Parse(Encode(new { client = "claude-code 2", name = "Chorus", started = "2026-01-01T10:09:00", records = new[] { new { title = "Write notes", summary = "display text", scope = new { tracks = new[] { "Demo Keys from=unparsed 🎹" }, from = "9.1.1.0", to = "17.1.1.0" } } } })) };
                if (!Scope(changes[0]).Contains("9–16") || !Scope(changes[0]).Contains("Demo Keys from=unparsed 🎹")) throw new InvalidDataException();
                policy = new J { { "default", "assist" } };
                foreach (string code in Languages)
                {
                    Language = code; dark = code != "de"; lastView = "";
                    if (code != "en" && T("Settings", "Einstellungen") == "Settings") throw new InvalidDataException(code);
                    body = Page(18); Render();
                    CaptureImage(body, 418, 520, report + ("." + code) + ".png");
                    nav = Page(); content = Page(18); for (int i = 0; i < 5; i++) { Select(i); CaptureImage(content, 530, 600, report + ("." + code) + i + ".png"); }
                    foreach (bool night in new[] { false, true })
                    {
                        dark = night;
                        foreach (var size in new[] { new Size(600, 270), new Size(732, 544) })
                            CheckSettingsLayout(size, report + "." + code + (night ? ".dark" : ".light") + size.Width + ".png");
                    }
                }
                log("All nine languages: full settings navigation, narrow/short layouts and both themes OK " + AppVersion);
                return 0;
            }
            catch (Exception e) { log(e.ToString()); return 1; }
        }
        void CheckSettingsLayout(Size size, string screenshot)
        {
            var shell = SettingsBody();
            void Layout() { shell.Measure(size); shell.Arrange(new Rect(size)); shell.UpdateLayout(); }
            for (int page = 0; page < 5; page++)
            {
                if (page == 0) Select(0);
                var button = nav.Children.OfType<Button>().ElementAt(page);
                button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Layout();
                if (selected != page || ((TextBlock)content.Children[0]).Text != Pages[page])
                    throw new InvalidDataException("Settings navigation selected the wrong page");
                foreach (var item in nav.Children.OfType<Button>())
                {
                    if (System.Windows.Automation.AutomationProperties.GetName(item) == "" || item.ActualWidth > nav.ActualWidth + 1)
                        throw new InvalidDataException("Settings navigation clipped or unnamed");
                    var label = (TextBlock)item.Content;
                    if (label.ActualWidth > item.ActualWidth - item.Padding.Left - item.Padding.Right + 1)
                        throw new InvalidDataException("Translated navigation label clipped");
                }
            }
            var navigation = shell.Children[0] as ScrollViewer;
            if (navigation == null) throw new InvalidDataException("Settings sidebar cannot scroll");
            navigation.ScrollToEnd(); Layout();
            var languages = nav.Children.OfType<ComboBox>().Single();
            if (System.Windows.Automation.AutomationProperties.GetName(languages) != T("Language", "Sprache"))
                throw new InvalidDataException("Language selector has no accessible label");
            var bounds = languages.TransformToAncestor(navigation).TransformBounds(new Rect(languages.RenderSize));
            if (bounds.Top < -1 || bounds.Bottom > navigation.ActualHeight + 1 || bounds.Width < 100)
                throw new InvalidDataException("Language selector cannot be reached in the settings window");
            int choice = Array.IndexOf(Languages, Language) + 1;
            languages.SelectedIndex = choice;
            if (Preference() != Language) throw new InvalidDataException("Language selection was not saved");
            CaptureImage(shell, (int)size.Width, (int)size.Height, screenshot);
        }
        static void CheckRecoveryIdentity()
        {
            J Edit(int seq, string client = "Test", string state = "finished") => Parse(Encode(new {
                project = "p", change_set = "cs_" + seq, started = "2026-01-01T10:00:00",
                status = state, client, records = new[] { new { seq } }
            }));
            var original = Edit(2);
            var changed = Edit(2); changed["records"] = new object[] { new J { { "seq", 99 } } };
            var otherProject = Edit(2); otherProject["project"] = "other";
            if (!SameEdit(original, Edit(2)) || SameEdit(original, changed) || SameEdit(original, otherProject) ||
                SameEdit(original, Edit(2, state: "open")) || SameEdit(original, Edit(2, state: "reverted"))) throw new InvalidDataException();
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
