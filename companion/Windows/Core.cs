// SPDX-License-Identifier: Apache-2.0
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using J = System.Collections.Generic.Dictionary<string, object>;

// Direct csc builds need this too: otherwise .NET selects legacy TLS compatibility defaults.
[assembly: System.Runtime.Versioning.TargetFramework(".NETFramework,Version=v4.8", FrameworkDisplayName = ".NET Framework 4.8")]

namespace CubaseCompanion
{
    internal static class Core
    {
        public const string Client = "cubase mcp companion";
        public const string Endpoint = "http://127.0.0.1:7720/mcp";
        public static string AppVersion => typeof(Core).Assembly.GetName().Version.ToString(3);
        public static string Home = Path.Combine(Environment.GetEnvironmentVariable("LOCALAPPDATA"), "cubase-mcp");
        public static string Here = AppDomain.CurrentDomain.BaseDirectory;
        public static string Bridge => Path.Combine(Home, @"runtime\cubase-mcp-stdio.exe");
        public static readonly string[] Languages = { "en", "de", "fr", "es", "it", "pt", "ja", "zh", "ru" };
        public static readonly string[] NativeNames = { "English", "Deutsch", "Français", "Español", "Italiano", "Português", "日本語", "简体中文", "Русский" };
        static string LanguageFile => Path.Combine(Home, "language.txt");
        public static string Preference()
        {
            try {
                string saved = File.ReadAllText(LanguageFile).Trim();
                if (Languages.Contains(saved)) return saved;
            } catch (IOException) { } catch (UnauthorizedAccessException) { }
            return "";
        }
        static string InitialLanguage()
        {
            string saved = Preference();
            return saved == "" ? CultureInfo.CurrentUICulture.TwoLetterISOLanguageName : saved;
        }
        public static void SaveLanguage(string value)
        {
            Directory.CreateDirectory(Home);
            File.WriteAllText(LanguageFile, value);
        }
        public static string Language = InitialLanguage();
        // Keep the published guide harness compatible.
        public static bool German { get => Language == "de"; set => Language = value ? "de" : "en"; }
        static readonly Lazy<J> Catalog = new Lazy<J>(() => {
            using (var stream = typeof(Core).Assembly.GetManifestResourceStream("ui-languages.json"))
            using (var reader = new StreamReader(stream)) return Parse(reader.ReadToEnd());
        });
        public static string T(string en, string de) => German ? de :
            Language == "en" ? en : Catalog.Value.Obj(Language).S(en, en);

        static JavaScriptSerializer Json => new JavaScriptSerializer { MaxJsonLength = 16 * 1024 * 1024 };
        public static string Encode(object o) => Json.Serialize(o);
        public static J Parse(string s) => Json.DeserializeObject(s) as J ?? throw new InvalidDataException();
        public static object Get(this J j, string key) => j != null && j.TryGetValue(key, out var o) ? o : null;
        public static string S(this J j, string key, string alt = "") => j.Get(key)?.ToString() ?? alt;
        public static J Obj(this J j, string key) => j.Get(key) as J ?? new J();
        public static bool Yes(this J j, string key) => j.Get(key) is bool b && b;
        public static object[] Arr(this J j, string key) => j.Get(key) as object[] ?? Array.Empty<object>();
        public static J[] Rows(this J j, string key) => j.Arr(key).OfType<J>().ToArray();
        public static J Read(string file)
        {
            string path = Path.Combine(Home, file);
            return File.Exists(path) ? Parse(File.ReadAllText(path)) : new J();
        }

        // Never truncate an active policy or let a second vote replace a pending one.
        public static void Save(string file, object data, bool createOnly = false)
        {
            string path = Path.Combine(Home, file);
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                File.WriteAllText(temp, Encode(data), new UTF8Encoding(false));
                if (!createOnly && File.Exists(path)) File.Replace(temp, path, null);
                else File.Move(temp, path);
            }
            finally { File.Delete(temp); }
        }
        // Matches the native Windows editor: never overwrite a concurrent permission edit.
        public static void EditPolicy(Action<J> edit)
        {
            Directory.CreateDirectory(Home);
            using (var guard = new FileStream(Path.Combine(Home, "access.json.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
            {
                var policy = Policy(); edit(policy); Save("access.json", policy);
            }
        }
        public static J Policy()
        {
            var j = Read("access.json");
            foreach (var k in new[] { "clients", "keys" })
                if (j.ContainsKey(k) && !(j[k] is J)) throw new InvalidDataException("access.json");
            if (j.ContainsKey("allow") && !(j["allow"] is object[])) throw new InvalidDataException("access.json");
            return j;
        }
        public static string EnsureKey(J policy, string client)
        {
            var keys = policy.Obj("keys");
            if (keys.S(client).Length < 16)
            {
                var bytes = new byte[32];
                using (var rng = System.Security.Cryptography.RandomNumberGenerator.Create()) rng.GetBytes(bytes);
                keys[client] = Convert.ToBase64String(bytes);
                policy["keys"] = keys;
            }
            return keys.S(client);
        }
        static readonly HttpClient http = new HttpClient(new HttpClientHandler
        {
            UseProxy = false,
            AllowAutoRedirect = false,
            UseCookies = false
        })
        { Timeout = Timeout.InfiniteTimeSpan };
        public static async Task<J> Rpc(string method, object args, int seconds = 6)
        {
            using (var request = new HttpRequestMessage(HttpMethod.Post, Endpoint))
            using (var cancel = new CancellationTokenSource(TimeSpan.FromSeconds(seconds)))
            {
                request.Headers.Add("Accept", "application/json, text/event-stream");
                request.Headers.Add("User-Agent", "Cubase MCP companion");
                string key = Policy().Obj("keys").S(Client);
                if (key.Length >= 16) request.Headers.Add("X-Cubase-MCP-Key", key);
                request.Content = new StringContent(Encode(new { jsonrpc = "2.0", id = 1, method, @params = args }), Encoding.UTF8, "application/json");
                using (var res = await http.SendAsync(request, cancel.Token).ConfigureAwait(false))
                {
                    var reply = Parse(await res.Content.ReadAsStringAsync().ConfigureAwait(false));
                    if (reply.ContainsKey("error")) throw new IOException(reply.Obj("error").S("message"));
                    var result = reply.Obj("result");
                    if (method != "tools/call") return result;
                    var text = result.Rows("content").FirstOrDefault().S("text");
                    if (result.Yes("isError")) throw new IOException(text);
                    return result.Get("structuredContent") as J ?? Parse(text);
                }
            }
        }
        public static Task<J> Call(string name, object args = null, int seconds = 10) =>
            Rpc("tools/call", new { name, arguments = args ?? new { } }, seconds);

        public static async Task<string> Run(string exe, string args, string input = null)
        {
            using (var p = Process.Start(new ProcessStartInfo(exe, args)
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                RedirectStandardInput = true,
                WorkingDirectory = Here,
                StandardOutputEncoding = Encoding.UTF8
            }))
            {
                // Closing stdin cancels all in-flight requests in the bridge.
                // Wait for this call's reply before signalling EOF.
                async Task<string> Response()
                {
                    if (input == null) return await p.StandardOutput.ReadToEndAsync().ConfigureAwait(false);
                    p.StandardInput.WriteLine(input);
                    string line;
                    while ((line = await p.StandardOutput.ReadLineAsync().ConfigureAwait(false)) != null)
                        if (Parse(line).S("id") == "1") return line;
                    throw new EndOfStreamException();
                }
                var stderr = p.StandardError.ReadToEndAsync();
                var output = Response();
                if (await Task.WhenAny(output, Task.Delay(30000)) != output)
                {
                    p.Kill(); throw new TimeoutException();
                }
                p.StandardInput.Close();
                if (!await Task.Run(() => p.WaitForExit(45000)))
                {
                    p.Kill();
                    throw new TimeoutException();
                }
                if (p.ExitCode != 0)
                    throw new IOException(T("The local check failed", "Lokale Prüfung fehlgeschlagen") + " (" + p.ExitCode + "): " + (await stderr).Trim());
                return (await output).Trim();
            }
        }
        public static async Task<J> Assistants(string id = null)
        {
            var ps = Path.Combine(Environment.SystemDirectory, @"WindowsPowerShell\v1.0\powershell.exe");
            if (id != null && !Regex.IsMatch(id, "^(all|desktop|chatgpt|antigravity|claude-code|codex)$")) throw new ArgumentException();
            return Parse(await Run(ps, "-NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File \""
                + Path.Combine(Here, "windows_assistants.ps1") + "\"" + (id == null ? "" : " -Action Connect -Client " + id)));
        }
        public static string Friendly(string name)
        {
            string n = name.Split(' ')[0].ToLowerInvariant();
            switch (n)
            {
                case "codex": case "codex-mcp-client": return "Codex";
                case "chatgpt": return "ChatGPT / Codex";
                case "claude-code": return "Claude Code";
                case "desktop": case "claude": case "claude-ai": return "Claude Desktop";
                case "antigravity": return "Antigravity";
                case "gemini": return "Gemini Desktop";
                case "skills": return "Skills";
                default: return Regex.Replace(name, @"\s+\d.*$", "").Replace("-", " ");
            }
        }
        public static string Scope(J set)
        {
            var tracks = new HashSet<string>();
            var bars = new List<int>();
            foreach (var r in set.Rows("records"))
            {
                if (r.ContainsKey("error")) continue;
                var scope = r.Obj("scope");
                foreach (var track in scope.Arr("tracks")) tracks.Add(Convert.ToString(track, CultureInfo.InvariantCulture));
                foreach (var key in new[] { "from", "start", "to" })
                {
                    string position = Convert.ToString(scope.Get(key), CultureInfo.InvariantCulture) ?? "";
                    var fields = position.Split('.');
                    if (int.TryParse(fields[0], out int bar) && bar > 0)
                        bars.Add(key == "to" && (position.EndsWith(".1.1.0") || fields.Length == 1) && bar > 1 ? bar - 1 : bar);
                }
            }
            var parts = new List<string> { Friendly(set.S("client")), string.Join(", ", tracks) };
            if (bars.Count > 0) parts.Add(bars.Min() == bars.Max() ? T("Bar ", "Takt ") + bars.Min() : T("Bars ", "Takte ") + bars.Min() + "–" + bars.Max());
            return string.Join("  ·  ", parts.Where(x => x.Length > 0));
        }

        // Same stamp and FNV variant as fileRevision in source/tools.cpp.
        public static string Revision(string path)
        {
            const ulong seed = 1469598103934665603UL;
            ulong hash = seed;
            using (var stream = File.OpenRead(path))
            {
                long t = File.GetLastWriteTimeUtc(path).ToFileTimeUtc() - 116444736000000000L;
                var buf = new byte[65536];
                int n;
                while ((n = stream.Read(buf, 0, buf.Length)) > 0)
                    for (int i = 0; i < n; i++) hash = unchecked((hash ^ buf[i]) * 1099511628211UL);
                var stamp = FormattableString.Invariant($"{Path.GetFileName(path)}|{stream.Length}|{t / 10000000}.{t % 10000000 * 100}|{hash:x16}");
                hash = seed;
                foreach (byte b in Encoding.UTF8.GetBytes(stamp)) hash = unchecked((hash ^ b) * 1099511628211UL);
                return "rv_" + hash.ToString("x16").Substring(0, 12);
            }
        }
        public static J[] Auditions()
        {
            var path = Path.Combine(Home, "auditions.json");
            if (!File.Exists(path)) return Array.Empty<J>();
            var rows = Json.DeserializeObject(File.ReadAllText(path)) as object[] ?? throw new InvalidDataException();
            return rows.OfType<J>().Where(a => Regex.IsMatch(a.S("id"), "^aud_[a-zA-Z0-9_-]+$") &&
                a.Arr("order").Length >= 2 && a.Arr("order").Distinct().Count() == a.Arr("order").Length &&
                a.Arr("order").All(i => i is int k && k >= 0 && k < a.Rows("takes").Length))
                .OrderByDescending(a => a.S("created")).ToArray();
        }
        public static bool Waiting(J a)
        {
            if (a.ContainsKey("choice") || File.Exists(Path.Combine(Home, "audition-choices", a.S("id") + ".json"))) return false;
            if (!DateTime.TryParse(a.S("created"), out var d) || d < DateTime.Now.AddHours(-12) || d > DateTime.Now.AddMinutes(5)) return false;
            return a.Arr("order").All(i => File.Exists(a.Rows("takes")[(int)i].S("file")));
        }
    }
}
