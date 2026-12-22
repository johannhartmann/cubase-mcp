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

    let p = ChangeScope.parse(summary: "Set volume, pan … track=Lead Vox volume_db=-3.0 pan=0.2")
    check(p.title == "Set volume, pan …" && p.values["track"] == "Lead Vox" && p.values["volume_db"] == "-3.0" && p.values["pan"] == "0.2",
          "summary: a track name with a space, then the next key", "\(p)")
    let q = ChangeScope.parse(summary: "Change notes track=Keys from=9.1.1.0 to=17.1.1.0 (failed)")
    check(q.values["to"] == "17.1.1.0", "summary: (failed) is not part of the last value", "\(q)")
    check(ChangeScope.parse(summary: "Save project").values.isEmpty, "summary: a title alone")

    let records: [JSON] = [["summary": "Change notes track=Demo Keys from=9.1.1.0 to=17.1.1.0"],
                           ["summary": "Set volume, pan … track=Demo Drums volume_db=2.0"],
                           ["summary": "Group tracks tracks=[\"Demo Bass\",\"Demo Keys\"] name=Band"],
                           ["summary": "Write notes track=Lost start=30.1.1.0", "error": "refused"]]
    let s = ChangeScope.of(records: records)
    check(s.tracks == ["Demo Keys", "Demo Drums", "Demo Bass"], "scope: the tracks in order, once each, failed records left out", "\(s.tracks)")
    check(s.fromBar == 9 && s.toBar == 16, "scope: an end at 17.1.1.0 is the end of bar 16", "\(String(describing: s.fromBar)) \(String(describing: s.toBar))")
    check(s.describe() == "Demo Keys, Demo Drums, Demo Bass · bars 9–16", "scope: in words", s.describe())
    let one = ChangeScope.of(records: [["summary": "Write notes track=Bass start=5.1.1.0"]])
    check(one.describe(bars: "Takte", bar: "Takt") == "Bass · Takt 5", "scope: a start alone is one bar, in the given words", one.describe())
    let mid = ChangeScope.of(records: [["summary": "Change notes track=X from=1.1.1.0 to=4.3.1.0"]])
    check(mid.toBar == 4, "scope: an end inside a bar keeps that bar")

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
