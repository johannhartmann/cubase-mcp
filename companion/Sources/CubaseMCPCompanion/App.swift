// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar companion of Cubase MCP: optional. Quitting it changes nothing for MCP clients; they talk to the
// extension in Cubase directly. Three places: the menu bar (status, pause, the latest changes to review and take back),
// windows when needed (a blind comparison, the setup) and the settings (assistants, permissions, updates,
// references, troubleshooting).
import AppKit
import CompanionCore
import SwiftUI

@main
struct CompanionApp: App {
    @StateObject private var model = AppModel()

    init() {
        // "Cubase MCP" --snapshot DIR: renders every view in simulated states to PNGs and quits (UI tests)
        let args = CommandLine.arguments
        if let i = args.firstIndex(of: "--snapshot"), i + 1 < args.count {
            Snapshots.render(to: URL(fileURLWithPath: args[i + 1]))
            exit(0)
        }
    }

    var body: some Scene {
        MenuBarExtra {
            MainView().environmentObject(model)
        } label: {
            // the state is in the symbol's shape and in its accessibility label, never in color alone
            menuIcon
                .accessibilityLabel("Cubase MCP: \(StatusText(model: model).title)")
        }
        .menuBarExtraStyle(.window)

        Window(L("Blind comparison"), id: WindowID.audition) {
            AuditionWindow().environmentObject(model)
        }
        .windowResizability(.contentSize)

        Window(L("Set up Cubase MCP"), id: WindowID.setup) {
            SetupWindow().environmentObject(model)
        }
        .windowResizability(.contentSize)

        Settings {
            SettingsView().environmentObject(model)
        }
    }
}

extension CompanionApp {
    /** the logo while all is well; otherwise a symbol whose shape says what is wrong */
    @ViewBuilder var menuIcon: some View {
        if model.menuSymbol == "waveform.circle", let logo = Logo.menuBar {
            Image(nsImage: logo)
        } else {
            Image(systemName: model.menuSymbol)
        }
    }
}

enum Logo {
    /** the logo as a template image for the menu bar (packaging/icons/MenuBar.png and @2x) */
    static let menuBar: NSImage? = {
        guard let img = Bundle.main.image(forResource: "MenuBar") else { return nil }
        img.isTemplate = true
        img.size = NSSize(width: 18, height: 18)
        return img
    }()
}

enum WindowID {
    static let audition = "audition"
    static let setup = "setup"
}

/** the app has no Dock icon: a window it opens must also bring the app forward */
func bringToFront() { NSApp.activate(ignoringOtherApps: true) }
