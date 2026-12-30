// SPDX-License-Identifier: Apache-2.0
// Shared by the Windows installer (Add-Type) and the companion. Cubase keeps the name a plug-in had when it was
// first activated. Windows counterpart of pkg-scripts/migrate-display-name.pl.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml;

namespace CubaseCompanion
{
    public sealed class DisplayNameResult
    {
        public List<string> Backups = new List<string>();
        public List<string> Errors = new List<string>();
        public bool CubaseOpen;
    }

    public static class DisplayName
    {
        const string Project = "5B7E2A116C4D4F0A9E3B1C770F1A2B3C", Insert = "48B8B8A07FBF43C3AD19792461C40C5D";
        static readonly Regex Folder = new Regex(@"^Cubase (?:[A-Za-z]+ )?[0-9]+(?:\.[0-9]+)*(?:_64)?$", RegexOptions.CultureInvariant);

        // Null keeps the name. Names chosen by the user stay.
        static string Replacement(string uid, string name)
        {
            if (uid == Project && (name == "Cubase MCP" || name == "Flow MCP Bridge")) return "MCP for Cubase";
            return uid == Insert && name == "Cubase MCP Insert" ? "MCP for Cubase Insert" : null;
        }

        sealed class Edit
        {
            public int Start;
            public string Old, New;
        }

        sealed class Frame
        {
            public string Kind = "", Id, Label;
            public List<string> Ids = new List<string>();
            public List<Edit> Names = new List<Edit>();
        }

        // Read the records, but change only the attribute text: the files also hold opaque plug-in state.
        public static string Migrate(string xml, bool cache)
        {
            if (!xml.Contains("Cubase MCP") && !xml.Contains("Flow MCP Bridge")) return xml;
            var lines = new List<int> { 0 };
            for (int i = 0; i < xml.Length; i++)
                if (xml[i] == '\n' || (xml[i] == '\r' && (i + 1 == xml.Length || xml[i + 1] != '\n'))) lines.Add(i + 1);
            var edits = new List<Edit>();
            var stack = new Stack<Frame>();
            var settings = new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, CheckCharacters = false };
            using (var reader = XmlReader.Create(new StringReader(xml), settings))
                while (reader.Read())
                {
                    if (reader.NodeType == XmlNodeType.EndElement) { Close(stack.Pop(), edits); continue; }
                    if (reader.NodeType != XmlNodeType.Element) continue;
                    string tag = reader.Name, key = reader.GetAttribute("name") ?? "", value = reader.GetAttribute("value") ?? "";
                    var parent = stack.Count > 0 ? stack.Peek() : null;
                    var outer = stack.Count > 1 ? stack.ElementAt(1) : null;
                    var frame = new Frame { Kind = tag == "member" ? key : "" };
                    if (cache && tag == "obj" && reader.GetAttribute("class") == "VstPlugInfo") { frame.Id = "uid"; frame.Label = "name"; }
                    else if (!cache && Regex.IsMatch(frame.Kind, "^ProjectPlugin[0-9]+$") && parent != null && parent.Kind == "ProjectPluginDevice")
                    { frame.Id = "ProjectPluginFuid"; frame.Label = "ProjectPluginName"; }
                    else if (!cache && frame.Kind == "Plugin") frame.Label = "Plugin Name";
                    bool empty = reader.IsEmptyElement;
                    if (tag == "string" && parent != null)
                    {
                        if (parent.Id != null && key == parent.Id) parent.Ids.Add(value.ToUpperInvariant());
                        else if (key == "GUID" && parent.Kind == "Plugin UID" && outer != null && outer.Kind == "Plugin") outer.Ids.Add(value.ToUpperInvariant());
                        else if (parent.Label != null && key == parent.Label && reader.MoveToAttribute("value"))
                        {
                            var at = (IXmlLineInfo)reader;
                            parent.Names.Add(new Edit { Start = lines[at.LineNumber - 1] + at.LinePosition - 1, Old = value });
                            reader.MoveToElement();
                        }
                    }
                    if (!empty) stack.Push(frame);
                }
            var result = new StringBuilder(xml);
            foreach (var edit in edits.OrderByDescending(e => e.Start))
            {
                var match = new Regex("\\Gvalue\\s*=\\s*[\"']").Match(xml, edit.Start);
                int start = edit.Start + match.Length;
                if (!match.Success || string.CompareOrdinal(xml, start, edit.Old, 0, edit.Old.Length) != 0)
                    throw new InvalidDataException("Unexpected attribute position.");
                result.Remove(start, edit.Old.Length).Insert(start, edit.New);
            }
            return result.ToString();
        }

        static void Close(Frame frame, List<Edit> edits)
        {
            // An entry with several IDs or names is ambiguous and stays.
            if (frame.Ids.Count != 1 || frame.Names.Count != 1) return;
            var edit = frame.Names[0];
            edit.New = Replacement(frame.Ids[0], edit.Old);
            if (edit.New != null) edits.Add(edit);
        }

        static bool Linked(string path) { return (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0; }

        static void MigrateFile(string path, Func<bool> cubaseOpen, DisplayNameResult result)
        {
            if (!File.Exists(path) || Linked(path)) return;
            var encoding = new UTF8Encoding(false, true);
            byte[] before = File.ReadAllBytes(path);
            string text = encoding.GetString(before);
            // The reader rejects a byte order mark in a string. Keep it in the file.
            string mark = text.StartsWith("\uFEFF", StringComparison.Ordinal) ? "\uFEFF" : "";
            bool cache = Path.GetFileName(path) == "VstPlugInfoV4.xml";
            string old = text.Substring(mark.Length), changed = Migrate(old, cache);
            if (changed == old) return;
            if (Migrate(changed, cache) != changed) throw new InvalidDataException("Display name verification failed.");
            // Cubase writes these files when it quits and would restore the old name.
            if (cubaseOpen()) { result.CubaseOpen = true; return; }
            string id = Guid.NewGuid().ToString("N").Substring(0, 8), stage = path + ".cubase-mcp-" + id, backup = path + ".before-cubase-mcp-" + id;
            try
            {
                File.WriteAllBytes(stage, encoding.GetBytes(mark + changed));
                if (cubaseOpen()) { result.CubaseOpen = true; return; }
                if (!File.ReadAllBytes(path).SequenceEqual(before)) throw new IOException("Preferences changed during the update.");
                File.Replace(stage, path, backup);
                result.Backups.Add(backup);
            }
            finally { File.Delete(stage); }
        }

        // appData is the roaming folder. Every numbered Cubase preference folder is checked, without a list of versions.
        public static DisplayNameResult Update(string appData, Func<bool> cubaseOpen)
        {
            var result = new DisplayNameResult();
            string root = Path.Combine(appData, "Steinberg");
            if (!Directory.Exists(root) || Linked(root)) return result;
            foreach (string folder in Directory.GetDirectories(root).Where(d => Folder.IsMatch(Path.GetFileName(d)) && !Linked(d)))
                foreach (string name in new[] { "Defaults.xml", "VstPlugInfoV4.xml" })
                    try { MigrateFile(Path.Combine(folder, name), cubaseOpen, result); }
                    catch (Exception e) { result.Errors.Add(Path.Combine(folder, name) + ": " + e.Message); }
            return result;
        }
    }
}
