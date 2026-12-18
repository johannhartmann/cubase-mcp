// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Tests of the follow-ups: a safe demo build (#30), the exact change sets of a comparison (#31), B revisions (#32),
// the bridge resolver (#36), a journaled rollback (#37), assistant activity and effective access (#38), the render
// preview (#39) and the first demo edit (#40). Called from main.swift.
import CompanionCore
import Foundation

/** a scripted MCP endpoint: answers per tool (with the call's number for that tool), records every call */
final class MockMCP: ToolCalling {
    static let reads: Set<String> = ["cubase_status", "project_overview", "list_presets", "list_changes", "project_summary", "get_notes", "diagnostics"]
    var calls: [String] = []
    var counts: [String: Int] = [:]
    let answer: (String, JSON, Int) throws -> JSON
    init(_ answer: @escaping (String, JSON, Int) throws -> JSON) { self.answer = answer }
    func call(_ tool: String, _ args: JSON, timeout: TimeInterval?) async throws -> JSON {
        calls.append(tool)
        counts[tool, default: 0] += 1
        return try answer(tool, args, counts[tool]!)
    }
    var writes: [String] { calls.filter { !Self.reads.contains($0) } }
}

func statusFor(_ project: String) -> JSON {
    ["cubase": ["running_in_cubase": true], "project": ["open": true, "id": project, "name": "Scratch"]]
}

/** a demo endpoint: project from 'projectAt' (by the n-th cubase_status), overview as given */
func demoMock(overview: @escaping () throws -> JSON, projectAt: @escaping (Int) -> String = { _ in "prj_1" }) -> MockMCP {
    MockMCP { tool, _, n in
        switch tool {
        case "cubase_status": return statusFor(projectAt(n))
        case "project_overview": return try overview()
        case "list_presets": return ["presets": [["preset": "Some Preset"]]]
        case "begin_changes": return ["change_set": "cs_7"]
        default: return [:]
        }
    }
}

func runFollowupTests() async {
    // --- #30 demo: nothing is written unless the same project is checked empty ----------------------------------
    let timeout = demoMock(overview: { throw MCPError.notReachable("Cubase did not answer in time") })
    var o = await DemoSong.run(with: timeout)
    if case .notEmpty(.failed)? = o.stopped { check(timeout.writes.isEmpty, "demo: an overview timeout stops it with zero writes", "\(timeout.writes)") }
    else { check(false, "demo: an overview timeout stops it with zero writes", "\(String(describing: o.stopped))") }
    check(o.stopped?.description.contains("Nothing was changed") == true, "demo: a failed check says nothing was changed (Retry offered)", o.stopped?.description ?? "")
    for (name, ov) in [("missing tracks", [:] as JSON), ("malformed tracks", ["tracks": "none"]), ("tracks without a type", ["tracks": [["name": "x"]]])] {
        let m = demoMock(overview: { ov })
        o = await DemoSong.run(with: m)
        if case .notEmpty(.failed)? = o.stopped { check(m.writes.isEmpty, "demo: \(name) stop it with zero writes", "\(m.writes)") }
        else { check(false, "demo: \(name) stop it with zero writes", "\(String(describing: o.stopped))") }
    }
    let full = demoMock(overview: { ["tracks": [["type": "audio", "name": "Vox"], ["type": "folder", "name": "F"]]] })
    o = await DemoSong.run(with: full)
    check(o.stopped == .notEmpty(.notEmpty(tracks: 2)) && full.writes.isEmpty, "demo: a project with tracks is refused with zero writes", "\(String(describing: o.stopped)) \(full.writes)")
    // a new empty project where Cubase shows its buses as tracks: the bus folder and the buses are not the musician's
    let buses: JSON = ["tracks": [["type": "folder", "name": "Eingang/Ausgang"],
                                  ["type": "output", "name": "Stereo Out", "folder": "Eingang/Ausgang"],
                                  ["type": "input", "name": "Stereo In", "folder": "Eingang/Ausgang"]]]
    check(DemoSong.countTracks(overview: buses) == 0, "demo: input/output buses and their folder do not count as tracks", "\(String(describing: DemoSong.countTracks(overview: buses)))")
    let busesAndVox: JSON = ["tracks": (buses["tracks"] as! [Any]) + [["type": "audio", "name": "Vox", "folder": "Eingang/Ausgang"]]]
    check(DemoSong.countTracks(overview: busesAndVox) == 2, "demo: a folder holding a track of the musician's counts", "\(String(describing: DemoSong.countTracks(overview: busesAndVox)))")
    check(DemoSong.countTracks(overview: ["tracks": [["type": "folder", "name": "Empty"]]]) == 1, "demo: an empty folder of the musician's counts")
    let switchDuringCheck = demoMock(overview: { ["tracks": []] }, projectAt: { $0 == 1 ? "prj_1" : "prj_2" })
    o = await DemoSong.run(with: switchDuringCheck)
    check(switchDuringCheck.writes.isEmpty && o.stopped != nil, "demo: a project switch during the check: zero writes", "\(switchDuringCheck.writes)")
    let switchBeforeWrite = demoMock(overview: { ["tracks": []] }, projectAt: { $0 <= 2 ? "prj_1" : "prj_2" })
    o = await DemoSong.run(with: switchBeforeWrite)
    check(switchBeforeWrite.writes.isEmpty && o.stopped == .projectChanged(DemoSong.changeSetName), "demo: a switch before the first write: zero writes", "\(switchBeforeWrite.writes) \(String(describing: o.stopped))")
    func flaky(_ failing: Set<Int>) -> MockMCP {
        MockMCP { tool, _, n in
            switch tool {
            case "cubase_status":
                if failing.contains(n) { throw MCPError.notReachable("Cubase did not answer in time") }
                return statusFor("prj_1")
            case "project_overview": return ["tracks": [], "tempo": []]
            case "list_presets": return ["presets": [["preset": "Some Preset"]]]
            case "begin_changes": return ["change_set": "cs_7"]
            default: return [:]
            }
        }
    }
    let once = flaky([4])
    o = await DemoSong.run(with: once)
    check(o.stopped == nil && once.writes.last == "end_changes", "demo: a status that fails once is asked again, the build goes on (#30)",
          "\(String(describing: o.stopped))")
    let twice = flaky([4, 5])
    o = await DemoSong.run(with: twice)
    if case let .failed(_, why)? = o.stopped {
        check(why.contains("did not answer"), "demo: a status that keeps failing is said as such, not as another project", why)
    } else { check(false, "demo: a status that keeps failing is said as such, not as another project", "\(String(describing: o.stopped))") }
    let empty = demoMock(overview: { ["tracks": [], "tempo": []] })
    o = await DemoSong.run(with: empty)
    let expectedWrites = 1 + DemoSong.steps().count + 1 // begin_changes, every step (a preset step loads once), end_changes
    check(o.stopped == nil && o.changeSet == "cs_7" && empty.writes.count == expectedWrites && empty.writes.first == "begin_changes" && empty.writes.last == "end_changes",
          "demo: a valid empty project is built under one named change set", "\(empty.writes.count) writes, \(String(describing: o.stopped))")
    let midway = demoMock(overview: { ["tracks": []] }, projectAt: { $0 <= 6 ? "prj_1" : "prj_2" })
    o = await DemoSong.run(with: midway)
    let ranSteps = midway.writes.filter { !["begin_changes", "end_changes"].contains($0) }.count
    if case .projectChanged? = o.stopped {
        check(ranSteps > 0 && ranSteps < DemoSong.steps().count && o.wrote && o.recovery.contains(DemoSong.changeSetName) && midway.writes.last == "end_changes",
              "demo: a switch during the build stops it; the partial build is one reviewable set", "\(ranSteps) steps; \(o.recovery)")
    } else { check(false, "demo: a switch during the build stops it", "\(String(describing: o.stopped))") }

    // --- #40 the first edit ---------------------------------------------------------------------------------------
    let chorus = DemoSong.chorusKeysNotes
    check(chorus.count == 24 && chorus.allSatisfy { $0["velocity"] as? Int == DemoSong.keysVelocity }, "demo: 24 chorus chord notes at velocity 85 (bars 9-17)", "\(chorus.count)")
    check(DemoSong.prompts[0].prompt == "Lower Demo Keys velocities by 25 in the chorus only." && DemoSong.keysVelocity - 25 == DemoSong.keysVelocityAfterEdit,
          "demo: the first prompt is the concrete velocity edit (85 -> 60)")
    check(DemoSong.chorusGrooveDeltaTicks == 80, "demo: the chorus hi-hats are swung 80 ticks against the straight bass (measurable in a dry run)", "\(DemoSong.chorusGrooveDeltaTicks)")
    func keysAsRead(chorusVelocity: Int, verse: Int = 85) -> [JSON] {
        var out: [JSON] = []
        for bar in 1 ... 16 { for p in [57, 60, 64] { out.append(["pitch": p, "pos": "\(bar).1.1.0", "velocity": bar < 5 ? 70 : (bar < 9 ? verse : chorusVelocity)]) } }
        return out
    }
    check(DemoSong.verifyKeysEdit(keysAsRead(chorusVelocity: 60)).ok, "demo check: the edit is recognized (24 notes 85 -> 60)")
    check(DemoSong.verifyKeysEdit(keysAsRead(chorusVelocity: 85), edited: false).ok, "demo check: after Revert the notes are 85 again")
    check(!DemoSong.verifyKeysEdit(keysAsRead(chorusVelocity: 85)).ok, "demo check: an unedited chorus is not taken for the edit")
    check(!DemoSong.verifyKeysEdit(keysAsRead(chorusVelocity: 60, verse: 60)).ok, "demo check: a changed verse is reported")
    let readme = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../../README.md")
    if let raw = try? String(contentsOf: readme, encoding: .utf8) {
        let text = raw.split(whereSeparator: { $0 == " " || $0 == "\n" }).joined(separator: " ") // Markdown wraps lines
        check(text.contains(DemoSong.prompts[0].prompt) && text.contains("Dry run first: let Demo Bass follow the groove of Demo Drums"),
              "the README quick start uses the same first prompts as the companion")
    }
    check(Metrics(lufs: nil, truePeak: nil, seconds: 4, sampleRate: 48000).silent, "a silent render is recognized (instrument check offered)")

    // --- #31 exact change sets ------------------------------------------------------------------------------------
    func set(_ n: Int, _ client: String = "claude-code", project: String = "prj_1", status: String = "finished", started: String = "2026-12-15T10:00:00") -> JSON {
        ["change_set": "cs_\(n)", "name": "edit \(n)", "client": client, "project": project, "status": status, "started": started]
    }
    let before = (1 ... 10).map { set($0) }
    var cmp = Comparison(id: "cmp-x", created: Date(), projectId: "prj_1", projectName: "Song", from: "9.1.1.0", to: "17.1.1.0", tracks: [], aFile: "/a.wav")
    cmp.recordA(before: before, after: before)
    let many = before + (11 ... 31).map { set($0) }
    var windowed = cmp
    windowed.freeze(atStart: Array(many.suffix(20)), atEnd: Array(many.suffix(20)))
    let (wst, wmsg) = windowed.revertOutcome(complete: true, applied: windowed.revertTargets)
    check(!(windowed.unresolved ?? []).isEmpty && wst == .partlyReverted && !wmsg.contains("back where A"),
          "scenario 1: 21 sets with a 20-set window: the missing one is reported, Revert never claims A", wmsg)
    var exact = cmp
    exact.freeze(atStart: many, atEnd: many)
    check(exact.revertTargets == (11 ... 31).map { "cs_\($0)" } && (exact.unresolved ?? ["?"]).isEmpty, "scenario 1: with the full history all 21 sets are frozen", "\(exact.revertTargets.count)")
    check(exact.revertOutcome(complete: true, applied: exact.revertTargets).0 == .reverted, "... and a complete revert returns to A")
    var two = cmp
    let atB = before + [set(11), set(12, started: "2026-12-15T10:00:00")]
    two.freeze(atStart: atB, atEnd: atB)
    let afterOther = atB + [set(13, "other-bot")]
    check(two.updateLater(afterOther) && two.later == ["cs_13"] && two.revertTargets == ["cs_11", "cs_12"],
          "scenario 2: an edit after B by another client stays out of the revert", "\(two.later ?? []) \(two.revertTargets)")
    let (st2, msg2) = two.revertOutcome(complete: true, applied: two.revertTargets)
    check(st2 == .reverted && msg2.contains("Later changes stay: edit 13"), "... Revert keeps the later edit and says so", msg2)
    check(!two.updateLater(Array(afterOther.suffix(2))), "... and the later edit stays listed when the poll window moves on")
    check(two.revertOutcome(complete: false, applied: ["cs_12"]).0 == .partlyReverted, "an incomplete revert is never 'back to A'")
    var sameSecond = Comparison(id: "c", created: Date(), projectId: "prj_1", projectName: "", from: "", to: "", tracks: [], aFile: "")
    sameSecond.recordA(before: [set(1, started: "2026-12-15T10:00:00")], after: [set(1, started: "2026-12-15T10:00:00")])
    let ss = [set(1, started: "2026-12-15T10:00:00"), set(2, started: "2026-12-15T10:00:00")]
    sameSecond.freeze(atStart: ss, atEnd: ss)
    check(sameSecond.revertTargets == ["cs_2"], "an edit in the same second as A is told apart by its number", "\(sameSecond.revertTargets)")
    var duringB = cmp
    duringB.freeze(atStart: before + [set(11)], atEnd: before + [set(11), set(12)])
    check(duringB.revertTargets == ["cs_11"] && (duringB.unresolved ?? []).contains { $0.contains("while B was rendering") }, "an edit while B renders is unresolved, not reverted")
    var duringA = Comparison(id: "c", created: Date(), projectId: "prj_1", projectName: "", from: "", to: "", tracks: [], aFile: "")
    duringA.recordA(before: before, after: before + [set(11)])
    duringA.freeze(atStart: before + [set(11), set(12)], atEnd: before + [set(11), set(12)])
    check((duringA.unresolved ?? []).contains { $0.contains("while A was rendering") }, "an edit while A renders is reported")
    var cross = cmp
    let crossSets = before + [set(11), set(12, "other-bot"), set(13, "Cubase MCP companion"), set(14, project: "prj_2"), set(15, status: "reverted")]
    cross.freeze(atStart: crossSets, atEnd: crossSets)
    check(cross.revertTargets == ["cs_11", "cs_12"] && (cross.notes ?? []).contains { $0.contains("several clients") },
          "cross-client changes are named; the companion's, other projects' and reverted sets are left out", "\(cross.revertTargets)")
    let tmpStore = ComparisonStore(root: FileManager.default.temporaryDirectory.appendingPathComponent("companion-cmp-\(getpid())"))
    try? tmpStore.save(two)
    let reloaded = tmpStore.all().first
    check(reloaded?.revertTargets == ["cs_11", "cs_12"] && reloaded?.later == ["cs_13"] && reloaded?.bSeq == 12, "the frozen sets and later edits survive an app restart")
    let oldRecord = #"{"id":"old","created":0,"projectId":"prj_1","projectName":"S","from":"1","to":"2","tracks":[],"aFile":"/a","changeSets":["cs_2"],"changeSetNames":["x"],"status":"ready"}"#
    try? FileManager.default.createDirectory(at: tmpStore.folder("old"), withIntermediateDirectories: true)
    try? Data(oldRecord.utf8).write(to: tmpStore.folder("old").appendingPathComponent("record.json"))
    let old = tmpStore.all().first { $0.id == "old" }
    check(old != nil && old!.revertOutcome(complete: true, applied: ["cs_2"]).0 == .partlyReverted, "a record of an older version still loads; Revert does not claim A for it")
    var failedB = cmp
    failedB.freeze(atStart: atB, atEnd: atB, heard: false)
    check(failedB.revertTargets == ["cs_11", "cs_12"] && (failedB.notes ?? []).contains { $0.contains("not heard") }, "B failed: the changes since A can be reviewed and reverted, marked as not heard")

    // --- #32 B revisions ------------------------------------------------------------------------------------------
    let r440 = tmpStore.root.appendingPathComponent("render-440.wav"), r880 = tmpStore.root.appendingPathComponent("render-880.wav")
    try? Data("440 Hz".utf8).write(to: r440)
    try? Data("880 Hz".utf8).write(to: r880)
    var rev = Comparison(id: "cmp-rev", created: Date(), projectId: "prj_1", projectName: "S", from: "1.1.1.0", to: "2.1.1.0", tracks: [], aFile: "/a.wav")
    let m440 = Metrics(lufs: -20, truePeak: -3, seconds: 2, sampleRate: 48000), m880 = Metrics(lufs: -14, truePeak: -1, seconds: 2, sampleRate: 48000)
    try? await tmpStore.publishB(&rev, render: r440.path) { _ in m440 }
    let first = rev.bFile
    try? await tmpStore.publishB(&rev, render: r880.path) { _ in m880 }
    check(rev.bFile != first && rev.bRevision == 2 && rev.bMetrics == m880 && (try? String(contentsOfFile: rev.bFile ?? "", encoding: .utf8)) == "880 Hz" && rev.aFile == "/a.wav",
          "a second B gets its own file and its own analysis (the player reloads on the new path); A is unchanged", rev.bFile ?? "")
    var failedOnce = false
    do { try await tmpStore.publishB(&rev, render: r440.path) { _ in throw MCPError.tool("analysis failed") } } catch { failedOnce = true }
    check(failedOnce && rev.bRevision == 2 && rev.bMetrics == m880 && (try? String(contentsOfFile: rev.bFile ?? "", encoding: .utf8)) == "880 Hz" &&
          !FileManager.default.fileExists(atPath: tmpStore.folder("cmp-rev").appendingPathComponent("B-r3.wav").path),
          "a failed analysis keeps the previous B (file and metrics together)")
    var failedDecode = false
    do { try await tmpStore.publishB(&rev, render: r440.path, decode: { _ in throw MCPError.tool("not decodable") }) { _ in m440 } } catch { failedDecode = true }
    check(failedDecode && rev.bRevision == 2 && rev.bMetrics == m880 &&
          !FileManager.default.fileExists(atPath: tmpStore.folder("cmp-rev").appendingPathComponent("B-r3.wav").path),
          "a new B the player cannot decode keeps the previous B playable (#32)")
    try? FileManager.default.removeItem(at: tmpStore.root)

    // --- #36 bridge resolver --------------------------------------------------------------------------------------
    let rh = FileManager.default.temporaryDirectory.appendingPathComponent("companion-resolve-\(getpid())")
    func fixture(userExt: Bool, sysExt: Bool, userBridge: Bool?, sysBridge: Bool?) -> Installation {
        try? FileManager.default.removeItem(at: rh)
        let i = Installation(home: rh.appendingPathComponent("home"), systemRoot: rh.appendingPathComponent("root"))
        if userExt { try? FileManager.default.createDirectory(at: i.userExtension, withIntermediateDirectories: true) }
        if sysExt { try? FileManager.default.createDirectory(at: i.systemExtensionURL, withIntermediateDirectories: true) }
        for (u, exec) in [(i.userBridge, userBridge), (i.systemBridge, sysBridge)] {
            guard let exec else { continue }
            try? FileManager.default.createDirectory(at: u.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? Data("#!/bin/sh\n".utf8).write(to: u)
            try? FileManager.default.setAttributes([.posixPermissions: exec ? 0o755 : 0o644], ofItemAtPath: u.path)
        }
        return i
    }
    var inst = fixture(userExt: true, sysExt: false, userBridge: true, sysBridge: nil)
    var ch = inst.resolveBridge()
    check(ch.bridge == inst.userBridge && !ch.warning, "bridge: user-only installation", ch.explanation)
    inst = fixture(userExt: false, sysExt: true, userBridge: nil, sysBridge: true)
    ch = inst.resolveBridge()
    check(ch.bridge == inst.systemBridge && ch.source == .system && !ch.warning, "bridge: package-only installation uses /Library/Application Support", ch.explanation)
    check(ClientSetup.stdioEntry(bridge: ch.bridge!.path, port: 7720)["command"] as? String == inst.systemBridge.path, "bridge: the generated client entry uses the resolved path")
    inst = fixture(userExt: true, sysExt: true, userBridge: true, sysBridge: true)
    ch = inst.resolveBridge()
    check(ch.bridge == inst.userBridge && ch.warning && ch.explanation.contains("installed twice"), "bridge: a duplicate installation is explained", ch.explanation)
    inst = fixture(userExt: false, sysExt: false, userBridge: nil, sysBridge: nil)
    ch = inst.resolveBridge()
    check(ch.bridge == nil && ch.warning && ch.explanation.contains("No usable stdio bridge"), "bridge: none installed", ch.explanation)
    inst = fixture(userExt: true, sysExt: false, userBridge: false, sysBridge: nil)
    ch = inst.resolveBridge()
    check(ch.bridge == nil && ch.explanation.contains("cannot be run"), "bridge: a non-executable bridge is not offered", ch.explanation)
    inst = fixture(userExt: false, sysExt: true, userBridge: true, sysBridge: false)
    ch = inst.resolveBridge()
    check(ch.bridge == inst.userBridge && ch.warning && ch.explanation.contains("cannot be run"), "bridge: the package's bridge broken, the user's used and said so", ch.explanation)
    try? FileManager.default.removeItem(at: rh)

    // --- #37 journaled rollback -----------------------------------------------------------------------------------
    let jh = FileManager.default.temporaryDirectory.appendingPathComponent("companion-rollback-\(getpid())")
    let ji = Installation(home: jh, systemRoot: jh.appendingPathComponent("root"))
    func bundle(_ url: URL, _ v: String, mcpb: Bool = false) {
        try? FileManager.default.createDirectory(at: url.appendingPathComponent("Contents/Resources"), withIntermediateDirectories: true)
        (["CFBundleShortVersionString": v] as NSDictionary).write(to: url.appendingPathComponent("Contents/Info.plist"), atomically: true)
        if mcpb { try? Data("mcpb \(v)".utf8).write(to: url.appendingPathComponent("Contents/Resources/cubase-mcp.mcpb")) }
    }
    func bridge(_ url: URL, _ v: String) {
        try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? Data("bridge \(v)".utf8).write(to: url)
        try? FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: url.path)
    }
    func upgraded(keptApp: Bool = true, previous: String = "1.0.0") { // B 1.1.0 installed, A kept (as install.sh leaves it)
        try? FileManager.default.removeItem(at: jh)
        bundle(ji.userExtension, "1.1.0"); bridge(ji.userBridge, "1.1.0"); bundle(ji.userApp, "1.1.0", mcpb: true)
        bundle(ji.previousExtension, previous); bridge(ji.previousBridge, previous)
        if keptApp { bundle(ji.previousApp, previous, mcpb: true) }
    }
    func state() -> String {
        func t(_ u: URL) -> String { (try? String(contentsOf: u, encoding: .utf8)) ?? "-" }
        return [Installation.bundleVersion(ji.userExtension), Installation.bundleVersion(ji.previousExtension), Installation.bundleVersion(ji.userApp),
                Installation.bundleVersion(ji.previousApp)].map { $0 ?? "-" }.joined(separator: ",") + "|" + t(ji.userBridge) + "|" + t(ji.previousBridge) + "|" +
            t(ji.userApp.appendingPathComponent("Contents/Resources/cubase-mcp.mcpb")) + "|" + t(ji.previousApp.appendingPathComponent("Contents/Resources/cubase-mcp.mcpb"))
    }
    upgraded()
    let atStart = state()
    let back = try? ji.rollback(cubaseRunning: false)
    check(state() == "1.0.0,1.1.0,1.0.0,1.1.0|bridge 1.0.0|bridge 1.1.0|mcpb 1.0.0|mcpb 1.1.0" && back?.companionTo == "1.0.0",
          "rollback B -> A: extension, bridge, companion and its MCP bundle all A", state())
    _ = try? ji.rollback(cubaseRunning: false)
    check(state() == atStart, "forward A -> B again: all B", state())
    var moves = 0
    let counter: Installation.Mover = { s, d in moves += 1; try FileManager.default.moveItem(at: s, to: d) }
    _ = try? ji.rollback(cubaseRunning: false, move: counter)
    _ = try? ji.rollback(cubaseRunning: false)
    for k in 1 ... moves {
        upgraded()
        var n = 0
        var err: Installation.RollbackError?
        do {
            _ = try ji.rollback(cubaseRunning: false) { s, d in
                n += 1
                if n == k { throw CocoaError(.fileWriteNoPermission) }
                try FileManager.default.moveItem(at: s, to: d)
            }
        } catch let e as Installation.RollbackError { err = e } catch {}
        var restored = false
        if case .restored? = err { restored = true }
        let left = (try? FileManager.default.contentsOfDirectory(atPath: ji.previousFolder.path))?.filter { $0.hasPrefix(".swap") } ?? ["?"]
        check(restored && state() == atStart && left.isEmpty && err!.description.contains("unchanged"),
              "rollback: a failure at move \(k) of \(moves) is undone and the message says unchanged", "\(state()) \(err.map { "\($0)" } ?? "no error")")
    }
    upgraded()
    var n2 = 0
    var err2: Installation.RollbackError?
    do {
        _ = try ji.rollback(cubaseRunning: false) { s, d in
            n2 += 1
            if n2 == 3 || n2 == 4 { throw CocoaError(.fileWriteNoPermission) } // move 3 fails, undoing move 2 fails too
            try FileManager.default.moveItem(at: s, to: d)
        }
    } catch let e as Installation.RollbackError { err2 = e } catch {}
    if case let .inconsistent(_, where_)? = err2 {
        check(where_.contains(".swap-") && where_.contains("extension missing") && err2!.description.contains("install.sh"),
              "rollback: when undoing fails too, the message says what is where and how to recover", where_)
    } else { check(false, "rollback: when undoing fails too, the message says what is where", "\(String(describing: err2))") }
    upgraded(keptApp: false, previous: "0.9.0")
    var refused = false
    do { _ = try ji.rollback(cubaseRunning: false) } catch Installation.RollbackError.invalid { refused = true } catch {}
    check(refused && Installation.bundleVersion(ji.userExtension) == "1.1.0", "rollback: an extension older than this companion supports is refused when the companion stays")
    upgraded(keptApp: false, previous: "1.0.0")
    let stays = try? ji.rollback(cubaseRunning: false)
    check(stays?.companionTo == nil && Installation.bundleVersion(ji.userApp) == "1.1.0" && stays?.message.contains("stays at 1.1.0") == true,
          "rollback: without a kept companion it stays newer, compatible by definition (extension >= \(Installation.companionNeedsExtension))", stays?.message ?? "")
    upgraded()
    try? FileManager.default.removeItem(at: ji.previousBridge)
    var noBridge = ""
    do { _ = try ji.rollback(cubaseRunning: false) } catch Installation.RollbackError.invalid(let why) { noBridge = why } catch {}
    check(noBridge.contains("no stdio bridge") && state() == atStart.replacingOccurrences(of: "|bridge 1.0.0|", with: "|-|"),
          "rollback: a kept set without a bridge is refused, nothing moves", noBridge + " " + state())
    upgraded()
    try? FileManager.default.removeItem(at: ji.previousApp.appendingPathComponent("Contents/Resources/cubase-mcp.mcpb"))
    var noMcpb = ""
    do { _ = try ji.rollback(cubaseRunning: false) } catch Installation.RollbackError.invalid(let why) { noMcpb = why } catch {}
    check(noMcpb.contains("MCP bundle") && Installation.bundleVersion(ji.userExtension) == "1.1.0",
          "rollback: a kept companion without its MCP bundle is refused, nothing moves", noMcpb)
    try? FileManager.default.removeItem(at: jh)

    // --- #38 assistant activity and effective access --------------------------------------------------------------
    func diag(_ u: [String: (Int, Int)]) -> JSON { ["tool_usage": Dictionary(uniqueKeysWithValues: u.map { ($0.key, ["calls": $0.value.0, "failed": $0.value.1] as JSON) })] }
    let reads: Set<String> = ["project_summary", "project_overview", "list_changes"]
    var act = AssistantActivity()
    act.ingest(diagnostics: diag(["list_changes": (10, 0)]), own: (["list_changes": 10], [:]), readOnly: reads, project: "prj_1")
    act.ingest(diagnostics: diag(["list_changes": (15, 0), "cubase_status": (40, 0)]), own: (["list_changes": 15, "cubase_status": 40], [:]), readOnly: reads, project: "prj_1")
    check(!act.verified, "setup: the companion's own polling does not verify an assistant")
    act.ingest(diagnostics: diag(["list_changes": (15, 0), "write_notes": (3, 0), "begin_changes": (1, 0)]), own: (["list_changes": 15, "write_notes": 3, "begin_changes": 1], [:]), readOnly: reads, project: "prj_1")
    check(!act.verified, "setup: the companion's demo edits do not verify an assistant")
    act.ingest(diagnostics: diag(["list_changes": (15, 0), "write_notes": (3, 0), "project_overview": (1, 0)]), own: (["list_changes": 15, "write_notes": 3, "begin_changes": 1, "project_overview": 2], [:]), readOnly: reads, project: "prj_1")
    act.ingest(diagnostics: diag(["list_changes": (15, 0), "write_notes": (3, 0), "project_overview": (2, 0)]), own: (["list_changes": 15, "write_notes": 3, "begin_changes": 1, "project_overview": 2], [:]), readOnly: reads, project: "prj_1")
    check(!act.verified, "setup: the companion's own call in flight is not taken for another client's")
    act.ingest(diagnostics: diag(["project_summary": (1, 1)]), own: (["list_changes": 15], [:]), readOnly: reads, project: "prj_1")
    check(!act.verified, "setup: a refused read (paused) does not verify")
    act.ingest(diagnostics: diag(["project_summary": (2, 1), "list_changes": (15, 0)]), own: (["list_changes": 15], [:]), readOnly: reads, project: "prj_1",
               now: Date(timeIntervalSince1970: 1000))
    check(act.verified && act.lastTool == "project_summary" && act.lastWasRead, "setup: a successful external project_summary verifies the connection without a write")
    check(act.describe(currentProject: "prj_1", now: Date(timeIntervalSince1970: 1030)).contains("30 s ago"), "setup: when the assistant last answered", act.describe(currentProject: "prj_1"))
    check(act.describe(currentProject: "prj_2").contains("another project"), "setup: a project change is accounted for")
    act.ingest(status: ["clients": [["name": "claude-code 2.1", "last_success": "1970-01-01T00:16:50Z", "last_tool": "project_summary"],
                                    ["name": "Cubase MCP companion", "last_success": "1970-01-01T00:17:00Z"]]], project: "prj_1")
    check(act.lastClient == "claude-code 2.1", "setup: the client's name when the extension reports it (cubase_status clients)", act.lastClient ?? "none")
    var restarted = act
    let seenBefore = restarted.successes
    restarted.ingest(diagnostics: diag(["project_summary": (1, 0)]), own: ([:], [:]), readOnly: reads, project: "prj_1")
    check(restarted.successes == seenBefore, "setup: a Cubase restart (counters from zero) is a new baseline, not a new call")
    restarted.ingest(diagnostics: diag(["project_summary": (2, 0)]), own: ([:], [:]), readOnly: reads, project: "prj_1")
    check(restarted.successes == seenBefore + 1, "setup: after reconnecting the next external read counts")
    let observe = EffectiveAccess(file: AccessFile(raw: ["default": "observe"]))
    check(!observe.canEdit && observe.canRead && !ConnectionState.ready.advice(access: observe).contains("edit"), "ready under Observe does not promise editing",
          ConnectionState.ready.advice(access: observe))
    let paused = EffectiveAccess(file: AccessFile(raw: ["default": "full", "paused": true]))
    check(paused.mode == .paused && ConnectionState.ready.advice(access: paused).contains("paused"), "ready while paused says so", paused.summary)
    check(EffectiveAccess(file: nil).mode == .full && EffectiveAccess(file: nil, error: "broken").mode == .observe, "no access.json = full; a broken one = read only")
    check(ConnectionState.noProject.advice(access: paused) == ConnectionState.noProject.advice, "Cubase availability stays separate from access")
    let own = AccessFile(raw: ["default": "full", "clients": ["claude-code": "observe"]])
    let forIt = EffectiveAccess(file: own, client: "claude-code 2.1")
    check(forIt.mode == .observe && !ConnectionState.ready.advice(access: forIt).contains("edit") && forIt.summary.hasPrefix("claude-code 2.1"),
          "the assistant that connected is shown with its own setting (Observe), not the default (Full)", ConnectionState.ready.advice(access: forIt))
    check(EffectiveAccess(file: own, client: "other-app").mode == .full, "another assistant without its own setting gets the default")
    check(EffectiveAccess(file: AccessFile(raw: ["default": "full", "paused": true, "clients": ["claude-code": "full"]]), client: "claude-code").mode == .paused,
          "a pause wins over the assistant's own setting")

    // --- #39 render preview ---------------------------------------------------------------------------------------
    let refrain: JSON = ["sections": ["known": true, "list": ["count": 2, "items": [["id": "m1", "name": "Verse", "pos": "5.1.1.0", "end": "9.1.1.0", "type": "cycle"],
                                                                                 ["id": "m2", "name": "Refrain", "pos": "9.1.1.0", "end": "17.1.1.0", "type": "cycle"]]]],
                         "locators": ["left": "1.1.1.0", "right": "5.1.1.0"],
                         "tracks": ["list": ["items": [["name": "Lead vocal with a very long name that does not fit the popover at all"], ["name": "Bass"]]]]]
    let choices = RangeOptions.choices(summary: refrain, selection: ["parts": [["start": "3.1.1.0", "end": "4.1.1.0"], ["start": "2.1.1.0", "end": "3.3.1.0"]]])
    check(choices.map(\.kind) == [.locators, .selection, .marker, .marker] && choices.contains { $0.label.hasPrefix("Refrain") } && !RangeOptions.isDemo(refrain),
          "range: locators, selected parts and every cycle marker are offered; no Chorus preset outside the demo", choices.map(\.label).joined(separator: " | "))
    check(choices[1].from == "2.1.1.0" && choices[1].to == "4.1.1.0", "range: the selection spans the selected parts")
    let pr = RenderPreview.make(project: "Song", choice: choices[3], typedFrom: "", typedTo: "", tracks: [], summary: refrain)
    check(pr.ok && pr.from == "9.1.1.0" && pr.to == "17.1.1.0" && pr.mode == "whole mix" && pr.line.contains("Song"), "range: Refrain resolves to bars 9-17 before rendering", pr.line)
    let chorusTyped = RenderPreview.make(project: "Song", choice: nil, typedFrom: "marker:Chorus", typedTo: "", tracks: [], summary: refrain)
    check(!chorusTyped.ok && chorusTyped.problems.joined().contains("Refrain"), "range: a missing Chorus marker is explained with the markers there are", chorusTyped.problems.joined(separator: " "))
    let typedRefrain = RenderPreview.make(project: "Song", choice: nil, typedFrom: "marker:refrain", typedTo: "", tracks: [], summary: refrain)
    let flat: JSON = ["locators": ["left": "5.1.1.0", "right": "5.1.1.0"]]
    let flatPr = RenderPreview.make(project: "Song", choice: nil, typedFrom: "", typedTo: "", tracks: [], summary: flat)
    check(RangeOptions.choices(summary: flat, selection: nil).allSatisfy { $0.kind != .locators } && flatPr.problems.first?.contains("Both locators are at 5.1.1.0") == true,
          "range: locators at one position are not offered and the message says so (#39)", flatPr.problems.joined(separator: " "))
    check(typedRefrain.ok && typedRefrain.to == "17.1.1.0", "range: marker:Name alone means the whole cycle marker", typedRefrain.problems.joined())
    let none = RenderPreview.make(project: "Song", choice: nil, typedFrom: "", typedTo: "", tracks: [], summary: ["sections": ["known": false]])
    check(!none.ok && none.problems.first?.contains("No range is available") == true, "range: no markers, no locators: a clear message, no silent default", none.problems.joined())
    let bars = RenderPreview.make(project: "Song", choice: nil, typedFrom: "9", typedTo: "5", tracks: [], summary: refrain)
    check(!bars.ok && bars.from == "9.1.1.0" && bars.problems.joined().contains("before it starts"), "range: typed bars are resolved and checked")
    let long = "Lead vocal with a very long name that does not fit the popover at all"
    let withTracks = RenderPreview.make(project: "Song", choice: choices[2], typedFrom: "", typedTo: "", tracks: [long, "Drums"], summary: refrain)
    check(!withTracks.ok && withTracks.problems.joined().contains("Drums") && withTracks.mode.contains(long), "range: target tracks are shown in full and unknown ones flagged", withTracks.problems.joined())
}
