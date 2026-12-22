// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Plain words for what the menu bar shows: an assistant's name as people know it, what a change set touched (tracks
// and bars, from list_changes' one-line summaries) and each assistant's connection as connect-clients reports it.
import Foundation

/** an assistant's name as people know it: "claude-code 2.1" is Claude Code, "codex-mcp-client 0.179.0" is Codex */
public enum AssistantName {
    static let known: [(String, String)] = [
        ("claude-code", "Claude Code"), ("claude-ai", "Claude Desktop"), ("claude desktop", "Claude Desktop"),
        ("codex", "Codex"), ("chatgpt", "ChatGPT"), ("antigravity", "Antigravity"), ("gemini-cli", "Gemini CLI"),
        ("gemini", "Gemini"), ("cursor", "Cursor"), ("cubase mcp companion", "Cubase MCP"),
    ]

    public static func display(_ client: String) -> String {
        let lower = client.lowercased().trimmingCharacters(in: .whitespaces)
        if lower.isEmpty { return "" }
        for (prefix, name) in known where lower.hasPrefix(prefix) { return name }
        // "some-client 1.2.3": without the version, words capitalized
        var words = client.split(separator: " ").map(String.init)
        if words.count > 1, let last = words.last, last.first?.isNumber == true { words.removeLast() }
        return words.joined(separator: " ").split(whereSeparator: { $0 == "-" || $0 == "_" })
            .map { $0.prefix(1).uppercased() + $0.dropFirst() }.joined(separator: " ")
    }
}

/** What a change set touched, read from its records' summaries ("Set volume … track=Drums from=9.1.1.0 to=17.1.1.0"),
 *  as the extension writes them (recordSummary: the tool's title, then key=value for a fixed list of keys). */
public struct ChangeScope: Equatable {
    public var tracks: [String] = []
    public var fromBar: Int?
    public var toBar: Int?
    /** each record as "title · track" */
    public var lines: [String] = []

    public init() {}

    /** the keys recordSummary writes, in its order */
    static let keys = ["track", "name", "tracks", "bpm", "volume_db", "pan", "from", "to", "start", "plugin", "slot", "strength", "grid"]

    /** the title and the key=value pairs of one summary; a value runs up to the next " key=" */
    public static func parse(summary: String) -> (title: String, values: [String: String]) {
        var marks: [(key: String, at: String.Index)] = []
        for k in keys {
            var from = summary.startIndex
            while let r = summary.range(of: " \(k)=", range: from ..< summary.endIndex) {
                marks.append((k, r.lowerBound))
                from = r.upperBound
            }
        }
        marks.sort { $0.at < $1.at }
        guard let first = marks.first else { return (summary.replacingOccurrences(of: " (failed)", with: ""), [:]) }
        var values: [String: String] = [:]
        for (i, m) in marks.enumerated() {
            let start = summary.index(m.at, offsetBy: m.key.count + 2)
            let end = i + 1 < marks.count ? marks[i + 1].at : summary.endIndex
            var v = String(summary[start ..< end])
            if i + 1 == marks.count, v.hasSuffix(" (failed)") { v = String(v.dropLast(9)) }
            if values[m.key] == nil { values[m.key] = v }
        }
        return (String(summary[..<first.at]), values)
    }

    static func bar(_ pos: String) -> Int? {
        let t = pos.trimmingCharacters(in: CharacterSet(charactersIn: "\" "))
        guard let head = t.split(separator: ".").first, let n = Int(head), n >= 1 else { return nil }
        return n
    }

    static func trackList(_ v: String) -> [String] {
        if let d = v.data(using: .utf8), let a = try? JSONSerialization.jsonObject(with: d) as? [String] { return a }
        if v.hasSuffix(" items") { return [] }
        return [v.trimmingCharacters(in: CharacterSet(charactersIn: "\" "))]
    }

    public static func of(records: [JSON]) -> ChangeScope {
        var s = ChangeScope()
        for r in records where r["error"] == nil {
            let (title, v) = parse(summary: r["summary"] as? String ?? "")
            var named: [String] = []
            if let t = v["track"] { named.append(contentsOf: trackList(t)) }
            if let t = v["tracks"] { named.append(contentsOf: trackList(t)) }
            for t in named where !t.isEmpty && !s.tracks.contains(t) { s.tracks.append(t) }
            let shortTitle = title.replacingOccurrences(of: " …", with: "").trimmingCharacters(in: .whitespaces)
            s.lines.append(named.isEmpty ? shortTitle : "\(shortTitle) · \(named.joined(separator: ", "))")
            for k in ["from", "start"] { if let p = v[k].flatMap(bar) { s.fromBar = min(s.fromBar ?? p, p) } }
            // an end at the start of a bar (17.1.1.0) ends with the bar before it
            if let t = v["to"], let p = bar(t) {
                let rest = t.trimmingCharacters(in: CharacterSet(charactersIn: "\" ")).split(separator: ".").dropFirst().map { Int($0) ?? 0 }
                let last = rest.enumerated().allSatisfy { $0.element == ($0.offset == 2 ? 0 : 1) } && p > 1 ? p - 1 : p
                s.toBar = max(s.toBar ?? last, last)
            }
        }
        return s
    }

    /** "Drums, Bass · bars 9–17" in the given words (the UI translates "bars" and "bar") */
    public func describe(bars: String = "bars", bar: String = "bar") -> String {
        var parts: [String] = []
        if !tracks.isEmpty { parts.append(tracks.prefix(3).joined(separator: ", ") + (tracks.count > 3 ? " …" : "")) }
        if let a = fromBar, let b = toBar, b > a { parts.append("\(bars) \(a)–\(b)") } else if let a = fromBar { parts.append("\(bar) \(a)") }
        return parts.joined(separator: " · ")
    }
}

/** an assistant as connect-clients status reports it: one tab-separated line per assistant */
public struct AssistantConnection: Equatable, Identifiable {
    public enum State: String { case connected, plugin, notConnected = "not-connected", notInstalled = "not-installed" }
    public var id: String
    public var label: String
    public var state: State

    public init(id: String, label: String, state: State) {
        self.id = id
        self.label = label
        self.state = state
    }

    /** "status<TAB>id<TAB>label<TAB>state" lines; anything else is ignored */
    public static func parse(_ output: String) -> [AssistantConnection] {
        output.split(separator: "\n").compactMap { line in
            let f = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
            guard f.count == 4, f[0] == "status", let st = State(rawValue: f[3]) else { return nil }
            return AssistantConnection(id: f[1], label: f[2], state: st)
        }
    }
}
