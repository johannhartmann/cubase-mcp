// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar's plain words: assistant names, what a change set touched, the assistants' connection list.
import CompanionCore
import Foundation

func runChangeInfoTests() {
    check(AssistantName.display("claude-code 2.1.4") == "Claude Code", "assistant name: Claude Code without its version")
    check(AssistantName.display("codex-mcp-client 0.179.0") == "Codex", "assistant name: Codex")
    check(AssistantName.display("Antigravity") == "Antigravity", "assistant name: Antigravity")
    check(AssistantName.display("my-own_tool 1.0") == "My Own Tool", "assistant name: an unknown one, readable")
    check(AssistantName.display("") == "", "assistant name: none")

    let records: [JSON] = [["title": "Change notes", "scope": ["tracks": ["Demo Keys from=🎹"], "from": "9.1.1.0", "to": "17.1.1.0"]],
                           ["title": "Set volume", "scope": ["tracks": ["Demo Drums"]]],
                           ["title": "Group tracks", "scope": ["tracks": ["Demo Bass", "Demo Keys from=🎹"]]],
                           ["scope": ["tracks": ["Lost"], "start": "30.1.1.0"], "error": "refused"]]
    let s = ChangeScope.of(records: records)
    check(s.tracks == ["Demo Keys from=🎹", "Demo Drums", "Demo Bass"], "scope: the tracks in order, once each, failed records left out", "\(s.tracks)")
    check(s.fromBar == 9 && s.toBar == 16, "scope: an end at 17.1.1.0 is the end of bar 16", "\(String(describing: s.fromBar)) \(String(describing: s.toBar))")
    check(s.describe() == "Demo Keys from=🎹, Demo Drums, Demo Bass · bars 9–16", "scope: in words", s.describe())
    let one = ChangeScope.of(records: [["scope": ["tracks": ["Bass"], "start": "5.1.1.0"]]])
    check(one.describe(bars: "Takte", bar: "Takt") == "Bass · Takt 5", "scope: a start alone is one bar, in the given words", one.describe())
    let mid = ChangeScope.of(records: [["scope": ["tracks": ["X"], "from": "1.1.1.0", "to": "4.3.1.0"]]])
    check(mid.toBar == 4, "scope: an end inside a bar keeps that bar")

    check(ChangeScope.of(records: [["summary": "track=X from=9"]]).tracks.isEmpty, "legacy summary remains display text")

    let fresh = try? Audition(record: ["id": "aud_1", "created": "2026-12-22T10:00:00", "blind": true, "revealed": false,
                                       "takes": [["file": "/x.wav", "revision": "r", "label": "a", "metrics": ["integrated_lufs": -14.0, "length_s": 4.0]]],
                                       "order": [0], "gain_db": [0.0], "votes": [JSON]()])
    let iso = DateFormatter(); iso.locale = Locale(identifier: "en_US_POSIX"); iso.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"
    let now = iso.date(from: "2026-12-22T12:00:00")!
    check(fresh?.isRecent(now: now) == true, "audition: two hours old is recent")
    check(fresh?.isRecent(now: now.addingTimeInterval(86400)) == false, "audition: a day old is not offered in the menu")
    let out = "status\tcodex\tCodex and the ChatGPT app\tconnected\nnoise\nstatus\tgemini-cli\tGemini CLI\tnot-installed\nstatus\tx\tX\tweird\n"
    let list = AssistantConnection.parse(out)
    check(list.map(\.id) == ["codex", "gemini-cli"] && list[0].state == .connected && list[1].state == .notInstalled,
          "assistants: status lines parsed, anything else ignored", "\(list)")
}
