// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar window: one sentence on the state with at most one action, Pause, and the latest changes by
// assistants, each to hear before and after and to take back. Everything else is in the settings.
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
        switch s {
        case .cubaseClosed:
            (title, sentence, symbol, tint) = (L("Cubase is not running"), L("Start Cubase, then your assistant can work with it."), "moon.zzz", .secondary)
            action = (L("Open Cubase"), .openCubase)
        case .extensionInactive:
            (title, sentence, symbol, tint) = (L("Cubase MCP is not switched on"),
                                               L("Switch Cubase MCP on once in Cubase. If Cubase is still starting, wait a moment."), "puzzlepiece.extension", .orange)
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
                (title, sentence, symbol, tint) = (L("Ready"), L("“%@” is open. %@", model.projectName, accessSentence(model.effectiveAccess.mode)), "checkmark.circle", .green)
                action = nil
            }
        }
    }
}

func accessSentence(_ m: AccessMode) -> String {
    switch m {
    case .paused: return L("No assistant can read or change anything right now.")
    case .observe: return L("Assistants can listen, not change.")
    case .assist: return L("Assistants can make changes that can be taken back.")
    case .full: return L("Assistants can change everything.")
    }
}

enum Route: Equatable {
    case home
    case listen(String)           // a comparison
    case revertSet(String)        // a change set
    case revertComparison(String) // the change sets heard in a comparison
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
            case let .listen(id): ListenView(comparisonId: id, go: { route.v = $0 })
            case let .revertSet(id): RevertView(target: .changeSet(id), go: { route.v = $0 })
            case let .revertComparison(id): RevertView(target: .comparison(id), go: { route.v = $0 })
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
            StatusHeader(st: st, act: act)
            if let au = model.waitingAudition {
                Banner(symbol: "square.stack", text: L("A blind comparison with %d takes is waiting for you.", au.takes.count), button: L("Open")) {
                    openWindow(id: WindowID.audition); bringToFront()
                }
            }
            if let a = model.newAssistants.first {
                Banner(symbol: "person.badge.plus", text: L("%@ found. Connect it so it can work with Cubase.", a.label),
                       button: model.connecting ? L("Connecting…") : L("Connect"), disabled: model.connecting) {
                    model.connectAssistants()
                }
            }
            if model.state.isReady && model.effectiveAccess.mode != .paused { BeforeSection(go: go) }
            changes
            if let busy = model.busy {
                HStack { ProgressView().controlSize(.small); Text(busy).font(.callout) }.accessibilityElement(children: .combine)
            }
            if let m = model.message { MessageBox(text: m) { model.message = nil } }
            Divider()
            HStack {
                Button(L("Settings…")) { openSettings(); bringToFront() }.keyboardShortcut(",")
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
            Text(L("LATEST CHANGES")).font(.caption.weight(.semibold)).foregroundStyle(.secondary)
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
            Text(L("When an assistant changes something, it shows up here: to listen to and to take back."))
                .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    func act(_ a: StatusText.Action) {
        switch a {
        case .openCubase: model.openCubase()
        case .showSetup: openWindow(id: WindowID.setup); bringToFront()
        case .retry: model.reconnect()
        case .resume: model.updateAccess { $0.paused = false }
        case .connectAssistants: model.connectAssistants()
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
                    Text(st.sentence).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                .accessibilityElement(children: .combine)
                Spacer(minLength: 4)
                if model.access != nil && model.accessError == nil {
                    Toggle(L("Pause"), isOn: Binding(get: { model.access?.paused ?? false }, set: { v in model.updateAccess { $0.paused = v } }))
                        .toggleStyle(.switch).controlSize(.small)
                        .help(L("Every assistant stops at once. A render that is running is cancelled. Edits already made stay."))
                }
            }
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
            Button(button, action: action).buttonStyle(.borderedProminent).controlSize(.small).disabled(disabled)
        }
        .padding(10)
        .background(Color.accentColor.opacity(0.12), in: RoundedRectangle(cornerRadius: 9))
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

/** the rarely used things of the menu bar: the setup again, the demo song */
struct MoreMenu: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.openWindow) private var openWindow
    var body: some View {
        Menu {
            Button(L("Show the setup")) { openWindow(id: WindowID.setup); bringToFront() }
            Button(L("Build the demo song in this empty project…")) { Task { await model.buildDemo() } }
                .disabled(!model.state.isReady || model.busy != nil)
            if RangeOptions.isDemo(model.summary) {
                Button(L("Check the demo keys")) { model.checkDemoKeys() }
            }
            if !model.auditions.isEmpty && model.auditions.first?.id != model.waitingAudition?.id || model.auditions.count > 1 {
                Button(L("Earlier blind comparisons…")) { openWindow(id: WindowID.audition); bringToFront() }
            }
        } label: {
            Image(systemName: "ellipsis.circle")
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .accessibilityLabel(L("More"))
    }
}

/** one change set: what, who, where; hear it (when a "before" was kept) and take it back */
struct ChangeCard: View {
    @EnvironmentObject var model: AppModel
    let cs: JSON
    let go: (Route) -> Void

    var id: String { cs["change_set"] as? String ?? "" }

    var body: some View {
        let scope = ChangeScope.of(records: cs["records"] as? [JSON] ?? [])
        let status = cs["status"] as? String ?? ""
        let byHand = model.handEdits.touching(id)
        let cmp = model.comparison(covering: id)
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
                Text(L("You edited it yourself afterwards. Taking it back keeps your edits."))
                    .font(.caption).padding(6).frame(maxWidth: .infinity, alignment: .leading)
                    .background(Color.yellow.opacity(0.18), in: RoundedRectangle(cornerRadius: 6))
                    .help(byHand.map(\.summary).joined(separator: "\n"))
            }
            if status != "reverted" {
                HStack(spacing: 8) {
                    if let c = cmp {
                        Button { go(.listen(c.id)) } label: { Label(L("Listen before/after"), systemImage: "play.fill") }
                            .buttonStyle(.borderedProminent).controlSize(.small)
                    }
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

/** before the change: keep a "before" of a range, so the change can be heard against it */
struct BeforeSection: View {
    @EnvironmentObject var model: AppModel
    let go: (Route) -> Void
    @StateObject private var uiRange = Box<String>("")
    @StateObject private var uiFrom = Box<String>("")
    @StateObject private var uiTo = Box<String>("")
    @StateObject private var uiTracks = Box<String>("")
    @StateObject private var uiOpen = Box<Bool>(false)

    var choices: [RangeChoice] { RangeOptions.choices(summary: model.summary, selection: model.selection) }
    var tracks: [String] { uiTracks.v.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty } }
    var chosen: RangeChoice? { choices.first { $0.id == uiRange.v } ?? (uiRange.v == "custom" ? nil : defaultChoice) }
    /** the locators (what a user means by "here"), else a chorus marker, else the first marker */
    var defaultChoice: RangeChoice? {
        choices.first { $0.kind == .locators } ?? choices.first { $0.kind == .selection }
            ?? choices.first { c in ["chorus", "refrain"].contains { c.label.lowercased().hasPrefix($0) } } ?? choices.first
    }
    var preview: RenderPreview {
        RenderPreview.make(project: model.projectName, choice: chosen, typedFrom: uiFrom.v, typedTo: uiTo.v, tracks: tracks, summary: model.summary)
    }

    var body: some View {
        if let w = model.comparisons.first(where: { $0.projectId == model.projectId && $0.status == .waitingForEdit }) {
            HStack(alignment: .top, spacing: 10) {
                Image(systemName: "record.circle").foregroundStyle(Color.accentColor).accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 3) {
                    Text(L("The “before” is kept (%@).", rangeWords(w.from, w.to, w.tracks))).font(.callout.weight(.semibold))
                    Text(w.aMetrics?.silent == true ? L("It is silent: an instrument may still be loading. Check Cubase, then keep it again.")
                                                    : L("Now ask your assistant for the change. Then you can hear both."))
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    HStack {
                        if w.aMetrics?.silent == true { Button(L("Keep again")) { model.renderAAgain(w.id) }.controlSize(.small) }
                        Button(L("Discard")) { model.deleteComparison(w.id) }.controlSize(.small)
                    }
                }
            }
            .padding(10)
            .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 9))
        } else {
            let p = preview
            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text(L("Hear the next change")).font(.callout.weight(.semibold))
                    Spacer()
                    Button(L("Keep “before”")) { model.startComparison(p) }
                        .controlSize(.small).disabled(model.busy != nil || !p.ok)
                        .help(L("Renders this range now, so you can compare it with the result of the next change."))
                }
                Text(L("Keep the “before” first, then ask your assistant.")).font(.caption).foregroundStyle(.secondary)
                HStack {
                    Picker(L("Range"), selection: Binding(get: { chosen?.id ?? "custom" }, set: { uiRange.v = $0 })) {
                        ForEach(choices) { c in Text(rangeLabel(c)).lineLimit(1).truncationMode(.middle).tag(c.id) }
                        Text(L("Other range…")).tag("custom")
                    }
                    .labelsHidden()
                    Button { uiOpen.v.toggle() } label: { Image(systemName: "slider.horizontal.3") }
                        .buttonStyle(.borderless).help(L("Only some tracks")).accessibilityLabel(L("Only some tracks"))
                }
                if chosen == nil {
                    HStack {
                        TextField(L("From bar"), text: $uiFrom.v).accessibilityLabel(L("From bar"))
                        TextField(L("To bar"), text: $uiTo.v).accessibilityLabel(L("To bar"))
                    }
                    .textFieldStyle(.roundedBorder)
                }
                if uiOpen.v || !uiTracks.v.isEmpty {
                    TextField(L("Only these tracks (comma separated)"), text: $uiTracks.v).textFieldStyle(.roundedBorder)
                }
                if !p.ok && (chosen == nil || !p.problems.isEmpty) && !(uiFrom.v.isEmpty && uiTo.v.isEmpty && chosen == nil && choices.isEmpty == false) {
                    ForEach(p.problems, id: \.self) { Text(L($0)).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
                }
            }
            .padding(10)
            .background(Color(nsColor: .controlBackgroundColor).opacity(0.6), in: RoundedRectangle(cornerRadius: 9))
        }
    }

    func rangeLabel(_ c: RangeChoice) -> String {
        let span = barsWords(c.from, c.to)
        switch c.kind {
        case .locators: return L("Between the locators") + " · " + span
        case .selection: return L("Selected parts") + " · " + span
        case .marker: return (c.label.components(separatedBy: " (").first ?? c.label) + " · " + span
        case .custom: return span
        }
    }
}

/** "bars 9–17" from positions */
func barsWords(_ from: String, _ to: String) -> String {
    let a = Int(from.split(separator: ".").first ?? ""), b = Int(to.split(separator: ".").first ?? "")
    guard let a, let b else { return "\(from) – \(to)" }
    return b > a + 1 ? L("bars %d–%d", a, b - 1) : L("bar %d", a)
}

func rangeWords(_ from: String, _ to: String, _ tracks: [String]) -> String {
    barsWords(from, to) + (tracks.isEmpty ? "" : " · " + tracks.joined(separator: ", "))
}
