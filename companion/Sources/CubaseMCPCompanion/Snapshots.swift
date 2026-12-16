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
        let m = AppModel(simulated: true)
        m.state = state
        if state == .ready || state == .noProject {
            let cubase: JSON = ["version": "16.0.5.174", "running_in_cubase": true]
            let project: JSON = state == .ready ? ["open": true, "name": "Demo Song", "id": "prj_1", "tracks": 5] : ["open": false]
            let access: JSON = ["mode": "full", "client": "cubase mcp companion"]
            m.status = ["version": "1.0.0", "cubase": cubase, "project": project, "access": access]
        }
        m.access = AccessFile(raw: ["default": "assist", "clients": ["claude-code": "full", "old-script": "paused"], "allow": ["run_command"]])
        let records: [JSON] = [["summary": "Set volume, pan … track=Drums volume_db=2.0", "recovery": "restore", "undo_steps": 0],
                               ["summary": "Change notes track=Keys", "recovery": "undo", "undo_steps": 1],
                               ["summary": "Set channel EQ track=Keys", "recovery": "restore", "undo_steps": 0]]
        let set1: JSON = ["change_set": "cs_3", "name": "Punchier chorus", "client": "claude-code 2.1", "started": "2026-12-15T10:04:11", "status": "finished", "changes": 3, "project": "prj_1", "records": records]
        let set2: JSON = ["change_set": "cs_2", "name": "Write MIDI notes", "client": "claude-code 2.1", "started": "2026-12-15T09:58:02", "status": "reverted", "changes": 1, "records": [JSON]()]
        m.changeSets = [set1, set2]
        m.handEdits.ingest(["name": "project.edited", "timestamp": "2026-12-15T10:06:40.120Z",
                            "data": ["by": "user", "project": ["id": "prj_1"], "may_conflict_with": ["cs_3"],
                                     "summary": "The user edited \"Demo Song\" in Cubase: Demo Keys (touches change set cs_3)"]])
        var c = Comparison(id: "cmp-1", created: Date(), projectId: "prj_1", projectName: "Demo Song", from: "9.1.1.0", to: "17.1.1.0", tracks: [], aFile: "/nonexistent/A.wav")
        c.aMetrics = Metrics(lufs: -14.2, truePeak: -1.1, lra: 4.0, correlation: 0.82, seconds: 20, sampleRate: 48000)
        c.bMetrics = Metrics(lufs: -12.9, truePeak: -0.4, lra: 3.1, correlation: 0.79, seconds: 20, sampleRate: 48000)
        c.changeSets = ["cs_3"]
        c.changeSetNames = ["Punchier chorus"]
        c.status = .readyToRenderB
        m.comparisons = [c]
        m.summary = ["sections": ["known": true, "list": ["count": 3, "items": [
            ["name": "Intro", "pos": "1.1.1.0", "end": "5.1.1.0"], ["name": "Verse", "pos": "5.1.1.0", "end": "9.1.1.0"],
            ["name": "Refrain with a long name for the popover", "pos": "9.1.1.0", "end": "17.1.1.0"]]]],
            "locators": ["left": "9.1.1.0", "right": "17.1.1.0"],
            "tracks": ["list": ["items": [["name": "Demo Keys"], ["name": "Demo Bass"], ["name": "Demo Drums"]]]]]
        m.summaryProject = "prj_1"
        // a blind audition of three takes, waiting for the pick (the files do not exist: the page explains that)
        let take: (String, String, Double) -> JSON = { f, l, lufs in
            ["file": "/nonexistent/\(f).wav", "revision": "rv_\(f)", "label": l, "candidate": NSNull(),
             "metrics": ["integrated_lufs": lufs, "true_peak_dbtp": -1.0, "length_s": 8.0, "silent": false]]
        }
        if let au = try? Audition(record: ["id": "aud_5f2c9e01aa", "created": "2026-12-16T10:04:11", "blind": true, "revealed": false,
                                           "takes": [take("a", "original", -14), take("b", "var 1", -12), take("c", "var 2", -13)],
                                           "order": [1, 2, 0], "gain_db": [-2.0, -1.0, 0.0],
                                           "level_note": "Matched by turning take 1 down 2.0 dB and take 2 down 1.0 dB.", "votes": [JSON]()]) {
            m.auditions = [au]
        }
        m.testResult = state == .ready ? ["HTTP http://127.0.0.1:7720/mcp: 63 tools, cubase_status from Cubase", "stdio bridge: 63 tools, cubase_status from Cubase"] : []
        return m
    }

    static func render(to dir: URL) {
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let states: [(String, ConnectionState)] = [("closed", .cubaseClosed), ("inactive", .extensionInactive),
                                                   ("failed", .connectionFailed("internal: x")), ("noproject", .noProject), ("ready", .ready)]
        for (name, st) in states {
            shot(MainView(fixedPage: st == .ready ? .overview : .setup).environmentObject(model(st)), dir.appendingPathComponent("state-\(name).png"))
        }
        for page in Page.allCases {
            for dark in [false, true] {
                shot(MainView(fixedPage: page).environmentObject(model(.ready)), dir.appendingPathComponent("page-\(page.rawValue.lowercased())\(dark ? "-dark" : "").png"), dark: dark)
            }
        }
        print("snapshots in \(dir.path)")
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
    }
}
