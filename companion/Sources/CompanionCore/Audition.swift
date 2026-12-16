// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Blind auditions of several takes (issue #51): the companion's side of the extension's audition_takes. The extension
// binds each take to its render revision, matches levels and shuffles once; this keeps what the player needs (files,
// gains, the take playing, one loop clock, the keys) and what may be shown (numbers until reveal).
import Foundation

public struct AuditionTake: Codable, Equatable {
    public var number: Int        // 1-based: the order heard (shuffled in a blind audition)
    public var file: String
    public var revision: String
    public var gainDb: Double     // playback gain, never above 0
    public var label: String?     // nil while blind
    public var candidate: String? // a create_variations candidate id, when the take is one
    public var seconds: Double?   // filled by the player when it loads the file

    public init(number: Int, file: String, revision: String, gainDb: Double, label: String? = nil, candidate: String? = nil) {
        self.number = number
        self.file = file
        self.revision = revision
        self.gainDb = gainDb
        self.label = label
        self.candidate = candidate
    }
}

public struct AuditionVote: Codable, Equatable {
    public var take: Int
    public var revision: String
    public var feedback: String

    public init(take: Int, revision: String, feedback: String) {
        self.take = take
        self.revision = revision
        self.feedback = feedback
    }
}

public struct Audition: Codable, Identifiable, Equatable {
    public var id: String
    public var blind: Bool
    public var revealed: Bool
    public var takes: [AuditionTake]
    public var levelNote: String
    public var notes: [String]
    public var votes: [AuditionVote]
    public var current: Int // the take playing (number)

    /** from audition_takes prepare (or status) */
    public init(prepared r: JSON) throws {
        guard let id = r["audition"] as? String, let list = r["takes"] as? [JSON], !list.isEmpty else {
            throw MCPError.protocolError("audition_takes did not return an audition")
        }
        self.id = id
        blind = r["blind"] as? Bool ?? true
        revealed = r["revealed"] as? Bool ?? !blind
        takes = list.compactMap { t in
            guard let n = t["take"] as? Int else { return nil }
            return AuditionTake(number: n, file: t["file"] as? String ?? "", revision: t["revision"] as? String ?? "",
                                gainDb: min(0, t["gain_db"] as? Double ?? 0), label: t["label"] as? String, candidate: t["candidate"] as? String)
        }.sorted { $0.number < $1.number }
        levelNote = r["level_match"] as? String ?? ""
        notes = r["notes"] as? [String] ?? []
        votes = []
        current = takes.first?.number ?? 1
    }

    /** what the player shows: a number while blind, the label after reveal */
    public func displayName(_ number: Int) -> String {
        guard let t = takes.first(where: { $0.number == number }) else { return "Take \(number)" }
        if blind && !revealed { return "Take \(number)" }
        return t.label.map { "\(number): \($0)" } ?? "Take \(number)"
    }

    /** the labels and candidates from audition_takes reveal */
    public mutating func reveal(_ r: JSON) {
        guard let list = r["takes"] as? [JSON] else { return }
        for t in list {
            guard let n = t["take"] as? Int, let i = takes.firstIndex(where: { $0.number == n }) else { continue }
            takes[i].label = t["label"] as? String
            takes[i].candidate = t["candidate"] as? String
        }
        revealed = true
    }

    /** a key pressed in the player: 1 to 9 choose that take at the current position, arrows step, space plays */
    public enum Key: Equatable { case select(Int), playPause }
    public func key(_ characters: String) -> Key? {
        switch characters {
        case " ": return .playPause
        case "\u{F703}", "]": return .select(current % takes.count + 1)                 // right arrow
        case "\u{F702}", "[": return .select((current + takes.count - 2) % takes.count + 1) // left arrow
        default:
            if let n = Int(characters), n >= 1, n <= takes.count { return .select(n) }
            return nil
        }
    }

    /** takes whose render changed since the audition was prepared (file re-rendered or removed): their votes are
     *  outdated and the player must not play them as the take that was measured */
    public func outdated(currentRevisions: [String: String]) -> [Int] {
        takes.filter { currentRevisions[$0.file] != $0.revision }.map(\.number)
    }

    /** a vote for the take playing, bound to its revision; nil (refused) when that take is outdated */
    public mutating func vote(feedback: String, currentRevisions: [String: String]) -> AuditionVote? {
        guard let t = takes.first(where: { $0.number == current }), currentRevisions[t.file] == t.revision else { return nil }
        let v = AuditionVote(take: t.number, revision: t.revision, feedback: feedback)
        votes.append(v)
        return v
    }
}

/** One clock for every take: the loop is the shortest take (longer ones are cut, said in the notes), and switching
 *  keeps the position. */
public struct LoopClock: Equatable {
    public let length: Double

    /** nil when a take has no length (missing or empty file) */
    public init?(lengths: [Double]) {
        guard let m = lengths.min(), m > 0 else { return nil }
        length = m
    }

    /** the position in the loop after 'elapsed' seconds of playback from 'start' */
    public func position(elapsed: Double, start: Double = 0) -> Double {
        let p = (start + elapsed).truncatingRemainder(dividingBy: length)
        return p < 0 ? p + length : p
    }
}

/** N takes: each turned down to the quietest measurable one (gain <= 0, so matching never clips); silent ones stay. */
public func matchLevels(_ metrics: [Metrics], enabled: Bool = true) -> [Double] {
    let measured = metrics.compactMap(\.lufs)
    guard enabled, measured.count >= 2, let target = measured.min() else { return metrics.map { _ in 0 } }
    return metrics.map { m in m.lufs.map { (target - $0 * 1.0) } ?? 0 }
}

/** prepares an audition through the extension (it binds revisions, measures, matches and shuffles) */
public func prepareAudition(_ mcp: ToolCalling, takes: [(file: String, label: String, candidate: String?)], blind: Bool = true) async throws -> Audition {
    let list: [JSON] = takes.map { t in
        var j: JSON = ["file": t.file, "label": t.label]
        if let c = t.candidate { j["candidate"] = c }
        return j
    }
    return try Audition(prepared: try await mcp.call("audition_takes", ["action": "prepare", "takes": list, "blind": blind], timeout: 120))
}
