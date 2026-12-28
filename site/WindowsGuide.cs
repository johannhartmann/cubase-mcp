// SPDX-License-Identifier: Apache-2.0
// Compile only with the release's Windows companion in the disposable Pages job.
// Use the actual WPF view. No Cubase process, client configuration or user profile.
using System;
using System.IO;
using System.Windows;
using System.Windows.Media.Imaging;

namespace CubaseCompanion
{
    internal partial class App
    {
        internal static void CaptureGuide()
        {
            Core.Home = Path.Combine(Environment.CurrentDirectory, "guide-profile");
            Directory.CreateDirectory(Core.Home);
            File.WriteAllText(Path.Combine(Core.Home, "access.json"), "{\"default\":\"observe\"}");
            var app = new App { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            foreach (var language in new[] { "de", "en" })
            {
                Core.German = language == "de";
                app.Settings(1);
                var view = (FrameworkElement)app.settings.Content;
                view.UpdateLayout();
                var bmp = new RenderTargetBitmap((int)view.ActualWidth, (int)view.ActualHeight,
                    96, 96, System.Windows.Media.PixelFormats.Pbgra32);
                bmp.Render(view);
                var png = new PngBitmapEncoder();
                png.Frames.Add(BitmapFrame.Create(bmp));
                using (var stream = File.Create("permissions-windows-" + language + ".png"))
                    png.Save(stream);
                app.settings.Close();
            }
            app.Shutdown();
        }
    }

    internal static class Guide
    {
        [STAThread]
        public static int Main()
        {
            try { App.CaptureGuide(); return 0; }
            catch (Exception ex) { Console.Error.WriteLine(ex); return 1; }
        }
    }
}
