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

namespace CubaseCompanion
{
    internal partial class App
    {
        // A style search for "Pop" also matches pattern presets such as
        // Addielove. Use a pitched bass, piano and GM-mapped kit for the score.
        static async Task<string> DemoPreset(string part)
        {
            string category = part == "Drums" ? "Drum&Perc" : part == "Keys" ? "Piano" : "Bass";
            string preferred = part == "Drums" ? "Dry Standard Kit" : part == "Keys" ? "Jazz Grand Piano A" : "Dry Finger Bass";
            string fallback = part == "Drums" ? "Kit" : category;
            foreach (var query in new[] { preferred, fallback })
            {
                var hits = (await Call("list_presets", new { plugin = "HALion Sonic", kind = "instrument", category, query, limit = 100 }, 60)).Rows("presets");
                var hit = hits.FirstOrDefault(x => x.S("name") == preferred)
                    ?? hits.FirstOrDefault(x => x.S("name").IndexOf(fallback, StringComparison.OrdinalIgnoreCase) >= 0);
                if (!string.IsNullOrEmpty(hit.S("preset"))) return hit.S("preset");
            }
            return null;
        }

        void Demo()
        {
            string id = project;
            var w = Shell(T("Demo song", "Demosong"), 456, 355);
            var p = Page(22); w.Content = Scroll(p);
            p.Children.Add(Text("Am   ·   F   ·   C   ·   G", 25, true));
            p.Children.Add(Text(T("16 bars at 96 BPM. Adds drums, bass, keys and markers in an empty project. Changes the tempo and locators.", "16 Takte bei 96 BPM. Fügt in einem leeren Projekt Drums, Bass, Keys und Marker hinzu. Ändert Tempo und Lokatoren.")));
            var note = Text(""); p.Children.Add(note);
            p.Children.Add(AsyncBtn(T("Build demo in this project…", "Demo in diesem Projekt erstellen…"), async () =>
            {
                await Guard(id);
                var overview = await Call("project_overview");
                var tracks = overview.Rows("tracks");
                bool Bus(J t) => t.S("type") == "input" || t.S("type") == "output";
                bool BusFolder(J t) => t.S("type") == "folder" && tracks.Any(x => x.S("folder") == t.S("name")) && tracks.Where(x => x.S("folder") == t.S("name")).All(Bus);
                if (!(overview.Get("tracks") is object[]) || tracks.Length != overview.Arr("tracks").Length || tracks.Any(t => !Bus(t) && !BusFolder(t)))
                    throw new IOException(T("Open a new empty project.", "Öffne ein neues, leeres Projekt."));
                if (!Confirm(T("Create demo in ", "Demo erstellen in ") + title + "?")) return;
                await Guard(id);
                await Call("begin_changes", new { name = "Demo song" });
                var skipped = new List<string>();
                try
                {
                    await Call("set_tempo", new { bpm = 96 });
                    int[][] chords = { new[] { 45, 48, 52 }, new[] { 41, 45, 48 }, new[] { 48, 52, 55 }, new[] { 43, 47, 50 } };
                    foreach (string part in new[] { "Drums", "Bass", "Keys" })
                    {
                        await Guard(id);
                        string name = "Demo " + part; note.Text = name + " …";
                        await Call("add_track", new { type = "instrument", name }, 60);
                        try
                        {
                            var preset = await DemoPreset(part);
                            if (preset == null) skipped.Add(name);
                            else
                            {
                                await Guard(id);
                                await Call("load_preset", new { track = name, preset }, 120);
                            }
                        }
                        catch (IOException) { await Guard(id); skipped.Add(name); }
                        await Guard(id);
                        var notes = new List<object>();
                        for (int bar = 0; bar < (part == "Keys" ? 16 : 12); bar++)
                        {
                            int[] chord = chords[bar % 4];
                            if (part == "Keys")
                            {
                                foreach (int pitch in chord) notes.Add(new { pitch = pitch + 12, start = bar * 4, length = 4, velocity = bar < 4 ? 70 : 85 });
                            }
                            else for (int e = 0; e < 8; e++)
                            {
                                double start = bar * 4 + e * .5;
                                if (part == "Bass") notes.Add(new { pitch = chord[0] - 12 + (e == 7 ? 7 : 0), start, length = .45, velocity = e % 2 == 0 ? 100 : 80 });
                                else
                                {
                                    notes.Add(new { pitch = 42, start = start + (bar >= 4 && e % 2 == 1 ? 1.0 / 6 : 0), length = .25, velocity = e % 2 == 0 ? 90 : 70 });
                                    if (e % 2 == 0) notes.Add(new { pitch = e % 4 == 0 ? 36 : 38, start, length = .25, velocity = e % 4 == 0 ? 110 : 100 });
                                }
                            }
                        }
                        await Call("write_notes", new { track = name, start = part == "Keys" ? 1 : 5, notes }, 60);
                    }
                    await Guard(id);
                    await Call("write_markers", new { add = new[] { new { name = "Intro", pos = 1, end = 5 }, new { name = "Verse", pos = 5, end = 9 }, new { name = "Chorus", pos = 9, end = 17 } } });
                    await Call("locators", new { left = 9, right = 17 });
                    note.Text = skipped.Count == 0 ? T("Ready", "Bereit") : T("Choose sounds for ", "Klänge auswählen für ") + string.Join(", ", skipped);
                }
                finally { await Call("end_changes"); }
            }, true));
            w.Show();
        }
    }
}
