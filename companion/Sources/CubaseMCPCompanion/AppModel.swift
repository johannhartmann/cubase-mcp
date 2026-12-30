// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The companion's state: polls the extension (read-only cubase_status, list_changes) and listens to its events
// (events/stream: edits by hand and by assistants refresh at once), keeps access.json, runs connection tests,
// blind choices and reverts. Every call goes through the same MCP endpoint assistants use.
import AppKit
import CompanionCore
import Foundation

@MainActor
final class AppModel: ObservableObject {
    let mcp = MCPClient(port: Int(ProcessInfo.processInfo.environment["CUBASE_MCP_PORT"] ?? "") ?? MCPClient.defaultPort)
    let install = Installation()

    @Published var state: ConnectionState = .cubaseClosed
    @Published var status: JSON = [:]
    @Published var changeSets: [JSON] = []
    @Published var access: AccessFile?
    @Published var accessError: String?
    @Published var busy: String?          // what is running now (connection check or revert)
    @Published var message: String?      // the last result, for the user
    @Published var testResult: [ConnectionCheck] = []
    @Published var release: Release?
    @Published var handEdits = HandEdits()   // the user's edits in Cubase, from the events
    @Published var eventsConnected = false
    @Published var activity = AssistantActivity() // other clients' successful calls (#38)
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
    /** A recent blind comparison awaiting a pick, with every take still available. */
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
    /** simulated: no polling, no files read (snapshots of every state, see Snapshots.swift) */
    let simulated: Bool

    init(simulated: Bool) {
        self.simulated = simulated
        if simulated { return }
        loadAccess()
        repairNames()
        timer = Timer.scheduledTimer(withTimeInterval: 3, repeats: true) { [weak self] _ in
            Task { @MainActor in await self?.poll(coalesce: false) }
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

    @Published var nameNotice = ""
    @Published var checkingNames = false

    func repairNames(manual: Bool = false) {
        guard !simulated, !checkingNames else { return }
        checkingNames = true
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        let path = Bundle.main.path(forResource: "migrate-display-name", ofType: "pl")
        Task.detached {
            let result = path.flatMap { try? ProcessRunner.run(executable: URL(fileURLWithPath: "/usr/bin/perl"),
                                                       arguments: [$0, home], timeout: 25) }
            await MainActor.run {
                self.checkingNames = false
                if let result, result.status == 0, !result.timedOut {
                    self.nameNotice = !result.output.isEmpty ? L("Display name updated. A backup was saved.") :
                        (manual ? L("No old display name found.") : "")
                } else if let result, String(decoding: result.output, as: UTF8.self).contains("close Cubase") {
                    self.nameNotice = L("Still seeing Flow MCP Bridge? Quit Cubase, then retry here.")
                } else {
                    self.nameNotice = L("Could not check the display name. Check access to Cubase preferences and the installer log.")
                }
            }
        }
    }

    @Published var requestedTab: SettingsTab?
    convenience init() { self.init(simulated: false) }

    static var cubaseRunning: Bool {
        NSWorkspace.shared.runningApplications.contains { isCubaseBundle($0.bundleIdentifier) }
    }

    private var lastDiagnosticPoll = Date.distantPast
    private var polling = false
    private var pollPending = false
    func poll(coalesce: Bool = true) async {
        guard !simulated else { return }
        if polling { if coalesce { pollPending = true }; return }
        polling = true
        defer {
            polling = false
            if pollPending {
                pollPending = false
                Task { @MainActor [weak self] in await self?.poll() }
            }
        }
        loadAccess() // Include changes made in the native project editor.
        lastPoll = Date()
        await loadAuditions() // files only: also while Cubase is closed
        if Date().timeIntervalSince(lastAssistantCheck) > 120 { refreshAssistants() }
        let running = Self.cubaseRunning
        do {
            let s = try await mcp.call("cubase_status", timeout: 5)
            status = s
            state = deriveState(Observation(cubaseRunning: running, status: s))
            activity.ingest(status: s, project: projectId)
            if state.isReady || state == .noProject {
                changeSets = (try? await mcp.call("list_changes", ["limit": 20], timeout: 5))?["change_sets"] as? [JSON] ?? changeSets
                if Date().timeIntervalSince(lastDiagnosticPoll) >= 120 {
                    lastDiagnosticPoll = Date()
                    await observeAssistants()
                }
            }
        } catch let e as MCPError {
            status = [:]
            state = deriveState(Observation(cubaseRunning: running, error: e))
        } catch {
            state = deriveState(Observation(cubaseRunning: running, error: .protocolError("\(error)")))
        }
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
    private var auditionGeneration = 0
    private var loadingAuditions = false
    @Published private(set) var choosingAudition = false

    func loadAuditions() async {
        guard !simulated, !loadingAuditions, !choosingAudition else { return }
        loadingAuditions = true
        defer { loadingAuditions = false }
        let generation = auditionGeneration
        let files = auditionFiles
        do {
            let (list, revs) = try await Task.detached(priority: .utility) {
                let list = try files.load()
                var revs: [String: String] = [:]
                for a in list where a.isPending {
                    for t in a.takes where revs[t.file] == nil {
                        try Task.checkCancellation()
                        revs[t.file] = renderRevision(t.file)
                    }
                }
                return (list, revs)
            }.value
            guard generation == auditionGeneration, !Task.isCancelled else { return }
            if list != auditions { auditions = list }
            if revs != takeRevisions { takeRevisions = revs }
            auditionsError = nil
        } catch {
            guard generation == auditionGeneration else { return }
            auditionsError = "The auditions cannot be read (\(error)). The extension writes \(auditionFiles.auditions.path)."
        }
    }

    /** Hash and re-read on a worker; no older poll may overwrite a confirmed pick. */
    func choose(_ id: String, take: Int, ranking: String, notes: String) async -> String? {
        guard !choosingAudition else { return "A choice is already being checked." }
        guard let original = auditions.first(where: { $0.id == id }) else { return "This audition is gone (the extension keeps the newest 20)." }
        choosingAudition = true
        auditionGeneration += 1
        defer { choosingAudition = false }
        let files = auditionFiles
        do {
            let chosen = try await Task.detached(priority: .userInitiated) {
                var a = original
                let revs = Dictionary(a.takes.map { ($0.file, renderRevision($0.file)) }, uniquingKeysWith: { x, _ in x })
                // The record may have been replaced while its renders were read.
                guard let current = try files.load().first(where: { $0.id == id }), current == original else {
                    throw MCPError.protocolError("The comparison changed. Refresh it before choosing.")
                }
                let c = try a.choose(take: take, ranking: a.parseRanking(ranking), notes: notes, currentRevisions: revs,
                                     at: ISO8601DateFormatter().string(from: Date()))
                try files.write(c)
                return a
            }.value
            if let i = auditions.firstIndex(where: { $0.id == id }) { auditions[i] = chosen }
            _ = try? await mcp.call("audition_takes", ["action": "status", "audition": id], timeout: 10)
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
            var lines: [ConnectionCheck] = []
            do {
                let names = try await mcp.toolNames()
                let s = try await mcp.call("cubase_status", timeout: 5)
                let inCubase = (s["cubase"] as? JSON)?["running_in_cubase"] as? Bool ?? false
                lines.append(ConnectionCheck("HTTP", passed: !names.isEmpty && inCubase, detail: "HTTP \(mcp.url.absoluteString): \(names.count) tools, cubase_status \(inCubase ? "from Cubase" : "not from Cubase")"))
            } catch {
                lines.append(ConnectionCheck("HTTP", passed: false, detail: "HTTP \(mcp.url.absoluteString): \(error)"))
            }
            let port = mcp.port
            let choice = bridgeChoice
            if let bridge = choice.bridge {
                let r = await Task.detached { StdioProbe.run(bridge: bridge, port: port) }.value
                lines.append(ConnectionCheck("stdio", passed: r.error == nil && r.running && r.tools > 0, detail: r.error.map { "stdio bridge \(bridge.path): \($0)" } ?? "stdio bridge \(bridge.path): \(r.tools) tools, cubase_status from Cubase"))
            } else {
                lines.append(ConnectionCheck("stdio", passed: false, detail: "stdio bridge: \(choice.explanation)"))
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
        do {
            let a = try AccessFile.update { f in
                change(&f)
                f.ensureCompanion()
            }
            access = a
            accessError = nil
            Task { await poll() }
        } catch {
            message = "Could not save access.json: \(error)"
        }
    }

    func resetAccess() {
        var a = AccessFile(raw: ["default": "observe"])
        a.ensureCompanion()
        do {
            try a.save()
            loadAccess()
        } catch { message = error.localizedDescription }
    }

    /** clients seen in the change history and in access.json, for the client list */
    var knownClients: [String] {
        var names = Set(changeSets.compactMap { $0["client"] as? String }.map { $0.lowercased() })
        for c in access?.clients ?? [] { names.insert(c.name) }
        names.remove(AccessFile.companionClient)
        return names.sorted()
    }

    // --- revert ----------------------------------------------------------------------------------------------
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

    // --- assistants: the installer's connect-clients, also after the installation ---------------------------
    static func connectScript() -> URL? {
        [Bundle.main.url(forResource: "connect-clients", withExtension: nil),
         URL(fileURLWithPath: "/Library/Application Support/cubase-mcp/connect-clients")]
            .compactMap { $0 }.first { FileManager.default.isReadableFile(atPath: $0.path) }
    }

    /** which assistants are installed and connected (reads only) */
    func refreshAssistants() {
        guard !simulated, let script = Self.connectScript() else { assistantsChecked = !simulated ? true : assistantsChecked; return }
        lastAssistantCheck = Date()
        let bridge = bridgeChoice.bridge
        Task.detached {
            let found = AssistantConnection.parse(AssistantConnector.run("status", script: script, bridge: bridge).joined(separator: "\n"))
            await MainActor.run {
                self.assistants = found.filter { $0.state != .notInstalled } + found.filter { $0.state == .notInstalled }
                self.assistantsChecked = true
            }
        }
    }

    func connectAssistant(_ assistant: String) {
        guard !simulated, !connecting else { return }
        guard let script = Self.connectScript() else { connectLog = [L("The connect script is missing: install Cubase MCP again.")]; return }
        guard mcp.port == MCPClient.defaultPort else { connectLog = [L("Works with the standard address only: see Troubleshooting.")]; return }
        connecting = true
        connectLog = []
        let bridge = bridgeChoice.bridge
        Task.detached {
            let lines = AssistantConnector.run("connect", script: script, bridge: bridge, assistant: assistant).map { $0.replacingOccurrences(of: "cubase-mcp connect: ", with: "") }
            await MainActor.run {
                self.connectLog = lines.isEmpty ? [L("Nothing to do.")] : lines
                self.connecting = false
                self.message = L("Check the assistant’s status and restart it if it was open.")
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
    var testOK: Bool { ConnectionCheck.allPassed(testResult) }

    /** versions, state and the last check as text, for a bug report (no paths of the user's projects) */
    var diagnosis: String {
        var l = ["Cubase MCP diagnosis", "state: \(state.title)", "Cubase: \(cubaseVersion)", "extension loaded: \(extensionVersion)",
                 "extension installed: \(install.extensionVersion ?? "-")", "companion: \(appVersion)", "endpoint: \(mcp.url.absoluteString)",
                 "access: \(effectiveAccess.summary)", "assistant: \(activity.describe(currentProject: projectId))"]
        l += assistants.map { "assistant \($0.id): \($0.state.rawValue)" }
        l += testResult.map { "check: \($0.detail)" }
        return l.joined(separator: "\n")
    }

    static func changeWords(_ summary: String) -> String {
        summary // legacy revert descriptions are display text, never parsed as fields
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

}
