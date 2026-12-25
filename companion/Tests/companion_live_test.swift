// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The companion's workflows against a running Cubase (issues #13, #14, #20), the way the app runs them:
// build the demo song in an EMPTY scratch project, render A of the chorus, let an "assistant" (another client)
// make a MIDI edit and a channel EQ change, find its change sets, render B, compare, revert, render again and
// compare with A. Also the stdio connection test. Refuses to run unless the open project is empty.
//
//   scripts/build_companion.sh && build/companion/companion-live-test [bridge]
import CompanionCore
import Foundation

var failures = 0
final class EventBox: @unchecked Sendable {
    private let lock = NSLock()
    private var items: [JSON] = []
    func add(_ e: JSON) { lock.withLock { items.append(e) } }
    var all: [JSON] { lock.withLock { items } }
}

func check(_ ok: Bool, _ name: String, _ detail: @autoclosure () -> String = "") {
    if !ok { failures += 1 }
    let d = detail()
    print("\(ok ? "ok  " : "FAIL") \(name)\(d.isEmpty ? "" : ": \(d)")")
}

let app = MCPClient(clientName: "Cubase MCP companion (live test)")
let assistant = MCPClient(clientName: "companion-live-test assistant")
let bridge = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : ClientSetup.bridgeURL.path

func main() async {
    var original: (id: String, tracks: Set<String>, tempo: Double, left: String, right: String, position: String)?
    do {
        let status = try await app.call("cubase_status")
        guard (status["cubase"] as? JSON)?["running_in_cubase"] as? Bool == true else { print("not running in Cubase"); exit(2) }
        let project = status["project"] as? JSON ?? [:]
        let overview = try await app.call("project_overview")
        let content = (overview["tracks"] as? [JSON] ?? []).filter { ["midi", "instrument", "audio"].contains($0["type"] as? String ?? "") }
        let tracks = overview["tracks"] as? [JSON] ?? []
        guard project["open"] as? Bool == true, let projectID = project["id"] as? String,
              tracks.allSatisfy({ ["folder", "input", "output"].contains($0["type"] as? String ?? "") }),
              content.isEmpty else {
            print("needs an empty scratch project open (found \(content.count) tracks with content): nothing was changed"); exit(2)
        }
        check(deriveState(Observation(cubaseRunning: true, status: status)) == .ready, "state: ready with a project")
        let tempoBefore = ((try await app.call("project_summary"))["tempo"] as? JSON)?["items"] as? [JSON]
        guard let bpmBefore = tempoBefore?.first?["bpm"] as? Double, bpmBefore.isFinite, bpmBefore > 0 else {
            print("Cannot read the original project tempo: nothing was changed"); exit(2)
        }

        guard tempoBefore?.count == 1 else { print("needs a single tempo"); exit(2) }
        let loc = try await app.call("locators")
        let cursor = try await app.call("transport", ["action": "position"])
        guard let left = loc["left"] as? String, let right = loc["right"] as? String,
              let position = cursor["position"] as? String else { print("transport unavailable"); exit(2) }
        original = (projectID, Set(tracks.compactMap { $0["id"] as? String }), bpmBefore, left, right, position)
        // demo song
        let outcome = await DemoSong.run(with: app)
        check(outcome.stopped == nil, "demo completed", String(describing: outcome.stopped))
        check(outcome.changeSet != nil, "the demo's edits are one named change set", outcome.changeSet ?? "none")
        let summary = try await app.call("project_summary")
        let sections = (((summary["sections"] as? JSON)?["list"] as? JSON)?["items"] as? [JSON]) ?? []
        check(sections.contains { ($0["name"] as? String) == "Chorus" }, "comparison marker present", "Chorus")

        // A: the chorus as it is
        let store = ComparisonStore(root: FileManager.default.temporaryDirectory.appendingPathComponent("companion-live-\(getpid())"))
        let histA = (try await app.call("list_changes", ["limit": 100]))["change_sets"] as? [JSON] ?? []
        let ra = try await app.call("export_mix", ["from": "marker:Chorus", "to": "marker:Chorus@end"], timeout: 600)
        var cmp = Comparison(id: "cmp", created: Date(), projectId: project["id"] as? String ?? "", projectName: "", from: "", to: "", tracks: [], aFile: "")
        cmp.recordA(before: histA, after: (try await app.call("list_changes", ["limit": 100]))["change_sets"] as? [JSON] ?? [])
        let aFile = try store.keep(render: ra["file"] as! String, as: "A", in: "cmp")
        let mA = Metrics(analysis: try await app.call("analyze_audio", ["file": aFile, "timeline": "none"]))
        check(mA.lufs != nil, "A is audible", "\(mA.lufs.map { String($0) } ?? "silent")")
        // the same chorus again, unchanged: how much renders of these instruments differ by themselves
        // (sample round robins and humanizing in Groove Agent and HALion)
        let ra2 = try await app.call("export_mix", ["from": "marker:Chorus", "to": "marker:Chorus@end"], timeout: 600)
        let mA2 = Metrics(analysis: try await app.call("analyze_audio", ["file": ra2["file"] as! String, "timeline": "none"]))
        let jitter = abs((mA2.lufs ?? 0) - (mA.lufs ?? 0))
        print(String(format: "     renders of the unchanged chorus differ by %.2f dB", jitter))

        // the companion listens: the assistant's edit arrives as an event, at once
        let heard = EventBox()
        let stream = EventStream(clientName: "Cubase MCP companion (live test)", name: "project.edited")
        stream.start(onEvent: { heard.add($0) })
        try await Task.sleep(nanoseconds: 1_000_000_000)

        // the assistant: one named change set with a MIDI edit and a channel EQ change
        func band() async throws -> JSON {
            let eq = try await app.call("get_channel_strip", ["track": "Demo Keys", "params": false])
            guard let b = ((eq["eq"] as? JSON)?["bands"] as? [JSON])?.first(where: { $0["band"] as? Int == 2 }) else {
                throw CocoaError(.fileReadCorruptFile)
            }
            return b
        }
        let originalBand = try await band()
        _ = try await assistant.call("begin_changes", ["name": "Punchier chorus"])
        let keys = try await assistant.call("get_notes", ["track": "Demo Keys", "from": "marker:Chorus", "to": "marker:Chorus@end"])
        func velocities(_ input: JSON) -> [Int] {
            ((input["parts"] as? [JSON]) ?? []).flatMap { ($0["notes"] as? [JSON]) ?? [] }.compactMap { $0["velocity"] as? Int }
        }
        let ids = ((keys["parts"] as? [JSON]) ?? []).flatMap { ($0["notes"] as? [JSON]) ?? [] }.compactMap { $0["id"] as? String }
        _ = try await assistant.call("edit_notes", ["changes": ids.map { ["id": $0, "velocity": 127] as JSON }])
        _ = try await assistant.call("set_channel_eq", ["track": "Demo Keys", "bands": [["band": 2, "on": true, "freq_hz": 1000, "gain_db": 9]]])
        _ = try await assistant.call("end_changes")
        let edited = try await app.call("get_notes", ["track": "Demo Keys", "from": "marker:Chorus", "to": "marker:Chorus@end"])
        let editedBand = try await band()
        check(!ids.isEmpty && velocities(edited) == Array(repeating: 127, count: ids.count) &&
              editedBand["on"] as? Bool == true && editedBand["gain_db"] as? Double == 9 &&
              editedBand["freq_hz"] as? Double == 1000, "edit reached the keys and EQ")
        for _ in 0 ..< 20 where heard.all.isEmpty { try await Task.sleep(nanoseconds: 250_000_000) }
        stream.stop()
        let byAssistant = heard.all.filter { ($0["data"] as? JSON)?["by"] as? String == "client" }
        let byUser = heard.all.filter { ($0["data"] as? JSON)?["by"] as? String == "user" }
        check(!byAssistant.isEmpty && byUser.isEmpty, "events/stream: the assistant's edits arrive, none taken for the user's",
              "\(heard.all.compactMap { ($0["data"] as? JSON)?["summary"] as? String })")
        // B: the sets heard in it are frozen when it starts rendering
        let histB = (try await app.call("list_changes", ["limit": 100]))["change_sets"] as? [JSON] ?? []
        let rb = try await app.call("export_mix", ["from": "marker:Chorus", "to": "marker:Chorus@end"], timeout: 600)
        cmp.freeze(atStart: histB, atEnd: (try await app.call("list_changes", ["limit": 100]))["change_sets"] as? [JSON] ?? [])
        check(cmp.revertTargetNames == ["Punchier chorus"] && (cmp.unresolved ?? ["?"]).isEmpty,
              "the comparison freezes exactly the assistant's change set (not the demo's or the renders)", "\(cmp.revertTargetNames) \(cmp.unresolved ?? [])")
        let bFile = try store.keep(render: rb["file"] as! String, as: "B", in: "cmp")
        let mB = Metrics(analysis: try await app.call("analyze_audio", ["file": bFile, "timeline": "none"]))
        let match = matchLevels(mA, mB)
        if let a = mA.lufs, let b = mB.lufs {
            check(match.matched && abs((a + match.gainA) - (b + match.gainB)) < 0.1 &&
                  max(match.gainA, match.gainB) == 0, "level match compensates measured difference", match.note)
        } else {
            check(false, "both versions have measurable audio")
        }
        check(differenceAllowed(mA, mB).0, "A and B are aligned (difference playback possible)")

        // revert: plan first (nothing changes), then apply
        guard cmp.revertTargets.count == 1, let id = cmp.revertTargets.first else { throw CocoaError(.fileReadCorruptFile) }
        let plan = try await app.call("revert_changes", ["change_set": id])
        check(plan["applied"] as? Bool == false, "revert plan changes nothing")
        let done = try await app.call("revert_changes", ["change_set": id, "confirm": true], timeout: 120)
        check(done["complete"] as? Bool == true, "revert complete", "\((done["plan"] as? [JSON] ?? []).map { "\($0["change"] ?? ""): \($0["status"] ?? "")" })")
        let rc = try await app.call("export_mix", ["from": "marker:Chorus", "to": "marker:Chorus@end"], timeout: 600)
        let mC = Metrics(analysis: try await app.call("analyze_audio", ["file": rc["file"] as! String, "timeline": "none"]))
        check(mC.lufs != nil, "restored chorus is audible")
        print("    observed LUFS after revert \(String(describing: mC.lufs))")
        let notesBack = try await app.call("get_notes", ["track": "Demo Keys", "from": "marker:Chorus", "to": "marker:Chorus@end"])
        check(!ids.isEmpty && velocities(keys).count == ids.count && velocities(notesBack) == velocities(keys),
              "the original velocities are restored")
        let restoredBand = try await band()
        check(NSDictionary(dictionary: originalBand).isEqual(to: restoredBand), "original EQ band restored")
        try? FileManager.default.removeItem(at: store.root)

        // stdio connection test
        let probe = StdioProbe.run(bridge: URL(fileURLWithPath: bridge), port: app.port)
        check(probe.error == nil && probe.tools > 0 && probe.running, "stdio test: tools and cubase_status through the bridge", probe.error ?? "\(probe.tools) tools")

    } catch {
        check(false, "unexpected error", "\(error)")
    }
    if let original {
        do {
            let status = try await app.call("cubase_status")
            guard (status["project"] as? JSON)?["id"] as? String == original.id else {
                print("active project changed, refusing cleanup")
                exit(1)
            }
            let ov = try await app.call("project_overview")
            let added = (ov["tracks"] as? [JSON] ?? []).filter { !original.tracks.contains($0["id"] as? String ?? "") }
            for t in added where (t["name"] as? String ?? "").hasPrefix(DemoSong.prefix) {
                _ = try await app.call("update_track", ["track": t["id"]!, "delete": true])
            }
            let m = try await app.call("get_markers")
            if let markers = m["markers"] as? [JSON], markers.allSatisfy({ ["Intro", "Verse", "Chorus"].contains($0["name"] as? String ?? "") }) {
                for t in added where t["type"] as? String == "marker" {
                    _ = try await app.call("update_track", ["track": t["id"]!, "delete": true])
                }
            }
            _ = try await app.call("set_tempo", ["bpm": original.tempo])
            _ = try await app.call("locators", ["left": original.left, "right": original.right])
            _ = try await app.call("transport", ["action": "locate", "at": original.position])
            let loc = try await app.call("locators")
            let cursor = try await app.call("transport", ["action": "position"])
            check(loc["left"] as? String == original.left && loc["right"] as? String == original.right &&
                  cursor["position"] as? String == original.position, "original locators and position restored")
            let after = try await app.call("project_overview")
            check(Set((after["tracks"] as? [JSON] ?? []).compactMap { $0["id"] as? String }) == original.tracks &&
                  (after["tempo"] as? [JSON])?.first?["bpm"] as? Double == original.tempo, "original tracks and tempo restored")
        } catch {
            check(false, "demo cleanup", "\(error)")
        }
    }
    print("\(failures) failure(s)")
    exit(failures == 0 ? 0 : 1)
}

Task { await main() }
RunLoop.main.run()
