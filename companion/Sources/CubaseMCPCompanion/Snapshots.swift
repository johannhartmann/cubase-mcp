// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Renders the window in simulated states, light and dark, to PNG files: a look at every state without Cubase, and
// a check that every page lays out. Nothing is read from or written to the user's files.
import AppKit
import CompanionCore
import SwiftUI

@MainActor
enum Snapshots {
    static func model(_ state: ConnectionState) -> AppModel {
        let m = AppModel(simulated: true); m.state = state
        m.status = ["connected": true, "project": ["id": "fixture", "name": "Test", "open": true]]
        m.access = AccessFile(raw: ["default": "assist"])
        m.assistants = [AssistantConnection(id: "codex", label: "Codex", state: .connected),
                        AssistantConnection(id: "claude-code", label: "Claude Code", state: .notConnected)]
        m.assistantsChecked = true
        return m
    }

    // Drive the same actions as the live settings window without touching a real access file.
    static func checkNavigation() {
        let host = NSHostingView(rootView: SettingsView().environmentObject(model(.ready)))
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 758, height: 560),
                              styleMask: [.borderless], backing: .buffered, defer: false)
        window.contentView = host
        func buttons(_ view: NSView) -> [NSButton] {
            if let b = view as? NSButton, b.identifier?.rawValue.hasPrefix("settings.") == true { return [b] }
            return view.subviews.flatMap(buttons)
        }
        func settle() {
            RunLoop.current.run(until: Date().addingTimeInterval(0.15))
            host.layoutSubtreeIfNeeded()
        }
        settle()
        for tab in SettingsTab.allCases.reversed() {
            let id = NSUserInterfaceItemIdentifier("settings." + tab.rawValue)
            let controls = buttons(host)
            precondition(controls.count == SettingsTab.allCases.count)
            guard let target = controls.first(where: { $0.identifier == id }) else { fatalError(tab.title) }
            precondition(target.bounds.height >= 28 && target.bounds.width >= target.intrinsicContentSize.width, tab.title)
            target.performClick(nil)
            settle()
            precondition(buttons(host).filter { $0.state == .on }.map { $0.identifier } == [id], tab.title)
        }
    }

    static func render(to dir: URL) {
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        for (code, _) in Lang.choices {
            Lang.override = code
            checkNavigation()
            for tab in SettingsTab.allCases {
                for dark in [false, true] {
                    let name = "settings-" + tab.rawValue + "-" + code + (dark ? "-dark" : "")
                    shot(SettingsView(fixedTab: tab).environmentObject(model(.ready)), dir.appendingPathComponent(name + ".png"), dark: dark)
                }
            }
            shot(SetupGuide(), dir.appendingPathComponent("guide-" + code + ".png"))
            shot(SetupWindow().environmentObject(model(.ready)), dir.appendingPathComponent("setup-" + code + ".png"))
        }
        Lang.override = nil
    }

    static func axLines(_ e: Any, _ out: inout [String], depth: Int = 0) {
        guard depth < 60, let el = e as? NSObject else { return }
        func attr(_ a: NSAccessibility.Attribute) -> Any? { el.accessibilityAttributeValue(a) }
        let role = attr(.role) as? String ?? ""
        let label = attr(.description) as? String ?? ""
        let title = attr(.title) as? String ?? ""
        let name = label.isEmpty ? title : label
        let value = attr(.value).map { "\($0)" } ?? ""
        if !role.isEmpty, !(name.isEmpty && value.isEmpty) { out.append("\(role): \(name.isEmpty ? value : name)") }
        for c in attr(.children) as? [Any] ?? [] { axLines(c, &out, depth: depth + 1) }
    }

    static func shot<V: View>(_ view: V, _ url: URL, dark: Bool = false) {
        let host = NSHostingView(rootView: view
            .environment(\.colorScheme, dark ? .dark : .light)
            .background(Color(nsColor: .windowBackgroundColor)))
        host.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
        let size = host.fittingSize
        host.frame = NSRect(origin: .zero, size: size)
        let window = NSWindow(contentRect: host.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.appearance = host.appearance
        window.contentView = host
        window.backgroundColor = dark ? .windowBackgroundColor : .windowBackgroundColor
        host.layoutSubtreeIfNeeded()
        RunLoop.current.run(until: Date().addingTimeInterval(0.2)) // let SwiftUI finish its first pass
        guard let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds) else { return }
        host.cacheDisplay(in: host.bounds, to: rep)
        try? rep.representation(using: .png, properties: [:])?.write(to: url)
        // Static SwiftUI text is not always in an off-screen AX tree. Check
        // the actual blue logo pixels separately from the sidebar button labels.
        let name = url.lastPathComponent
        if ["menu-ready", "settings-", "setup-"].contains(where: { name.hasPrefix($0) }) {
            var blue = 0
            let scale = CGFloat(rep.pixelsHigh) / max(1, size.height)
            for y in 0..<min(rep.pixelsHigh, Int(52 * scale)) {
                for x in 0..<rep.pixelsWide {
                    guard let c = rep.colorAt(x: x, y: y)?.usingColorSpace(.sRGB) else { continue }
                    if c.blueComponent - c.redComponent > 0.18 && c.greenComponent > c.redComponent {
                        blue += 1
                    }
                }
            }
            precondition(blue > 45, "Missing app mark in " + name)
        }
        if !dark { // what assistive technology reaches on this page (#39): next to the picture
            var lines: [String] = []
            axLines(host, &lines)
            try? (lines.joined(separator: "\n") + "\n").write(to: url.deletingPathExtension().appendingPathExtension("ax.txt"), atomically: true, encoding: .utf8)
        }
    }
}
