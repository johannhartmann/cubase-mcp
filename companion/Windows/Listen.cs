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
using System.Windows.Input;
using Microsoft.Win32;

namespace CubaseCompanion
{
    internal partial class App
    {
        static string Metric(J values, string key, string format = "0.0") =>
            values.Get(key) is object value ? Convert.ToDouble(value).ToString(format) : "–";

        static string Letter(int number) => ((char)('A' + number - 1)).ToString();

        // The companion file uses one-based positions in playback order,
        // whereas audition_takes status returns letters for those positions.
        static string ChoiceText(J choice)
        {
            string pick = Letter((int)choice["take"]);
            string rank = string.Join(" › ", choice.Arr("ranking").OfType<int>().Select(Letter));
            return T("Pick  ", "Auswahl  ") + pick + (rank.Length > 1 ? "     ·    " + rank : "") +
                (choice.S("notes") == "" ? "" : "\n" + choice.S("notes"));
        }

        static int[] Ranking(string text, int count, int pick)
        {
            var rank = text.ToUpperInvariant().Where(char.IsLetterOrDigit)
                .Select(c => c >= '1' && c <= '9' ? c - '0' : c - 'A' + 1).ToArray();
            if (rank.Any(k => k < 1 || k > count) || rank.Distinct().Count() != rank.Length || (rank.Length > 0 && rank[0] != pick))
                throw new FormatException(T("Rank your pick first, using each available take at most once.", "Setze deine Wahl zuerst und verwende jeden verfügbaren Take höchstens einmal."));
            return rank;
        }

        void PlayerWindow(string[] paths, double[] gains, J audition, J comparison)
        {
            bool blind = audition != null;
            string title = blind ? T("Blind comparison", "Blindvergleich") : T("Before and after", "Vorher und nachher");
            var player = new Player(paths, gains);
            var w = Shell(title, 548, 556);
            var body = Page(18); w.Content = Scroll(body);
            body.Children.Add(Text(title, 23, true));
            var card = Card(body, true);
            var current = Text("", 19, true, Blue); card.Children.Add(current);
            string Name(int i) => i < 0 ? T("Difference", "Differenz") : blind ? Letter(i + 1) : i == 0 ? T("Before", "Vorher") : T("After", "Nachher");
            var row = Row(); card.Children.Add(row);
            void Pick(int i)
            {
                player.Take = i; current.Text = Name(i);
                row.Children.Clear();
                for (int n = 0; n < paths.Length; n++) { int k = n; row.Children.Add(Btn(Name(k), () => Pick(k), i == k)); }
                if (!blind) row.Children.Add(Btn(T("Difference", "Differenz"), () => Pick(-1), i == -1));
            }
            Pick(0);
            var bar = new Slider { Maximum = player.Length - 1, Margin = new Thickness(0, 14, 0, 4), IsMoveToPointEnabled = true };
            bool updating = false;
            bar.ValueChanged += (_, __) => { if (!updating) player.Position = (int)bar.Value; };
            card.Children.Add(bar);
            var time = Text("", 13, false, Muted); card.Children.Add(time);
            var controls = Row(); card.Children.Add(controls);
            var play = Btn("▶  Play", player.Play, true); controls.Children.Add(play);
            void In() { if (player.Position < player.End - 100) player.Start = player.Position; }
            void Out() { if (player.Position > player.Start + 100) player.End = player.Position; }
            void Full() { player.End = player.Length; player.Start = 0; }
            controls.Children.Add(Btn("I   ·   " + T("Start", "Anfang"), In));
            controls.Children.Add(Btn("O   ·   " + T("End", "Ende"), Out));
            controls.Children.Add(Btn("L   ·   " + T("Full loop", "Ganze Passage"), Full));
            var match = new CheckBox { Content = T("Same loudness", "Gleiche Lautheit"), IsChecked = true, Foreground = Fg, Margin = new Thickness(0, 10, 0, 4) };
            match.Click += (_, __) => player.Match = match.IsChecked == true; card.Children.Add(match);
            if (player.Trimmed) card.Children.Add(Text(T("Loop limited to the shortest take.", "Schleife auf den kürzesten Take begrenzt."), 12));
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(85) };
            timer.Tick += (_, __) =>
            {
                if (player.Failure != null) { timer.Stop(); Error(player.Failure); w.Close(); return; }
                updating = true; bar.Value = player.Position; updating = false;
                time.Text = $"{player.Seconds(player.Position):0.0} s     ·     Loop   {player.Seconds(player.Start):0.0} – {player.Seconds(player.End):0.0} s";
                play.Content = player.Playing ? "Ⅱ  Pause" : "▶  Play";
            };
            w.Closed += (_, __) => { timer.Stop(); player.Dispose(); };
            w.PreviewKeyDown += (_, e) =>
            {
                if (e.OriginalSource is TextBox) return;
                int k = (int)e.Key - (int)Key.A;
                if (e.Key >= Key.D1 && e.Key <= Key.D9) k = (int)e.Key - (int)Key.D1;
                if (k >= 0 && k < paths.Length) Pick(k);
                else switch (e.Key)
                    {
                        case Key.D: if (!blind) Pick(-1); break;
                        case Key.I: In(); break;
                        case Key.O: Out(); break;
                        case Key.L: Full(); break;
                        case Key.Left: Pick((Math.Max(0, player.Take) + paths.Length - 1) % paths.Length); break;
                        case Key.Right: Pick((player.Take + 1) % paths.Length); break;
                        case Key.Space: player.Play(); break;
                        default: return;
                    }
                e.Handled = true;
            };
            var action = Card(body);
            if (blind)
            {
                var takes = audition.Arr("order").Select(i => audition.Rows("takes")[(int)i]).ToArray();
                if (takes.Any(x => x.Obj("metrics").Yes("silent"))) action.Children.Add(Text(T("At least one take is silent.", "Mindestens ein Take ist stumm.")));
                string id = audition.S("id"), file = Path.Combine("audition-choices", id + ".json");
                var choice = audition.Obj("choice");
                if (choice.Get("take") is int chosen && chosen > 0 && chosen <= takes.Length && choice.S("by") == "companion")
                {
                    for (int i = 0; i < takes.Length; i++) action.Children.Add(Text(Name(i) + "   " + takes[i].S("label") + "   " + Metric(takes[i].Obj("metrics"), "integrated_lufs") + " LUFS"));
                    action.Children.Add(Text(ChoiceText(choice), 15, true, Blue));
                }
                else if (File.Exists(Path.Combine(Home, file))) action.Children.Add(Text(T("Waiting for Cubase to confirm.", "Warte auf Bestätigung von Cubase.")));
                else
                {
                    string example = takes.Length == 2 ? "B A" : "B A C";
                    action.Children.Add(Text(T($"Optional ranking ({example}) and notes", $"Optionale Reihenfolge ({example}) und Notizen"), 13));
                    var rank = new TextBox { MaxLength = 80 }; var notes = new TextBox { MaxLength = 1800, Margin = new Thickness(0, 6, 0, 5) };
                    action.Children.Add(rank); action.Children.Add(notes);
                    action.Children.Add(AsyncBtn(T("Choose current take…", "Diesen Take wählen…"), async () =>
                    {
                        int n = player.Take; int[] order = Ranking(rank.Text, takes.Length, n + 1);
                        if (!Confirm(T("Choose take ", "Take wählen  ") + Name(n) + "?")) return;
                        if (Revision(paths[n]) != takes[n].S("revision")) throw new InvalidDataException();
                        Save(file, new { audition = id, take = n + 1, letter = Name(n), revision = takes[n].S("revision"), ranking = order, notes = notes.Text, by = "companion", at = DateTime.Now.ToString("s") }, true);
                        w.Close();
                        if (!running) return;
                        await Call("audition_takes", new { action = "status", audition = id });
                        var updated = Auditions().FirstOrDefault(x => x.S("id") == id);
                        if (updated.Obj("choice").S("revision") != takes[n].S("revision")) throw new IOException(T("Choice not confirmed.", "Auswahl nicht bestätigt."));
                        await Audition(updated);
                    }, true));
                }
            }
            else
            {
                foreach (var k in new[] { "A", "B" })
                {
                    var m = comparison.Obj(k);
                    var metrics = m.Yes("silent") ? T("Silent", "Stumm") : $"{Metric(m.Obj("loudness"), "integrated_lufs")} LUFS   ·   {Metric(m.Obj("level"), "true_peak_dbtp")} dBTP   ·   {Metric(m.Obj("loudness"), "range_lu")} LU   ·   ρ {Metric(m.Obj("stereo"), "correlation", "0.00")}";
                    action.Children.Add(Text(k + "     " + metrics, 13));
                    if (Convert.ToDouble(m.Obj("level").Get("true_peak_dbtp")) > 0)
                        action.Children.Add(Text(k + T(" exceeds 0 dBTP. Check for clipping.", " überschreitet 0 dBTP. Auf Übersteuerung prüfen."), 13, true));
                }
                var actions = Row(); action.Children.Add(actions);
                actions.Children.Add(Btn(T("Keep", "Behalten"), () => { comparison["kept"] = true; Save(PathFor(comparison, "record.json"), comparison); lastView = ""; w.Close(); }, true));
                if (!comparison.Yes("kept") && comparison.Rows("included").Length > 0 && project == comparison.S("project") &&
                    comparison.Rows("included").All(set => changes.Any(live => SameEdit(live, set))))
                    actions.Children.Add(AsyncBtn(T("Take back…", "Zurücknehmen…"), async () => { w.Close(); await Revert(comparison.Rows("included")); }));
                actions.Children.Add(Btn(T("Save after…", "Nachher speichern…"), () =>
                {
                    var d = new SaveFileDialog { Filter = "Wave|*.wav", FileName = "After.wav" }; if (d.ShowDialog() == true) File.Copy(paths[1], d.FileName, true);
                }));
            }
            w.ContentRendered += (_, __) => play.Focus();
            timer.Start(); w.Show();
        }
    }
}
