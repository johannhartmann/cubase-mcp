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
                if (SettingsPage(new[] {"--settings", "assistants"}) != 0 || SettingsPage(new[] {"--settings", "troubleshooting"}) != 2 ||
                    SettingsPage(new[] {"--settings"}) != -2 || SettingsPage(new[] {"--settings", "unknown"}) != -2)
                    throw new InvalidDataException("Editor navigation arguments");
                var framework = (System.Runtime.Versioning.TargetFrameworkAttribute)Attribute.GetCustomAttribute(
                    typeof(Core).Assembly, typeof(System.Runtime.Versioning.TargetFrameworkAttribute));
                if (framework?.FrameworkName != ".NETFramework,Version=v4.8" ||
                    System.Net.ServicePointManager.SecurityProtocol != System.Net.SecurityProtocolType.SystemDefault)
                    throw new InvalidDataException("Companion must use .NET 4.8 and OS-selected TLS protocols.");
                log("Runtime target and OS-selected TLS protocols OK");
                running = true; status = Parse(Encode(new { version = AppVersion, connected = true, project = new { id = "demo", name = "Demo Song" } }));
                apps = Parse(Encode(new { desktop = "connected", chatgpt = "connected", antigravity = "available", gemini = "unavailable" }));
                foreach (string code in Languages)
                {
                    Language = code; dark = code != "de";
                    if (code != "en" && T("Settings", "Einstellungen") == "Settings") throw new InvalidDataException(code);
                    nav = Page(); content = Page(18); for (int i = 0; i < 3; i++) { Select(i); CaptureImage(content, 530, 600, report + ("." + code) + i + ".png"); }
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
            for (int page = 0; page < 3; page++)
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
            CaptureImage(shell, (int)size.Width, (int)size.Height, screenshot);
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
