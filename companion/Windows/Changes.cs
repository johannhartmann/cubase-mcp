// SPDX-License-Identifier: Apache-2.0
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using J = System.Collections.Generic.Dictionary<string, object>;
using static CubaseCompanion.Core;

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
        static bool SameEdit(J a, J b) => a.S("project") == b.S("project") && a.S("change_set") == b.S("change_set") &&
            a.S("started") == b.S("started") && a.S("status") == "finished" && b.S("status") == "finished" &&
            a.Rows("records").Select(r => r.S("seq")).SequenceEqual(b.Rows("records").Select(r => r.S("seq")));
        static async Task CheckEdit(J set)
        {
            var live = await Call("list_changes", new { change_set = set.S("change_set") });
            if (!SameEdit(live, set)) throw new IOException(T("The edit changed. Refresh the change history.", "Die Änderung ist nicht mehr aktuell. Aktualisiere den Änderungsverlauf."));
        }
        async Task Audition(J a)
        {
            var takes = a.Arr("order").Select(i => a.Rows("takes")[(int)i]).ToArray();
            if (!await Task.Run(() => takes.All(t => File.Exists(t.S("file")) && Revision(t.S("file")) == t.S("revision"))))
                throw new IOException(T("A take is missing or has changed. Prepare another comparison.", "Ein Take fehlt oder wurde geändert. Erstelle einen neuen Vergleich."));
            var gains = a.Arr("gain_db");
            PlayerWindow(takes.Select(t => t.S("file")).ToArray(), takes.Select((t, k) => k < gains.Length ? Convert.ToDouble(gains[k]) : 0).ToArray(), a);
        }
    }
}
