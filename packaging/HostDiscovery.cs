// SPDX-License-Identifier: Apache-2.0
// Shared by the Windows installer (Add-Type) and the companion. Versions identify
// hosts; they never decide whether a host provides the project plug-in interface.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace CubaseCompanion
{
    public sealed class HostInstallation
    {
        public int major;
        public string executable;
        public string entry = "unverified";
        public string server { get { return major > 0 ? "cubase-mcp-" + major : "cubase-mcp"; } }
    }

    public static class HostDiscovery
    {
        static readonly Regex Name = new Regex(@"^Cubase(?: ?([0-9]+))?\.exe$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

        public static bool IsExecutable(string path) { return Name.IsMatch(Path.GetFileName(path)); }
        public static int Major(string path)
        {
            var match = Name.Match(Path.GetFileName(path));
            if (!match.Success) return 0;
            int major;
            if (match.Groups[1].Success && int.TryParse(match.Groups[1].Value, out major) && major > 0) return major;
            if (File.Exists(path))
            {
                try { return Math.Max(0, FileVersionInfo.GetVersionInfo(path).FileMajorPart); }
                catch (IOException) { }
            }
            return 0;
        }

        static IEnumerable<string> RegistryRoots()
        {
            foreach (var hive in new[] { Registry.LocalMachine, Registry.CurrentUser })
            {
                using (var uninstall = hive.OpenSubKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"))
                    if (uninstall != null)
                        foreach (var name in uninstall.GetSubKeyNames())
                            using (var app = uninstall.OpenSubKey(name))
                                if (app != null && Regex.IsMatch(Convert.ToString(app.GetValue("DisplayName")), @"^(Steinberg )?Cubase\b", RegexOptions.IgnoreCase))
                                {
                                    string root = Convert.ToString(app.GetValue("InstallLocation"));
                                    if (!string.IsNullOrEmpty(root)) yield return root;
                                }
                using (var paths = hive.OpenSubKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths"))
                    if (paths != null)
                        foreach (var name in paths.GetSubKeyNames().Where(IsExecutable))
                            using (var app = paths.OpenSubKey(name))
                            {
                                string exe = Convert.ToString(app == null ? null : app.GetValue("")).Trim('"');
                                if (!string.IsNullOrEmpty(exe)) yield return Path.GetDirectoryName(exe);
                            }
            }
        }

        static IEnumerable<string> Candidates(string root, int depth)
        {
            if (File.Exists(root)) { if (IsExecutable(root)) yield return root; yield break; }
            if (!Directory.Exists(root)) yield break;
            foreach (var exe in Directory.GetFiles(root, "*.exe")) if (IsExecutable(exe)) yield return exe;
            if (depth == 0) yield break;
            foreach (var dir in Directory.GetDirectories(root))
            {
                string name = Path.GetFileName(dir);
                if (!name.StartsWith("Cubase", StringComparison.OrdinalIgnoreCase) && !name.Equals("Steinberg", StringComparison.OrdinalIgnoreCase)) continue;
                if ((File.GetAttributes(dir) & FileAttributes.ReparsePoint) != 0) continue;
                foreach (var exe in Candidates(dir, depth - 1)) yield return exe;
            }
        }

        public static HostInstallation[] Find(string[] roots)
        {
            IEnumerable<string> search = roots ?? new string[0];
            if (!search.Any()) search = new[] {
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Steinberg"),
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "Steinberg")
            }.Concat(RegistryRoots());
            return search.Where(p => !string.IsNullOrEmpty(p)).SelectMany(p => Candidates(p, 2))
                .Select(Path.GetFullPath).Distinct(StringComparer.OrdinalIgnoreCase)
                .Select(p => new HostInstallation { major = Major(p), executable = p })
                .OrderBy(h => h.major).ThenBy(h => h.executable, StringComparer.OrdinalIgnoreCase).ToArray();
        }

        public static bool Running()
        {
            foreach (var process in Process.GetProcesses())
                using (process)
                    try { if (IsExecutable(process.ProcessName + ".exe")) return true; }
                    catch (InvalidOperationException) { } // process exited during enumeration
                    catch (System.ComponentModel.Win32Exception) { }
            return false;
        }
    }
}
