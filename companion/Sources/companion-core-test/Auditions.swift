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
    check(au.displayName(2) == "Take 2" && au.takes.allSatisfy { $0.label == nil }, "audition: blind shows numbers only")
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
    check(au.revealed && au.displayName(3) == "3: original" && au.takes[1].candidate == "var_1", "audition: reveal names every take")
    // N-take level matching
    let m = [Metrics(lufs: -14, truePeak: -1, seconds: 8, sampleRate: 48000), Metrics(lufs: -11, truePeak: 0.5, seconds: 8, sampleRate: 48000),
             Metrics(lufs: nil, truePeak: nil, seconds: 8, sampleRate: 48000), Metrics(lufs: -16.5, truePeak: -3, seconds: 8, sampleRate: 48000)]
    let g = matchLevels(m)
    check(g == [-2.5, -5.5, 0, 0], "audition: N takes turned down to the quietest, a silent one unchanged", "\(g)")
    check(matchLevels(m, enabled: false) == [0, 0, 0, 0] && matchLevels([m[0], m[2]]) == [0, 0], "audition: off, or one measurable take: no matching")
}
