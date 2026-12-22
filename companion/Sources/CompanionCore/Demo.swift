// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The demo song (issue #20): an original 16-bar piece built in an empty project through the same MCP tools an
// assistant uses, so there is no project file to ship and "reset" is: new empty project, build again. Only stock
// Cubase Pro instruments; the notes are written here and are part of this repository (Apache-2.0).
import Foundation

public enum DemoSong {
    public static let prefix = "Demo "
    public static let tempo = 96.0
    /** how late the chorus off-beat hi-hats are: 1/6 beat = 80 ticks at 480 per beat (an eighth-note triplet swing) */
    public static let swingBeats = 1.0 / 6.0
    /** the velocity of the Keys chords in verse and chorus, and what the first suggested edit makes of it (#40) */
    public static let keysVelocity = 85
    public static let keysVelocityAfterEdit = 60
    /** the name the demo's own edits are grouped under in the change history (#30) */
    public static let changeSetName = "Demo song"

    /** A minor: Am F C G, 4 bars each section; Intro 1-5, Verse 5-9, Chorus 9-17 */
    static let chords: [[Int]] = [[45, 48, 52], [41, 45, 48], [48, 52, 55], [43, 47, 50]]
    static let roots: [Int] = [33, 29, 36, 31]

    public struct Step {
        public var tool: String
        public var args: JSON
        public var what: String
        public var optional = false // an instrument that is not installed does not stop the demo
    }

    public static func steps() -> [Step] {
        var s: [Step] = []
        s.append(Step(tool: "set_tempo", args: ["bpm": tempo], what: "Tempo \(Int(tempo)) BPM"))
        // a stock sound per track, found by list_presets at run time ("#preset": list_presets, then load_preset)
        for (name, plugin, query) in [("Drums", "Groove Agent SE", "Pop"), ("Bass", "HALion Sonic", "Bass"), ("Keys", "HALion Sonic", "Piano")] {
            s.append(Step(tool: "add_track", args: ["type": "instrument", "name": prefix + name], what: "\(name) track"))
            s.append(Step(tool: "#preset", args: ["track": prefix + name, "plugin": plugin, "query": query], what: "\(name) sound from \(plugin)", optional: true))
        }
        // drums: kick on 1 and 3, snare on 2 and 4, eighth hi-hats; from the verse on. In the chorus the off-beat
        // hi-hats are swung (a triplet feel, \(swingBeats) beats late), the bass stays straight: "let the bass follow
        // the drum groove" then has a measurable timing difference to move (#40)
        var drums: [JSON] = []
        for bar in 0 ..< 12 {
            for e in 0 ..< 8 {
                let at = Double(bar * 4) + Double(e) * 0.5
                let swung = bar >= 4 && e % 2 == 1 ? swingBeats : 0
                drums.append(["pitch": 42, "start": at + swung, "length": 0.25, "velocity": e % 2 == 0 ? 90 : 70])
                if e == 0 || e == 4 { drums.append(["pitch": 36, "start": at, "length": 0.25, "velocity": 110]) }
                if e == 2 || e == 6 { drums.append(["pitch": 38, "start": at, "length": 0.25, "velocity": 100]) }
            }
        }
        s.append(Step(tool: "write_notes", args: ["track": prefix + "Drums", "start": 5, "notes": drums], what: "Drum groove (bars 5-17)"))
        // bass: root eighths with the fifth before each change
        var bass: [JSON] = []
        for bar in 0 ..< 12 {
            let r = roots[bar % 4]
            for e in 0 ..< 8 {
                let p = e == 7 ? r + 7 : r
                bass.append(["pitch": p, "start": Double(bar * 4) + Double(e) * 0.5, "length": 0.45, "velocity": e % 2 == 0 ? 100 : 80])
            }
        }
        s.append(Step(tool: "write_notes", args: ["track": prefix + "Bass", "start": 5, "notes": bass], what: "Bass line (bars 5-17)"))
        // keys: whole-bar chords from the start
        var keys: [JSON] = []
        for bar in 0 ..< 16 {
            for p in chords[bar % 4] { keys.append(["pitch": p + 12, "start": Double(bar * 4), "length": 4, "velocity": bar < 4 ? 70 : keysVelocity]) }
        }
        s.append(Step(tool: "write_notes", args: ["track": prefix + "Keys", "start": 1, "notes": keys], what: "Chords Am F C G (bars 1-17)"))
        s.append(Step(tool: "write_markers", args: ["add": [
            ["name": "Intro", "pos": 1, "end": 5], ["name": "Verse", "pos": 5, "end": 9], ["name": "Chorus", "pos": 9, "end": 17]]],
            what: "Sections Intro, Verse, Chorus"))
        s.append(Step(tool: "locators", args: ["left": 9, "right": 17], what: "Locators on the chorus"))
        return s
    }

    // --- building it safely (#30) ---------------------------------------------------------------------------

    /** the result of the empty-project check: the demo starts only after .empty */
    public enum EmptyCheck: Equatable {
        case empty(projectId: String, projectName: String)
        case notEmpty(tracks: Int)
        case failed(String) // the check could not be done: a retry may help, nothing was changed

        public var message: String {
            switch self {
            case let .empty(_, name): return "\(name) is empty: the demo can be built."
            case let .notEmpty(n):
                return "The open project has \(n) track(s). Open a new empty project first (File > New Project > Empty): the demo adds its tracks to the open project. Nothing was changed."
            case let .failed(why): return "Could not check that the project is empty (\(why)). Nothing was changed; check again when Cubase answers."
            }
        }
    }

    /** the open project's id and name from cubase_status, or why there is none */
    static func openProject(_ status: JSON) -> Result<(id: String, name: String), Why> {
        guard (status["cubase"] as? JSON)?["running_in_cubase"] as? Bool == true else { return .failure(Why("the extension is not running inside Cubase")) }
        guard let p = status["project"] as? JSON else { return .failure(Why("cubase_status did not describe the project")) }
        if let e = p["error"] as? String { return .failure(Why(e)) }
        guard p["open"] as? Bool == true else { return .failure(Why("no project is open")) }
        guard let id = p["id"] as? String, !id.isEmpty else { return .failure(Why("cubase_status gave no project id")) }
        return .success((id, p["name"] as? String ?? id))
    }

    /** an overview counts only if it is well-formed: "tracks" is a list of objects that each have a type */
    /** the tracks the musician made: Cubase can show its input and output buses as tracks (in a folder of their
     *  own, "Input/Output") even in a new empty project; those are not counted */
    public static func countTracks(overview: JSON) -> Int? {
        guard let list = overview["tracks"] as? [Any] else { return nil }
        var tracks: [JSON] = []
        for t in list {
            guard let o = t as? JSON, o["type"] is String else { return nil }
            tracks.append(o)
        }
        let isBus = { (o: JSON) in o["type"] as? String == "output" || o["type"] as? String == "input" }
        return tracks.filter { o in
            if isBus(o) { return false }
            if o["type"] as? String == "folder", let name = o["name"] as? String {
                let inside = tracks.filter { $0["folder"] as? String == name }
                if !inside.isEmpty && inside.allSatisfy(isBus) { return false }
            }
            return true
        }.count
    }

    /** cubase_status, project_overview, cubase_status again: the same open project, and it has no tracks. Read-only. */
    public static func checkEmpty(with mcp: ToolCalling) async -> EmptyCheck {
        let before: (id: String, name: String)
        do {
            switch openProject(try await mcp.call("cubase_status", [:], timeout: 10)) {
            case let .success(p): before = p
            case let .failure(why): return .failed(why.text)
            }
            let overview = try await mcp.call("project_overview", [:], timeout: 30)
            guard let n = countTracks(overview: overview) else { return .failed("project_overview gave no readable track list") }
            switch openProject(try await mcp.call("cubase_status", [:], timeout: 10)) {
            case let .success(p) where p.id == before.id: break
            case .success: return .failed("another project was opened during the check")
            case let .failure(why): return .failed(why.text)
            }
            return n == 0 ? .empty(projectId: before.id, projectName: before.name) : .notEmpty(tracks: n)
        } catch {
            return .failed("\(error)")
        }
    }

    public enum Stop: Error, CustomStringConvertible, Equatable {
        case notEmpty(EmptyCheck)
        case projectChanged(String) // the step that was not run
        case failed(String, String) // the step and the error

        public var description: String {
            switch self {
            case let .notEmpty(c): return c.message
            case let .projectChanged(step): return "Another project was opened: the demo stopped before \"\(step)\"."
            case let .failed(step, why): return "\"\(step)\" failed: \(why)"
            }
        }
    }

    public struct Outcome {
        public var log: [String]             // one line per step
        public var changeSet: String?        // the named set the demo's edits are grouped under
        public var projectId: String?
        public var stopped: Stop?            // nil: complete
        public var wrote: Bool               // whether any change reached the project
        public var recovery: String {
            guard stopped != nil, wrote else { return "" }
            return "The steps that ran are grouped as \"\(changeSetName)\"\(changeSet.map { " (\($0))" } ?? ""): review or revert them in Activity, or close the project without saving and start again."
        }
    }

    /** checks the project, then builds the demo in it under one named change set. Before every step the open project is
     *  compared with the checked one; a switch stops the build. An optional step that fails is reported, not fatal. */
    public static func run(with mcp: ToolCalling, progress: (String) -> Void = { _ in }) async -> Outcome {
        progress("Checking that the project is empty")
        let check = await checkEmpty(with: mcp)
        guard case let .empty(projectId, _) = check else {
            return Outcome(log: [], changeSet: nil, projectId: nil, stopped: .notEmpty(check), wrote: false)
        }
        var out = Outcome(log: [], changeSet: nil, projectId: projectId, stopped: nil, wrote: false)
        func sameProject(before step: String) async -> Bool {
            // a status that could not be read is not another project (#30): asked once more, then said as it is
            var status: JSON?
            var why = ""
            for attempt in 0 ..< 2 where status == nil {
                do { status = try await mcp.call("cubase_status", [:], timeout: 10) } catch {
                    why = "\(error)"
                    if attempt == 0 { try? await Task.sleep(nanoseconds: 500_000_000) }
                }
            }
            guard let status else {
                out.stopped = .failed(step, "Cubase MCP did not answer whether the same project is open (\(why)); the demo stopped to be safe")
                return false
            }
            if case let .success(p) = openProject(status), p.id == projectId { return true }
            out.stopped = .projectChanged(step)
            return false
        }
        guard await sameProject(before: changeSetName) else { return out }
        do {
            let set = try await mcp.call("begin_changes", ["name": changeSetName], timeout: 30)
            out.changeSet = set["change_set"] as? String
        } catch {
            out.stopped = .failed("Start the change set", "\(error)")
            return out
        }
        for step in steps() {
            guard await sameProject(before: step.what) else { break }
            progress(step.what)
            do {
                if step.tool == "#preset" {
                    let found = try await mcp.call("list_presets", ["plugin": step.args["plugin"]!, "query": step.args["query"]!, "limit": 1], timeout: 60)
                    guard let preset = (found["presets"] as? [JSON])?.first?["preset"] as? String else {
                        throw MCPError.tool("no \(step.args["query"]!) preset of \(step.args["plugin"]!) found")
                    }
                    out.wrote = true
                    _ = try await mcp.call("load_preset", ["track": step.args["track"]!, "preset": preset], timeout: 120)
                } else {
                    out.wrote = true
                    _ = try await mcp.call(step.tool, step.args, timeout: 120)
                }
                out.log.append("✓ " + step.what)
            } catch {
                if !step.optional {
                    out.stopped = .failed(step.what, "\(error)")
                    break
                }
                out.log.append("– \(step.what): \(error) (the demo plays without it)")
            }
        }
        // the set stays reviewable either way; after a project switch the extension has closed it already
        _ = try? await mcp.call("end_changes", [:], timeout: 30)
        return out
    }

    // --- the first edits to try (#40) --------------------------------------------------------------------------

    public struct Prompt {
        public var prompt: String
        public var hear: String   // what to listen for
        public var verify: String // how to check it, and that Revert brings it back
        public var back: String   // how to take it back
    }

    /** the first one is the predictable one: same wording as the README's first steps */
    public static let prompts: [Prompt] = [
        Prompt(prompt: "Lower Demo Keys velocities by 25 in the chorus only.",
               hear: "From bar 9 the chords are softer; drums and bass are unchanged, and so are the intro and verse.",
               verify: "Check the result (Listen) reads Demo Keys: 24 chord notes from bar 9 up to bar 17 at velocity 60 instead of 85, intro 70 and verse 85 as before. After Revert the same check shows 85 again.",
               back: "Revert to A in Listen, or Revert in Activity."),
        Prompt(prompt: "Dry run first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the timing moves, change nothing yet.",
               hear: "Nothing changes yet. Applied, the bass off-beats move later onto the swung hi-hats.",
               verify: "The dry run lists the chorus bass off-beats moving about 80 ticks (1/6 beat) later; the on-beats stay.",
               back: "A dry run changes nothing; once applied, Revert or one undo step."),
        Prompt(prompt: "Which chords are in the chorus? Put a marker on each bar.",
               hear: "Nothing to hear: markers Am, F, C, G on bars 9-12 (and again 13-16).",
               verify: "get_markers lists them.",
               back: "Revert in Activity."),
    ]

    /** the 24 Keys notes the first prompt changes: whole-bar chords from bar 9 up to bar 17 */
    public static var chorusKeysNotes: [JSON] {
        let keys = steps().first { $0.tool == "write_notes" && ($0.args["track"] as? String) == prefix + "Keys" }
        let start = (keys?.args["start"] as? Int) ?? 1
        return ((keys?.args["notes"] as? [JSON]) ?? []).filter {
            let bar = start + Int((($0["start"] as? Double) ?? 0) / 4)
            return bar >= 9 && bar < 17
        }
    }

    /** the timing difference the groove prompt can measure: chorus off-beat hi-hat minus the bass note under it, in ticks */
    public static var chorusGrooveDeltaTicks: Int {
        func notes(_ track: String) -> [JSON] {
            (steps().first { $0.tool == "write_notes" && ($0.args["track"] as? String) == prefix + track }?.args["notes"] as? [JSON]) ?? []
        }
        let hats = notes("Drums").filter { $0["pitch"] as? Int == 42 }.compactMap { $0["start"] as? Double }.filter { $0 >= 16 }
        let bass = notes("Bass").compactMap { $0["start"] as? Double }.filter { $0 >= 16 && $0.truncatingRemainder(dividingBy: 1) != 0 }
        guard let b = bass.first, let h = hats.first(where: { $0 > b && $0 < b + 0.5 }) else { return 0 }
        return Int(((h - b) * 480).rounded())
    }

    /** whether get_notes of Demo Keys shows the first edit: 24 chorus notes at 60, intro and verse as built.
     *  'notes' are get_notes' notes (pos "bar.beat.sixteenth.tick", velocity). */
    public static func verifyKeysEdit(_ notes: [JSON], edited: Bool = true) -> (ok: Bool, detail: String) {
        func bar(_ n: JSON) -> Int { Int(((n["pos"] as? String) ?? "").split(separator: ".").first ?? "") ?? 0 }
        let chorus = notes.filter { (9 ..< 17).contains(bar($0)) }
        let intro = notes.filter { (1 ..< 5).contains(bar($0)) }, verse = notes.filter { (5 ..< 9).contains(bar($0)) }
        let want = edited ? keysVelocityAfterEdit : keysVelocity
        let vel = { (ns: [JSON]) in Set(ns.compactMap { $0["velocity"] as? Int }) }
        var problems: [String] = []
        if chorus.count != 24 { problems.append("\(chorus.count) chorus notes instead of 24") }
        if vel(chorus) != [want] { problems.append("chorus velocities \(vel(chorus).sorted()) instead of \(want)") }
        if intro.count != 12 || vel(intro) != [70] { problems.append("the intro changed (\(intro.count) notes, velocities \(vel(intro).sorted()))") }
        if verse.count != 12 || vel(verse) != [keysVelocity] { problems.append("the verse changed (\(verse.count) notes, velocities \(vel(verse).sorted()))") }
        if problems.isEmpty {
            return (true, edited ? "24 chorus chord notes at velocity \(want) (were \(keysVelocity)); intro and verse unchanged."
                                 : "All Keys notes are as the demo built them: chorus at \(keysVelocity), intro 70, verse 85.")
        }
        return (false, problems.joined(separator: "; "))
    }
}
