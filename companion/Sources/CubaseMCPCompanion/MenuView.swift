// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar window: one sentence on the state with at most one action, Pause, and the latest changes by
// assistants, each to review and take back. Everything else is in the settings.
import AppKit
import CompanionCore
import SwiftUI

/** what the header says: the state in one sentence and the one thing to do, if any */
struct StatusText {
    enum Action { case openCubase, showSetup, retry, resume, connectAssistants }
    var title: String
    var sentence: String
    var symbol: String
    var tint: Color
    var action: (label: String, kind: Action)?

    @MainActor init(model: AppModel) {
        let s = model.state
        if model.status["restart_required"] as? Bool == true {
            (title, sentence, symbol, tint) = (L("No connection"), L("Native fault. Restart Cubase before continuing."), "exclamationmark.triangle", .red)
            return
        }
        switch s {
        case .cubaseClosed:
            (title, sentence, symbol, tint) = (L("Cubase is not running"), L("Start Cubase, then your assistant can work with it."), "moon.zzz", .secondary)
            action = (L("Open Cubase"), .openCubase)
        case .extensionInactive:
            (title, sentence, symbol, tint) = (L("No connection"),
                                               L("Check that Cubase MCP is enabled and its local port is available. The extension retries every 10 seconds."), "puzzlepiece.extension", .orange)
            action = (L("Show me how"), .showSetup)
        case let .connectionFailed(why):
            (title, sentence, symbol, tint) = (L("No connection"), L("Cubase MCP answered with an error: %@. If it stays, restart Cubase.", why), "exclamationmark.triangle", .orange)
            action = (L("Try again"), .retry)
        case .noProject:
            (title, sentence, symbol, tint) = (L("No project open"), L("Open a project in Cubase, or create an empty one."), "doc.badge.plus", .secondary)
            action = nil
        case .ready:
            if model.effectiveAccess.mode == .paused {
                (title, sentence, symbol, tint) = (L("Paused"), L("No assistant can read or change anything right now."), "pause.circle", .orange)
                action = model.access?.paused == true ? (L("Resume"), .resume) : nil
            } else if let w = model.updateWaiting {
                (title, sentence, symbol, tint) = (L("Restart Cubase"), L("Cubase MCP %@ is installed, Cubase still uses %@. After a restart the new version is active.", w.installed, w.loaded),
                                                   "arrow.clockwise.circle", .orange)
                action = nil
            } else if model.noAssistantConnected {
                (title, sentence, symbol, tint) = (L("Connect your assistant"), L("“%@” is open, but no assistant is connected yet.", model.projectName),
                                                   "person.badge.plus", .orange)
                action = (model.connecting ? L("Connecting…") : L("Connect assistants"), .connectAssistants)
            } else {
                (title, sentence, symbol, tint) = (L("Ready"), (model.effectiveAccess.mode == .assist && model.access?.allowed.isEmpty == false
                    ? L("Extra permissions active. Some actions cannot be undone.") : accessSentence(model.effectiveAccess.mode)), "checkmark.circle", .green)
                action = nil
            }
        }
    }
}

func accessSentence(_ m: AccessMode) -> String {
    switch m {
    case .paused: return L("No assistant can read or change anything right now.")
    case .observe: return L("Assistants can listen, not change.")
    case .assist: return L("Editing with undo support.")
    case .full: return L("Assistants can change everything.")
    }
}

enum Route: Equatable {
    case home
    case revertSet(String)        // a change set
}

struct MainView: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.openWindow) private var openWindow
    var fixedRoute: Route? = nil // snapshots
    @StateObject private var route = Box<Route>(.home)
    @AppStorage("sawSetup") private var sawSetup = false

    var current: Route { fixedRoute ?? route.v }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            switch current {
            case .home: HomeView(go: { route.v = $0 })
            case let .revertSet(id): RevertView(id: id, go: { route.v = $0 })
            }
        }
        .padding(14)
        .frame(width: 400)
        .onAppear {
            guard fixedRoute == nil else { return }
            model.refreshAssistants()
            // first launch: the setup window until Cubase MCP answered once
            if model.state.isReady || model.state == .noProject { sawSetup = true }
            else if !sawSetup && !model.simulated { openWindow(id: WindowID.setup); bringToFront() }
        }
    }
}

struct HomeView: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.openWindow) private var openWindow
    @Environment(\.openSettings) private var openSettings
    let go: (Route) -> Void
    @StateObject private var uiAll = Box<Bool>(false)

    var body: some View {
        let st = StatusText(model: model)
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                BrandHeader()
                Spacer()
                if model.state.isReady { Text(model.projectName).font(.headline).lineLimit(1).truncationMode(.middle) }
            }
            if !model.nameNotice.isEmpty {
                Banner(symbol: "info.circle", text: model.nameNotice, button: L("Troubleshooting")) {
                    model.requestedTab = .troubleshooting
                    openSettings()
                    bringToFront()
                }
            }
            StatusHeader(st: st, act: act)
                .padding(12)
                .background(Color.primary.opacity(0.045), in: RoundedRectangle(cornerRadius: 10))
            if let au = model.waitingAudition {
                Banner(symbol: "square.stack", text: L("A blind comparison with %d takes is waiting for you.", au.takes.count), button: L("Open")) {
                    openWindow(id: WindowID.audition); bringToFront()
                }
            }
            if let a = model.newAssistants.first {
                Banner(symbol: "person.badge.plus", text: L("%@ found. Connect it so it can work with Cubase.", a.label),
                       button: model.connecting ? L("Connecting…") : L("Connect"), disabled: model.connecting) {
                    model.connectAssistant(a.id)
                }
            }
            changes
            if let busy = model.busy {
                HStack { ProgressView().controlSize(.small); Text(busy).font(.callout) }.accessibilityElement(children: .combine)
            }
            if let m = model.message { MessageBox(text: m) { model.message = nil } }
            Divider()
            HStack {
                Button { openSettings(); bringToFront() } label: { Label(L("Settings…"), systemImage: "gearshape") }.keyboardShortcut(",")
                Spacer()
                MoreMenu()
                Button(L("Quit")) { NSApp.terminate(nil) }.keyboardShortcut("q")
                    .help(L("Assistants stay connected: they talk to Cubase directly."))
            }
            .buttonStyle(.borderless)
        }
    }

    @ViewBuilder var changes: some View {
        let sets = uiAll.v ? model.changeSets : Array(model.changeSets.prefix(3))
        // changes can be heard and taken back only while their project is open
        if !model.changeSets.isEmpty && model.state.isReady {
            Divider()
            Text(L("Latest changes")).font(.headline).accessibilityAddTraits(.isHeader)
            if let gap = model.handEdits.gapNote {
                MessageBox(text: L("Your own edits in Cubase from a while ago could not all be read; “taken back” may keep fewer of them.") + (Lang.german ? "" : " (\(gap))")) {
                    model.handEdits.acknowledgeGap()
                }
            }
            ScrollView {
                VStack(spacing: 8) {
                    ForEach(Array(sets.enumerated()), id: \.offset) { _, s in ChangeCard(cs: s, go: go) }
                }
            }
            .frame(maxHeight: uiAll.v ? 420 : nil)
            .fixedSize(horizontal: false, vertical: !uiAll.v)
            if model.changeSets.count > 3 {
                Button(uiAll.v ? L("Show fewer") : L("All changes of this session (%d)…", model.changeSets.count)) { uiAll.v.toggle() }
                    .buttonStyle(.link).font(.callout)
            }
        } else if model.state.isReady {
            Text(L("When an assistant changes something, it shows up here: to review and to take back."))
                .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    func act(_ a: StatusText.Action) {
        switch a {
        case .openCubase: model.openCubase()
        case .showSetup: openWindow(id: WindowID.setup); bringToFront()
        case .retry: model.reconnect()
        case .resume: model.updateAccess { $0.paused = false }
        case .connectAssistants: model.requestedTab = .assistants; openSettings(); bringToFront()
        }
    }
}

struct StatusHeader: View {
    @EnvironmentObject var model: AppModel
    let st: StatusText
    let act: (StatusText.Action) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .top, spacing: 10) {
                Image(systemName: st.symbol).font(.title2).foregroundStyle(st.tint).accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 2) {
                    Text(st.title).font(.title3.bold())
                }
                .accessibilityElement(children: .combine)
                Spacer(minLength: 4)
                if model.access != nil && model.accessError == nil {
                    Toggle(L("Pause AI"), isOn: Binding(get: { model.access?.paused ?? false }, set: { v in model.updateAccess { $0.paused = v } }))
                        .toggleStyle(.switch).controlSize(.small)
                        .help(L("Every assistant stops at once. A render that is running is cancelled. Edits already made stay."))
                }
            }
            Text(st.sentence).font(.callout).fixedSize(horizontal: false, vertical: true)
            if let a = st.action {
                Button(a.label) { act(a.kind) }.buttonStyle(.borderedProminent).controlSize(.regular)
            }
        }
    }
}

struct Banner: View {
    let symbol: String
    let text: String
    let button: String
    var disabled = false
    let action: () -> Void
    var body: some View {
        HStack(spacing: 10) {
            Image(systemName: symbol).foregroundStyle(Color.accentColor).accessibilityHidden(true)
            Text(text).font(.callout).fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 4)
            Button(button, action: action).buttonStyle(.bordered).controlSize(.small).disabled(disabled)
        }
        .padding(.horizontal, 4)
    }
}

struct MessageBox: View {
    let text: String
    let dismiss: () -> Void
    var body: some View {
        HStack(alignment: .top) {
            Text(text).font(.callout).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
            Spacer()
            Button(action: dismiss) { Image(systemName: "xmark") }.buttonStyle(.borderless).accessibilityLabel(L("Dismiss message"))
        }
        .padding(8)
        .background(.quaternary, in: RoundedRectangle(cornerRadius: 6))
    }
}

/** the rarely used things of the menu bar: the setup again */
struct MoreMenu: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.openWindow) private var openWindow
    var body: some View {
        Menu {
            Button(L("Show the setup")) { openWindow(id: WindowID.setup); bringToFront() }
        } label: {
            Image(systemName: "ellipsis.circle")
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .accessibilityLabel(L("More"))
    }
}

/** one change set: what, who, where; review it and take it back */
struct ChangeCard: View {
    @EnvironmentObject var model: AppModel
    let cs: JSON
    let go: (Route) -> Void

    var id: String { cs["change_set"] as? String ?? "" }

    var body: some View {
        let scope = ChangeScope.of(records: cs["records"] as? [JSON] ?? [])
        let status = cs["status"] as? String ?? ""
        let byHand = model.handEdits.touching(id)
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline) {
                Text(cs["name"] as? String ?? L("Change")).font(.body.weight(.semibold)).lineLimit(2)
                Spacer()
                Text(timeOf(cs["started"] as? String)).font(.caption).foregroundStyle(.secondary)
            }
            Text(([AssistantName.display(cs["client"] as? String ?? "")] + [scope.describe(bars: L("bars"), bar: L("bar"))])
                .filter { !$0.isEmpty }.joined(separator: " · ") + statusSuffix(status))
                .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            if !byHand.isEmpty && status != "reverted" {
                Text(L("You edited it yourself afterwards. Review your later edits before taking this back."))
                    .font(.caption).padding(6).frame(maxWidth: .infinity, alignment: .leading)
                    .background(Color.yellow.opacity(0.18), in: RoundedRectangle(cornerRadius: 6))
                    .help(byHand.map(\.summary).joined(separator: "\n"))
            }
            if status != "reverted" {
                HStack(spacing: 8) {
                    if status != "open" {
                        Button(L("Take back…")) { go(.revertSet(id)) }.controlSize(.small)
                    }
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 9))
        .overlay(RoundedRectangle(cornerRadius: 9).stroke(Color.primary.opacity(0.08)))
        .opacity(status == "reverted" ? 0.65 : 1)
        .accessibilityElement(children: .contain)
    }

    func statusSuffix(_ s: String) -> String {
        switch s {
        case "reverted": return " · " + L("taken back")
        case "partly reverted": return " · " + L("partly taken back")
        case "open": return " · " + L("in progress")
        default: return ""
        }
    }
}

/** "2026-12-15T10:04:11" → "10:04" */
func timeOf(_ iso: String?) -> String {
    guard let s = iso, s.count >= 16 else { return "" }
    return String(s.dropFirst(11).prefix(5))
}
