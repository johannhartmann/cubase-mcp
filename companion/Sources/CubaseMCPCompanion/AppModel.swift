// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Setup and connection checks run only while explicitly requested.
import AppKit
import CompanionCore
import Foundation

@MainActor
final class AppModel: ObservableObject {
    let mcp = MCPClient(port: Int(ProcessInfo.processInfo.environment["CUBASE_MCP_PORT"] ?? "") ?? MCPClient.defaultPort)
    let install = Installation()

    @Published var state: ConnectionState = .cubaseClosed
    @Published var status: JSON = [:]
    @Published var access: AccessFile?
    @Published var accessError: String?
    @Published var busy: String?          // what is running now (connection check or revert)
    @Published var message: String?      // the last result, for the user
    @Published var testResult: [ConnectionCheck] = []
    @Published var release: Release?
    @Published var activity = AssistantActivity() // other clients' successful calls (#38)
    @Published var assistants: [AssistantConnection] = [] // connect-clients status: what is installed and connected
    @Published var assistantsChecked = false
    @Published var connecting = false
    @Published var connectLog: [String] = []
    private var lastAssistantCheck = Date.distantPast
    private var readOnlyTools: Set<String> = []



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
    /** simulated: no polling, no files read (snapshots of every state, see Snapshots.swift) */
    let simulated: Bool

    init(simulated: Bool) {
        self.simulated = simulated
        if simulated { return }
        loadAccess()
        repairNames()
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
                    self.nameNotice = L("Still seeing the old plug-in name? Quit Cubase, then retry here.")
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
        if Date().timeIntervalSince(lastAssistantCheck) > 120 { refreshAssistants() }
        guard (try? await refreshStatus()) != nil else { return }
        if state.isReady || state == .noProject {
            await observeAssistants()
        }
    }

    // The status banner and the manual connection check use the same host observation.
    private func refreshStatus() async throws -> JSON {
        do {
            let result = try await mcp.call("cubase_status", timeout: 5)
            status = result
            state = deriveState(Observation(cubaseRunning: Self.cubaseRunning, status: result))
            activity.ingest(status: result, project: projectId)
            return result
        } catch {
            status = [:]
            let failure = error as? MCPError ?? .protocolError(String(describing: error))
            state = deriveState(Observation(cubaseRunning: Self.cubaseRunning, error: failure))
            throw error
        }
    }

    func reconnect() {
        guard !simulated else { return }
        testResult = []
        Task { await poll() }
    }

    /** diagnostics' call counts minus the companion's own: another client's successful call verifies the setup */
    private func observeAssistants() async {
        if readOnlyTools.isEmpty, let list = try? await mcp.toolList() {
            readOnlyTools = Set(list.filter { (($0["annotations"] as? JSON)?["readOnlyHint"] as? Bool) == true }.compactMap { $0["name"] as? String })
        }
        guard let d = try? await mcp.call("diagnostics", timeout: 5) else { return }
        activity.ingest(diagnostics: d, own: mcp.ownUsage, readOnly: readOnlyTools, project: projectId)
    }

    // --- connection tests (read-only) ------------------------------------------------------------------------
    func testConnections() {
        busy = L("Checking the connection…")
        testResult = []
        Task {
            var lines: [ConnectionCheck] = []
            do {
                let s = try await refreshStatus()
                let names = try await mcp.toolNames()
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
        guard let script = Self.connectScript() else { connectLog = [L("The connect script is missing: install MCP for Cubase again.")]; return }
        guard mcp.port == MCPClient.defaultPort else { connectLog = [L("Works with the standard address only: see Troubleshooting.")]; return }
        connecting = true
        connectLog = []
        let bridge = bridgeChoice.bridge
        Task.detached {
            let lines = AssistantConnector.run("connect", script: script, bridge: bridge, assistant: assistant).map { $0.replacingOccurrences(of: "MCP for Cubase connect: ", with: "") }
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
        var l = ["MCP for Cubase diagnosis", "state: \(state.title)", "Cubase: \(cubaseVersion)", "extension loaded: \(extensionVersion)",
                 "extension installed: \(install.extensionVersion ?? "-")", "companion: \(appVersion)", "endpoint: \(mcp.url.absoluteString)",
                 "access: \(effectiveAccess.summary)", "assistant: \(activity.describe(currentProject: projectId))"]
        l += assistants.map { "assistant \($0.id): \($0.state.rawValue)" }
        l += testResult.map { "check: \($0.detail)" }
        return l.joined(separator: "\n")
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
