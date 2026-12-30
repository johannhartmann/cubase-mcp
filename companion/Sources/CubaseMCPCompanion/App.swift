// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// On-demand setup and diagnostics. Project interaction lives in the Cubase editor.
import AppKit
import CompanionCore
import SwiftUI

// The editor may navigate to these two pages. URLs never change permissions.
@MainActor final class CompanionDelegate: NSObject, NSApplicationDelegate {
    lazy var model = AppModel()
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
    func application(_ application: NSApplication, open urls: [URL]) {
        guard let url = urls.first, url.scheme == "cubase-mcp-settings",
              let tab = SettingsTab(rawValue: url.host ?? ""), [.assistants, .troubleshooting].contains(tab) else { return }
        model.requestedTab = tab
        application.windows.first?.makeKeyAndOrderFront(nil)
        application.activate(ignoringOtherApps: true)
    }

}

@main
struct CompanionApp: App {
    @NSApplicationDelegateAdaptor(CompanionDelegate.self) private var delegate
    private var model: AppModel { delegate.model }

    init() {
        // "MCP for Cubase" --snapshot DIR: renders every view in simulated states to PNGs and quits (UI tests)
        let args = CommandLine.arguments
        if let i = args.firstIndex(of: "--snapshot"), i + 1 < args.count {
            Snapshots.render(to: URL(fileURLWithPath: args[i + 1]))
            exit(0)
        }
    }

    var body: some Scene {
        Window("MCP for Cubase", id: "maintenance") {
            SettingsView().environmentObject(model)
                .onAppear { model.refreshAssistants() }
        }
        .windowResizability(.contentSize)
        Window(L("Set up MCP for Cubase"), id: WindowID.setup) {
            SetupWindow().environmentObject(model)
        }
        .windowResizability(.contentSize)
    }
}

struct BrandHeader: View {
    var body: some View {
        HStack(spacing: 7) {
            Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 26, height: 26).accessibilityHidden(true)
            Text("MCP for Cubase").font(.headline)
        }
    }
}

enum WindowID {
    static let setup = "setup"
}

// Bring explicitly opened setup windows forward.
func bringToFront() { NSApp.activate(ignoringOtherApps: true) }
