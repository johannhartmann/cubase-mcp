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
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace CubaseCompanion
{
    internal partial class App
    {
        async Task Guard(string id)
        {
            var current = await Call("cubase_status");
            if (id == "" || !current.Obj("project").Yes("open") || current.Obj("project").S("id") != id)
                throw new IOException(T("The project changed. Check the open project.", "Projekt gewechselt. Prüfe das offene Projekt."));
        }
        void ChangeCard(J set)
        {
            var p = Card(body);
            string time = DateTime.TryParse(set.S("started"), out var when) ? when.ToString("HH:mm") : "";
            Pair(p, set.S("name", T("Change", "Änderung")), Text(time, 12, false, Muted), Scope(set));
            if (set.S("status") == "reverted") { p.Children.Add(Text(T("Taken back", "Zurückgenommen"), 12, false, Muted)); return; }
            if (set.S("status") == "open") { p.Children.Add(Text(T("Still editing", "Noch in Bearbeitung"), 12, false, Muted)); return; }
            if (edited.Contains(set.S("change_set"))) p.Children.Add(Text(T("You edited this again. Review what will be kept.", "Du hast hier weitergearbeitet. Prüfe, was erhalten bleibt."), 13, false, Blue));
            var row = Row(); p.Children.Add(row);
            var cmp = ForChange(Records(), set);
            if (cmp != null)
            {
                string label = "▶   " + T("Before / after", "Vorher / Nachher");
                if (cmp.ContainsKey("B") && File.Exists(PathFor(cmp, "B.wav"))) row.Children.Add(Btn(label, () => Compare(cmp), true));
                else row.Children.Add(AsyncBtn(label, () => After(cmp), true));
            }
            row.Children.Add(AsyncBtn(T("Take back…", "Zurücknehmen…"), () => Revert(new[] { set })));
        }
        async Task Revert(J[] targets)
        {
            if (targets.Length == 0) return;
            string id = targets[0].S("project");
            await Guard(id);
            var lines = new List<string>(); bool possible = false;
            foreach (var set in targets)
            {
                if (set.S("project") != id) throw new InvalidDataException();
                string cs = set.S("change_set");
                await CheckEdit(set);
                var result = await Call("revert_changes", new { change_set = cs });
                lines.Add(set.S("name"));
                foreach (var item in result.Rows("plan"))
                {
                    var action = item.S("action"); var state = item.S("status");
                    string how = state == "conflict" ? T("Changed again, will be kept", "Erneut geändert, bleibt erhalten") :
                        state == "unsupported" ? T("Cannot be restored", "Nicht wiederherstellbar") :
                        action.Contains("restore") ? T("Restore previous values", "Alte Werte wiederherstellen") :
                        action.Contains("delete the notes") ? T("Remove written notes", "Geschriebene Noten entfernen") :
                        action.Contains("delete the part") ? T("Remove created part", "Erstellten Part entfernen") :
                        action.Contains("delete the track") ? T("Remove added track", "Hinzugefügte Spur entfernen") : action;
                    lines.Add("• " + item.S("change") + " — " + how);
                    possible |= state == "will do";
                }
            }
            var w = Shell(T("Take back changes", "Änderungen zurücknehmen"), 565, 510);
            var p = Page(20); w.Content = Scroll(p);
            p.Children.Add(Text(T("What will change", "Was sich ändern wird"), 21, true));
            foreach (string l in lines) p.Children.Add(Text(l, 14, !l.StartsWith("•")));
            if (possible) p.Children.Add(AsyncBtn(T("Take back now", "Jetzt zurücknehmen"), async () =>
            {
                foreach (var set in targets)
                {
                    await Guard(id);
                    await CheckEdit(set);
                    var r = await Call("revert_changes", new { change_set = set.S("change_set"), confirm = true }, 120);
                    if (r.Yes("plan_changed")) { MessageBox.Show(T("The plan changed. Check it again before taking anything back.", "Der Plan hat sich geändert. Prüfe ihn vor dem Zurücknehmen erneut.")); break; }
                    if (!r.Yes("complete")) { MessageBox.Show(T("Some edits were kept.", "Einige Änderungen blieben erhalten.") + "\n" + string.Join("\n", r.Rows("plan").Where(i => i.S("status") != "done").Select(i => i.S("change") + " · " + i.S("status")))); break; }
                }
                w.Close();
            }, true));
            p.Children.Add(Btn(T("Cancel", "Abbrechen"), w.Close));
            w.Show();
        }
        string ComparisonDir => Path.Combine(Home, "comparisons");
        IEnumerable<J> Records()
        {
            if (!Directory.Exists(ComparisonDir)) yield break;
            foreach (var dir in Directory.GetDirectories(ComparisonDir, "cmp-*").OrderByDescending(x => x))
            {
                if ((File.GetAttributes(dir) & FileAttributes.ReparsePoint) != 0) continue;
                if (!File.Exists(Path.Combine(dir, "record.json"))) continue;
                J c;
                try { c = Read(Path.Combine(dir, "record.json")); } catch { continue; }
                if (Regex.IsMatch(c.S("id"), @"^cmp-[0-9a-f-]+$") && Path.GetFileName(dir) == c.S("id") && File.Exists(Path.Combine(dir, "A.wav"))) yield return c;
            }
        }
        string PathFor(J c, string name) => Path.Combine(ComparisonDir, c.S("id"), name);
        static bool SameEdit(J a, J b) => a.S("project") == b.S("project") && a.S("change_set") == b.S("change_set") &&
            a.S("started") == b.S("started") && a.S("status") == "finished" && b.S("status") == "finished" &&
            a.Rows("records").Select(r => r.S("seq")).SequenceEqual(b.Rows("records").Select(r => r.S("seq")));
        static async Task CheckEdit(J set)
        {
            var live = await Call("list_changes", new { change_set = set.S("change_set") });
            if (!SameEdit(live, set)) throw new IOException(T("The edit changed. Refresh the comparison.", "Die Änderung ist nicht mehr aktuell. Aktualisiere den Vergleich."));
        }
        static bool Covers(J c, J set) => c.S("project") == set.S("project") &&
            set.S("status") == "finished" && !set.S("client").StartsWith(Client, StringComparison.OrdinalIgnoreCase) && !c.Arr("existing").Contains(set.S("change_set")) &&
            string.CompareOrdinal(set.S("started"), c.S("created")) >= 0;
        static J ForChange(IEnumerable<J> newestFirst, J set)
        {
            // A kept comparison closes its interval. Never fall back to an older
            // passage, or attach a later edit to an already rendered B.
            var c = newestFirst.FirstOrDefault(x => Covers(x, set));
            if (c == null || c.Yes("kept")) return null;
            return !c.ContainsKey("B") || c.Rows("included").Any(s => SameEdit(s, set)) ? c : null;
        }
        static J[] Freeze(J comparison, J[] history) => history.Where(s => Covers(comparison, s))
            .OrderByDescending(s => s.Rows("records").Select(r => Convert.ToInt64(r.Get("seq"))).DefaultIfEmpty().Max()).ToArray();
        async Task<J> RenderPart(J c, string side)
        {
            string id = c.S("project");
            await Guard(id);
            var args = new J { { "from", c["from"] }, { "to", c["to"] } };
            if (c.Arr("tracks").Length > 0) args["tracks"] = c["tracks"];
            var rendered = await Call("export_mix", args, 900);
            await Guard(id);
            string path = rendered.S("file");
            if (!File.Exists(path)) throw new IOException(T("Render unavailable.", "Render fehlt."));
            var metrics = await Call("analyze_audio", new { file = path, timeline = "none" }, 120);
            Directory.CreateDirectory(PathFor(c, ""));
            string dest = PathFor(c, side + ".wav");
            await Task.Run(() => File.Copy(path, dest, true));
            c[side] = metrics;
            return c;
        }
        void Capture()
        {
            var w = Shell(T("Keep before", "Vorher sichern"), 484, 534);
            var p = Page(20); w.Content = Scroll(p);
            string id = project;
            p.Children.Add(Text(title, 22, true));
            var range = Row();
            var from = new TextBox { Text = "1", Width = 110, Padding = new Thickness(5) };
            var to = new TextBox { Text = "9", Width = 110, Padding = new Thickness(5) };
            Label(p, T("From bar   /   to bar (exclusive)", "Ab Takt   /   bis Takt (exklusiv)"));
            range.Children.Add(from); range.Children.Add(Text("   →   ")); range.Children.Add(to); p.Children.Add(range);
            var choices = Row(); p.Children.Add(choices);
            Label(p, T("Tracks · leave empty for the full mix", "Spuren · leer für den gesamten Mix"));
            var list = new ListBox { Height = 154, Background = Paper, Foreground = Fg, BorderBrush = Line, SelectionMode = SelectionMode.Multiple }; p.Children.Add(list);
            p.Children.Add(AsyncBtn(T("Render and keep before", "Vorher rendern und sichern"), async () =>
            {
                object Bar(string text)
                {
                    if (!Regex.IsMatch(text, @"^[1-9]\d*(\.\d+){0,3}$")) throw new FormatException(T("Check the range.", "Bereich prüfen."));
                    return int.TryParse(text, out int i) ? (object)i : text;
                }
                var c = new J{{"project",id},{"name",title},{"from",Bar(from.Text)},{"to",Bar(to.Text)},{"tracks",list.SelectedItems.Cast<object>().ToArray()},
                    {"id","cmp-"+DateTime.Now.ToString("yyyyMMddHHmmssfff")+"-"+Guid.NewGuid().ToString("N")}};
                await RenderPart(c, "A");
                var history = await Call("list_changes", new { limit = 100 });
                c["existing"] = history.Rows("change_sets").Select(x => x.S("change_set")).ToArray();
                c["created"] = DateTime.Now.ToString("s");
                Save(PathFor(c, "record.json"), c);
                waitingForEdit = c;
                w.Close(); ShowMenu();
            }, true));
            w.Show(); _ = Ranges();
            async Task Ranges()
            {
                try
                {
                    var s = await Call("project_summary", new { max_tracks = 500 }, 20);
                    foreach (var track in Items(s.Obj("tracks").Get("list"))) if (track.S("name") != "") list.Items.Add(track.S("name"));
                    if (list.Items.Count == 0)
                    {
                        list.Visibility = Visibility.Collapsed;
                        p.Children.Insert(p.Children.IndexOf(list), Text(T("No tracks to select. Rendering the full mix.", "Keine Spuren zur Auswahl. Der gesamte Mix wird gerendert."), 13, false, Muted));
                    }
                    void Choice(string name, string a, string b)
                    {
                        if (a == "" || b == "" || a == b) return;
                        choices.Children.Add(Btn(name, () => { from.Text = a; to.Text = b; }));
                    }
                    var loc = s.Obj("locators");
                    Choice(T("Locators", "Lokatoren"), loc.S("left"), loc.S("right"));
                    foreach (var m in Items(s.Obj("sections").Get("list"))) Choice(m.S("name"), m.S("pos"), m.S("end"));
                    var parts = Items((await Call("get_selection", new { max_notes = 0 })).Get("parts"));
                    int[] Key(string t) => t.Split('.').Select(x => int.TryParse(x, out int n) ? n : 0).ToArray();
                    string Sort(string t) => string.Join(".", Key(t).Select(x => x.ToString("D9")));
                    if (parts.Length > 0) Choice(T("Selection", "Auswahl"), parts.Select(x => x.S("start")).OrderBy(Sort).First(), parts.Select(x => x.S("end")).OrderBy(Sort).Last());
                }
                catch (Exception e) { p.Children.Add(Text(e.Message, 12)); }
            }
        }
        static J[] Items(object raw) => raw is object[] a ? a.OfType<J>().ToArray() : (raw as J).Rows("items");
        async Task After(J c)
        {
            // Freeze the history before rendering. An edit arriving during export or
            // analysis may not be audible in B and must never be undone with it.
            var history = (await Call("list_changes", new { limit = 100 })).Rows("change_sets");
            var included = Freeze(c, history);
            await RenderPart(c, "B");
            c["included"] = included;
            Save(PathFor(c, "record.json"), c);
            waitingForEdit = null;
            Compare(c);
        }
        void Library()
        {
            var w = Shell(T("Comparisons", "Vergleiche"), 520, 560);
            var p = Page(19); w.Content = Scroll(p);
            Label(p, T("Blind comparisons", "Blindvergleiche"));
            if (auditions.Length == 0) p.Children.Add(Text(T("No takes yet.", "Noch keine Takes.")));
            foreach (var a in auditions) Pair(Card(p), a.S("created").Replace("T", " ") + "  ·  " + a.Arr("order").Length + " Takes", AsyncBtn(T("Open", "Öffnen"), () => Audition(a)));
            Label(p, T("Before and after", "Vorher und nachher"));
            var all = Records().ToList();
            if (all.Count == 0) p.Children.Add(Text(T("Keep a passage before asking for an edit.", "Sichere eine Passage vor der nächsten Änderung.")));
            foreach (var c in all)
            {
                var box = Card(p); box.Children.Add(Text(c.S("name") + "    " + c.S("from") + " – " + c.S("to"), 15, true));
                box.Children.Add(Text(c.S("created").Replace("T", " "), 13, false, Muted));
                var row = Row(); box.Children.Add(row);
                if (c.ContainsKey("B") && File.Exists(PathFor(c, "B.wav"))) row.Children.Add(Btn(T("Listen", "Anhören"), () => Compare(c)));
                if (c.S("project") == project && !c.Yes("kept")) row.Children.Add(AsyncBtn(T("Render after", "Nachher rendern"), () => After(c)));
                row.Children.Add(Btn(T("Recycle", "Papierkorb"), () =>
                {
                    if (!Confirm(T("Move this comparison to the Recycle Bin?", "Diesen Vergleich in den Papierkorb legen?"))) return;
                    if (Directory.GetFileSystemEntries(PathFor(c, "")).Any(path => !new[] { "A.wav", "B.wav", "record.json" }.Contains(Path.GetFileName(path)) || !File.Exists(path)))
                        throw new IOException(T("The folder contains other files.", "Der Ordner enthält weitere Dateien."));
                    Microsoft.VisualBasic.FileIO.FileSystem.DeleteDirectory(PathFor(c, ""), Microsoft.VisualBasic.FileIO.UIOption.OnlyErrorDialogs, Microsoft.VisualBasic.FileIO.RecycleOption.SendToRecycleBin);
                    if (waitingForEdit.S("id") == c.S("id")) waitingForEdit = null;
                    lastView = "";
                    w.Close();
                }));
            }
            w.Show();
        }
        static double? Loud(J m) => m.Yes("silent") ? null : m.Obj("loudness").Get("integrated_lufs") is object x ? (double?)Convert.ToDouble(x) : null;
        void Compare(J c)
        {
            var a = Loud(c.Obj("A")); var b = Loud(c.Obj("B"));
            double delta = (a - b) ?? 0;
            var files = new[] { PathFor(c, "A.wav"), PathFor(c, "B.wav") };
            PlayerWindow(files, new[] { Math.Min(0, -delta), Math.Min(0, delta) }, null, c);
        }
        async Task Audition(J a)
        {
            var takes = a.Arr("order").Select(i => a.Rows("takes")[(int)i]).ToArray();
            if (!await Task.Run(() => takes.All(t => File.Exists(t.S("file")) && Revision(t.S("file")) == t.S("revision"))))
                throw new IOException(T("A take is missing or has changed. Prepare another comparison.", "Ein Take fehlt oder wurde geändert. Erstelle einen neuen Vergleich."));
            var gains = a.Arr("gain_db");
            PlayerWindow(takes.Select(t => t.S("file")).ToArray(), takes.Select((t, k) => k < gains.Length ? Convert.ToDouble(gains[k]) : 0).ToArray(), a, null);
        }
    }
}
