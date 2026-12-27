// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The windows the menu bar opens when needed: the setup (until every step is done) and a blind comparison.
import AppKit
import CompanionCore
import SwiftUI

struct SetupWindow: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.dismiss) private var dismiss

    struct Step: Identifiable {
        let id: Int
        let title: String
        let detail: String
        let done: Bool
        var action: (label: String, run: () -> Void)?
    }

    static let firstCheck = "Which project is open and what sections does it contain? Leave it unchanged."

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
            Step(id: 3, title: L("Switch Cubase MCP on once"),
                 detail: L("In Cubase, open the right zone of the project window, go to Project Plug-ins and switch Cubase MCP on. From then on Cubase starts it by itself."),
                 done: active),
            Step(id: 4, title: L("Open a project"),
                 detail: L("Open the project you want your assistant to work on."), done: model.state == .ready),
            Step(id: 5, title: L("Connect your assistant"),
                 detail: connected ? L("Connected. Ask it, for example: “%@”", L(Self.firstCheck))
                                   : L("Cubase MCP adds itself to the assistants installed on this Mac."),
                 done: connected,
                 action: connected ? nil : (model.connecting ? L("Connecting…") : L("Connect assistants"), { model.connectAssistants() })),
        ]
    }

    var body: some View {
        let s = steps
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 12) {
                Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 48, height: 48).accessibilityHidden(true)
                Text(L("Set up Cubase MCP")).font(.title2.bold())
            }
            Text(L("Five steps, once. This window shows only until everything is done."))
                .font(.callout).foregroundStyle(.secondary)
            Text(L("New installs let assistants change your project with a way back. Review access in Settings > Permissions.")).font(.caption).foregroundStyle(.secondary)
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
                        if let a = step.action, !step.done {
                            Button(a.label, action: a.run).controlSize(.small).disabled(model.connecting)
                        }
                    }
                }
                .opacity(step.done || s.first(where: { !$0.done })?.id == step.id ? 1 : 0.55)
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
        .onAppear { model.refreshAssistants() }
    }
}

struct AuditionWindow: View {
    var body: some View {
        AuditionsPage()
            .padding(20)
            .frame(width: 520)
    }
}
