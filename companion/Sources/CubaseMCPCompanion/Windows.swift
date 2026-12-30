// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The windows the menu bar opens when needed: the setup (until every step is done) and a blind comparison.
import AppKit
import CompanionCore
import SwiftUI

struct SetupWindow: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @Environment(\.openSettings) private var openSettings

    struct Step: Identifiable {
        let id: Int
        let title: String
        let detail: String
        let done: Bool
        var action: (label: String, run: () -> Void)?
    }

    static let firstCheck = "Which project is open and what sections does it contain? Leave it unchanged."

    @StateObject private var guideVisible = Box(false)

    var steps: [Step] {
        let installed = model.install.extensionVersion != nil || model.simulated
        let running = model.state != .cubaseClosed
        let active = [.ready, .noProject].contains(model.state)
        let connected = model.activity.verified || model.assistants.contains { $0.state == .connected || $0.state == .plugin }
        return [
            Step(id: 1, title: L("Cubase MCP is installed"),
                 detail: installed ? L("Everything Cubase needs is in place.") : L("Run the Cubase MCP installer."), done: installed),
            Step(id: 2, title: L("Start Cubase"),
                 detail: L("If Cubase was running during the installation, quit it and start it again."), done: running,
                 action: running ? nil : (L("Open Cubase"), { model.openCubase() })),
            Step(id: 3, title: L("Open a project"),
                 detail: L("Open an empty project first. The Hub alone is not enough."), done: model.state == .ready),
            Step(id: 4, title: L("Switch Cubase MCP on once"),
                 detail: L("In the right zone, choose the puzzle icon, then + Add Extension and Cubase MCP."),
                 done: active),
            Step(id: 5, title: L("Connect your assistant"),
                 detail: connected ? L("Connected. Ask it, for example: “%@”", L(Self.firstCheck))
                                   : L("Choose which assistant to connect in Settings."),
                 done: connected,
                 action: connected ? nil : (model.connecting ? L("Connecting…") : L("Connect assistants"), { model.requestedTab = .assistants; openSettings() })),
        ]
    }

    var body: some View {
        let s = steps
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 12) {
                Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 48, height: 48).accessibilityHidden(true)
                Text(L("Set up Cubase MCP")).font(.title2.bold())
            }
            Text(L("Five steps, once. This window shows only until everything is done."))
                .font(.callout).foregroundStyle(.secondary)
            Label(L("Review permissions before connecting an assistant. Some changes cannot be undone."), systemImage: "hand.raised")
                .font(.callout).padding(10).background(Color.orange.opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
            ForEach(s) { step in
                HStack(alignment: .top, spacing: 12) {
                    Image(systemName: step.done ? "checkmark.circle.fill" : "\(step.id).circle")
                        .font(.title2).frame(width: 28)
                        .foregroundStyle(step.done ? Color.green : Color.accentColor)
                        .accessibilityHidden(true)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(step.title).font(.headline)
                        Text(step.detail).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                            .textSelection(.enabled)
                        if step.id == 4 && !step.done {
                            Button(L("Show the two steps")) { guideVisible.v = true }.controlSize(.small)
                        }
                        if let a = step.action, !step.done {
                            Button(a.label, action: a.run).controlSize(.small).disabled(model.connecting)
                        }
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(8)
                .background(s.first(where: { !$0.done })?.id == step.id ? Color.accentColor.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 9))
                .accessibilityElement(children: .contain)
                .accessibilityValue(step.done ? L("done") : L("to do"))
            }
            ForEach(model.connectLog, id: \.self) { Text($0).font(.caption).foregroundStyle(.secondary) }
            HStack {
                Spacer()
                Button(s.allSatisfy(\.done) ? L("Done") : L("Later")) { dismiss() }.keyboardShortcut(.defaultAction)
            }
        }
        .padding(22)
        .frame(width: 480)
        .sheet(isPresented: $guideVisible.v) {
            VStack {
                SetupGuide()
                Button(L("Done")) { guideVisible.v = false }.keyboardShortcut(.defaultAction)
            }.padding(.bottom)
        }
        .onAppear { model.refreshAssistants() }
    }
}

struct SetupGuide: View {
    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            guide("project", L("1. Open the right zone and select the puzzle icon"), 32, 178)
            guide("extensions", L("2. Add Cubase MCP with the + button"), 108, 94)
        }.padding(20)
    }

    @ViewBuilder func guide(_ name: String, _ label: String, _ top: CGFloat, _ height: CGFloat) -> some View {
        Text(label).font(.headline)
        if let url = Bundle.main.url(forResource: name, withExtension: "jpg"), let image = NSImage(contentsOf: url) {
            Image(nsImage: image).resizable().frame(width: 2560, height: 1348)
                .offset(y: -top).frame(width: 420, height: height, alignment: .topTrailing).clipped()
                .accessibilityLabel(label)
        }
    }
}

struct AuditionWindow: View {
    var body: some View {
        AuditionsPage()
            .padding(20)
            .frame(width: 520)
    }
}
