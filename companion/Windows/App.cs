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

[assembly: System.Reflection.AssemblyTitle("Cubase MCP")]
[assembly: System.Reflection.AssemblyProduct("Cubase MCP")]
[assembly: System.Reflection.AssemblyDescription("Cubase MCP companion for Windows")]

namespace CubaseCompanion
{
    internal partial class App : Application
    {
        static readonly string Instance = @"Local\CubaseMCPCompanion-" + System.Security.Principal.WindowsIdentity.GetCurrent().User;
        Forms.NotifyIcon tray;
        Window main;
        StackPanel body;
        bool pinned;
        bool polling, scanning, expanded, busy, paused, badPolicy, dark, running;
        J status = new J(), apps = new J(), assistantDiagnostics = new J(), policy = new J();
        J[] changes = Array.Empty<J>(), auditions = Array.Empty<J>();
        string project => status.Obj("project").S("id");
        string title => status.Obj("project").S("name");
        string lastView = "", diagnostic = "";
        DateTime scanned = DateTime.MinValue;
        readonly HashSet<string> dismissed = new HashSet<string>();
        static readonly System.Drawing.Icon icon = System.Drawing.Icon.ExtractAssociatedIcon(typeof(App).Assembly.Location);
        static readonly ImageSource logo = Imaging.CreateBitmapSourceFromHIcon(icon.Handle, Int32Rect.Empty, BitmapSizeOptions.FromEmptyOptions());

        internal static int SettingsPage(string[] args)
        {
            int flag = Array.IndexOf(args, "--settings");
            if (flag < 0) return -1;
            if (flag + 1 >= args.Length) return -2;
            return args[flag + 1] == "assistants" ? 0 : args[flag + 1] == "troubleshooting" ? 4 : -2;
        }

        [STAThread]
        public static int Main(string[] args)
        {
            var app = new App { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            if (args.Length == 2 && (args[0] == "--test" || args[0] == "--live-check" || args[0] == "--audio-check")) return app.Check(args[0], args[1]);
            int page = SettingsPage(args);
            if (page == -2) return 2;
            // Destination events also work when the companion is already running.
            using (var assistants = new EventWaitHandle(false, EventResetMode.AutoReset, Instance + "-assistants"))
            using (var troubleshooting = new EventWaitHandle(false, EventResetMode.AutoReset, Instance + "-troubleshooting"))
            using (var signal = new EventWaitHandle(false, EventResetMode.AutoReset, Instance, out bool created))
            {
                if (!created) { (page == 0 ? assistants : page == 4 ? troubleshooting : signal).Set(); return 0; }
                var watcher = ThreadPool.RegisterWaitForSingleObject(signal, (_, __) => app.Dispatcher.BeginInvoke(new Action(app.ShowMenu)), null, -1, false);
                var settingsWatcher = ThreadPool.RegisterWaitForSingleObject(assistants, (_, __) => app.Dispatcher.BeginInvoke(new Action(() => app.Settings(0))), null, -1, false);
                var helpWatcher = ThreadPool.RegisterWaitForSingleObject(troubleshooting, (_, __) => app.Dispatcher.BeginInvoke(new Action(() => app.Settings(4))), null, -1, false);
                app.pinned = args.Contains("--pin");
                Forms.WindowsFormsSynchronizationContext.AutoInstall = false;
                app.Startup += (_, __) => { app.Start(); if (page >= 0) app.Settings(page); };
                app.Run();
                watcher.Unregister(null); settingsWatcher.Unregister(null); helpWatcher.Unregister(null);
                app.tray.Dispose();
            }
            return 0;
        }
        void Start()
        {
            dark = (int?)Registry.GetValue(@"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize", "AppsUseLightTheme", 1) == 0;
            tray = new Forms.NotifyIcon { Icon = icon, Text = "Cubase MCP", Visible = true };
            tray.MouseClick += (_, e) => ShowMenu();
            main = Shell("Cubase MCP", 418, 646);
            // Expose an open popup to the task switcher and assistive tools.
            // Hide() removes its button when the user returns to Cubase.
            main.ShowInTaskbar = true;
            main.Topmost = true;
            main.ResizeMode = ResizeMode.NoResize;
            main.WindowStyle = WindowStyle.None;
            main.Deactivated += (_, __) => { if (!busy && !menuOpen && !pinned) main.Hide(); };
            main.Closing += (_, e) => { if (!quitting) { e.Cancel = true; main.Hide(); } };
            var panel = new DockPanel();
            var head = Row();
            head.Margin = new Thickness(19, 15, 12, 8);
            head.Children.Add(new Image { Source = logo, Width = 32, Height = 32, Margin = new Thickness(0, 0, 9, 0) });
            head.Children.Add(Text("Cubase MCP", 17, true));
            var dots = Btn("•••", More);
            AutomationProperties.SetName(dots, T("More options", "Weitere Optionen"));
            var top = new DockPanel();
            dots.Margin = new Thickness(0, 14, 16, 6);
            DockPanel.SetDock(dots, Dock.Right); top.Children.Add(dots);
            Button pin = null;
            string PinText() => pinned ? T("Unpin", "Ablösen") : T("Pin", "Anheften");
            pin = Btn(PinText(), () => { pinned = !pinned; pin.Content = PinText(); });
            pin.Margin = new Thickness(0, 14, 6, 6);
            DockPanel.SetDock(pin, Dock.Right); top.Children.Add(pin); top.Children.Add(head);
            DockPanel.SetDock(top, Dock.Top); panel.Children.Add(top);
            var bottom = new DockPanel { Margin = new Thickness(18, 8, 14, 14) };
            var quit = Btn(T("Quit", "Beenden"), () => { quitting = true; Shutdown(); });
            DockPanel.SetDock(quit, Dock.Right); bottom.Children.Add(quit);
            var options = Btn("⚙   " + T("Settings", "Einstellungen"), () => Settings(0));
            DockPanel.SetDock(options, Dock.Left); bottom.Children.Add(options);
            DockPanel.SetDock(bottom, Dock.Bottom); panel.Children.Add(bottom);
            body = Page();
            body.Margin = new Thickness(18, 3, 18, 0);
            panel.Children.Add(Scroll(body));
            main.Content = new Border { BorderBrush = Line, BorderThickness = new Thickness(1), Child = panel };
            main.PreviewKeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Escape) main.Hide(); };
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
            timer.Tick += async (_, __) => await Poll();
            timer.Start(); ShowMenu();
        }
        bool quitting, menuOpen;
        void ShowMenu()
        {
            var pos = Forms.Cursor.Position;
            var bounds = Forms.Screen.FromPoint(pos).WorkingArea;
            var scale = VisualTreeHelper.GetDpi(main);
            main.WindowStartupLocation = WindowStartupLocation.Manual;
            main.Height = Math.Min(646, bounds.Height / scale.DpiScaleY - 12);
            main.Left = (bounds.Right - 10) / scale.DpiScaleX - main.Width;
            main.Top = (bounds.Bottom - 10) / scale.DpiScaleY - main.Height;
            Render(); main.Show(); main.Activate();
            Dispatcher.BeginInvoke(new Action(async () => await Poll()));
        }

        // UI primitives shared by the popup and the settings / player windows.
        static Brush Ink(string hex) => (Brush)new BrushConverter().ConvertFromString("#" + hex);
        Brush Bg => Ink(dark ? "16191F" : "F5F7FA");
        Brush Paper => Ink(dark ? "21252D" : "FFFFFF");
        Brush Line => Ink(dark ? "353B48" : "DFE5ED");
        Brush Fg => Ink(dark ? "F2F5FB" : "192535");
        Brush Muted => Ink(dark ? "B5BFCE" : "526478");
        Brush Blue => Ink(dark ? "88BCFF" : "125EC0");
        Brush Tint => Ink(dark ? "192F4A" : "E6F0FF");
        Window Shell(string name, double w = 600, double h = 590) => new Window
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
        static ScrollViewer Scroll(UIElement p) => new ScrollViewer { Content = p, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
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
                finally { busy = false; b.IsEnabled = true; b.Content = label; await Poll(); }
            }, primary);
            return b;
        }
        void Error(Exception e) => MessageBox.Show(e.Message, "Cubase MCP", MessageBoxButton.OK, MessageBoxImage.Warning);
        bool Confirm(string msg) => MessageBox.Show(msg, "Cubase MCP", MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) == MessageBoxResult.Yes;
        void Pair(Panel p, string name, UIElement right, string detail = null)
        {
            var box = new DockPanel(); DockPanel.SetDock(right, Dock.Right); box.Children.Add(right);
            box.Children.Add(Text(name, 15, true)); p.Children.Add(box);
            if (!string.IsNullOrEmpty(detail)) p.Children.Add(Text(detail, 13, false, Muted));
        }
        void More()
        {
            var menu = new ContextMenu { Placement = PlacementMode.MousePoint };
            void Add(string name, Action a) { var item = new MenuItem { Header = name }; item.Click += (_, __) => a(); menu.Items.Add(item); }
            Add(T("Show setup", "Einrichtung anzeigen"), Setup);
            Add(T("Check connection", "Verbindung prüfen"), () => Settings(4));
            menuOpen = true;
            menu.Closed += (_, __) => { menuOpen = false; if (!main.IsActive && !pinned) main.Hide(); };
            menu.IsOpen = true;
        }
        string cursor = "", eventProject = "";
        readonly HashSet<string> edited = new HashSet<string>();
        async Task Edits()
        {
            if (eventProject != project) { edited.Clear(); cursor = ""; eventProject = project; }
            if (project == "") return;
            var args = new J { { "types", new[] { "project.edited", "mixer.changed" } }, { "limit", 200 } };
            if (cursor != "") args["cursor"] = cursor;
            var page = await Call("get_events", args);
            cursor = page.S("cursor");
            foreach (var e in page.Rows("events"))
                if (e.S("by") == "user" && e.Obj("project").S("id", project) == project)
                    foreach (var id in e.Arr("may_conflict_with").OfType<string>()) edited.Add(id);
            edited.RemoveWhere(k => !changes.Any(c => c.S("change_set") == k));
        }
        async Task Poll()
        {
            if (polling || busy) return;
            polling = true;
            try
            {
                running = HostDiscovery.Running();
                try { policy = Policy(); badPolicy = false; } catch { badPolicy = true; }
                paused = policy.Yes("paused") || policy.S("default") == "paused";
                try { auditions = Auditions(); } catch { auditions = Array.Empty<J>(); }
                if ((DateTime.Now - scanned).TotalSeconds > 120) _ = Scan();
                status = !paused && !badPolicy ? await Call("cubase_status", null, 5) : new J();
                if (status.Yes("connected")) running = true;
                changes = project.Length > 0 ? (await Call("list_changes", new { limit = 100 })).Rows("change_sets")
                    .Where(c => c.S("project") == project && !c.S("client").ToLowerInvariant().StartsWith(Client)).ToArray() : Array.Empty<J>();
                try { await Edits(); } catch (Exception e) { diagnostic = e.Message; }
            }
            catch (Exception e) { status = new J(); changes = Array.Empty<J>(); diagnostic = e.Message; }
            finally
            {
                polling = false;
                if (!busy) Render();
                tray.Text = "Cubase MCP · " + State();
                if (setupWindow?.IsVisible == true) RefreshSetup();
                if (!checkedFirstRun && !scanning && !busy)
                {
                    checkedFirstRun = true;
                    if (!File.Exists(Path.Combine(Home, "companion-ready")) && (project == "" || !Connected)) Setup();
                    else MarkReady();
                }
                MarkReady();
            }
        }
        bool checkedFirstRun;
        void MarkReady()
        {
            if (project != "" && Connected && !File.Exists(Path.Combine(Home, "companion-ready")))
                try { Save("companion-ready", true); } catch (IOException) { }
        }
        bool Connected => apps.Values.Contains("connected");
        async Task Scan(string client = null)
        {
            if (scanning) return;
            scanning = true;
            try { apps = await Assistants(client); assistantDiagnostics = apps.Obj("diagnostics"); apps.Remove("diagnostics"); scanned = DateTime.Now; }
            catch (Exception e) { diagnostic = e.Message; apps = new J { { "skills", "error" } }; }
            finally { scanning = false; if (main != null) Render(); }
        }
        string State() => status.Yes("restart_required") ? T("Restart Cubase", "Cubase neu starten") : badPolicy ? T("Check permissions", "Rechte prüfen") : paused ? T("Paused", "Pausiert") :
            !running ? T("Cubase is closed", "Cubase ist geschlossen") : !status.Yes("connected") ? T("Waiting for Cubase MCP", "Warte auf Cubase MCP") :
            status.Obj("project").S("error") != "" ? T("Cannot read project", "Projekt nicht lesbar") :
            project == "" ? T("Open a project", "Projekt öffnen") : !Connected ? T("Connect an assistant", "Assistent verbinden") : T("Ready", "Bereit");
        string Mode(string key) => key == "full" ? T("Full control", "Alles erlauben") : key == "assist" ? T("Changes with a way back", "Ändern mit Rückweg") :
            key == "paused" ? T("Paused", "Pausiert") : T("Only listen", "Nur zuhören");
        void Pause()
        {
            try {
                EditPolicy(p => {
                    if (p.S("default") == "paused") p["default"] = "observe";
                    p["paused"] = !paused;
                });
                _ = Poll();
            } catch (Exception e) { Error(e); }
        }
        void Render()
        {
            var pending = auditions.FirstOrDefault(Waiting);
            string view = Encode(new { state = State(), title, project, mode = policy.S("default"), apps, changes, expanded, edited, waiting = pending.S("id"), dismissed, version = status.S("version") });
            if (view == lastView) return;
            lastView = view; body.Children.Clear();
            var card = Card(body, true);
            var button = badPolicy ? Btn(T("Details", "Details"), () => Settings(4)) : Btn(paused ? T("Resume", "Fortsetzen") : T("Pause", "Pause"), Pause);
            Pair(card, (paused ? "Ⅱ   " : project != "" ? "✓   " : "○   ") + State(), button,
                badPolicy ? T("The access file is unreadable.", "Die Zugriffsdatei ist nicht lesbar.") :
                paused ? T("All assistants are paused.", "Alle Assistenten pausieren.") :
                status.Obj("project").S("error") != "" ? status.Obj("project").S("error") :
                project != "" ? title + "  ·  " + Mode(policy.S("default", "full")) : T("Follow the setup steps.", "Folge den Schritten zur Einrichtung."));
            if (!paused && !badPolicy && (project == "" || !Connected)) card.Children.Add(Btn(T("Show setup", "Einrichtung anzeigen"), Setup, true));
            if (project != "" && AppVersion != status.S("version")) card.Children.Add(Text(T("Different plug-in version. Check for updates.", "Abweichende Plug-in-Version. Updates prüfen."), 12, false, Muted));
            if (pending != null) Pair(Card(body), T("Blind comparison", "Blindvergleich") + "  ·  " + pending.Arr("order").Length + " Takes", AsyncBtn(T("Open", "Öffnen"), () => Audition(pending), true));
            var found = apps.FirstOrDefault(a => (string)a.Value == "available" && !dismissed.Contains(a.Key)).Key;
            if (found != null)
            {
                var row = Row(); row.Children.Add(AsyncBtn(T("Connect", "Verbinden"), () => Scan(found), true));
                row.Children.Add(Btn("×", () => { dismissed.Add(found); Render(); })); Pair(Card(body), Friendly(found), row);
            }
            if (project != "" && !paused)
            {
                Label(body, T("Latest changes", "Letzte Änderungen"));
                if (changes.Length == 0)
                {
                    var empty = Card(body);
                    empty.Children.Add(Text(T("No changes yet", "Noch keine Änderungen"), 15, true));
                    empty.Children.Add(Text(T("Changes made by assistants appear here. You can review them and take them back.", "Hier erscheinen Änderungen deiner Assistenten. Du kannst sie prüfen und zurücknehmen."), 13, false, Muted));
                }
                foreach (var c in changes.Take(expanded ? 100 : 3)) ChangeCard(c);
                if (changes.Length > 3) body.Children.Add(Btn(expanded ? T("Show fewer", "Weniger anzeigen") : T("All changes", "Alle Änderungen"), () => { expanded = !expanded; Render(); }));
            }
        }
    }
}
