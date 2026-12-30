// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Settings (⌘,): assistants, permissions, references, updates and, for when something does not work, the
// troubleshooting page with everything technical (versions, addresses, configuration snippets, keys).
import AppKit
import CompanionCore
import SwiftUI
import UniformTypeIdentifiers

enum SettingsTab: String, CaseIterable, Identifiable {
    case assistants, updates, troubleshooting
    var id: String { rawValue }
    var title: String {
        switch self {
        case .assistants: return L("Assistants")
        case .updates: return L("Updates")
        case .troubleshooting: return L("Troubleshooting")
        }
    }
    var symbol: String {
        switch self {
        case .assistants: return "person.2"
        case .updates: return "arrow.down.circle"
        case .troubleshooting: return "stethoscope"
        }
    }
}

// AppKit provides keyboard focus and a named control in the hosted accessibility tree.
private struct SidebarButton: NSViewRepresentable {
    let tab: SettingsTab
    let selected: Bool
    let select: () -> Void

    final class Coordinator: NSObject {
        var action: () -> Void
        init(_ action: @escaping () -> Void) { self.action = action }
        @objc func activate() { action() }
    }

    func makeCoordinator() -> Coordinator { Coordinator(select) }

    func makeNSView(context: Context) -> NSButton {
        let button = NSButton(title: tab.title, target: context.coordinator, action: #selector(Coordinator.activate))
        button.isBordered = false
        button.alignment = .left
        button.imagePosition = .imageLeading
        let icon = NSImage(systemSymbolName: tab.symbol, accessibilityDescription: tab.title)?.copy() as? NSImage
        icon?.accessibilityDescription = tab.title
        button.image = icon
        button.identifier = NSUserInterfaceItemIdentifier("settings." + tab.rawValue)
        button.setAccessibilityLabel(tab.title)
        button.setContentHuggingPriority(.defaultLow, for: .horizontal)
        return button
    }

    func updateNSView(_ button: NSButton, context: Context) {
        context.coordinator.action = select
        button.font = .systemFont(ofSize: 13, weight: selected ? .semibold : .regular)
        button.contentTintColor = .labelColor
        button.state = selected ? .on : .off
        button.setAccessibilitySelected(selected)
    }
}

struct SettingsView: View {
    @EnvironmentObject var model: AppModel
    var fixedTab: SettingsTab? = nil // snapshots
    @StateObject private var tab: Box<SettingsTab>
    init(fixedTab: SettingsTab? = nil, initial: SettingsTab = .assistants) {
        self.fixedTab = fixedTab
        _tab = StateObject(wrappedValue: Box(initial))
    }

    var body: some View {
        let current = fixedTab ?? tab.v
        HStack(alignment: .top, spacing: 0) {
            VStack(alignment: .leading, spacing: 5) {
                BrandHeader().padding(.leading, 7).padding(.bottom, 17)
                ForEach(SettingsTab.allCases) { t in
                    if t == .updates { Divider().padding(.vertical, 8) }
                    SidebarButton(tab: t, selected: current == t) { tab.v = t }
                        .frame(maxWidth: .infinity)
                        .frame(height: 34)
                        .padding(.horizontal, 10)
                        .background(Color.accentColor.opacity(current == t ? 0.16 : 0), in: RoundedRectangle(cornerRadius: 8))
                }
                Spacer(minLength: 20)

            }
            .padding(.horizontal, 12).padding(.vertical, 18)
            .frame(width: 205)
            .background(Color.primary.opacity(0.045))
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 14) {
                    switch current {
                    case .assistants: AssistantsPane(show: { tab.v = $0 })
                    case .updates: UpdatesPane()
                    case .troubleshooting: TroubleshootingPane().onAppear { model.reconnect() }
                    }
                }
                .padding(24)
                .frame(maxWidth: .infinity, alignment: .leading)
            }.id(current)
        }
        .onChange(of: model.requestedTab, initial: true) { _, value in
            if let value { tab.v = value; model.requestedTab = nil }
        }
        .frame(width: 758)
        .frame(minHeight: fixedTab == nil ? 500 : 338)
    }
}

struct PaneSection<Content: View>: View {
    let title: String
    var primary = false
    var note: String? = nil
    @ViewBuilder let content: Content
    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title).font(primary ? .title2.bold() : .headline).accessibilityAddTraits(.isHeader)
            if let note { Text(note).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            content
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

// MARK: Assistants
struct AssistantsPane: View {
    @EnvironmentObject var model: AppModel
    let show: (SettingsTab) -> Void
    @StateObject private var uiNote = Box<String>("")

    private func appIcon(_ id: String) -> NSImage? {
        let names = ["codex": ["Codex", "ChatGPT"], "antigravity": ["Antigravity", "Gemini"],
                     "claude-desktop": ["Claude"]]
        for name in names[id] ?? [] {
            let path = "/Applications/" + name + ".app"
            if FileManager.default.fileExists(atPath: path) { return NSWorkspace.shared.icon(forFile: path) }
        }
        return nil
    }

    var mcpb: URL? { Bundle.main.url(forResource: "cubase-mcp", withExtension: "mcpb") }

    var body: some View {
        PaneSection(title: L("Assistants on this Mac"), primary: true,
                note: L("Choose which apps can work with Cubase. Connecting adds MCP for Cubase and its skills to the selected app.")) {
            VStack(spacing: 0) {
                ForEach(Array(model.assistants.enumerated()), id: \.element.id) { i, a in
                    if i > 0 { Divider() }
                    HStack(spacing: 11) {
                        Group {
                            if !model.simulated, let icon = appIcon(a.id) {
                                Image(nsImage: icon).resizable()
                            } else {
                                Image(systemName: "person.crop.circle").font(.title).foregroundStyle(.secondary)
                            }
                        }
                        .frame(width: 28, height: 28).accessibilityHidden(true)
                        VStack(alignment: .leading, spacing: 3) {
                            Text(Lang.german ? labelDE(a.label) : a.label).fontWeight(.medium)
                            HStack(spacing: 5) {
                                Image(systemName: symbol(a.state)).foregroundStyle(tint(a.state)).accessibilityHidden(true)
                                Text(words(a.state)).foregroundStyle(.secondary)
                            }.font(.callout)
                        }
                        Spacer()
                        if a.state == .notConnected {
                            Button(L("Connect")) { model.connectAssistant(a.id) }
                                .buttonStyle(.borderedProminent)
                                .disabled(model.connecting)
                                .accessibilityLabel(L("Connect %@", Lang.german ? labelDE(a.label) : a.label))
                        }
                    }
                    .padding(.vertical, 9)
                    .accessibilityElement(children: .contain)
                }
                if model.assistants.isEmpty {
                    Text(model.assistantsChecked ? L("No supported assistant was found.") : L("Looking for assistants…"))
                        .foregroundStyle(.secondary).padding(.vertical, 7).frame(maxWidth: .infinity, alignment: .leading)
                }
            }
            .padding(.horizontal, 13)
            .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 10))
            .padding(.vertical, 5)
            HStack {
                Button(L("Check again")) { model.refreshAssistants() }.disabled(model.connecting)
                Spacer()
                Button(L("Another assistant…")) { show(.troubleshooting) }.buttonStyle(.link)
            }
            if !model.connectLog.isEmpty {
                VStack(alignment: .leading, spacing: 2) {
                    ForEach(model.connectLog, id: \.self) { Text($0).font(.caption).foregroundStyle(.secondary).textSelection(.enabled) }
                    Text(L("Restart an assistant that was open, so it loads MCP for Cubase.")).font(.caption.weight(.semibold))
                }
            }
        }
        if mcpb != nil {
            PaneSection(title: "Claude Desktop", note: L("Prefer an extension in Claude Desktop? It asks you to confirm.")) {
                Button(L("Install as a Claude Desktop extension…")) { installMCPB() }
                if !uiNote.v.isEmpty { Text(uiNote.v).font(.callout) }
            }
        }
    }

    func symbol(_ s: AssistantConnection.State) -> String {
        switch s {
        case .connected, .plugin: return "checkmark.circle.fill"
        case .notConnected: return "circle.dashed"
        case .notInstalled: return "minus.circle"
        }
    }
    func tint(_ s: AssistantConnection.State) -> Color {
        switch s {
        case .connected, .plugin: return .green
        case .notConnected: return .orange
        case .notInstalled: return .secondary
        }
    }
    func words(_ s: AssistantConnection.State) -> String {
        switch s {
        case .connected: return L("connected")
        case .plugin: return L("connected (plugin)")
        case .notConnected: return L("not connected")
        case .notInstalled: return L("not installed")
        }
    }
    func labelDE(_ l: String) -> String { l.replacingOccurrences(of: " and ", with: " und ").replacingOccurrences(of: "the ChatGPT app", with: "die ChatGPT-App").replacingOccurrences(of: "for Mac", with: "für Mac") }

    func installMCPB() {
        guard let mcpb else { return }
        if let claude = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.anthropic.claudefordesktop") {
            NSWorkspace.shared.open([mcpb], withApplicationAt: claude, configuration: NSWorkspace.OpenConfiguration())
            uiNote.v = L("Claude Desktop opened it: confirm the installation there.")
        } else {
            uiNote.v = L("Claude Desktop is not installed.")
        }
    }
}

// MARK: Updates (#15)
struct UpdatesPane: View {
    @EnvironmentObject var model: AppModel
    var body: some View {
        let installed = model.install.extensionVersion ?? (model.simulated ? model.extensionVersion : "")
        PaneSection(title: L("MCP for Cubase %@", installed.isEmpty ? "" : installed), primary: true) {
            if let w = model.updateWaiting {
                Label(L("Cubase still uses %@. Restart Cubase to use %@.", w.loaded, w.installed), systemImage: "arrow.clockwise.circle").font(.callout)
            }
            VStack(alignment: .leading, spacing: 8) {
                Button(L("Check for updates")) { model.checkForUpdates() }.buttonStyle(.borderedProminent).disabled(model.busy != nil)
                Text(L("Updates are checked manually.")).font(.caption).foregroundStyle(.secondary)
            }
            if let r = model.release {
                if isNewer(r.version, than: installed.isEmpty ? "0" : installed) {
                    Text(L("Version %@ is available.", r.version)).font(.headline)
                    ScrollView { Text(r.notes).font(.caption).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading) }.frame(maxHeight: 140)
                    Text(AppModel.cubaseRunning ? L("Quit Cubase before you install it.") : L("Download the installer and open it. The current version is kept, so you can go back."))
                        .font(.callout)
                    Link(L("Download version %@", r.version), destination: r.url)
                } else {
                    Label(L("You have the latest version."), systemImage: "checkmark.circle").font(.callout)
                }
            }
        }
        if let prev = model.install.previousVersion {
            Divider().padding(.vertical, 6)
            PaneSection(title: L("Go back"), note: L("The previous version %@ is kept.", prev)) {
                Button(L("Go back to %@", prev)) { model.rollback() }.disabled(AppModel.cubaseRunning)
                if AppModel.cubaseRunning { Text(L("Quit Cubase first.")).font(.caption).foregroundStyle(.secondary) }
            }
        }
    }
}

// MARK: Troubleshooting
struct TroubleshootingPane: View {
    @Environment(\.openWindow) private var openWindow
    @EnvironmentObject var model: AppModel
    @StateObject private var uiClient = Box<ClientSetup.PluginClient>(.claudeCode)
    @StateObject private var uiDetails = Box<Bool>(false)
    @StateObject private var uiOther = Box<Bool>(false)
    @StateObject private var uiNote = Box<String>("")

    var body: some View {
        let port = model.mcp.port
        let choice = model.bridgeChoice
        PaneSection(title: L("Connection status"), primary: true) {
            let status = StatusText(model: model)
            HStack(alignment: .top, spacing: 10) {
                Image(systemName: status.symbol).font(.title2).foregroundStyle(status.tint).accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 4) {
                    Text(status.title).font(.headline)
                    Text(status.sentence).fixedSize(horizontal: false, vertical: true)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(12)
            .background(Color.primary.opacity(0.04), in: RoundedRectangle(cornerRadius: 10))
            if !model.nameNotice.isEmpty { Text(model.nameNotice) }
        }
        PaneSection(title: L("Check the connection"), note: L("Test whether MCP for Cubase responds. Your project stays unchanged.")) {
            HStack {
                Button(L("Check connection")) { model.testConnections() }.buttonStyle(.borderedProminent).disabled(model.busy != nil)
                Button(L("Reconnect")) { model.reconnect() }
                Spacer()
                Button(L("Copy diagnosis")) { copyToPasteboard(model.diagnosis) }
                    .help(L("Versions, state and the check's result as text, for a bug report"))
            }
            if !model.testResult.isEmpty {
                let ok = model.testOK
                Label(ok ? L("MCP for Cubase is reachable. Check your assistant separately.") : L("Open a project, enable MCP for Cubase and check again. See Technical details."),
                      systemImage: ok ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                    .foregroundStyle(.primary)
                    .padding(9).frame(maxWidth: .infinity, alignment: .leading)
                    .background((ok ? Color.green : Color.orange).opacity(0.13), in: RoundedRectangle(cornerRadius: 8))

            }
            if model.install.duplicate() || choice.warning {
                Label(choice.explanation, systemImage: "exclamationmark.triangle").font(.callout).fixedSize(horizontal: false, vertical: true)
            }
        }
        Divider()
        Button(L("Show setup")) { openWindow(id: WindowID.setup) }
        Button(L("Check display name")) { model.repairNames(manual: true) }.disabled(model.checkingNames)
        DisclosureGroup(isExpanded: $uiDetails.v) {
            VStack(alignment: .leading, spacing: 4) {
                ForEach(model.testResult) { Text($0.detail).font(.caption).foregroundStyle(.secondary).textSelection(.enabled) }
                Row(label: L("Project"), value: model.projectName)
                Row(label: "Cubase", value: model.cubaseVersion)
                Row(label: L("In Cubase"), value: model.extensionVersion)
                Row(label: L("Installed"), value: model.install.extensionVersion ?? (model.simulated ? model.extensionVersion : L("not installed")))
                Row(label: L("This app"), value: model.appVersion)
                Row(label: L("Address"), value: model.mcp.url.absoluteString)
                Row(label: L("Assistant"), value: model.activity.describe(currentProject: model.projectId))
                Row(label: L("Permissions"), value: model.effectiveAccess.summary)
                Row(label: L("Bridge"), value: choice.bridge?.path ?? choice.explanation)
            }
            .padding(.top, 6)
        } label: { Text(L("Technical details")).font(.headline) }
        DisclosureGroup(isExpanded: $uiOther.v) {
            VStack(alignment: .leading, spacing: 10) {
                Text(L("For an assistant that MCP for Cubase does not connect by itself: paste one of these where it expects MCP servers."))
                    .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                CopyBox(text: ClientSetup.snippet(ClientSetup.httpEntry(port: port)), hint: L("Over the network on this Mac (Streamable HTTP)"))
                if let bridge = choice.bridge {
                    CopyBox(text: ClientSetup.snippet(ClientSetup.stdioEntry(bridge: bridge.path, port: port)), hint: L("As a program (stdio bridge)"))
                }
                Picker(L("Commands for"), selection: $uiClient.v) {
                    ForEach(ClientSetup.PluginClient.allCases) { Text($0.rawValue).tag($0) }
                }
                if port == MCPClient.defaultPort {
                    let plugin = ClientSetup.pluginCommands(uiClient.v)
                    CopyBox(text: plugin, hint: L("The plugin: connection and skills, in a terminal"))
                }
                CopyBox(text: ClientSetup.serverCommand(uiClient.v, port: port), hint: L("Only the connection, in a terminal"))
                Text(L("For more than the default permission, give the assistant its key: the header X-Cubase-MCP-Key, or CUBASE_MCP_KEY for the bridge."))
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                if !uiNote.v.isEmpty { Text(uiNote.v).font(.callout).fixedSize(horizontal: false, vertical: true) }
            }
            .padding(.top, 6)
        } label: { Text(L("Other assistants")).font(.headline) }
    }


}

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
        .font(.callout)
        .accessibilityElement(children: .combine)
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
                    .buttonStyle(.borderless).help(L("Copy")).accessibilityLabel(L("Copy: %@", hint))
            }
            .padding(6)
            .background(.quaternary, in: RoundedRectangle(cornerRadius: 5))
            Text(hint).font(.caption2).foregroundStyle(.secondary)
        }
    }
}
