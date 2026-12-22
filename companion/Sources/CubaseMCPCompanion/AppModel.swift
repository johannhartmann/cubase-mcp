// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The companion's state: polls the extension (read-only cubase_status, list_changes) and listens to its events
// (events/stream: edits by hand and by assistants refresh at once), keeps access.json, runs connection tests,
// comparisons, reverts and the demo. Every call goes through the same MCP endpoint assistants use.
import AppKit
import AVFoundation
import CompanionCore
import Foundation

@MainActor
final class AppModel: ObservableObject {
    let mcp = MCPClient(port: Int(ProcessInfo.processInfo.environment["CUBASE_MCP_PORT"] ?? "") ?? MCPClient.defaultPort)
    let store = ComparisonStore()
    let install = Installation()

    @Published var state: ConnectionState = .cubaseClosed
    @Published var status: JSON = [:]
    @Published var changeSets: [JSON] = []
    @Published var access: AccessFile?
    @Published var accessError: String?
    @Published var comparisons: [Comparison] = []
    @Published var busy: String?          // what is running now (render, revert, demo ...)
    @Published var message: String?      // the last result, for the user
    @Published var testResult: [String] = []
    @Published var release: Release?
    @Published var demoLog: [String] = []
    @Published var handEdits = HandEdits()   // the user's edits in Cubase, from the events
    @Published var eventsConnected = false
    @Published var activity = AssistantActivity() // other clients' successful calls (#38)
    @Published var demoCheckFailed = false         // the empty-project check could not be done: offer Retry (#30)
    @Published var summary: JSON = [:]             // project_summary, for the range choices (#39)
    @Published var selection: JSON?                // get_selection, for the range choices
    @Published var summaryProject = ""             // the project the summary is from
    @Published var auditions: [Audition] = []      // audition_takes, newest first (#51)
    @Published var auditionsError: String?
    @Published var takeRevisions: [String: String] = [:] // each take's render as it is now (re-rendered or missing = changed)
    @Published var assistants: [AssistantConnection] = [] // connect-clients status: what is installed and connected
    @Published var assistantsChecked = false
    @Published var connecting = false
    @Published var connectLog: [String] = []
    let auditionFiles = AuditionFiles()
    private var lastAssistantCheck = Date.distantPast
    private var readOnlyTools: Set<String> = []

    private var streams: [EventStream] = []

    private var timer: Timer?
    private var lastPoll = Date.distantPast

    var projectName: String { (status["project"] as? JSON)?["name"] as? String ?? "" }
    var projectId: String { (status["project"] as? JSON)?["id"] as? String ?? "" }
    var cubaseVersion: String { (status["cubase"] as? JSON)?["version"] as? String ?? "" }
    var extensionVersion: String { status["version"] as? String ?? "" }
    var myMode: String { (status["access"] as? JSON)?["mode"] as? String ?? "" }
    var appVersion: String { Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "dev" }
    /** what assistants may do, kept apart from whether Cubase answers (#38) */
    var effectiveAccess: EffectiveAccess { EffectiveAccess(file: access, error: accessError, client: activity.lastClient) }
    /** the one stdio bridge for the probe, the shown command and the client settings (#36) */
    var bridgeChoice: Installation.BridgeChoice { install.resolveBridge() }
    /** a blind comparison to offer in the menu: waiting for a pick, prepared recently, every take still there
     *  (older ones, for example left by tests, stay under ⋯ > Earlier blind comparisons) */
    var waitingAudition: Audition? {
        auditions.first { a in
            a.isPending && a.isRecent() && (simulated || a.takes.allSatisfy { FileManager.default.fileExists(atPath: $0.file) })
        }
    }

    /** the menu bar symbol: its shape says the state */
    var menuSymbol: String {
        if state.isReady && effectiveAccess.mode == .paused { return "pause.circle" }
        return state.isReady ? "waveform.circle" : state.symbol
    }
    /** a newer extension is installed than the one Cubase loaded: Cubase needs a restart */
    var updateWaiting: (installed: String, loaded: String)? {
        guard !simulated, let i = install.extensionVersion, !extensionVersion.isEmpty, i != extensionVersion, isNewer(i, than: extensionVersion) else { return nil }
        return (i, extensionVersion)
    }
    /** assistants are installed, none is connected and none has answered */
    var noAssistantConnected: Bool {
        assistantsChecked && !activity.verified && !assistants.isEmpty
            && !assistants.contains { $0.state == .connected || $0.state == .plugin }
            && assistants.contains { $0.state == .notConnected }
    }
    /** installed but not connected, and not waved away */
    var newAssistants: [AssistantConnection] {
        guard !noAssistantConnected else { return [] }
        let dismissed = Set(UserDefaults.standard.stringArray(forKey: "dismissedAssistants") ?? [])
        return assistants.filter { $0.state == .notConnected && !dismissed.contains($0.id) }
    }
    func dismissAssistant(_ id: String) {
        var d = UserDefaults.standard.stringArray(forKey: "dismissedAssistants") ?? []
        d.append(id)
        UserDefaults.standard.set(d, forKey: "dismissedAssistants")
        objectWillChange.send()
    }
    /** the comparison whose "before" was kept before this change set, in the open project */
    func comparison(covering changeSet: String) -> Comparison? {
        comparisons.first { c in
            c.projectId == projectId && [.readyToRenderB, .ready, .bFailed, .kept].contains(c.status)
                && (c.revertTargets.contains(changeSet) || c.changeSets.contains(changeSet))
        }
    }
    private var comparing: Bool { comparisons.contains { [.waitingForEdit, .readyToRenderB, .ready, .bFailed].contains($0.status) } }

    /** simulated: no polling, no files read (snapshots of every state, see Snapshots.swift) */
    let simulated: Bool

    init(simulated: Bool) {
        self.simulated = simulated
        if simulated { return }
        loadAccess()
        comparisons = store.all()
        loadAuditions()
        timer = Timer.scheduledTimer(withTimeInterval: 3, repeats: true) { [weak self] _ in
            Task { @MainActor in await self?.poll() }
        }
        Task { await poll() }
        // what changes the change history or what you hear: refresh at once instead of at the next poll
        for name in ["project.edited", "mixer.changed"] {
            let s = EventStream(port: mcp.port, name: name)
            s.start(onEvent: { [weak self] occ in
                Task { @MainActor in
                    guard let self else { return }
                    self.handEdits.ingest(occ)
                    await self.poll()
                }
            }, onConnected: { [weak self, weak s] up in
                let gap = s?.historyGap ?? false
                Task { @MainActor in
                    self?.eventsConnected = up
                    if gap && self?.handEdits.gapAt == nil { self?.handEdits.markGap() } // #34
                }
            })
            streams.append(s)
        }
    }

    convenience init() { self.init(simulated: false) }

    static var cubaseRunning: Bool {
        NSWorkspace.shared.runningApplications.contains { isCubaseBundle($0.bundleIdentifier) }
    }

    func poll() async {
        guard !simulated else { return }
        lastPoll = Date()
        loadAuditions() // files only: also while Cubase is closed
        if Date().timeIntervalSince(lastAssistantCheck) > 120 { refreshAssistants() }
        let running = Self.cubaseRunning
        do {
            let s = try await mcp.call("cubase_status", timeout: 5)
            status = s
            state = deriveState(Observation(cubaseRunning: running, status: s))
            activity.ingest(status: s, project: projectId)
            if state.isReady || state == .noProject {
                // comparisons need every set since A: the extension keeps 100
                changeSets = (try? await mcp.call("list_changes", ["limit": comparing ? 100 : 20], timeout: 5))?["change_sets"] as? [JSON] ?? changeSets
                await observeAssistants()
                await advanceComparisons()
                if state.isReady && summaryProject != projectId { await refreshRange() }
            }
        } catch let e as MCPError {
            status = [:]
            state = deriveState(Observation(cubaseRunning: running, error: e))
        } catch {
            state = deriveState(Observation(cubaseRunning: running, error: .protocolError("\(error)")))
        }
        if state != .ready { markProjectGone() }
    }

    func reconnect() { Task { await poll() } }

    /** diagnostics' call counts minus the companion's own: another client's successful call verifies the setup */
    private func observeAssistants() async {
        if readOnlyTools.isEmpty, let list = try? await mcp.toolList() {
            readOnlyTools = Set(list.filter { (($0["annotations"] as? JSON)?["readOnlyHint"] as? Bool) == true }.compactMap { $0["name"] as? String })
        }
        guard let d = try? await mcp.call("diagnostics", timeout: 5) else { return }
        activity.ingest(diagnostics: d, own: mcp.ownUsage, readOnly: readOnlyTools, project: projectId)
    }

    // --- blind auditions of several takes (#51) ----------------------------------------------------------------
    /** auditions.json as the extension wrote it, with choices written here; published only when something changed,
     *  so the player is not reloaded by the poll */
    func loadAuditions() {
        guard !simulated else { return }
        do {
            let list = try auditionFiles.load()
            if list != auditions { auditions = list }
            auditionsError = nil
        } catch {
            auditionsError = "The auditions cannot be read (\(error)). The extension writes \(auditionFiles.auditions.path)."
        }
        var revs: [String: String] = [:]
        for a in auditions where a.isPending { for t in a.takes { revs[t.file] = renderRevision(t.file) } }
        if revs != takeRevisions { takeRevisions = revs }
    }

    /** the pick, against the takes' renders as they are right now; written where audition_takes reads it */
    func choose(_ id: String, take: Int, ranking: String, notes: String) -> String? {
        guard var a = auditions.first(where: { $0.id == id }) else { return "This audition is gone (the extension keeps the newest 20)." }
        let revs = Dictionary(a.takes.map { ($0.file, renderRevision($0.file)) }, uniquingKeysWith: { x, _ in x })
        do {
            let c = try a.choose(take: take, ranking: a.parseRanking(ranking), notes: notes, currentRevisions: revs,
                                 at: ISO8601DateFormatter().string(from: Date()))
            try auditionFiles.write(c)
            if let i = auditions.firstIndex(where: { $0.id == id }) { auditions[i] = a }
            // let the extension check and take the pick now (a read: audition_takes status merges it); if Cubase is not
            // running or the call is refused, the assistant's next audition_takes call does it
            Task {
                _ = try? await mcp.call("audition_takes", ["action": "status", "audition": id], timeout: 10)
                loadAuditions()
            }
            return nil
        } catch let e as AuditionError {
            return e.description
        } catch {
            return "The choice could not be saved: \(error)"
        }
    }

    // --- connection tests (read-only) ------------------------------------------------------------------------
    func testConnections() {
        busy = L("Checking the connection…")
        testResult = []
        Task {
            var lines: [String] = []
            do {
                let names = try await mcp.toolNames()
                let s = try await mcp.call("cubase_status", timeout: 5)
                let inCubase = (s["cubase"] as? JSON)?["running_in_cubase"] as? Bool ?? false
                lines.append("HTTP \(mcp.url.absoluteString): \(names.count) tools, cubase_status \(inCubase ? "from Cubase" : "not from Cubase")")
            } catch {
                lines.append("HTTP \(mcp.url.absoluteString): \(error)")
            }
            let port = mcp.port
            let choice = bridgeChoice
            if let bridge = choice.bridge {
                let r = await Task.detached { StdioProbe.run(bridge: bridge, port: port) }.value
                lines.append(r.error.map { "stdio bridge \(bridge.path): \($0)" } ?? "stdio bridge \(bridge.path): \(r.tools) tools, cubase_status from Cubase")
            } else {
                lines.append("stdio bridge: \(choice.explanation)")
            }
            testResult = lines
            busy = nil
        }
    }

    // --- access.json -----------------------------------------------------------------------------------------
    func loadAccess() {
        do {
            access = try AccessFile.load() ?? AccessFile()
            accessError = nil
        } catch {
            accessError = "access.json cannot be read (\(error)). Clients may only read until it is fixed; Reset writes a new one."
        }
    }

    func updateAccess(_ change: (inout AccessFile) -> Void) {
        var a = access ?? AccessFile()
        change(&a)
        a.ensureCompanion()
        do {
            try a.save()
            access = a
            accessError = nil
            Task { await poll() }
        } catch {
            accessError = "Could not save access.json: \(error)"
        }
    }

    func resetAccess() {
        var a = AccessFile()
        a.ensureCompanion()
        try? a.save()
        loadAccess()
    }

    /** clients seen in the change history and in access.json, for the client list */
    var knownClients: [String] {
        var names = Set(changeSets.compactMap { $0["client"] as? String }.map { $0.lowercased() })
        for c in access?.clients ?? [] { names.insert(c.name) }
        names.remove(AccessFile.companionClient)
        return names.sorted()
    }

    // --- revert ----------------------------------------------------------------------------------------------
    func revertPlan(_ ids: [String]) async -> [(String, JSON)] {
        var plans: [(String, JSON)] = []
        for id in ids.reversed() { // newest first
            if let p = try? await mcp.call("revert_changes", ["change_set": id]) { plans.append((id, p)) }
        }
        return plans
    }

    /** applies the plans newest first; returns a summary line per set */
    func revert(_ ids: [String]) async -> (lines: [String], complete: Bool) {
        busy = L("Taking back…")
        defer { busy = nil }
        var lines: [String] = []
        var complete = true
        for id in ids.reversed() {
            do {
                let r = try await mcp.call("revert_changes", ["change_set": id, "confirm": true], timeout: 120)
                if r["plan_changed"] as? Bool == true { // #24: nothing applied; the new plan needs a fresh decision
                    lines.append("• " + L("Something changed in the meantime, so nothing was taken back. Look at it again."))
                    complete = false
                    continue
                }
                for item in r["plan"] as? [JSON] ?? [] {
                    let st = item["status"] as? String ?? ""
                    let what = Self.changeWords(item["change"] as? String ?? "")
                    switch st {
                    case "done": lines.append("✓ \(what)")
                    case "conflict": lines.append("– \(what): " + L("left as it is, it was changed again since"))
                    case "unsupported": lines.append("– \(what): " + L("cannot come back"))
                    default: lines.append("• \(what): \(st)" + ((item["why"] as? String).map { " (\($0))" } ?? ""))
                    }
                }
                complete = complete && (r["complete"] as? Bool ?? false)
            } catch {
                lines.append("✗ \(id): \(error)")
                complete = false
            }
        }
        await poll()
        return (lines, complete)
    }

    // --- comparisons (A before, B after) ---------------------------------------------------------------------
    private func history() async -> [JSON]? {
        (try? await mcp.call("list_changes", ["limit": 100], timeout: 10))?["change_sets"] as? [JSON]
    }

    /** the range choices of the open project (#39) */
    func refreshRange() async {
        guard state.isReady, !simulated else { return } // snapshots never contact the extension
        let id = projectId
        if let s = try? await mcp.call("project_summary", ["max_tracks": 500], timeout: 20) {
            summary = s
            summaryProject = id
        }
        selection = try? await mcp.call("get_selection", ["max_notes": 0], timeout: 10)
    }

    /** renders A exactly as previewed: the resolved range, the listed tracks, in the project that was shown */
    func startComparison(_ preview: RenderPreview) {
        guard state.isReady else { message = state.advice; return }
        guard preview.ok, let from = preview.from, let to = preview.to else { message = preview.problems.joined(separator: " "); return }
        let shownProject = summaryProject
        guard shownProject == projectId else { message = "Another project was opened: check the range again."; Task { await refreshRange() }; return }
        busy = L("Keeping the “before”…")
        Task {
            defer { busy = nil }
            do {
                let id = "cmp-" + String(Int(Date().timeIntervalSince1970 * 1000))
                let started = Date()
                let before = await history() ?? []
                var args: JSON = ["from": from, "to": to]
                if !preview.tracks.isEmpty { args["tracks"] = preview.tracks }
                let r = try await mcp.call("export_mix", args, timeout: 900)
                guard let file = r["file"] as? String else { throw MCPError.protocolError("export_mix returned no file") }
                let after = await history() ?? before
                await poll()
                guard projectId == shownProject else { throw MCPError.tool("another project was opened while A was rendering; nothing was kept") }
                let kept = try store.keep(render: file, as: "A", in: id)
                var c = Comparison(id: id, created: started, projectId: shownProject, projectName: preview.project,
                                   from: r["from"] as? String ?? from, to: r["to"] as? String ?? to, tracks: preview.tracks, aFile: kept)
                c.mode = preview.mode
                c.recordA(before: before, after: after)
                c.aMetrics = Metrics(analysis: try await mcp.call("analyze_audio", ["file": kept, "timeline": "none"], timeout: 120))
                if c.aMetrics?.silent == true {
                    c.message = "A is silent. An instrument may still be loading, or the tracks have no sound: check the instruments in Cubase (the demo uses HALion Sonic and Groove Agent SE), then Render A again."
                }
                try store.save(c)
                comparisons = store.all()
                message = c.aMetrics?.silent == true ? c.message : nil
            } catch {
                message = L("The “before” could not be recorded: %@", "\(error)")
            }
        }
    }

    /** a silent A: render the same range again (after checking the instruments) */
    func renderAAgain(_ id: String) {
        guard let c = comparisons.first(where: { $0.id == id }) else { return }
        guard projectId == c.projectId else { message = "Another project is open: A must come from \(c.projectName)."; return }
        let p = RenderPreview(project: c.projectName, from: c.from, to: c.to, tracks: c.tracks, mode: c.mode ?? "whole mix", problems: [])
        deleteComparison(id)
        summaryProject = projectId
        startComparison(p)
    }

    /** waiting comparisons show the change sets since A; a frozen B only gains a list of later sets (#31) */
    private func advanceComparisons() async {
        var changed = false
        for var c in comparisons where c.projectId == projectId {
            var this = false
            switch c.status {
            case .waitingForEdit, .readyToRenderB:
                guard let p = c.pending(changeSets) else { continue }
                if p.included.map(\.id) != c.changeSets {
                    c.changeSets = p.included.map(\.id)
                    c.changeSetNames = p.included.map(\.name)
                    if c.status == .waitingForEdit && !p.included.isEmpty { c.status = .readyToRenderB }
                    this = true
                }
            case .ready, .bFailed:
                if c.updateLater(changeSets) {
                    c.message = "Changes made after B are not in it: render B again to hear them. Revert leaves them alone."
                    this = true
                }
            default: continue
            }
            if this { try? store.save(c); changed = true }
        }
        if changed { comparisons = store.all() }
    }

    private func markProjectGone() {
        guard state == .noProject || state == .cubaseClosed else { return }
        var changed = false
        for var c in comparisons where [.waitingForEdit, .readyToRenderB].contains(c.status) {
            c.status = .projectGone
            c.message = "The project was closed. The renders stay; nothing can be rendered or reverted for it any more."
            try? store.save(c)
            changed = true
        }
        if changed { comparisons = store.all() }
    }

    func renderB(_ id: String) {
        guard var c = comparisons.first(where: { $0.id == id }) else { return }
        guard projectId == c.projectId else { message = "Another project is open: B must come from \(c.projectName)."; return }
        busy = L("Recording the “after”…")
        Task {
            defer { busy = nil }
            let start = await history() ?? changeSets
            do {
                var args: JSON = ["from": c.from, "to": c.to]
                if !c.tracks.isEmpty { args["tracks"] = c.tracks }
                let r = try await mcp.call("export_mix", args, timeout: 900)
                guard let file = r["file"] as? String else { throw MCPError.protocolError("export_mix returned no file") }
                let end = await history() ?? start
                await poll()
                guard projectId == c.projectId else { throw MCPError.tool("another project was opened while B was rendering") }
                let mcp = self.mcp
                try await store.publishB(&c, render: file, decode: { f in
                    let af = try AVAudioFile(forReading: URL(fileURLWithPath: f))
                    guard ABPlayer.read(af) != nil else { throw MCPError.tool("the new B render could not be decoded") }
                }) { f in
                    Metrics(analysis: try await mcp.call("analyze_audio", ["file": f, "timeline": "none"], timeout: 120))
                }
                c.freeze(atStart: start, atEnd: end)
                c.status = .ready
                c.message = nil
            } catch {
                if let b = c.bFile, let rev = c.bRevision {
                    // the previous B stays what you hear, with the change sets frozen for it
                    let at = c.bRenderedAt.map { DateFormatter.localizedString(from: $0, dateStyle: .none, timeStyle: .short) } ?? "earlier"
                    c.bError = "The new B could not be rendered (\(error)). You still hear B revision \(rev) from \(at): it does not contain later changes."
                    c.message = c.bError
                    _ = b
                    if c.status == .bFailed { c.status = .ready }
                } else {
                    c.freeze(atStart: start, atEnd: start, heard: false)
                    c.status = .bFailed
                    c.message = "B could not be rendered: \(error). The edits are still applied: render B again, or review and revert them."
                }
            }
            try? store.save(c)
            comparisons = store.all()
        }
    }

    func keep(_ id: String) {
        guard var c = comparisons.first(where: { $0.id == id }) else { return }
        c.status = .kept
        c.message = "Kept: the project stays as it is now."
        try? store.save(c)
        comparisons = store.all()
    }

    func revertComparison(_ id: String) async -> [String] {
        guard var c = comparisons.first(where: { $0.id == id }) else { return [] }
        guard projectId == c.projectId else { return ["Another project is open: open \(c.projectName) to revert."] }
        let targets = c.revertTargets
        let (lines, complete) = await revert(targets)
        (c.status, c.message) = c.revertOutcome(complete: complete, applied: targets)
        try? store.save(c)
        comparisons = store.all()
        return lines
    }

    func deleteComparison(_ id: String) {
        try? store.remove(id)
        comparisons = store.all()
    }

    // --- assistants: the installer's connect-clients, also after the installation ---------------------------
    static func connectScript() -> URL? {
        [Bundle.main.url(forResource: "connect-clients", withExtension: nil),
         URL(fileURLWithPath: "/Library/Application Support/cubase-mcp/connect-clients")]
            .compactMap { $0 }.first { FileManager.default.isReadableFile(atPath: $0.path) }
    }

    /** runs connect-clients off the main thread; its output lines */
    nonisolated static func runConnect(_ mode: String, script: URL, bridge: URL?) -> [String] {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/bash")
        p.arguments = [script.path, mode]
        var env = ProcessInfo.processInfo.environment
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        // an app started from the Dock has a short PATH: add where the assistants' commands live
        env["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin:\(home)/.local/bin"
        if let bridge { env["CUBASE_MCP_CONNECT_BRIDGE"] = bridge.path }
        p.environment = env
        let out = Pipe()
        p.standardOutput = out
        p.standardError = out
        p.standardInput = FileHandle.nullDevice
        do {
            try p.run()
            let data = out.fileHandleForReading.readDataToEndOfFile()
            p.waitUntilExit()
            return String(decoding: data, as: UTF8.self).split(separator: "\n").map(String.init).filter { !$0.isEmpty }
        } catch {
            return ["Could not run the connect script: \(error.localizedDescription)"]
        }
    }

    /** which assistants are installed and connected (reads only) */
    func refreshAssistants() {
        guard !simulated, let script = Self.connectScript() else { assistantsChecked = !simulated ? true : assistantsChecked; return }
        lastAssistantCheck = Date()
        let bridge = bridgeChoice.bridge
        Task.detached {
            let found = AssistantConnection.parse(Self.runConnect("status", script: script, bridge: bridge).joined(separator: "\n"))
            await MainActor.run {
                self.assistants = found.filter { $0.state != .notInstalled } + found.filter { $0.state == .notInstalled }
                self.assistantsChecked = true
            }
        }
    }

    /** adds Cubase MCP and its skills to every installed assistant that has neither (nothing else is touched) */
    func connectAssistants() {
        guard !simulated, !connecting else { return }
        guard let script = Self.connectScript() else { connectLog = [L("The connect script is missing: install Cubase MCP again.")]; return }
        guard mcp.port == MCPClient.defaultPort else { connectLog = [L("Works with the standard address only: see Troubleshooting.")]; return }
        connecting = true
        connectLog = []
        let bridge = bridgeChoice.bridge
        Task.detached {
            let lines = Self.runConnect("connect", script: script, bridge: bridge).map { $0.replacingOccurrences(of: "cubase-mcp connect: ", with: "") }
            await MainActor.run {
                self.connectLog = lines.isEmpty ? [L("Nothing to do.")] : lines
                self.connecting = false
                self.message = ([L("Connected.")] + lines.filter { $0.contains("did not take") || $0.contains("restart") }).joined(separator: "\n")
                    + "\n" + L("Restart an assistant that was open, so it loads Cubase MCP.")
                self.refreshAssistants()
            }
        }
    }

    func openCubase() {
        let apps = (try? FileManager.default.contentsOfDirectory(atPath: "/Applications")) ?? []
        guard let name = apps.filter({ $0.hasPrefix("Cubase") && $0.hasSuffix(".app") }).sorted().last else {
            message = L("Cubase was not found in Applications."); return
        }
        NSWorkspace.shared.openApplication(at: URL(fileURLWithPath: "/Applications/\(name)"), configuration: NSWorkspace.OpenConfiguration())
    }

    /** the connection test passed over every way it tried */
    var testOK: Bool { !testResult.isEmpty && testResult.allSatisfy { $0.contains(" tools") && !$0.contains("not from Cubase") } }

    /** versions, state and the last check as text, for a bug report (no paths of the user's projects) */
    var diagnosis: String {
        var l = ["Cubase MCP diagnosis", "state: \(state.title)", "Cubase: \(cubaseVersion)", "extension loaded: \(extensionVersion)",
                 "extension installed: \(install.extensionVersion ?? "-")", "companion: \(appVersion)", "endpoint: \(mcp.url.absoluteString)",
                 "access: \(effectiveAccess.summary)", "assistant: \(activity.describe(currentProject: projectId))"]
        l += assistants.map { "assistant \($0.id): \($0.state.rawValue)" }
        l += testResult.map { "check: \($0)" }
        return l.joined(separator: "\n")
    }

    static func changeWords(_ summary: String) -> String {
        let (title, v) = ChangeScope.parse(summary: summary)
        let short = title.replacingOccurrences(of: " …", with: "").trimmingCharacters(in: .whitespaces)
        return [short, v["track"] ?? v["name"]].compactMap { $0 }.joined(separator: " · ")
    }

    // --- updates (#15): only when the user asks; nothing is contacted on its own ------------------------------
    func checkForUpdates() {
        busy = L("Checking for updates…")
        Task {
            defer { busy = nil }
            do {
                var req = URLRequest(url: Release.latestURL)
                req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
                let (data, _) = try await URLSession.shared.data(for: req)
                guard let j = try JSONSerialization.jsonObject(with: data) as? JSON, let r = Release(github: j) else {
                    throw MCPError.protocolError("no release information")
                }
                release = r
            } catch {
                message = "Could not check for updates: \(error)"
            }
        }
    }

    func rollback() {
        do {
            message = try install.rollback(cubaseRunning: Self.cubaseRunning).message
        } catch {
            message = "\(error)"
        }
    }

    // --- demo (#20, #30, #40) ------------------------------------------------------------------------------
    /** checks that the open project is empty (read-only), then builds the demo bound to that project */
    func buildDemo() async {
        guard state.isReady else { message = state.advice; return }
        busy = "Checking that the project is empty"
        demoLog = []
        demoCheckFailed = false
        defer { busy = nil }
        let outcome = await DemoSong.run(with: mcp) { [weak self] step in
            Task { @MainActor in self?.busy = step }
        }
        demoLog = outcome.log
        switch outcome.stopped {
        case nil:
            message = "The demo is ready: press Play in Cubase (the locators are on the chorus). Its edits are grouped as \"\(DemoSong.changeSetName)\". Then try the first prompt below."
        case let .notEmpty(check)?:
            if case .failed = check { demoCheckFailed = true }
            message = check.message
        case let stop?:
            message = "The demo stopped: \(stop). " + outcome.recovery
        }
        await poll()
        await refreshRange()
    }

    /** reads Demo Keys and says whether the first prompt's edit (or its revert) is there */
    func checkDemoKeys() {
        Task {
            do {
                let r = try await mcp.call("get_notes", ["track": DemoSong.prefix + "Keys"], timeout: 20)
                let notes = ((r["parts"] as? [JSON]) ?? []).flatMap { ($0["notes"] as? [JSON]) ?? [] }
                let edited = DemoSong.verifyKeysEdit(notes), original = DemoSong.verifyKeysEdit(notes, edited: false)
                message = edited.ok ? "Edit found: \(edited.detail)" : (original.ok ? "Unchanged: \(original.detail)" : "Neither the edit nor the original: \(edited.detail)")
            } catch {
                message = "Could not read Demo Keys: \(error)"
            }
        }
    }
}
