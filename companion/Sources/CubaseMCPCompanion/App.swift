// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar companion of Cubase MCP: optional. Quitting it changes nothing for MCP clients; they talk to the
// extension in Cubase directly. Three places: the menu bar (status, pause, the latest changes to review and take back),
// windows when needed (a blind comparison, the setup) and the settings (assistants, permissions, updates,
// references, troubleshooting).
import AppKit
import CompanionCore
import SwiftUI

// The editor may navigate to these two pages. URLs never change permissions.
@MainActor final class CompanionDelegate: NSObject, NSApplicationDelegate {
    lazy var model = AppModel()
    private var editorWindow: NSWindow?

    func application(_ application: NSApplication, open urls: [URL]) {
        guard let url = urls.first, url.scheme == "cubase-mcp-settings",
              let tab = SettingsTab(rawValue: url.host ?? ""), [.assistants, .troubleshooting].contains(tab) else { return }
        let window = editorWindow ?? NSWindow(contentRect: NSRect(x: 0, y: 0, width: 758, height: 560),
                                              styleMask: [.titled, .closable, .miniaturizable], backing: .buffered, defer: false)
        window.title = "Cubase MCP"
        window.isReleasedWhenClosed = false
        window.contentViewController = NSHostingController(rootView: SettingsView(initial: tab).environmentObject(model))
        if editorWindow == nil { window.center() }
        editorWindow = window
        model.refreshAssistants()
        window.makeKeyAndOrderFront(nil)
        application.activate(ignoringOtherApps: true)
    }
}

@main
struct CompanionApp: App {
    @NSApplicationDelegateAdaptor(CompanionDelegate.self) private var delegate
    private var model: AppModel { delegate.model }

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
            MenuIdentity(model: model)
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

struct MenuIdentity: View {
    @ObservedObject var model: AppModel
    var body: some View {
        menuIcon.accessibilityLabel("Cubase MCP: \(StatusText(model: model).title)")
    }
    @ViewBuilder var menuIcon: some View {
        HStack(spacing: 2) {
            if let logo = Logo.menuBar { Image(nsImage: logo) }
            else { Image(systemName: "waveform.circle") }
            if model.menuSymbol != "waveform.circle" {
                Image(systemName: model.menuSymbol).font(.caption)
            }
        }
    }
}

struct BrandHeader: View {
    var body: some View {
        HStack(spacing: 7) {
            Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 26, height: 26).accessibilityHidden(true)
            Text("Cubase MCP").font(.headline)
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
