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
using System.Threading;
using System.Windows.Interop;
using System.Windows.Media.Imaging;
using System.Windows.Automation;
using System.Windows.Controls.Primitives;
using Forms = System.Windows.Forms;
using Microsoft.Win32;

[assembly: System.Reflection.AssemblyTitle("MCP for Cubase")]
[assembly: System.Reflection.AssemblyProduct("MCP for Cubase")]
[assembly: System.Reflection.AssemblyDescription("MCP for Cubase companion for Windows")]

namespace CubaseCompanion
{
    internal partial class App : Application
    {
        static readonly string Instance = @"Local\CubaseMCPCompanion-" + System.Security.Principal.WindowsIdentity.GetCurrent().User;
        bool polling, scanning, busy, paused, badPolicy, dark, running;
        J status = new J(), apps = new J(), assistantDiagnostics = new J(), policy = new J();
        string project => status.Obj("project").S("id");
        string diagnostic = "";
        static readonly System.Drawing.Icon icon = System.Drawing.Icon.ExtractAssociatedIcon(typeof(App).Assembly.Location);
        static readonly ImageSource logo = Imaging.CreateBitmapSourceFromHIcon(icon.Handle, Int32Rect.Empty, BitmapSizeOptions.FromEmptyOptions());

        internal static int SettingsPage(string[] args)
        {
            int flag = Array.IndexOf(args, "--settings");
            if (flag < 0) return -1;
            if (flag + 1 >= args.Length) return -2;
            return args[flag + 1] == "assistants" ? 0 : args[flag + 1] == "troubleshooting" ? 2 : -2;
        }

        [STAThread]
        public static int Main(string[] args)
        {
            var app = new App { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            if (args.Length == 2 && (args[0] == "--test" || args[0] == "--live-check")) return app.Check(args[0], args[1]);
            int page = SettingsPage(args);
            if (page == -2) return 2;
            // Destination events also work when the companion is already running.
            using (var assistants = new EventWaitHandle(false, EventResetMode.AutoReset, Instance + "-assistants"))
            using (var troubleshooting = new EventWaitHandle(false, EventResetMode.AutoReset, Instance + "-troubleshooting"))
            using (var signal = new EventWaitHandle(false, EventResetMode.AutoReset, Instance, out bool created))
            {
                // This process was started from the foreground, so it may pass that right to the open window.
                if (!created) { AllowSetForegroundWindow(-1); (page == 0 ? assistants : page == 2 ? troubleshooting : signal).Set(); return 0; }
                var watcher = ThreadPool.RegisterWaitForSingleObject(signal, (_, __) => app.Dispatcher.BeginInvoke(new Action(() => app.Settings(0))), null, -1, false);
                var settingsWatcher = ThreadPool.RegisterWaitForSingleObject(assistants, (_, __) => app.Dispatcher.BeginInvoke(new Action(() => app.Settings(0))), null, -1, false);
                var helpWatcher = ThreadPool.RegisterWaitForSingleObject(troubleshooting, (_, __) => app.Dispatcher.BeginInvoke(new Action(() => app.Settings(2))), null, -1, false);
                Forms.WindowsFormsSynchronizationContext.AutoInstall = false;
                app.Startup += (_, __) => { app.Start(); app.Settings(page >= 0 ? page : 0); };
                app.Run();
                watcher.Unregister(null); settingsWatcher.Unregister(null); helpWatcher.Unregister(null);
            }
            return 0;
        }
        void Start()
        {
            ShutdownMode = ShutdownMode.OnLastWindowClose;
            dark = (int?)Registry.GetValue(@"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize", "AppsUseLightTheme", 1) == 0;
        }
        // UI primitives shared by the popup and the settings / player windows.
        [System.Runtime.InteropServices.DllImport("user32.dll")]
        static extern bool AllowSetForegroundWindow(int process);
        [System.Runtime.InteropServices.DllImport("dwmapi.dll")]
        static extern int DwmSetWindowAttribute(IntPtr window, int attribute, ref int value, int size);
        static Brush Ink(string hex) => (Brush)new BrushConverter().ConvertFromString("#" + hex);
        Brush Bg => Ink(dark ? "16191F" : "F5F7FA");
        Brush Paper => Ink(dark ? "21252D" : "FFFFFF");
        Brush Line => Ink(dark ? "353B48" : "DFE5ED");
        Brush Fg => Ink(dark ? "F2F5FB" : "192535");
        Brush Muted => Ink(dark ? "B5BFCE" : "526478");
        Brush Blue => Ink(dark ? "88BCFF" : "125EC0");
        Brush Tint => Ink(dark ? "192F4A" : "E6F0FF");
        Window Shell(string name, double w = 600, double h = 590)
        {
            var window = CreateShell(name, w, h);
            // DWMWA_USE_IMMERSIVE_DARK_MODE. Windows versions without it keep the light title bar.
            int on = 1;
            if (dark) window.SourceInitialized += (_, __) => DwmSetWindowAttribute(new WindowInteropHelper(window).Handle, 20, ref on, sizeof(int));
            return window;
        }
        Window CreateShell(string name, double w, double h) => new Window
        {
            Title = name,
            Width = w,
            Height = h,
            MinWidth = Math.Min(390, w),
            MinHeight = 300,
            Background = Bg,
            Foreground = Fg,
            Icon = logo,
            FontFamily = new FontFamily("Segoe UI"),
            WindowStartupLocation = WindowStartupLocation.CenterScreen,
            FontSize = 14,
            UseLayoutRounding = true
        };
        static StackPanel Page(int margin = 0) => new StackPanel { Margin = new Thickness(margin) };
        static WrapPanel Row() => new WrapPanel { VerticalAlignment = VerticalAlignment.Center };
        ScrollViewer Scroll(UIElement p)
        {
            var view = new ScrollViewer { Content = p, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
            if (dark && !SystemParameters.HighContrast) view.Resources.Add(typeof(ScrollBar), DarkScrollBar());
            return view;
        }
        static Style DarkScrollBar() => (Style)System.Windows.Markup.XamlReader.Parse(
            "<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='ScrollBar'><Setter Property='Width' Value='12'/>" +
            "<Setter Property='Template'><Setter.Value><ControlTemplate TargetType='ScrollBar'><Border Background='#16191F'>" +
            "<Track Name='PART_Track' IsDirectionReversed='True'>" +
            "<Track.DecreaseRepeatButton><RepeatButton Command='ScrollBar.PageUpCommand' Opacity='0' Focusable='False'/></Track.DecreaseRepeatButton>" +
            "<Track.IncreaseRepeatButton><RepeatButton Command='ScrollBar.PageDownCommand' Opacity='0' Focusable='False'/></Track.IncreaseRepeatButton>" +
            "<Track.Thumb><Thumb><Thumb.Template><ControlTemplate TargetType='Thumb'><Border Background='#5A6373' CornerRadius='4' Margin='2'/></ControlTemplate></Thumb.Template></Thumb></Track.Thumb>" +
            "</Track></Border></ControlTemplate></Setter.Value></Setter></Style>");
        TextBlock Text(string text, double size = 14, bool bold = false, Brush color = null) => new TextBlock
        {
            Text = text,
            FontSize = size,
            FontWeight = bold ? FontWeights.SemiBold : FontWeights.Normal,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 3, 0, 4),
            Foreground = color ?? Fg,
            VerticalAlignment = VerticalAlignment.Center
        };
        void Label(Panel p, string text) => p.Children.Add(new TextBlock
        {
            Text = text.ToUpperInvariant(),
            FontSize = 11.5,
            Foreground = Muted,
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(1, 13, 0, 6)
        });
        StackPanel Card(Panel parent, bool tint = false)
        {
            var p = Page();
            parent.Children.Add(new Border
            {
                Background = tint ? Tint : Paper,
                BorderBrush = tint ? Tint : Line,
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(10),
                Padding = new Thickness(14, 10, 14, 11),
                Child = p,
                Margin = new Thickness(0, 0, 0, 8)
            });
            return p;
        }
        Button Btn(string name, Action click, bool primary = false)
        {
            var border = new FrameworkElementFactory(typeof(Border));
            border.SetValue(Border.CornerRadiusProperty, new CornerRadius(6));
            border.SetValue(Border.BackgroundProperty, new TemplateBindingExtension(Control.BackgroundProperty));
            border.SetValue(Border.PaddingProperty, new TemplateBindingExtension(Control.PaddingProperty));
            var presenter = new FrameworkElementFactory(typeof(ContentPresenter));
            presenter.SetValue(FrameworkElement.HorizontalAlignmentProperty, HorizontalAlignment.Center);
            border.AppendChild(presenter);
            var b = new Button
            {
                Content = name,
                Padding = new Thickness(11, 6, 11, 7),
                FontSize = 13,
                FontWeight = FontWeights.SemiBold,
                Foreground = primary ? Brushes.White : Fg,
                Background = primary ? Ink("1265CA") : Ink(dark ? "343B48" : "E9EEF4"),
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(0, 4, 6, 1),
                Cursor = System.Windows.Input.Cursors.Hand,
                Template = new ControlTemplate(typeof(Button)) { VisualTree = border }
            };
            b.MouseEnter += (_, __) => b.Opacity = .76; b.MouseLeave += (_, __) => b.Opacity = 1;
            b.Click += (_, __) => { try { click(); } catch (Exception e) { Error(e); } };
            return b;
        }
        Button AsyncBtn(string name, Func<Task> action, bool primary = false)
        {
            Button b = null;
            b = Btn(name, async () =>
            {
                if (busy) return;
                busy = true; b.IsEnabled = false; var label = b.Content; b.Content = T("Working…", "Bitte warten…");
                try { await action(); }
                catch (Exception e) { Error(e); }
                finally { busy = false; b.IsEnabled = true; b.Content = label; }
            }, primary);
            return b;
        }
        void Error(Exception e) => MessageBox.Show(e.Message, "MCP for Cubase", MessageBoxButton.OK, MessageBoxImage.Warning);
        bool Confirm(string msg) => MessageBox.Show(msg, "MCP for Cubase", MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) == MessageBoxResult.Yes;
        void Pair(Panel p, string name, UIElement right, string detail = null)
        {
            var box = new DockPanel(); DockPanel.SetDock(right, Dock.Right); box.Children.Add(right);
            box.Children.Add(Text(name, 15, true)); p.Children.Add(box);
            if (!string.IsNullOrEmpty(detail)) p.Children.Add(Text(detail, 13, false, Muted));
        }
        // A setup check is explicit: no tray, timer, events or project-history subscription.
        async Task Poll()
        {
            if (polling) return;
            polling = true;
            try {
                running = HostDiscovery.Running();
                try { policy = Policy(); badPolicy = false; } catch { badPolicy = true; }
                paused = policy.Yes("paused") || policy.S("default") == "paused";
                status = !paused && !badPolicy ? await Call("cubase_status", null, 5) : new J();
                if (status.Yes("connected")) running = true;
            } catch { status = new J(); }
            finally { polling = false; if (setupWindow?.IsVisible == true) RefreshSetup(); }
        }
        bool Connected => apps.Values.Contains("connected");
        async Task Scan(string client = null)
        {
            if (scanning) return;
            scanning = true;
            try { apps = await Assistants(client); assistantDiagnostics = apps.Obj("diagnostics"); apps.Remove("diagnostics"); }
            catch (Exception e) { diagnostic = e.Message; apps = new J { { "skills", "error" } }; }
            finally { scanning = false; }
        }
        string State() => status.Yes("restart_required") ? T("Restart Cubase", "Cubase neu starten") : badPolicy ? T("Check permissions", "Rechte prüfen") : paused ? T("Paused", "Pausiert") :
            !running ? T("Cubase is closed", "Cubase ist geschlossen") : !status.Yes("connected") ? T("Waiting for MCP for Cubase", "Warte auf MCP for Cubase") :
            status.Obj("project").S("error") != "" ? T("Cannot read project", "Projekt nicht lesbar") :
            project == "" ? T("Open a project", "Projekt öffnen") : !Connected ? T("Connect an assistant", "Assistent verbinden") : T("Ready", "Bereit");
    }
}
