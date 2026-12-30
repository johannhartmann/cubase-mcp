// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Renders the window in simulated states, light and dark, to PNG files: a look at every state without Cubase, and
// a check that every page lays out. Nothing is read from or written to the user's files.
import AppKit
import AVFoundation
import CompanionCore
import SwiftUI

@MainActor
enum Snapshots {
    /** short tones in a temporary folder, for the blind player fixture (nothing of the user's is read or written) */
    static let tones: URL = {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("cubase-mcp-snapshots", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        for (name, gain, hz) in [("a", 0.4, 110.0), ("b", 0.5, 147.0), ("c", 0.45, 165.0)] {
            let url = dir.appendingPathComponent("\(name).wav")
            guard !FileManager.default.fileExists(atPath: url.path),
                  let fmt = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 2),
                  let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: 48000 * 4),
                  let file = try? AVAudioFile(forWriting: url, settings: fmt.settings) else { continue }
            buf.frameLength = buf.frameCapacity
            for i in 0 ..< Int(buf.frameLength) {
                let t = Double(i) / 48000, beat = t.truncatingRemainder(dividingBy: 0.5)
                let v = Float(gain * exp(-beat * 6) * sin(2 * .pi * hz * t))
                buf.floatChannelData![0][i] = v
                buf.floatChannelData![1][i] = v * 0.9
            }
            try? file.write(from: buf)
        }
        return dir
    }()

    static func model(_ state: ConnectionState) -> AppModel {
        let m = AppModel(simulated: true)
        m.state = state
        if state == .ready || state == .noProject {
            let cubase: JSON = ["version": "16.0.5.174", "running_in_cubase": true]
            let project: JSON = state == .ready ? ["open": true, "name": "Demo Song", "id": "prj_1", "tracks": 5] : ["open": false]
            let access: JSON = ["mode": "full", "client": "cubase mcp companion"]
            m.status = ["version": Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "", "cubase": cubase, "project": project, "access": access]
        }
        m.access = AccessFile(raw: ["default": "assist", "clients": ["claude-code": "full", "old-script": "paused"], "allow": ["run_command"]])
        let records: [JSON] = [["summary": "Set volume, pan … track=Demo Drums volume_db=2.0", "recovery": "restore", "undo_steps": 0],
                               ["summary": "Change notes track=Demo Keys from=9.1.1.0 to=17.1.1.0", "recovery": "undo", "undo_steps": 1],
                               ["summary": "Set channel EQ track=Demo Keys", "recovery": "restore", "undo_steps": 0]]
        let set1: JSON = ["change_set": "cs_3", "name": "Punchier chorus", "client": "claude-code 2.1", "started": "2026-12-15T10:04:11", "status": "finished", "changes": 3, "project": "prj_1", "records": records]
        let set2: JSON = ["change_set": "cs_2", "name": "Write MIDI notes", "client": "claude-code 2.1", "started": "2026-12-15T09:58:02", "status": "reverted", "changes": 1,
                           "records": [["summary": "Write notes track=Demo Bass start=1.1.1.0", "recovery": "delete"]]]
        let set0: JSON = ["change_set": "cs_4", "name": "Wider pads", "client": "codex-mcp-client 0.179.0", "started": "2026-12-15T10:09:30", "status": "finished", "changes": 1, "project": "prj_1",
                          "records": [["summary": "Set stereo width track=Demo Pads", "recovery": "restore"]]]
        m.changeSets = state == .ready ? [set0, set1, set2] : []
        m.handEdits.ingest(["name": "project.edited", "timestamp": "2026-12-15T10:06:40.120Z",
                            "data": ["by": "user", "project": ["id": "prj_1"], "may_conflict_with": ["cs_3"],
                                     "summary": "The user edited \"Demo Song\" in Cubase: Demo Keys (touches change set cs_3)"]])
        m.assistants = [AssistantConnection(id: "codex", label: "Codex and the ChatGPT app", state: .connected),
                        AssistantConnection(id: "claude-code", label: "Claude Code", state: .connected),
                        AssistantConnection(id: "claude-desktop", label: "Claude Desktop", state: .notConnected),
                        AssistantConnection(id: "antigravity", label: "Antigravity and Gemini for Mac", state: .plugin),
                        AssistantConnection(id: "gemini-cli", label: "Gemini CLI", state: .notInstalled)]
        m.assistantsChecked = true
        // a blind audition of three takes, waiting for the pick (short tones, see tones)
        let take: (String, String, Double) -> JSON = { f, l, lufs in
            ["file": tones.appendingPathComponent("\(f).wav").path, "revision": renderRevision(tones.appendingPathComponent("\(f).wav").path), "label": l, "candidate": NSNull(),
             "metrics": ["integrated_lufs": lufs, "true_peak_dbtp": -1.0, "length_s": 8.0, "silent": false]]
        }
        if state == .ready, let au = try? Audition(record: ["id": "aud_5f2c9e01aa", "created": { let f = DateFormatter(); f.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"; return f.string(from: Date().addingTimeInterval(-600)) }(), "blind": true, "revealed": false,
                                           "takes": [take("a", "original", -14), take("b", "var 1", -12), take("c", "var 2", -13)],
                                           "order": [1, 2, 0], "gain_db": [-2.0, -1.0, 0.0],
                                           "level_note": "Matched by turning take 1 down 2.0 dB and take 2 down 1.0 dB.", "votes": [JSON]()]) {
            m.auditions = [au]
        }
        m.testResult = state == .ready ? [ConnectionCheck("HTTP", passed: true, detail: "HTTP: cubase_status"), ConnectionCheck("stdio", passed: true, detail: "stdio: cubase_status")] : []
        return m
    }

    static let samplePlan: [JSON] = [
        ["change": "Set volume, pan … track=Demo Drums volume_db=2.0", "action": "restore the values before the change", "status": "will do"],
        ["change": "Change notes track=Demo Keys", "action": "undo", "status": "will do"],
        ["change": "Set channel EQ track=Demo Keys", "action": "restore the values before the change", "status": "conflict",
         "why": "changed again since (by hand or by another call): the current value is kept"],
    ]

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
        let states: [(String, ConnectionState)] = [("closed", .cubaseClosed), ("inactive", .extensionInactive),
                                                   ("failed", .connectionFailed("internal: x")), ("noproject", .noProject), ("ready", .ready)]
        for (code, _) in Lang.choices where code != "en" && code != "de" {
            Lang.override = code
            precondition(L("Settings") != "Settings", "Missing language " + code)
            checkNavigation()
            shot(SettingsView(fixedTab: .permissions).environmentObject(model(.ready)),
                 dir.appendingPathComponent("settings-permissions-\(code).png"))
        }
        for lang in ["en", "de"] {
            Lang.override = lang
            let sfx = lang == "en" ? "" : "-de"
            for (name, st) in states {
                shot(MainView(fixedRoute: .home).environmentObject(model(st)), dir.appendingPathComponent("menu-\(name)\(sfx).png"))
            }
            shot(MainView(fixedRoute: .home).environmentObject(model(.ready)), dir.appendingPathComponent("menu-ready\(sfx)-dark.png"), dark: true)
            let paused = model(.ready)
            paused.access?.paused = true
            shot(MainView(fixedRoute: .home).environmentObject(paused), dir.appendingPathComponent("menu-paused\(sfx).png"))
            let lonely = model(.ready)
            lonely.assistants = lonely.assistants.map { var a = $0; if a.state != .notInstalled { a.state = .notConnected }; return a }
            lonely.changeSets = []
            shot(MainView(fixedRoute: .home).environmentObject(lonely), dir.appendingPathComponent("menu-noassistant\(sfx).png"))
            for dark in [false, true] {
                let d = dark ? "-dark" : ""
                shot(MainView(fixedRoute: .revertSet("cs_3")).environmentObject(model(.ready)), dir.appendingPathComponent("revert\(sfx)\(d).png"), dark: dark)
            }
            shot(SetupGuide(), dir.appendingPathComponent("guide\(sfx).png"))
            checkNavigation()
            for tab in SettingsTab.allCases {
                shot(SettingsView(fixedTab: tab).environmentObject(model(.ready)), dir.appendingPathComponent("settings-\(tab.rawValue)\(sfx).png"))
            }
            shot(SettingsView(fixedTab: .permissions).environmentObject(model(.ready)), dir.appendingPathComponent("settings-permissions\(sfx)-dark.png"), dark: true)
            for (name, st) in [("start", ConnectionState.cubaseClosed), ("done", .ready)] {
                let m = model(st)
                if st != .ready { m.assistants = m.assistants.map { var a = $0; if a.state != .notInstalled { a.state = .notConnected }; return a } }
                shot(SetupWindow().environmentObject(m), dir.appendingPathComponent("setup-\(name)\(sfx).png"))
            }
            shot(AuditionWindow().environmentObject(model(.ready)), dir.appendingPathComponent("audition\(sfx).png"))
        }
        Lang.override = "en"
        // a long revert result at the menu's width: summed up, scrollable, the buttons below still in view (#39)
        let long = (1...18).map { i in
            i % 3 == 0 ? "– Set volume, pan · A track with a very long name for the menu number \(i): left as it is, it was changed again since"
                       : "✓ Set channel EQ · Keys \(i)"
        }
        shot(RevertLines(lines: long).padding().frame(width: 400), dir.appendingPathComponent("revert-long.png"))
        shot(RevertLines(lines: Array(long.prefix(3))).padding().frame(width: 400), dir.appendingPathComponent("revert-short.png"))
        Lang.override = nil
        print("snapshots in \(dir.path)")
    }

    /** every element VoiceOver and the keyboard reach, "role: label" per line, from the hosted view's accessibility tree */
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
