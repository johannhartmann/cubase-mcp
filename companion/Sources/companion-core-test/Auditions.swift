// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Tests of blind auditions of several takes (#51): the extension's answer as the player's state, numbers until
// reveal, one loop clock, keys, votes bound to the take's revision, N-take level matching. Called from main.swift.
import CompanionCore
import Foundation

func runAuditionTests() async {
    // what audition_takes prepare answers for three blind takes (the extension shuffled them)
    let prepared: JSON = ["audition": "aud_1", "blind": true, "level_match": "Matched to the quietest take", "notes": [],
                          "takes": [["take": 2, "file": "/r/render-b.wav", "revision": "rv_b", "gain_db": -3.0],
                                    ["take": 1, "file": "/r/render-c.wav", "revision": "rv_c", "gain_db": 0],
                                    ["take": 3, "file": "/r/render-a.wav", "revision": "rv_a", "gain_db": -6.0]]]
    let mock = MockMCP { tool, args, _ in
        if tool == "audition_takes", args["action"] as? String == "prepare", (args["takes"] as? [JSON])?.count == 3 { return prepared }
        return [:]
    }
    guard var au = try? await prepareAudition(mock, takes: [("/r/render-a.wav", "original", nil), ("/r/render-b.wav", "var 1", "var_1"),
                                                             ("/r/render-c.wav", "var 2", "var_2")]) else {
        check(false, "audition: prepared through audition_takes")
        return
    }
    check(mock.calls == ["audition_takes"] && au.takes.map(\.number) == [1, 2, 3] && au.takes.allSatisfy { $0.gainDb <= 0 },
          "audition: prepared through audition_takes, in the order heard, gains never above 0")
    check(au.displayName(2) == "B" && au.takes.allSatisfy { $0.label == nil }, "audition: blind shows neutral letters only")
    // reference recordings approved for one project (#77): opaque ids, revocable, a replaced file is no longer current
    do {
        let tmpR = FileManager.default.temporaryDirectory.appendingPathComponent("companion-refs-\(getpid())")
        try? FileManager.default.createDirectory(at: tmpR, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tmpR) }
        let wav = tmpR.appendingPathComponent("My Reference.wav")
        try? Data(repeating: 0, count: 64).write(to: wav)
        let rf = ReferenceFiles(root: tmpR)
        let e1 = try? rf.add(path: wav.path, projectId: "prj_1", projectName: "Song")
        let e2 = try? rf.add(path: wav.path, projectId: "prj_1", projectName: "Song")
        let stored = (try? Data(contentsOf: rf.file)).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSON }
        let first = (stored?["references"] as? [JSON])?.first
        check(e1 != nil && e2 != nil && e1!.id != e2!.id && e1!.id.hasPrefix("ref_") && e1!.id.count == 20 && e1!.label == "My Reference" &&
              e1!.revision == renderRevision(wav.path) && (first?["project"] as? JSON)?["id"] as? String == "prj_1",
              "reference: approved for the open project with an opaque id and the file's revision")
        check((try? rf.add(path: wav.path, projectId: "", projectName: "")) == nil, "reference: no project open, nothing approved")
        let mp3 = tmpR.appendingPathComponent("x.mp3")
        try? Data(repeating: 0, count: 8).write(to: mp3)
        check((try? rf.add(path: mp3.path, projectId: "prj_1", projectName: "Song")) == nil, "reference: only WAV or AIFF (what the extension reads)")
        try? rf.revoke(e1?.id ?? "")
        check(rf.load().map(\.id) == [e2?.id ?? "?"], "reference: revoking removes only that id")
        Thread.sleep(forTimeInterval: 0.01)
        try? Data(repeating: 1, count: 96).write(to: wav)
        check(rf.load().first?.current == false, "reference: a replaced file is no longer the approved one")
    }
    // the passage every take renders (#51): project, tracks and range, shown above the player
    let passage: JSON = ["project": ["id": "prj_1", "name": "Song"], "tracks": ["Bass", "Keys"], "from": "9.1.1.0", "to": "17.1.1.0"]
    check(Audition.passageText(passage) == "Song · Bass, Keys · 9.1.1.0 – 17.1.1.0", "audition: the passage names project, tracks and range",
          Audition.passageText(passage) ?? "nil")
    check(Audition.passageText(["tracks": NSNull(), "from": "1.1.1.0", "to": "5.1.1.0"]) == "the mix · 1.1.1.0 – 5.1.1.0" &&
          Audition.passageText(nil) == nil && Audition.passageText([:]) == nil,
          "audition: a mix render is 'the mix'; no passage, no line")
    var withPassage = prepared
    withPassage["passage"] = passage
    check((try? Audition(prepared: withPassage))?.passage == "Song · Bass, Keys · 9.1.1.0 – 17.1.1.0", "audition: prepare carries the passage")
    let record: JSON = ["id": "aud_2", "takes": [["file": "/r/a.wav", "revision": "rv_a"], ["file": "/r/b.wav", "revision": "rv_b"]],
                        "order": [1, 0], "passage": passage]
    check((try? Audition(record: record))?.passage?.hasPrefix("Song") == true, "audition: a kept audition (auditions.json) carries the passage too")
    // keys: numbers choose, arrows step around, space plays
    au.current = 3
    check(au.key("2") == .select(2) && au.key("]") == .select(1) && au.key("[") == .select(2) && au.key(" ") == .playPause && au.key("7") == nil,
          "audition: keys 1-3, next and previous wrap, space plays, other numbers do nothing")
    // one clock: the shortest take is the loop, switching keeps the position
    let clock = LoopClock(lengths: [8.0, 8.0, 7.5])!
    check(clock.length == 7.5 && abs(clock.position(elapsed: 9.0) - 1.5) < 1e-9 && abs(clock.position(elapsed: 2.0, start: 7.0) - 1.5) < 1e-9,
          "audition: one loop clock over the shortest take; the position carries over a switch")
    check(LoopClock(lengths: [8.0, 0]) == nil, "audition: a take without audio has no clock (the player explains it)")
    // votes against the exact take heard
    let revs = ["/r/render-a.wav": "rv_a", "/r/render-b.wav": "rv_b", "/r/render-c.wav": "rv_c"]
    au.current = 2
    let v = au.vote(feedback: "warmer", currentRevisions: revs)
    check(v == AuditionVote(take: 2, revision: "rv_b", feedback: "warmer"), "audition: a vote names the take heard and its revision")
    var rerendered = revs
    rerendered["/r/render-b.wav"] = "rv_b2"
    check(au.vote(feedback: "", currentRevisions: rerendered) == nil && au.outdated(currentRevisions: rerendered) == [2],
          "audition: a re-rendered take is outdated, a vote for it is refused")
    // restart: the state survives encoding
    let data = try? JSONEncoder().encode(au)
    let back = data.flatMap { try? JSONDecoder().decode(Audition.self, from: $0) }
    check(back == au && back?.votes.count == 1, "audition: the mapping and votes survive a restart (Codable)")
    au.reveal(["takes": [["take": 1, "label": "var 2", "candidate": "var_2"], ["take": 2, "label": "var 1", "candidate": "var_1"],
                         ["take": 3, "label": "original"]]])
    check(au.revealed && au.displayName(3) == "C · original" && au.takes[1].candidate == "var_1", "audition: reveal names every take")
    // N-take level matching
    let m = [Metrics(lufs: -14, truePeak: -1, seconds: 8, sampleRate: 48000), Metrics(lufs: -11, truePeak: 0.5, seconds: 8, sampleRate: 48000),
             Metrics(lufs: nil, truePeak: nil, seconds: 8, sampleRate: 48000), Metrics(lufs: -16.5, truePeak: -3, seconds: 8, sampleRate: 48000)]
    let g = matchLevels(m)
    check(g == [-2.5, -5.5, 0, 0], "audition: N takes turned down to the quietest, a silent one unchanged", "\(g)")
    check(matchLevels(m, enabled: false) == [0, 0, 0, 0] && matchLevels([m[0], m[2]]) == [0, 0], "audition: off, or one measurable take: no matching")
    await runAuditionPlayerTests()
}

/** the player's side (#51): the record as the extension keeps it, letters that never reshuffle, one clock with a loop
 *  range that carries the playhead, gains, keys, and the choice file audition_takes reads */
func runAuditionPlayerTests() async {
    let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("companion-audition-\(getpid())")
    try? FileManager.default.removeItem(at: tmp)
    try? FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
    let files = AuditionFiles(root: tmp)
    check((try? files.load())?.isEmpty == true, "audition files: no auditions.json is no auditions, not an error")

    // three renders on disk, so revisions are real
    var paths: [String] = []
    for n in ["a", "b", "c"] {
        let p = tmp.appendingPathComponent("render-\(n).wav").path
        FileManager.default.createFile(atPath: p, contents: Data(repeating: 1, count: 100))
        paths.append(p)
    }
    // the revision as the extension computes it: a fixed file (name, size, mtime, content) against a value computed independently
    let fixed = tmp.appendingPathComponent("take.wav")
    FileManager.default.createFile(atPath: fixed.path, contents: Data(count: 10))
    var times = [timespec(tv_sec: 1_700_000_000, tv_nsec: 123_456_789), timespec(tv_sec: 1_700_000_000, tv_nsec: 123_456_789)]
    _ = utimensat(AT_FDCWD, fixed.path, &times, 0)
    check(String(format: "%016llx", fnv64("abc")) == "e16801510db89efd" && renderRevision(fixed.path) == "rv_7938cf3ebd0c",
          "audition files: the render revision is the extension's (FNV-1a of name, size, mtime, content)", renderRevision(fixed.path))
    check(renderRevision(tmp.appendingPathComponent("none.wav").path) == "", "audition files: a missing render has no revision")
    let rev = Dictionary(uniqueKeysWithValues: paths.map { ($0, renderRevision($0)) })

    // auditions.json as tools.cpp writes it: takes in the order given, 'order' = which one is heard first
    func take(_ i: Int, _ label: String, _ cand: Any, _ lufs: Double) -> JSON {
        ["label": label, "candidate": cand, "file": paths[i], "revision": rev[paths[i]]!,
         "metrics": ["integrated_lufs": lufs, "true_peak_dbtp": -1.0, "length_s": 8.0, "silent": false]]
    }
    let rec: JSON = ["id": "aud_1234abcd", "created": "2026-12-16T10:00:00", "blind": true, "revealed": false,
                     "takes": [take(0, "original", NSNull(), -14), take(1, "var 1", "var_1", -11), take(2, "var 2", "var_2", -12)],
                     "order": [2, 0, 1], "gain_db": [-2.0, 0.0, -3.0], "level_note": "Matched", "notes": [String](), "votes": [JSON]()]
    let old: JSON = ["id": "aud_old", "created": "2026-12-15T10:00:00", "blind": false, "revealed": true,
                     "takes": [take(0, "x", NSNull(), -14), take(1, "y", NSNull(), -14)], "order": [0, 1], "gain_db": [0.0, 0.0], "votes": [JSON](),
                     "choice": ["take": 2, "revision": "rv_y", "ranking": [2, 1], "notes": "", "by": "claude", "at": "t"]]
    func writeRecords(_ list: [JSON]) { try? JSONSerialization.data(withJSONObject: list).write(to: files.auditions) }
    writeRecords([old, rec])
    guard let loaded = try? files.load(), loaded.count == 2, var au = loaded.first else {
        check(false, "audition files: auditions.json read")
        return
    }
    check(au.id == "aud_1234abcd" && loaded[1].id == "aud_old" && au.isPending && !loaded[1].isPending,
          "audition files: newest first; pending until a choice")
    check(au.takes.map(\.file) == [paths[2], paths[0], paths[1]] && au.takes.map(\.gainDb) == [-2, 0, -3] && au.takes.map(\.letter) == ["A", "B", "C"],
          "audition: the extension's order is the letters' order, each with its own gain")
    let again = try? files.load()
    check(again?.first?.takes == au.takes, "audition: the letters stay the same after a reload (shuffled once, by the extension)")
    check(au.takes.map { au.displayName($0.number) } == ["A", "B", "C"] && au.takes[0].label == "var 2",
          "audition: the record knows the names, the player shows only letters until the choice")

    // keys: letters as shown, loop keys
    au.current = 1
    check(au.key("c") == .select(3) && au.key("B") == .select(2) && au.key("d") == nil && au.key("i") == .loopIn && au.key("o") == .loopOut
          && au.key("l") == .loopClear && au.key("\u{F702}") == .select(3), "audition: keys a-c choose, i/o/l set and clear the loop, left wraps")

    // one clock with a loop range: playback from the playhead runs to the loop's end, then loops the range
    let clock = LoopClock(lengths: [8.0, 8.0, 7.9])!
    let loop = clock.loop(5.0, 2.0)!
    check(loop == LoopRange(start: 2, end: 5) && clock.loop(1, 1.1) == nil && clock.loop(0, 7.9) == nil && clock.loop(-1, 99) == nil,
          "audition: a loop range from two playheads, in any order; too short or everything is no range")
    check(abs(clock.position(elapsed: 1.0, start: 3.0, loop: loop) - 4.0) < 1e-9 && abs(clock.position(elapsed: 2.5, start: 3.0, loop: loop) - 2.5) < 1e-9
          && abs(clock.position(elapsed: 7.0, start: 2.0, loop: loop) - 3.0) < 1e-9 && abs(clock.position(elapsed: 9.4, start: 0, loop: nil) - 1.5) < 1e-9,
          "audition: the playhead runs to the loop's end, then loops the range; without a range, the shortest take")
    check(clock.carry(3.5, into: loop) == 3.5 && clock.carry(6.0, into: loop) == 2.0 && clock.carry(1.0, into: nil) == 1.0 && clock.carry(7.9, into: nil) == 0,
          "audition: a new range or a restart carries the playhead over when it is inside, else starts the range")

    // level matching: the extension's gains, never above 0; off = as rendered
    check(playbackGain(db: -6.0206, matching: true) < 0.501 && playbackGain(db: -6.0206, matching: true) > 0.499 && playbackGain(db: 3, matching: true) == 1
          && playbackGain(db: -6, matching: false) == 1, "audition: playback gain from gain_db, never louder, unity when matching is off")

    // ranking, then the choice: refused for a re-rendered or missing take, the ranking starts with the pick
    check(au.parseRanking("c, a b a x 9") == [3, 1, 2] && au.parseRanking("2 > 3") == [2, 3], "audition: a ranking from letters or numbers, best first")
    var changed = rev
    changed[paths[0]] = "rv_other"
    var refused: AuditionError?
    do { _ = try au.choose(take: 2, currentRevisions: changed, at: "t") } catch { refused = error as? AuditionError }
    check(refused == .outdated("B") && !au.revealed && au.choice == nil, "audition: a pick of a re-rendered take is refused and reveals nothing")
    changed[paths[0]] = ""
    do { _ = try au.choose(take: 2, currentRevisions: changed, at: "t") } catch { refused = error as? AuditionError }
    check(refused == .missing("B"), "audition: a pick of a missing render is refused")
    guard let c = try? au.choose(take: 3, ranking: [1, 3, 9], notes: "airier", currentRevisions: rev, at: "2026-12-16T10:05:00") else {
        check(false, "audition: a pick")
        return
    }
    check(c.take == 3 && c.revision == rev[paths[1]] && c.ranking == [3, 1] && !au.revealed && au.displayName(3) == "C",
          "audition: the pick names the exact take heard, its ranking starts with it; still blind until the extension accepts it")
    do { _ = try au.choose(take: 1, currentRevisions: rev, at: "t") } catch { refused = error as? AuditionError }
    check(refused == .decided("C"), "audition: one choice per audition")

    // the choice file: where audition_takes reads it, the letter for people, atomic, and seen again after a restart
    try? files.write(c)
    let written = (try? Data(contentsOf: files.choiceFile("aud_1234abcd"))).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSON }
    check(written?["take"] as? Int == 3 && written?["letter"] as? String == "C" && written?["revision"] as? String == rev[paths[1]]
          && written?["ranking"] as? [Int] == [3, 1] && written?["notes"] as? String == "airier" && written?["audition"] as? String == "aud_1234abcd",
          "audition files: the choice is written to audition-choices/<id>.json", "\(written ?? [:])")
    let reloaded = (try? files.load())?.first
    check(reloaded?.choice == c && reloaded?.choicePending == true && reloaded?.revealed == false && reloaded?.isPending == false,
          "audition files: after a restart the written choice is shown, waiting for the extension to read it")
    // the extension merged it (and removed the file): the record carries the choice
    try? FileManager.default.removeItem(at: files.choiceFile("aud_1234abcd"))
    var merged = rec
    merged["revealed"] = true
    merged["choice"] = ["take": 3, "file": paths[1], "revision": rev[paths[1]]!, "ranking": [3, 1], "notes": "airier", "by": "companion", "at": "x"]
    writeRecords([old, merged])
    let m2 = (try? files.load())?.first
    check(m2?.choice?.take == 3 && m2?.choicePending == false && m2?.revealed == true, "audition files: a choice the extension read is no longer pending")
    var refusedRec = rec
    refusedRec["choice_refused"] = ["take": 1, "why": "take A was re-rendered: prepare a new audition"]
    writeRecords([refusedRec])
    check((try? files.load())?.first?.choiceRefused?.contains("re-rendered") == true && (try? files.load())?.first?.isPending == true,
          "audition files: a refused choice is explained and the audition is open again")
    check((try? AuditionFiles(root: tmp).write(AuditionChoice(audition: "../x", take: 1, revision: "", ranking: [], notes: ""))) == nil,
          "audition files: an id with a path is refused")
    try? Data("{ broken".utf8).write(to: files.auditions)
    check((try? files.load()) == nil, "audition files: a broken auditions.json is an error, not an empty list")
    try? FileManager.default.removeItem(at: tmp)
}
