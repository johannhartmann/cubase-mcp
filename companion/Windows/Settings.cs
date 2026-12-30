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
            setupWindow = Shell(T("Set up Cubase MCP", "Cubase MCP einrichten"), 506, 604);
            setupBody = Page(22); setupWindow.Content = Scroll(setupBody);
            setupWindow.Closed += (_, __) => { setupWindow = null; setupSignature = null; };
            RefreshSetup(); setupWindow.Show();
        }
        void RefreshSetup()
        {
            string key = State() + project + Connected + running + AppVersion + scanning;
            if (key == setupSignature) return;
            setupSignature = key; setupBody.Children.Clear();
            setupBody.Children.Add(Text(T("Get started", "Erste Schritte"), 24, true));
            setupBody.Children.Add(Text(T("Five steps to your first session.", "In fünf Schritten zur ersten Session."), 14, false, Muted));
            setupBody.Children.Add(Text(T("New installs let assistants change your project with a way back. Review access in Settings > Permissions.", "Bei Neuinstallationen dürfen Assistenten Änderungen mit Rückweg vornehmen. Prüfe den Zugriff unter Einstellungen > Berechtigungen."), 13, false, Muted));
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
                paused ? T("Resume in the tray menu.", "Im Menü fortsetzen.") : T("Enable Cubase MCP in the right zone and check its local port. The listener retries every 10 seconds.", "Aktiviere Cubase MCP in der rechten Zone und prüfe den lokalen Port. Neuer Versuch alle 10 Sekunden."));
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
        string[] Pages => new[] { T("Assistants", "Assistenten"), T("Permissions", "Berechtigungen"), T("References", "Referenzen"), T("Updates", "Updates"), T("Troubleshooting", "Fehlerdiagnose") };
        void Settings(int index)
        {
            if (settings == null)
            {
                settings = Shell("Cubase MCP   ·   " + T("Settings", "Einstellungen"), 732, 574);
                settings.MinWidth = 600;
                settings.Content = SettingsBody();
                settings.Closed += (_, __) => settings = null;
            }
            Select(index); settings.Show(); settings.Activate();
            if (index == 0) _ = Reload();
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
            if (settings != null && selected == 0) Select(0);
        }
        void Select(int index)
        {
            selected = index;
            nav.Children.Clear();
            nav.Children.Add(new Image { Source = logo, Width = 48, Height = 48, HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(6, 10, 0, 6) });
            nav.Children.Add(Text("Cubase MCP", 17, true));
            nav.Children.Add(Text("v" + AppVersion, 12, false, Muted));
            foreach (var i in Enumerable.Range(0, 5))
            {
                var button = Btn(Pages[i], () => Select(i), i == index);
                button.Content = new TextBlock { Text = Pages[i], TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center };
                System.Windows.Automation.AutomationProperties.SetName(button, Pages[i]);
                nav.Children.Add(button);
            }
            nav.Children.Add(Text(T("Language", "Sprache"), 13, true));
            var languages = new ComboBox { ItemsSource = new[] { T("System language", "Systemsprache") }.Concat(NativeNames),
                SelectedIndex = Array.IndexOf(Languages, Preference()) + 1 };
            System.Windows.Automation.AutomationProperties.SetName(languages, T("Language", "Sprache"));
            languages.SelectionChanged += (_, __) => {
                if (languages.SelectedIndex < 0) return;
                try { SaveLanguage(languages.SelectedIndex == 0 ? "" : Languages[languages.SelectedIndex - 1]); }
                catch (Exception e) { MessageBox.Show(e.Message); }
            };
            nav.Children.Add(languages);
            nav.Children.Add(Text(T("Restart the app to change language.", "Zum Wechseln die App neu starten."), 12, false, Muted));
            content.Children.Clear(); content.Children.Add(Text(Pages[index], 23, true));
            try
            {
                switch (index)
                {
                    case 0: Clients(); break;
                    case 1: Permissions(); break;
                    case 2: References(); break;
                    case 3: Updates(); break;
                    case 4: Diagnose(); break;
                }
            }
            catch (Exception e) { content.Children.Add(Text(e.Message)); }
        }
        void Clients()
        {
            content.Children.Add(Text(T("Restart assistants after connecting. Existing entries are kept.", "Starte die Assistenten nach dem Verbinden neu. Vorhandene Einträge bleiben erhalten."), 13, false, Muted));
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
        void Permissions()
        {
            var p = Policy();
            bool stopped = p.Yes("paused") || p.S("default") == "paused";
            var group = Card(content, true);
            Pair(group, T("All assistants", "Alle Assistenten"), Btn(stopped ? T("Resume", "Fortsetzen") : T("Pause", "Pause"), () =>
            {
                paused = stopped; Pause(); Select(1);
            }));
            string[] modes = { "observe", "assist", "full", "paused" };
            var options = new[]{T("Read, analyze and render only","Nur lesen, analysieren und rendern"),
                T("Recommended for editing","Für die Bearbeitung empfohlen"),T("Includes recording and overwriting files","Auch Aufnahmen und Dateien überschreiben")};
            foreach (int i in Enumerable.Range(0, 3))
            {
                var choice = new RadioButton { Content = Text(Mode(modes[i]) + "  ·  " + options[i], 13), IsChecked = p.S("default", "full") == modes[i], Foreground = Fg, Margin = new Thickness(0, 6, 0, 5) };
                choice.Click += (_, __) => ApplyPolicy(j => j["default"] = modes[i]);
                group.Children.Add(choice);
            }
            Label(content, T("Also allow in assist mode", "Mit Rückweg zusätzlich erlauben"));
            var extras = Card(content);
            foreach (string k in new[] { "run_command", "record", "discard", "save" })
            {
                string name = k == "run_command" ? T("Run commands (save, record and discard separately)", "Befehle ausführen (Speichern, Aufnehmen und Verwerfen separat)") : k == "record" ? T("Start recording", "Aufnahme starten") :
                    k == "save" ? T("Overwrite the project", "Projekt überschreiben") : T("Discard plug-in settings", "Plug-in-Einstellungen verwerfen");
                var check = new CheckBox { Content = Text(name, 13), Foreground = Fg, IsChecked = p.Arr("allow").Contains(k), Margin = new Thickness(0, 5, 0, 5) };
                check.Click += (_, __) => ApplyPolicy(j => { var allow = j.Arr("allow").ToList(); allow.Remove(k); if (check.IsChecked == true) allow.Add(k); j["allow"] = allow; });
                extras.Children.Add(check);
            }
            Label(content, T("Individual assistants", "Einzelne Assistenten"));
            var local = Card(content);
            foreach (var k in p.Obj("clients").Keys)
            {
                var buttons = Row();
                buttons.Children.Add(Btn(T("Copy key", "Schlüssel kopieren"), () => { string key = ""; ApplyPolicy(j => key = EnsureKey(j, k)); if (key != "") Clipboard.SetText(key); }));
                buttons.Children.Add(Btn(T("Remove", "Entfernen"), () => ApplyPolicy(j => { j.Obj("clients").Remove(k); j.Obj("keys").Remove(k); })));
                Pair(local, k + " · " + Mode(p.Obj("clients").S(k)), buttons);
            }
            var client = new TextBox { Margin = new Thickness(0, 6, 0, 6), Padding = new Thickness(4) };
            local.Children.Add(Text(T("Client name (for example claude-code)", "Clientname (z. B. claude-code)"), 13));
            local.Children.Add(client);
            var row = Row(); var mode = new ComboBox { ItemsSource = modes.Select(Mode), SelectedIndex = 0, MinWidth = 160, Margin = new Thickness(0, 4, 10, 0) };
            row.Children.Add(mode); row.Children.Add(Btn(T("Set mode", "Modus setzen"), () =>
            {
                string k = client.Text.Trim().ToLowerInvariant(); if (k == "") return;
                ApplyPolicy(j => { var clients = j.Obj("clients"); clients[k] = modes[mode.SelectedIndex]; j["clients"] = clients; EnsureKey(j, k); });
            })); local.Children.Add(row);
            local.Children.Add(Text(T("A higher mode requires a client key in CUBASE_MCP_KEY.", "Für zusätzliche Rechte braucht der Client seinen Schlüssel in CUBASE_MCP_KEY."), 12, false, Muted));
        }
        void ApplyPolicy(Action<J> edit)
        {
            try { var p = Policy(); edit(p); Save("access.json", p); _ = Poll(); }
            catch (Exception e) { Error(e); }
            Select(1);
        }
        void References()
        {
            var data = Read("references.json");
            if (data.ContainsKey("references") && !(data["references"] is object[])) throw new InvalidDataException();
            content.Children.Add(Text(T("Approve excerpts of a WAV or AIFF for this project only. Share the reference code with your assistant.", "Erlaube Ausschnitte einer WAV- oder AIFF-Datei nur für dieses Projekt. Teile den Referenzcode mit deinem Assistenten."), 14, false, Muted));
            foreach (var r in data.Rows("references"))
            {
                var box = Card(content); box.Children.Add(Text(r.S("label"), 15, true)); box.Children.Add(Text(r.Obj("project").S("name"), 13, false, Muted));
                var row = Row(); box.Children.Add(row);
                row.Children.Add(Btn(T("Copy code", "Code kopieren"), () => Clipboard.SetText(r.S("id"))));
                row.Children.Add(Btn(T("Revoke", "Widerrufen"), () =>
                {
                    var j = Read("references.json"); j["references"] = j.Rows("references").Where(x => x.S("id") != r.S("id")).ToArray(); Save("references.json", j); Select(2);
                }));
            }
            string id = project;
            if (id == "") { content.Children.Add(Text(T("Open a project first.", "Öffne zuerst ein Projekt."))); return; }
            content.Children.Add(AsyncBtn(T("Add a reference…", "Referenz hinzufügen…"), async () =>
            {
                var d = new OpenFileDialog { Filter = "Audio|*.wav;*.wave;*.aif;*.aiff" };
                if (d.ShowDialog() != true) return;
                string label = Path.GetFileName(d.FileName);
                if (!Confirm(T("Allow excerpts for ", "Ausschnitte erlauben für ") + title + "?\n" + label)) return;
                var rev = await Task.Run(() => Revision(d.FileName)); await Guard(id);
                var j = Read("references.json"); var items = j.Rows("references").Cast<object>().ToList();
                items.Add(new { id = "ref_" + Guid.NewGuid().ToString("N").Substring(0, 16), path = d.FileName, revision = rev, label, project = new { id, name = title }, created = DateTime.Now.ToString("s") });
                j["references"] = items; j["version"] = 1; Save("references.json", j); Select(2);
            }, true));
        }
        void Updates()
        {
            var c = Card(content);
            c.Children.Add(Text("Cubase MCP " + AppVersion, 18, true));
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
            box.Children.Add(Text("Cubase MCP " + AppVersion + "\n" + Endpoint + "\n" + Bridge, 13));
            var result = Text(diagnostic, 13, false, Muted);
            box.Children.Add(AsyncBtn(T("Check connection", "Verbindung prüfen"), async () => { diagnostic = result.Text = await Probe(); }, true));
            box.Children.Add(result);
            box.Children.Add(Btn(T("Copy diagnosis", "Diagnose kopieren"), () => Clipboard.SetText("Companion " + AppVersion + "\n" + diagnostic)));
            box.Children.Add(Btn(T("Copy MCP configuration", "MCP-Konfiguration kopieren"), () => Clipboard.SetText(Encode(new { mcpServers = Read(@"runtime\hosts.json").Obj("mcpServers") }))));
            box.Children.Add(Btn(T("Show setup", "Einrichtung anzeigen"), Setup));
        }
    }
}
