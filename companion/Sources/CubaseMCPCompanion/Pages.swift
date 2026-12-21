// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The pages of the companion window.
import AppKit
import CompanionCore
import SwiftUI

func copyToPasteboard(_ s: String) {
    NSPasteboard.general.clearContents()
    NSPasteboard.general.setString(s, forType: .string)
}

struct Row: View {
    let label: String
    let value: String
    var body: some View {
        HStack(alignment: .firstTextBaseline) {
            Text(label).foregroundStyle(.secondary).frame(width: 110, alignment: .leading)
            Text(value.isEmpty ? "–" : value).textSelection(.enabled)
        }
        .accessibilityElement(children: .combine)
    }
}

// MARK: Overview (#6)
struct OverviewPage: View {
    @EnvironmentObject var model: AppModel
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Row(label: "Project", value: model.projectName)
            Row(label: "Cubase", value: model.cubaseVersion)
            Row(label: "Extension", value: model.extensionVersion.isEmpty ? (model.install.extensionVersion.map { "\($0) (installed, not loaded)" } ?? "not installed") : model.extensionVersion)
            Row(label: "Companion", value: model.appVersion)
            Row(label: "Connection", value: model.mcp.url.absoluteString)
            // three separate things (#38): Cubase answers (the header), an assistant was seen, what assistants may do
            Row(label: "Assistant", value: model.activity.describe(currentProject: model.projectId))
            Row(label: "Access", value: model.effectiveAccess.summary)
            if let latest = model.changeSets.first {
                Row(label: "Latest change", value: "\(latest["name"] as? String ?? "") – \(latest["client"] as? String ?? "") at \((latest["started"] as? String ?? "").suffix(8))")
            }
            if model.install.duplicate() || model.bridgeChoice.warning {
                Label(model.bridgeChoice.explanation, systemImage: "exclamationmark.triangle").font(.callout).fixedSize(horizontal: false, vertical: true)
            }
            HStack {
                Button("Test connection") { model.testConnections() }
                    .help("Read-only: lists the tools and asks cubase_status, over HTTP and through the stdio bridge.")
            }
            ForEach(model.testResult, id: \.self) { Text($0).font(.callout).textSelection(.enabled) }
        }
    }
}

// MARK: Setup walkthrough (#6)
struct SetupPage: View {
    @EnvironmentObject var model: AppModel

    struct Step: Identifiable {
        let id: Int
        let symbol: String
        let title: String
        let detail: String
        let done: Bool
    }

    var steps: [Step] {
        let installed = model.install.extensionVersion != nil
        let running = model.state != .cubaseClosed
        let active = [.ready, .noProject].contains(model.state)
        return [
            Step(id: 1, symbol: "shippingbox", title: "Install the extension",
                 detail: installed ? "CubaseMCP.vst3 \(model.install.extensionVersion!) is installed." : "Run the installer from the releases page (Updates shows the link).", done: installed),
            Step(id: 2, symbol: "music.note.house", title: "Start Cubase",
                 detail: "Cubase loads extensions when it starts. If it was running during the installation, quit and start it again.", done: running),
            Step(id: 3, symbol: "sidebar.right", title: "Activate Cubase MCP once",
                 detail: "In the project window open the right zone, go to the Project Plug-ins and switch Cubase MCP on. Cubase loads it at every start from then on.", done: active),
            Step(id: 4, symbol: "doc.badge.plus", title: "Open a project",
                 detail: "Any project, or a new empty one for the demo song (Listen).", done: model.state == .ready),
            Step(id: 5, symbol: "link", title: "Connect your assistant",
                 detail: "Connect shows the one step each client needs. Then ask it, read-only: “\(SetupPage.firstCheck)” "
                     + (model.activity.verified ? model.activity.describe(currentProject: model.projectId) : "This step is done when an assistant has answered (the companion's own calls do not count)."),
                 done: model.activity.verified),
        ]
    }

    static let firstCheck = "Which project is open and what sections does it contain? Leave it unchanged."

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            ForEach(steps) { s in
                HStack(alignment: .top, spacing: 10) {
                    Image(systemName: s.done ? "checkmark.circle.fill" : s.symbol)
                        .font(.title3).frame(width: 26)
                        .foregroundStyle(s.done ? Color.green : Color.accentColor)
                        .accessibilityHidden(true)
                    VStack(alignment: .leading, spacing: 2) {
                        Text("\(s.id). \(s.title)").bold()
                        Text(s.detail).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    }
                }
                .accessibilityElement(children: .combine)
                .accessibilityValue(s.done ? "done" : "to do")
            }
            Row(label: "Access now", value: model.effectiveAccess.summary)
            if model.state == .extensionInactive {
                Text("Cubase is running but the extension does not answer on port \(String(model.mcp.port)). Step 3 is the usual reason; a firewall does not matter (only 127.0.0.1 is used).")
                    .font(.callout)
            }
        }
    }
}

// MARK: Activity and Changes (#9, #10)
struct ActivityPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var uiPlan = Box<[(String, JSON)]>([])
    @StateObject private var uiPlanFor = Box<[String]>([])
    @StateObject private var uiResult = Box<[String]>([])

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            if model.changeSets.isEmpty {
                Text("No changes by assistants in this Cubase session yet.").foregroundStyle(.secondary)
            }
            let mine = model.handEdits.recent(in: model.projectId)
            if let gap = model.handEdits.gapNote {
                HStack(alignment: .top) {
                    Text(gap).font(.caption).fixedSize(horizontal: false, vertical: true)
                    Button("OK") { model.handEdits.acknowledgeGap() }.controlSize(.small)
                }
            }
            if !mine.isEmpty {
                Text("Your edits in Cubase").font(.subheadline.bold())
                ForEach(Array(mine.enumerated()), id: \.offset) { _, e in
                    Text("\(e.localTime) · \(e.summary)").font(.caption).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 4) {
                    ForEach(Array(model.changeSets.enumerated()), id: \.offset) { _, s in ChangeSetRow(set: s, onRevert: preview) }
                }
            }
            .frame(maxHeight: 260)
            if !uiPlan.v.isEmpty {
                Divider()
                Text("Revert plan – nothing is changed until you confirm").font(.subheadline.bold())
                ForEach(Array(uiPlan.v.enumerated()), id: \.offset) { _, p in
                    ForEach(Array((p.1["plan"] as? [JSON] ?? []).enumerated()), id: \.offset) { _, item in
                        Text("• \(item["change"] as? String ?? ""): \(item["action"] as? String ?? "") – \(item["status"] as? String ?? "")\((item["why"] as? String).map { " (\($0))" } ?? "")")
                            .font(.callout).fixedSize(horizontal: false, vertical: true)
                    }
                }
                Text("Values you changed by hand since are conflicts and stay as they are. Settings of replaced plug-ins cannot come back; to be safe, save a new version of the project first (File > Save New Version).")
                    .font(.caption).foregroundStyle(.secondary)
                HStack {
                    Button("Revert") {
                        Task { uiResult.v = await model.revert(uiPlanFor.v).lines; uiPlan.v = [] }
                    }.keyboardShortcut(.defaultAction)
                    Button("Cancel") { uiPlan.v = [] }.keyboardShortcut(.cancelAction)
                }
            }
            ForEach(uiResult.v, id: \.self) { Text($0).font(.callout) }
        }
    }

    func preview(_ id: String) {
        Task {
            uiPlanFor.v = [id]
            uiPlan.v = await model.revertPlan([id])
            uiResult.v = []
        }
    }
}

struct ChangeSetRow: View {
    @EnvironmentObject var model: AppModel
    let set: JSON
    let onRevert: (String) -> Void
    @StateObject private var uiOpen = Box<Bool>(false)

    var body: some View {
        let records = set["records"] as? [JSON] ?? []
        let byHand = model.handEdits.touching(set["change_set"] as? String ?? "")
        DisclosureGroup(isExpanded: $uiOpen.v) {
            VStack(alignment: .leading, spacing: 2) {
                ForEach(Array(records.enumerated()), id: \.offset) { _, r in
                    Text("\(r["summary"] as? String ?? "") · \(r["recovery"] as? String ?? "")\((r["undo_steps"] as? Int ?? 0) > 0 ? " · \(r["undo_steps"]!) undo" : "")\(r["error"] != nil ? " · failed" : "")")
                        .font(.caption).textSelection(.enabled)
                }
                if set["status"] as? String != "reverted" {
                    Button("Revert this…") { onRevert(set["change_set"] as? String ?? "") }.controlSize(.small)
                }
            }
        } label: {
            VStack(alignment: .leading, spacing: 1) {
                Text(set["name"] as? String ?? "").bold()
                Text("\(set["client"] as? String ?? "") · \((set["started"] as? String ?? "").suffix(8)) · \(set["changes"] as? Int ?? 0) change(s) · \(set["status"] as? String ?? "")")
                    .font(.caption).foregroundStyle(.secondary)
                if !byHand.isEmpty {
                    Label("Changed by hand in Cubase since (\(byHand.count)×): a revert keeps your edits", systemImage: "hand.raised")
                        .font(.caption).help(byHand.map(\.summary).joined(separator: "\n"))
                }
            }
        }
        .accessibilityElement(children: .contain)
    }
}

// MARK: Access (#8)
struct AccessPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var uiNewClient = Box<String>("")

    var body: some View {
        let a = model.access ?? AccessFile()
        VStack(alignment: .leading, spacing: 8) {
            if let e = model.accessError {
                Label(e, systemImage: "exclamationmark.triangle").font(.callout)
                Button("Reset access.json") { model.resetAccess() }
            }
            Toggle(isOn: Binding(get: { a.paused }, set: { v in model.updateAccess { $0.paused = v } })) {
                VStack(alignment: .leading) {
                    Text("Pause Cubase MCP").bold()
                    Text("Every assistant stops at once. A render that is running is cancelled; Cubase removes the partial file. Edits already made stay.")
                        .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
            .toggleStyle(.switch)
            Picker("Assistants may", selection: Binding(get: { a.defaultMode }, set: { v in model.updateAccess { $0.defaultMode = v } })) {
                ForEach(AccessMode.allCases.filter { $0 != .paused }) { Text($0.label).tag($0) }
            }
            Text(a.defaultMode.explanation).font(.caption).foregroundStyle(.secondary)
            if a.defaultMode == .assist || a.clients.contains(where: { $0.mode == .assist }) {
                Text("In Assist, also allow:").font(.subheadline)
                ForEach(Consent.allCases) { c in
                    Toggle(c.label, isOn: Binding(get: { a.allowed.contains(c) }, set: { on in
                        model.updateAccess { f in if on { f.allowed.insert(c) } else { f.allowed.remove(c) } }
                    }))
                }
            }
            Divider()
            Text("Per assistant").font(.subheadline)
            ForEach(model.knownClients, id: \.self) { name in
                HStack {
                    Text(name).lineLimit(1)
                    Spacer()
                    Picker(name, selection: Binding(get: { a.clients.first { $0.name == name }?.mode.rawValue ?? "default" },
                                                    set: { v in model.updateAccess { $0.setClient(name, AccessMode(rawValue: v)) } })) {
                        Text("Default").tag("default")
                        ForEach(AccessMode.allCases) { Text($0 == .paused ? "Revoked" : $0.label).tag($0.rawValue) }
                    }
                    .labelsHidden().frame(width: 130)
                }
                if a.needsKey(name) {
                    HStack {
                        Text(a.key(for: name) == nil ? "Above the default: counts only with this assistant's key."
                                                     : "Key set: give it to this assistant (Connect page).")
                            .font(.caption).foregroundStyle(.secondary)
                        Spacer()
                        Button(a.key(for: name) == nil ? "Make key" : "Copy key") {
                            var k = ""
                            model.updateAccess { k = $0.ensureKey(for: name) }
                            NSPasteboard.general.clearContents()
                            NSPasteboard.general.setString(k, forType: .string)
                        }
                    }
                }
            }
            HStack {
                TextField("Assistant name (start of its name)", text: $uiNewClient.v)
                Button("Add") { model.updateAccess { $0.setClient(uiNewClient.v, .observe) }; uiNewClient.v = "" }.disabled(uiNewClient.v.isEmpty)
            }
            Text("Saved in ~/Library/Application Support/cubase-mcp/access.json. The extension checks it before every call, for every kind of client; assistants cannot change it. An assistant names itself, so a mode above the default needs its key (an assistant without one gets the default). The companion keeps itself in Assist so Revert works.")
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }
}

// MARK: Connect (#7)
struct ConnectPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var uiNote = Box<String>("")
    @StateObject private var client = Box<ClientSetup.PluginClient>(.claudeCode)
    @StateObject private var uiConnecting = Box<Bool>(false)
    @StateObject private var uiConnectLog = Box<[String]>([])

    var mcpb: URL? { Bundle.main.url(forResource: "cubase-mcp", withExtension: "mcpb") }

    var body: some View {
        let port = model.mcp.port
        let choice = model.bridgeChoice
        VStack(alignment: .leading, spacing: 10) {
            Group {
                Text("Installed assistants").bold()
                Button(uiConnecting.v ? "Connecting…" : "Connect installed assistants") { connectInstalled(bridge: choice.bridge) }
                    .disabled(uiConnecting.v || port != MCPClient.defaultPort)
                Text(port == MCPClient.defaultPort
                     ? "Adds Cubase MCP to Codex and ChatGPT, Antigravity and Gemini for Mac, Gemini CLI, Claude Code and Claude Desktop, as far as they are installed, and links the skills. Assistants that have it already are left alone. Restart them afterwards."
                     : "Works with the standard port 7720 only: use the commands below.")
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                ForEach(uiConnectLog.v, id: \.self) { Text($0).font(.callout).textSelection(.enabled) }
            }
            Group {
                Text("Claude Desktop").bold()
                if mcpb != nil {
                    Button("Install in Claude Desktop…") { installMCPB() }
                    Text("Opens the bundle in Claude Desktop, which asks you to confirm the installation.").font(.caption).foregroundStyle(.secondary)
                }
                Button("Add the bridge to Claude Desktop's configuration") { addToDesktop(port: port) }
                    .disabled(choice.bridge == nil)
                    .help("Adds a 'cubase-mcp' server to claude_desktop_config.json and keeps everything else; a copy of the old file is kept next to it. Restart Claude Desktop afterwards.")
            }
            Group {
                Picker("Assistant", selection: $client.v) {
                    ForEach(ClientSetup.PluginClient.allCases) { Text($0.rawValue).tag($0) }
                }
                let plugin = port == MCPClient.defaultPort ? ClientSetup.pluginCommands(client.v) : nil // the plugin's address is fixed
                if let plugin {
                    CopyBox(text: plugin, hint: "The plugin: the connection and the Agent Skills. Paste into a terminal once." +
                        (client.v == .geminiMac ? " Then use Gemini's Antigravity button (top right), not its normal chat." : ""))
                }
                CopyBox(text: ClientSetup.serverCommand(client.v, port: port), hint: plugin != nil ? "Or the connection alone, without skills" : "Paste into a terminal once.")
            }
            Group {
                Text("Other clients").bold()
                CopyBox(text: ClientSetup.snippet(ClientSetup.httpEntry(port: port)), hint: "Streamable HTTP")
                if let bridge = choice.bridge {
                    CopyBox(text: ClientSetup.snippet(ClientSetup.stdioEntry(bridge: bridge.path, port: port)), hint: "stdio: the bridge as a command")
                }
                Text(choice.explanation).font(.caption).foregroundStyle(choice.warning ? .primary : .secondary).fixedSize(horizontal: false, vertical: true)
                Text("For a mode above the default (Access page), add the assistant's key: the header X-Cubase-MCP-Key for HTTP, or CUBASE_MCP_KEY in the bridge's environment.")
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            Button("Test both connections") { model.testConnections() }
            ForEach(model.testResult, id: \.self) { Text($0).font(.callout).textSelection(.enabled) }
            if !uiNote.v.isEmpty { Text(uiNote.v).font(.callout).fixedSize(horizontal: false, vertical: true) }
            Text("Clients may start before Cubase: the bridge waits and announces the tools once the extension answers.")
                .font(.caption).foregroundStyle(.secondary)
        }
    }

    /** the installer's connect-clients (this app's copy, else the installed one), off the main thread */
    func connectInstalled(bridge: URL?) {
        let candidates = [Bundle.main.url(forResource: "connect-clients", withExtension: nil),
                          URL(fileURLWithPath: "/Library/Application Support/cubase-mcp/connect-clients")]
        guard let script = candidates.compactMap({ $0 }).first(where: { FileManager.default.isReadableFile(atPath: $0.path) }) else {
            uiConnectLog.v = ["The connect script is missing: reinstall Cubase MCP."]; return
        }
        uiConnecting.v = true
        uiConnectLog.v = []
        DispatchQueue.global(qos: .userInitiated).async {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: "/bin/bash")
            p.arguments = [script.path, "connect"]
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
            var lines: [String]
            do {
                try p.run()
                let data = out.fileHandleForReading.readDataToEndOfFile()
                p.waitUntilExit()
                lines = String(decoding: data, as: UTF8.self).split(separator: "\n")
                    .map { $0.replacingOccurrences(of: "cubase-mcp connect: ", with: "") }.filter { !$0.isEmpty }
            } catch {
                lines = ["Could not run the connect script: \(error.localizedDescription)"]
            }
            DispatchQueue.main.async {
                uiConnectLog.v = lines.isEmpty ? ["Nothing to do."] : lines
                uiConnecting.v = false
            }
        }
    }

    func installMCPB() {
        guard let mcpb else { return }
        if let claude = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.anthropic.claudefordesktop") {
            NSWorkspace.shared.open([mcpb], withApplicationAt: claude, configuration: NSWorkspace.OpenConfiguration())
            uiNote.v = "Claude Desktop opened the bundle: confirm the installation there."
        } else {
            uiNote.v = "Claude Desktop is not installed. Use the configuration for other clients instead."
        }
    }

    func addToDesktop(port: Int) {
        let url = ClientSetup.claudeDesktopConfigURL
        let old = try? Data(contentsOf: url)
        guard let bridge = model.bridgeChoice.bridge else { uiNote.v = model.bridgeChoice.explanation; return }
        do {
            let (data, result) = try ClientSetup.merge(config: old, entry: ClientSetup.stdioEntry(bridge: bridge.path, port: port))
            switch result {
            case let .alreadyThere(name): uiNote.v = "Claude Desktop already has Cubase MCP (as '\(name)'). Nothing was changed."
            case .nameTaken: uiNote.v = "Claude Desktop has another server named 'cubase-mcp'. Nothing was changed; rename it or add the bridge by hand."
            case .added:
                try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
                if let old { try old.write(to: url.appendingPathExtension("before-cubase-mcp"), options: .atomic) }
                try data!.write(to: url, options: .atomic)
                uiNote.v = "Added. Quit and start Claude Desktop to load it."
            }
        } catch {
            uiNote.v = "\(error)"
        }
    }
}

struct CopyBox: View {
    let text: String
    let hint: String
    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack(alignment: .top) {
                Text(text).font(.system(.caption, design: .monospaced)).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                Spacer()
                Button { copyToPasteboard(text) } label: { Image(systemName: "doc.on.doc") }
                    .buttonStyle(.borderless).help("Copy").accessibilityLabel("Copy \(hint)")
            }
            .padding(6)
            .background(.quaternary, in: RoundedRectangle(cornerRadius: 5))
            Text(hint).font(.caption2).foregroundStyle(.secondary)
        }
    }
}

// MARK: Updates (#15)
struct UpdatesPage: View {
    @EnvironmentObject var model: AppModel
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Row(label: "Extension", value: model.install.extensionVersion ?? "not installed")
            Row(label: "Loaded in Cubase", value: model.extensionVersion)
            Row(label: "Companion", value: model.appVersion)
            Row(label: "Kept for rollback", value: model.install.previousVersion ?? "none")
            HStack {
                Button("Check for updates") { model.checkForUpdates() }
                    .help("Asks GitHub for the latest release. Nothing is contacted unless you press this.")
                Link("Releases page", destination: URL(string: "https://github.com/johannhartmann/cubase-mcp/releases")!)
            }
            if let r = model.release {
                let installed = model.install.extensionVersion ?? "0"
                Text(isNewer(r.version, than: installed) ? "Version \(r.version) is available." : "You have the latest version (\(installed)).").bold()
                ScrollView { Text(r.notes).font(.caption).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 120)
                if isNewer(r.version, than: installed) {
                    Text(AppModel.cubaseRunning ? "Quit Cubase before installing: the extension is replaced only while Cubase is closed." :
                        "Download the installer from the release page. The current version is kept for a rollback.")
                        .font(.callout)
                    Link("Open release \(r.version)", destination: r.url)
                }
            }
            if model.install.previousVersion != nil {
                Button("Roll back to \(model.install.previousVersion!)") { model.rollback() }
                    .disabled(AppModel.cubaseRunning)
                    .help(AppModel.cubaseRunning ? "Quit Cubase first." : "Swaps the installed and the kept version; again goes forward.")
            }
        }
    }
}
