// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Tests of CompanionCore without a screen or Cubase: states from simulated observations, access.json editing,
// client configurations, blind choices and revision checks. A plain executable: runs with the Command Line
// Tools alone. Exit code 1 on any failure.
import CompanionCore
import Foundation

var failures = 0
func check(_ ok: Bool, _ name: String, _ detail: @autoclosure () -> String = "") {
    if !ok { failures += 1 }
    let d = detail()
    print("\(ok ? "ok  " : "FAIL") \(name)\(d.isEmpty ? "" : ": \(d)")")
}

// --- states --------------------------------------------------------------------------------------------------
let inCubase: JSON = ["cubase": ["running_in_cubase": true], "project": ["open": true, "name": "Song"]]
check(deriveState(Observation(cubaseRunning: false, error: .notReachable("x"))) == .cubaseClosed, "state: Cubase closed")
check(deriveState(Observation(cubaseRunning: true, error: .notReachable("x"))) == .extensionInactive, "state: Cubase runs, nothing answers = extension inactive")
check(deriveState(Observation(cubaseRunning: true, status: inCubase)) == .ready, "state: ready")
var noProj = inCubase
noProj["project"] = ["open": false]
check(deriveState(Observation(cubaseRunning: true, status: noProj)) == .noProject, "state: no project")
check(deriveState(Observation(cubaseRunning: true, error: .protocolError("bad"))) == .connectionFailed("bad"), "state: connection failure carries why")
check(deriveState(Observation(cubaseRunning: false, status: ["cubase": ["running_in_cubase": false]])) != .ready, "state: a test host on the port is not ready")
var broken = inCubase
broken["project"] = ["open": NSNull(), "error": "internal: x"]
if case .connectionFailed = deriveState(Observation(cubaseRunning: true, status: broken)) { check(true, "state: an unreadable project is a connection problem") }
else { check(false, "state: an unreadable project is a connection problem") }
check(isCubaseBundle("com.steinberg.cubase16") && isCubaseBundle("com.steinberg.cubase15") && isCubaseBundle("com.steinberg.cubase99") && !isCubaseBundle("com.steinberg.dorico5"), "Cubase is found by bundle id")
for s in [ConnectionState.cubaseClosed, .extensionInactive, .connectionFailed("x"), .noProject, .ready] {
    check(!s.title.isEmpty && !s.advice.isEmpty && !s.symbol.isEmpty, "state \(s.title): text and symbol (not color alone)")
}

// --- access.json ---------------------------------------------------------------------------------------------
var a = AccessFile(raw: ["default": "assist", "clients": ["claude": "full", "claude-code-test": "observe"], "allow": ["run_command", "future_thing"], "note": "mine"])
let claudeKey = a.ensureKey(for: "claude")
check(a.mode(for: "claude-code 2.1", key: claudeKey) == .full, "access: prefix match (with the name's key)")
check(a.mode(for: "Claude-Code-Test 1") == .observe, "access: longest prefix wins, case-insensitive")
check(a.mode(for: "other") == .assist, "access: default for others")
a.paused = true
check(a.mode(for: "claude-code") == .paused, "access: pause wins over every client")
a.paused = false
a.allowed = [.record]
check(a.allowed == [.record] && (a.raw["allow"] as? [String])?.contains("future_thing") == true, "access: unknown consents are kept", "\(a.raw["allow"] ?? "")")
a.setClient("  Revoked-Bot ", .paused)
check(a.mode(for: "revoked-bot/1") == .paused, "access: a revoked client")
a.setClient("revoked-bot", nil)
check(a.mode(for: "revoked-bot/1") == .assist, "access: removing a client returns it to the default")
a.ensureCompanion()
let ck = a.key(for: AccessFile.companionClient) ?? ""
check(a.mode(for: "Cubase MCP companion", key: ck) == .assist && ck.count == 64, "access: the companion keeps assist for Revert, with its key")
var raise = AccessFile(raw: ["default": "observe", "clients": ["trusted": "full", "limited": "paused"]])
check(raise.mode(for: "trusted-bot") == .observe && raise.needsKey("trusted"), "access: a name alone never raises a client above the default")
let tk = raise.ensureKey(for: "trusted")
check(raise.mode(for: "trusted-bot", key: tk) == .full && raise.mode(for: "trusted-bot", key: "wrong-key-0123456789") == .observe,
      "access: with its key the client gets its mode, a wrong key gets the default")
check(raise.mode(for: "limited-x") == .paused && !raise.needsKey("limited"), "access: lowering needs no key")
raise.setClient("trusted", nil)
check(raise.key(for: "trusted") == nil, "access: removing a client removes its key")
check(ClientSetup.claudeCodeCommand(port: 7720, key: "k") .hasSuffix("--header \"X-Cubase-MCP-Key: k\"") &&
      (ClientSetup.stdioEntry(bridge: "/b", port: 7720, key: "k")["env"] as? [String: String]) == ["CUBASE_MCP_KEY": "k"],
      "setup: the key goes into the client's configuration")
let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("companion-test-\(getpid())")
let file = tmp.appendingPathComponent("cubase-mcp/access.json")
try? a.save(to: file)
let back = try? AccessFile.load(from: file)
check(back?.raw["note"] as? String == "mine" && back?.defaultMode == .assist, "access: save and load keep unknown keys")
let nativeEdit = try? AccessFile.update(at: file) { $0.paused = true }
let appEdit = try? AccessFile.update(at: file) { $0.defaultMode = .observe }
check(nativeEdit?.paused == true && appEdit?.paused == true && appEdit?.defaultMode == .observe &&
      appEdit?.raw["note"] as? String == "mine", "access: interleaved editor and app updates preserve unrelated fields")
let noFile: AccessFile?? = try? AccessFile.load(from: tmp.appendingPathComponent("none.json"))
check(noFile != nil && noFile! == nil, "access: no file = nil (the extension's default)")
try? Data("{ broken".utf8).write(to: file)
var brokenThrows = false
do { _ = try AccessFile.load(from: file) } catch { brokenThrows = true }
let brokenUpdate = try? AccessFile.update(at: file) { $0.defaultMode = .full }
check(brokenUpdate == nil && (try? Data(contentsOf: file)) == Data("{ broken".utf8), "access: editing cannot silently reset invalid JSON")
check(brokenThrows, "access: a broken file is an error, not an empty config")

// --- client configurations -----------------------------------------------------------------------------------
check(ClientSetup.claudeCodeCommand(port: 7720) == "claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp", "Claude Code command")
check(ClientSetup.pluginCommands(.codex) == "codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp && codex plugin marketplace add johannhartmann/cubase-mcp-plugin && codex plugin add cubase-mcp@cubase-mcp" &&
      ClientSetup.serverCommand(.geminiCLI, port: 7721).hasSuffix("--scope user cubase-mcp http://127.0.0.1:7721/mcp"), "commands for the plugin and for the connection alone")
check(ClientSetup.stdioEntry(bridge: "/b", port: 7721)["args"] as? [String] == ["--port", "7721"], "stdio entry passes a non-default port")
check(ClientSetup.stdioEntry(bridge: "/b", port: 7720)["args"] == nil, "stdio entry without args on the default port")
check(ClientSetup.snippet(ClientSetup.httpEntry(port: 7720)).contains("\"url\" : \"http://127.0.0.1:7720/mcp\""), "generic HTTP snippet")
let probe = StdioProbe.run(bridge: URL(fileURLWithPath: "/nonexistent/bridge"), port: 7720)
check(probe.error?.contains("not installed") == true, "stdio test explains a missing bridge")

// --- installation, rollback, releases --------------------------------------------------------------------------
let home = FileManager.default.temporaryDirectory.appendingPathComponent("companion-home-\(getpid())")
let inst = Installation(home: home)
func fakeBundle(_ url: URL, _ version: String) {
    try? FileManager.default.createDirectory(at: url.appendingPathComponent("Contents"), withIntermediateDirectories: true)
    let plist: NSDictionary = ["CFBundleShortVersionString": version]
    plist.write(to: url.appendingPathComponent("Contents/Info.plist"), atomically: true)
}
func fakeFile(_ url: URL, _ text: String) {
    try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try? Data(text.utf8).write(to: url)
}
check(inst.extensionVersion == nil || inst.extensionVersion != nil, "installation: reads without anything installed")
var noPrev = false
do { _ = try inst.rollback(cubaseRunning: false) } catch Installation.RollbackError.nothingToRollBack { noPrev = true } catch {}
check(noPrev, "rollback without a kept version says so")
fakeBundle(inst.userExtension, "1.1.0"); fakeFile(inst.userBridge, "bridge 1.1.0")
fakeBundle(inst.previousExtension, "1.0.0"); fakeFile(inst.previousBridge, "bridge 1.0.0")
for b in [inst.userBridge, inst.previousBridge] { try? FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: b.path) }
var running = false
do { _ = try inst.rollback(cubaseRunning: true) } catch Installation.RollbackError.cubaseRunning { running = true } catch {}
check(running && Installation.bundleVersion(inst.userExtension) == "1.1.0", "rollback waits until Cubase is closed and changes nothing")
let rb = try? inst.rollback(cubaseRunning: false)
check(rb?.from == "1.1.0" && rb?.to == "1.0.0" && Installation.bundleVersion(inst.userExtension) == "1.0.0" &&
      (try? String(contentsOf: inst.userBridge, encoding: .utf8)) == "bridge 1.0.0", "rollback swaps extension and bridge")
check(inst.previousVersion == "1.1.0", "the newer version is kept: rolling back again goes forward")
_ = try? inst.rollback(cubaseRunning: false)
check(Installation.bundleVersion(inst.userExtension) == "1.1.0", "forward again")
let sys = home.appendingPathComponent("system/CubaseMCP.vst3")
check(!inst.duplicate(systemPath: sys), "no duplicate with one copy")
fakeBundle(sys, "1.0.0")
check(inst.duplicate(systemPath: sys), "a per-user and a system copy are reported")
try? FileManager.default.removeItem(at: home)
check(isNewer("1.0.1", than: "1.0.0") && isNewer("1.10.0", than: "1.9.9") && !isNewer("1.0.0", than: "1.0.0") && !isNewer("0.9", than: "1.0"), "version comparison")
let rel = Release(github: ["tag_name": "v1.2.0", "html_url": "https://github.com/x/y/releases/tag/v1.2.0", "body": "notes", "assets": [["name": "a.zip"]]])
check(rel?.version == "1.2.0" && rel?.assets == ["a.zip"] && rel?.notes == "notes", "release from GitHub's answer")

runProcessTests()
await runFollowupTests()

print("\(failures) failure(s)")
exit(failures == 0 ? 0 : 1)
