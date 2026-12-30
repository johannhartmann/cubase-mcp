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
using Microsoft.Win32;
using System.Net.Http;

namespace CubaseCompanion
{
    internal partial class App
    {
        Window setupWindow, settings;
        StackPanel setupBody, content, nav;
        string setupSignature;
        int selected;
        void Setup()
        {
            if (setupWindow != null) { setupWindow.Activate(); return; }
            setupWindow = Shell(T("Set up MCP for Cubase", "MCP for Cubase einrichten"), 506, 604);
            setupBody = Page(22); setupWindow.Content = Scroll(setupBody);
            setupWindow.Closed += (_, __) => { setupWindow = null; setupSignature = null; };
            // Check again on activation and when Cubase starts or quits. The timer only looks at the process, not at the project.
            setupWindow.Activated += (_, __) => _ = Poll();
            bool open = HostDiscovery.Running();
            var watch = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
            watch.Tick += (_, __) => { if (!polling && HostDiscovery.Running() != open) { open = !open; _ = Poll(); } };
            setupWindow.Closed += (_, __) => watch.Stop();
            watch.Start();
            RefreshSetup(); setupWindow.Show(); _ = Reload();
        }
        string EnablePlugin => T("Enable MCP for Cubase in the right zone and check its local port. The listener retries every 10 seconds.", "Aktiviere MCP for Cubase in der rechten Zone und prüfe den lokalen Port. Neuer Versuch alle 10 Sekunden.");
        void RefreshSetup()
        {
            string key = State() + project + Connected + running + AppVersion + scanning;
            if (key == setupSignature) return;
            setupSignature = key; setupBody.Children.Clear();
            setupBody.Children.Add(Text(T("Get started", "Erste Schritte"), 24, true));
            setupBody.Children.Add(Text(T("Five steps to your first session.", "In fünf Schritten zur ersten Session."), 14, false, Muted));
            setupBody.Children.Add(Text(T("Manage permissions in the MCP for Cubase editor inside Cubase.", "Verwalte Berechtigungen im Editor von MCP for Cubase in Cubase."), 13, false, Muted));
            void Step(int n, bool ok, string note, Button b = null, string more = null)
            {
                var pane = Card(setupBody, !ok && b != null);
                var label = (ok ? "✓    " : n + "    ") + note;
                if (!ok && b != null) Pair(pane, label, b);
                else pane.Children.Add(Text(label, 15, true, ok ? Blue : Fg));
                if (!ok && more != null) pane.Children.Add(Text(more, 13, false, Muted));
            }
            Step(1, File.Exists(Bridge), T("Installed", "Installiert"), null, T("Run the Windows installer.", "Starte das Windows-Setup."));
            Step(2, running, T("Cubase is running", "Cubase läuft"), Btn(T("Open Cubase", "Cubase öffnen"), OpenCubase, true));
            Step(3, status.Yes("connected"), T("Project plug-in active", "Projekt-Plug-in aktiv"), AsyncBtn(T("Check", "Prüfen"), async () => { busy = false; await Poll(); }),
                paused ? T("Resume in the MCP for Cubase editor.", "Im Editor von MCP for Cubase fortsetzen.") : EnablePlugin);
            Step(4, project != "", T("Project open", "Projekt geöffnet"), null, T("Open a project in Cubase.", "Öffne ein Projekt in Cubase."));
            Step(5, Connected, T("Assistant connected", "Assistent verbunden"), Btn(T("Assistants", "Assistenten"), () => Settings(0), true));
            setupBody.Children.Add(Btn(T("Done", "Fertig"), () => setupWindow.Close()));
        }
        void OpenCubase()
        {
            string exe = Read(@"runtime\hosts.json").Rows("hosts").OrderByDescending(h => Convert.ToInt32(h.Get("major"))).FirstOrDefault(h => File.Exists(h.S("executable")) && HostDiscovery.IsExecutable(h.S("executable"))).S("executable");
            if (!File.Exists(exe) || !HostDiscovery.IsExecutable(exe))
                throw new IOException(T("Start Cubase from the Start menu.", "Starte Cubase im Startmenü."));
            Process.Start(exe);
        }
        string[] Pages => new[] { T("Assistants", "Assistenten"), T("Updates", "Updates"), T("Troubleshooting", "Fehlerdiagnose") };
        void Settings(int index)
        {
            if (settings == null)
            {
                settings = Shell("MCP for Cubase   ·   " + T("Settings", "Einstellungen"), 732, 574);
                settings.MinWidth = 600;
                settings.Content = SettingsBody();
                settings.Closed += (_, __) => settings = null;
            }
            Open(index); settings.Show();
            if (settings.WindowState == WindowState.Minimized) settings.WindowState = WindowState.Normal;
            settings.Activate();
        }
        void Open(int index)
        {
            Select(index);
            if (index == 0 && settings != null) _ = Reload();
        }
        DockPanel SettingsBody()
        {
            var shell = new DockPanel(); nav = Page(14);
            var navigation = Scroll(nav); navigation.Width = 230;
            DockPanel.SetDock(navigation, Dock.Left); shell.Children.Add(navigation);
            content = Page(18); shell.Children.Add(Scroll(content));
            return shell;
        }
        async Task Reload(string id = null)
        {
            await Scan(id);
            if (setupWindow?.IsVisible == true) RefreshSetup();
            if (settings != null && selected == 0) Select(0);
        }
        void Select(int index)
        {
            selected = index;
            nav.Children.Clear();
            nav.Children.Add(new Image { Source = logo, Width = 48, Height = 48, HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(6, 10, 0, 6) });
            nav.Children.Add(Text("MCP for Cubase", 17, true));
            nav.Children.Add(Text("v" + AppVersion, 12, false, Muted));
            foreach (var i in Enumerable.Range(0, 3))
            {
                var button = Btn(Pages[i], () => Open(i), i == index);
                button.Content = new TextBlock { Text = Pages[i], TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center };
                System.Windows.Automation.AutomationProperties.SetName(button, Pages[i]);
                nav.Children.Add(button);
            }
            content.Children.Clear(); content.Children.Add(Text(Pages[index], 23, true));
            try
            {
                switch (index)
                {
                    case 0: Clients(); break;
                    case 1: Updates(); break;
                    case 2: Diagnose(); break;
                }
            }
            catch (Exception e) { content.Children.Add(Text(e.Message)); }
        }
        void Clients()
        {
            content.Children.Add(Text(T("Restart assistants after connecting. Existing entries are kept.", "Starte die Assistenten nach dem Verbinden neu. Vorhandene Einträge bleiben erhalten."), 13, false, Muted));
            if (apps.Count == 0) content.Children.Add(Text(T("Working…", "Bitte warten…"), 13, false, Muted));
            foreach (var pair in apps)
            {
                var c = Card(content); string s = (string)pair.Value;
                string detail = s == "connected" ? T("Configured", "Eingerichtet") : s == "absent" ? T("Not installed", "Nicht installiert") :
                    s == "unavailable" ? (pair.Key == "gemini" ? T("No local MCP integration", "Keine lokale MCP-Anbindung") : T("Start this app once.", "App einmal starten.")) :
                    s == "error" ? T("Check configuration", "Konfiguration prüfen") : T("Not connected", "Nicht verbunden");
                if (s == "error" && assistantDiagnostics.Obj(pair.Key).S("message").Length > 0)
                    detail += ": " + assistantDiagnostics.Obj(pair.Key).S("operation") + " — " + assistantDiagnostics.Obj(pair.Key).S("message") + " (" + assistantDiagnostics.Obj(pair.Key).S("code") + ")";
                if (s == "available") Pair(c, Friendly(pair.Key), AsyncBtn(T("Connect", "Verbinden"), () => Reload(pair.Key)), detail);
                else Pair(c, Friendly(pair.Key), Text(detail, 13, false, s == "connected" ? Blue : Muted));
            }
            var row = Row(); content.Children.Add(row);
            row.Children.Add(AsyncBtn(T("Connect all", "Alle verbinden"), () => Reload("all"), true));
            row.Children.Add(AsyncBtn(T("Refresh", "Aktualisieren"), () => Reload()));
            content.Children.Add(Text(T("Connect all also installs the Cubase skills for compatible clients.", "„Alle verbinden“ installiert auch die Cubase-Skills für kompatible Clients."), 13, false, Muted));
        }
        void Updates()
        {
            var c = Card(content);
            c.Children.Add(Text("MCP for Cubase " + AppVersion, 18, true));
            c.Children.Add(Text(T("Close Cubase and the companion before installing an update.", "Beende Cubase und die Companion-App vor dem Update."), 13, false, Muted));
            var output = Text("");
            c.Children.Add(AsyncBtn(T("Check for updates", "Nach Updates suchen"), async () =>
            {
                output.Text = T("Checking for updates…", "Suche nach Updates…");
                try
                {
                    using (var http = new HttpClient { Timeout = TimeSpan.FromSeconds(20) })
                    {
                        http.DefaultRequestHeaders.UserAgent.ParseAdd("CubaseMCP/" + AppVersion);
                        http.DefaultRequestHeaders.Accept.ParseAdd("application/vnd.github+json");
                        var j = Parse(await http.GetStringAsync("https://api.github.com/repos/johannhartmann/cubase-mcp/releases/latest"));
                        if (string.IsNullOrWhiteSpace(j.S("tag_name"))) throw new InvalidDataException(T("No release information received.", "Keine Versionsinformationen erhalten."));
                        output.Text = T("Latest release  ", "Neueste Version  ") + j.S("tag_name") + "\n\n" + j.S("body");
                    }
                }
                catch (TaskCanceledException)
                {
                    output.Text = T("The update check timed out. Try again or open the releases page.", "Zeitüberschreitung bei der Update-Suche. Versuche es erneut oder öffne die Veröffentlichungen.");
                }
                catch (Exception e)
                {
                    output.Text = T("Could not check for updates: ", "Update-Suche fehlgeschlagen: ") + e.GetBaseException().Message;
                }
            }, true));
            c.Children.Add(Btn(T("View releases", "Veröffentlichungen öffnen"), () => Process.Start("https://github.com/johannhartmann/cubase-mcp/releases")));
            c.Children.Add(output);
        }
        async Task<string> Probe()
        {
            var tools = await Rpc("tools/list", new { });
            var s = await Call("cubase_status");
            var input = Encode(new { jsonrpc = "2.0", id = 1, method = "tools/call", @params = new { name = "cubase_status", arguments = new { } } });
            var output = await Core.Run(Bridge, "", input);
            var other = Parse(output).Obj("result").Obj("structuredContent");
            if (!other.Yes("connected") || other.Obj("project").S("id") != s.Obj("project").S("id") || tools.Rows("tools").Length == 0)
                throw new IOException(T("Bridge and plug-in do not agree.", "Bridge und Plug-in melden unterschiedliche Projekte."));
            return "HTTP + stdio ✓   ·   " + tools.Rows("tools").Length + " Tools\nCubase " + s.Obj("cubase").S("version") + "   ·   MCP " + s.S("version") + "\n" + s.Obj("project").S("name");
        }
        void Diagnose()
        {
            var box = Card(content);
            box.Children.Add(Text("MCP for Cubase " + AppVersion + "\n" + Endpoint + "\n" + Bridge, 13));
            var result = Text(diagnostic, 13, false, Muted);
            box.Children.Add(AsyncBtn(T("Check connection", "Verbindung prüfen"), async () =>
            {
                diagnostic = result.Text = "";
                try { diagnostic = await Probe(); }
                catch (Exception e) when (e is HttpRequestException || e is OperationCanceledException)
                {
                    diagnostic = HostDiscovery.Running() ? EnablePlugin : T("Cubase is closed", "Cubase ist geschlossen");
                }
                catch (Exception e) { diagnostic = e.Message; }
                result.Text = diagnostic;
            }, true));
            box.Children.Add(result);
            box.Children.Add(Btn(T("Copy diagnosis", "Diagnose kopieren"), () => Clipboard.SetText("Companion " + AppVersion + "\n" + diagnostic)));
            box.Children.Add(Btn(T("Copy MCP configuration", "MCP-Konfiguration kopieren"), () => Clipboard.SetText(Encode(new { mcpServers = Read(@"runtime\hosts.json").Obj("mcpServers") }))));
            box.Children.Add(Btn(T("Show setup", "Einrichtung anzeigen"), Setup));
            var name = Text("", 13, false, Muted);
            box.Children.Add(AsyncBtn(T("Check display name", "Anzeigenamen prüfen"), async () => { name.Text = ""; name.Text = await RepairName(); }));
            box.Children.Add(name);
        }
        // Cubase keeps the plug-in name from the first activation in its preferences.
        static async Task<string> RepairName()
        {
            var names = await Task.Run(() => DisplayName.Update(Environment.GetEnvironmentVariable("APPDATA"), HostDiscovery.Running));
            if (names.Errors.Count > 0) return T("Could not check the display name. Check access to Cubase preferences and the installer log.",
                "Anzeigename konnte nicht geprüft werden. Prüfe die Zugriffsrechte auf die Cubase-Einstellungen und das Installationsprotokoll.");
            if (names.CubaseOpen) return T("Still seeing the old plug-in name? Quit Cubase, then retry here.",
                "Wird noch der alte Plug-in-Name angezeigt? Beende Cubase und prüfe hier den Anzeigenamen erneut.");
            return names.Backups.Count > 0 ? T("Display name updated. A backup was saved.", "Anzeigename aktualisiert. Eine Sicherung wurde angelegt.") :
                T("No old display name found.", "Kein alter Anzeigename gefunden.");
        }
    }
}
