// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Bridge resolution, journaled rollback, assistant activity and effective access.
import CompanionCore
import Foundation

/** a scripted MCP endpoint: answers per tool (with the call's number for that tool), records every call */
final class MockMCP: ToolCalling {
    var calls: [String] = []
    var counts: [String: Int] = [:]
    let answer: (String, JSON, Int) throws -> JSON
    init(_ answer: @escaping (String, JSON, Int) throws -> JSON) { self.answer = answer }
    func call(_ tool: String, _ args: JSON, timeout: TimeInterval?) async throws -> JSON {
        calls.append(tool)
        counts[tool, default: 0] += 1
        return try answer(tool, args, counts[tool]!)
    }
}

func runFollowupTests() async {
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
    upgraded(keptApp: false, previous: "0.8.0")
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
    check(!act.verified, "setup: the companion's own calls do not verify an assistant")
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

}
