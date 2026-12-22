// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Blind auditions of several takes (issue #51): the companion's side of the extension's audition_takes. The extension
// binds each take to its render revision, matches levels and shuffles once (auditions.json); this keeps what the
// player needs (files, gains, one loop clock with an optional loop range, the keys), what may be shown (letters until
// the choice) and writes the musician's choice where audition_takes reads it (audition-choices/<id>.json).
import Foundation

/** the neutral name of a take heard: 1 = A, 2 = B ... (the extension answers with the same letters) */
public func auditionLetter(_ number: Int) -> String {
    guard number >= 1, number <= 26, let u = UnicodeScalar(64 + number) else { return "\(number)" }
    return String(Character(u))
}

public struct AuditionTake: Codable, Equatable {
    public var number: Int        // 1-based: the order heard (shuffled in a blind audition), shown as a letter
    public var file: String
    public var revision: String
    public var gainDb: Double     // playback gain, never above 0
    public var label: String?     // hidden while blind (nil from prepare; from the record it is known but not shown)
    public var candidate: String? // a create_variations candidate id, when the take is one
    public var seconds: Double?   // the measured length (record), or filled by the player when it loads the file
    public var lufs: Double?      // measured, shown only after the reveal
    public var truePeak: Double?
    public var silent: Bool

    public init(number: Int, file: String, revision: String, gainDb: Double, label: String? = nil, candidate: String? = nil,
                seconds: Double? = nil, lufs: Double? = nil, truePeak: Double? = nil, silent: Bool = false) {
        self.number = number
        self.file = file
        self.revision = revision
        self.gainDb = gainDb
        self.label = label
        self.candidate = candidate
        self.seconds = seconds
        self.lufs = lufs
        self.truePeak = truePeak
        self.silent = silent
    }

    public var letter: String { auditionLetter(number) }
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

/** the musician's pick: the take heard (its number and exact revision), optionally a ranking (best first, the pick
 *  first) and notes. Written by the companion, merged into the record by the extension. */
public struct AuditionChoice: Codable, Equatable {
    public var audition: String
    public var take: Int
    public var revision: String
    public var ranking: [Int]
    public var notes: String
    public var by: String
    public var at: String

    public init(audition: String, take: Int, revision: String, ranking: [Int], notes: String, by: String = "companion", at: String = "") {
        self.audition = audition
        self.take = take
        self.revision = revision
        self.ranking = ranking
        self.notes = notes
        self.by = by
        self.at = at
    }

    /** the file audition_takes reads (snake case keys, the letter for people reading it) */
    public var json: JSON {
        ["audition": audition, "take": take, "letter": auditionLetter(take), "revision": revision, "ranking": ranking,
         "notes": notes, "by": by, "at": at]
    }

    public init?(json j: JSON, audition: String) {
        guard let t = j["take"] as? Int else { return nil }
        self.init(audition: audition, take: t, revision: j["revision"] as? String ?? "", ranking: j["ranking"] as? [Int] ?? [t],
                  notes: j["notes"] as? String ?? "", by: j["by"] as? String ?? "companion", at: j["at"] as? String ?? "")
    }
}

public enum AuditionError: Error, Equatable, CustomStringConvertible {
    case decided(String)          // a choice was made already
    case noSuchTake(Int)
    case outdated(String)         // the take's render changed since the audition was prepared
    case missing(String)

    public var description: String {
        switch self {
        case .decided(let l): return "This audition is decided already (\(l))."
        case .noSuchTake(let n): return "There is no take \(auditionLetter(n))."
        case .outdated(let l): return "Take \(l) was re-rendered since the audition was prepared: what you hear is not what was measured. Ask your assistant to prepare a new audition."
        case .missing(let l): return "The render of take \(l) is missing. Ask your assistant to render it again and prepare a new audition."
        }
    }
}

public struct Audition: Codable, Identifiable, Equatable {
    public var id: String
    public var created: String
    public var blind: Bool
    public var revealed: Bool
    public var takes: [AuditionTake]  // in the order heard
    public var levelNote: String
    public var notes: [String]
    public var votes: [AuditionVote]
    public var current: Int           // the take playing (number)
    public var choice: AuditionChoice?
    public var choicePending: Bool    // written by the companion, not yet read by the extension
    public var choiceRefused: String? // the extension did not accept the choice (why)
    public var passage: String?       // what every take renders: project · tracks · range (nil: not known to be one passage)

    /** "Song · Bass, Keys · 9.1.1.0 – 17.1.1.0" from audition_takes' passage; nil when it says nothing */
    public static func passageText(_ p: JSON?) -> String? {
        guard let p = p else { return nil }
        var parts: [String] = []
        if let name = (p["project"] as? JSON)?["name"] as? String, !name.isEmpty { parts.append(name) }
        if let tracks = p["tracks"] as? [Any], !tracks.isEmpty {
            parts.append(tracks.map { ($0 as? String) ?? (($0 as? JSON)?["name"] as? String) ?? "\($0)" }.joined(separator: ", "))
        } else {
            parts.append("the mix")
        }
        if let from = p["from"] as? String, let to = p["to"] as? String { parts.append("\(from) – \(to)") }
        return parts.count > 1 ? parts.joined(separator: " · ") : nil
    }

    /** from audition_takes prepare (or status) */
    public init(prepared r: JSON) throws {
        guard let id = r["audition"] as? String, let list = r["takes"] as? [JSON], !list.isEmpty else {
            throw MCPError.protocolError("audition_takes did not return an audition")
        }
        self.id = id
        created = ""
        blind = r["blind"] as? Bool ?? true
        revealed = r["revealed"] as? Bool ?? !blind
        takes = list.compactMap { t in
            guard let n = t["take"] as? Int else { return nil }
            return AuditionTake(number: n, file: t["file"] as? String ?? "", revision: t["revision"] as? String ?? "",
                                gainDb: min(0, t["gain_db"] as? Double ?? 0), label: t["label"] as? String, candidate: t["candidate"] as? String)
        }.sorted { $0.number < $1.number }
        levelNote = r["level_match"] as? String ?? ""
        notes = r["notes"] as? [String] ?? []
        passage = Audition.passageText(r["passage"] as? JSON)
        votes = []
        current = takes.first?.number ?? 1
        choice = nil
        choicePending = false
        choiceRefused = nil
    }

    /** from a record of auditions.json (the extension's own file): the takes in the order heard, as the extension
     *  stored it once. The mapping is never shuffled again here, so it is the same after every reload and restart. */
    public init(record r: JSON) throws {
        guard let id = r["id"] as? String, let stored = r["takes"] as? [JSON], let order = r["order"] as? [Int], !order.isEmpty,
              order.allSatisfy({ $0 >= 0 && $0 < stored.count }), Set(order).count == order.count else {
            throw MCPError.protocolError("an audition record without takes or order")
        }
        self.id = id
        created = r["created"] as? String ?? ""
        blind = r["blind"] as? Bool ?? true
        revealed = r["revealed"] as? Bool ?? !blind
        let gains = r["gain_db"] as? [Double] ?? []
        takes = order.enumerated().map { k, i in
            let t = stored[i]
            let m = t["metrics"] as? JSON ?? [:]
            return AuditionTake(number: k + 1, file: t["file"] as? String ?? "", revision: t["revision"] as? String ?? "",
                                gainDb: min(0, k < gains.count ? gains[k] : 0), label: t["label"] as? String, candidate: t["candidate"] as? String,
                                seconds: m["length_s"] as? Double, lufs: m["integrated_lufs"] as? Double, truePeak: m["true_peak_dbtp"] as? Double,
                                silent: m["silent"] as? Bool ?? false)
        }
        levelNote = r["level_note"] as? String ?? ""
        notes = r["notes"] as? [String] ?? []
        passage = Audition.passageText(r["passage"] as? JSON)
        votes = (r["votes"] as? [JSON] ?? []).compactMap { v in
            guard let t = v["take"] as? Int else { return nil }
            return AuditionVote(take: t, revision: v["revision"] as? String ?? "", feedback: v["feedback"] as? String ?? "")
        }
        current = 1
        choice = (r["choice"] as? JSON).flatMap { AuditionChoice(json: $0, audition: id) }
        choicePending = false
        choiceRefused = (r["choice_refused"] as? JSON)?["why"] as? String
    }

    /** a neutral letter while blind and undecided; the letter and what it was after the reveal */
    public func displayName(_ number: Int) -> String {
        guard let t = takes.first(where: { $0.number == number }) else { return auditionLetter(number) }
        if blind && !revealed { return t.letter }
        return t.label.map { "\(t.letter) · \($0)" } ?? t.letter
    }

    /** waiting for the musician (no choice yet, also none written by the companion) */
    public var isPending: Bool { choice == nil }

    /** prepared within the last hours (created is local time, "2026-12-19T10:55:27") */
    public func isRecent(hours: Double = 12, now: Date = Date()) -> Bool {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"
        guard let d = f.date(from: String(created.prefix(19))) else { return false }
        return now.timeIntervalSince(d) < hours * 3600 && d.timeIntervalSince(now) < 300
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

    /** a key pressed in the player: 1 to 9 or a to h choose that take at the current position, arrows and [ ] step,
     *  space plays, i and o set the loop's start and end at the playhead, l clears the loop */
    public enum Key: Equatable { case select(Int), playPause, loopIn, loopOut, loopClear }
    public func key(_ characters: String) -> Key? {
        switch characters.lowercased() {
        case " ": return .playPause
        case "\u{F703}", "]": return .select(current % takes.count + 1)                 // right arrow
        case "\u{F702}", "[": return .select((current + takes.count - 2) % takes.count + 1) // left arrow
        case "i": return .loopIn
        case "o": return .loopOut
        case "l": return .loopClear
        default:
            if let n = Int(characters), n >= 1, n <= takes.count { return .select(n) }
            if let c = characters.lowercased().unicodeScalars.first, characters.count == 1, c.value >= 97 {
                let n = Int(c.value) - 96
                if n <= takes.count, n <= 8 { return .select(n) }
            }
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

    /** "B C, a" or "2 3 1": take numbers, best first; letters and numbers beyond the takes and repeats are left out */
    public func parseRanking(_ text: String) -> [Int] {
        var out: [Int] = []
        for word in text.split(whereSeparator: { " ,;>/".contains($0) }) {
            let w = word.trimmingCharacters(in: .whitespaces).uppercased()
            let n = Int(w) ?? (w.count == 1 ? w.unicodeScalars.first.map { Int($0.value) - 64 } : nil)
            if let n, n >= 1, n <= takes.count, !out.contains(n) { out.append(n) }
        }
        return out
    }

    /** the pick, bound to the exact take heard: refused when undecidable (decided already, outdated or missing take).
     *  The ranking starts with the pick. It reveals nothing yet: the names show once the extension has accepted the
     *  pick (auditions.json records it), so a pick it refuses (a take re-rendered meanwhile) never showed them. */
    public mutating func choose(take n: Int, ranking: [Int] = [], notes: String = "", currentRevisions: [String: String], at: String) throws -> AuditionChoice {
        if let c = choice { throw AuditionError.decided(auditionLetter(c.take)) }
        guard let t = takes.first(where: { $0.number == n }) else { throw AuditionError.noSuchTake(n) }
        let now = currentRevisions[t.file] ?? ""
        if now.isEmpty { throw AuditionError.missing(t.letter) }
        if now != t.revision { throw AuditionError.outdated(t.letter) }
        var rank = [n]
        for r in ranking where r >= 1 && r <= takes.count && !rank.contains(r) { rank.append(r) }
        let c = AuditionChoice(audition: id, take: n, revision: t.revision, ranking: rank, notes: String(notes.prefix(2000)), at: at)
        choice = c
        choicePending = true
        return c
    }
}

//------------------------------------------------------------------------
/** The extension's audition files: auditions.json (read only here; the extension writes it) and one choice file per
 *  decided audition in audition-choices/ (written only here, atomically; the extension reads and removes it). */
public struct AuditionFiles {
    public let root: URL

    public init(root: URL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/cubase-mcp")) {
        self.root = root
    }

    public var auditions: URL { root.appendingPathComponent("auditions.json") }
    public var choices: URL { root.appendingPathComponent("audition-choices") }
    public func choiceFile(_ id: String) -> URL { choices.appendingPathComponent("\(id).json") }

    /** newest first, with a choice the companion wrote and the extension has not read yet; a broken file is an
     *  error (not an empty list) */
    public func load() throws -> [Audition] {
        guard FileManager.default.fileExists(atPath: auditions.path) else { return [] }
        let data = try Data(contentsOf: auditions)
        guard let list = try JSONSerialization.jsonObject(with: data) as? [JSON] else {
            throw MCPError.protocolError("\(auditions.path) is not a list of auditions")
        }
        return list.compactMap { r -> Audition? in
            guard var a = try? Audition(record: r) else { return nil }
            if a.choice == nil, !a.id.contains("/"), let d = try? Data(contentsOf: choiceFile(a.id)),
               let j = try? JSONSerialization.jsonObject(with: d) as? JSON, let c = AuditionChoice(json: j, audition: a.id) {
                a.choice = c
                a.choicePending = true // shown as picked, still blind until the extension accepts it
            }
            return a
        }.reversed()
    }

    /** writes the choice atomically (a temporary file, then rename) */
    public func write(_ c: AuditionChoice) throws {
        guard !c.audition.isEmpty, !c.audition.contains("/") else { throw MCPError.protocolError("an audition id without a name") }
        try FileManager.default.createDirectory(at: choices, withIntermediateDirectories: true)
        let data = try JSONSerialization.data(withJSONObject: c.json, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: choiceFile(c.audition), options: .atomic)
    }
}

/** a render's revision as the extension computes it (fileRevision in tools.cpp: FNV-1a 64 of
 *  name|size|mtime|content hash); "" when the file is missing. A file re-rendered at the same path gets another
 *  revision, also on a file system that keeps whole seconds (HFS+, exFAT) when the size stays the same. The content
 *  hash is reused for a file whose time is older than a few seconds and that is still the same file (inode and change
 *  time); a fresh file is read each time. */
public func renderRevision(_ path: String) -> String {
    var st = stat()
    guard stat(path, &st) == 0 else { return "" }
    let stamp = "\((path as NSString).lastPathComponent)|\(Int64(st.st_size))|\(Int64(st.st_mtimespec.tv_sec)).\(Int64(st.st_mtimespec.tv_nsec))"
    // The key also holds the file's identity (inode and change time), which setting the modification time back
    // does not restore: a file replaced at the same path with the same size and time is read again.
    let identity = "\(UInt64(st.st_dev)):\(UInt64(st.st_ino)):\(Int64(st.st_ctimespec.tv_sec)).\(Int64(st.st_ctimespec.tv_nsec))"
    let key = path + "\n" + stamp + "\n" + identity
    var content = contentHashCache.get(key)
    if content == nil {
        guard let h = fileContentHash(path) else { return "" }
        content = h
        if Int64(time(nil)) - Int64(st.st_mtimespec.tv_sec) > 3 { contentHashCache.set(key, h) }
    }
    return "rv_" + String(String(format: "%016llx", fnv64(stamp + "|" + String(format: "%016llx", content!))).prefix(12))
}

/** FNV-1a 64 of a file's bytes; nil if it cannot be read */
public func fileContentHash(_ path: String) -> UInt64? {
    guard let fh = FileHandle(forReadingAtPath: path) else { return nil }
    defer { try? fh.close() }
    var h: UInt64 = 1469598103934665603
    while true {
        let chunk: Data?
        do { chunk = try fh.read(upToCount: 65536) } catch { return nil }
        guard let chunk, !chunk.isEmpty else { break } // nil or empty: the end of the file
        chunk.withUnsafeBytes { (p: UnsafeRawBufferPointer) in
            for b in p { h = (h ^ UInt64(b)) &* 1099511628211 }
        }
    }
    return h
}

private final class ContentHashCache: @unchecked Sendable {
    private let lock = NSLock()
    private var map: [String: UInt64] = [:]
    func get(_ k: String) -> UInt64? { lock.lock(); defer { lock.unlock() }; return map[k] }
    func set(_ k: String, _ v: UInt64) {
        lock.lock(); defer { lock.unlock() }
        if map.count > 4096 { map.removeAll() }
        map[k] = v
    }
}
private let contentHashCache = ContentHashCache()

public func fnv64(_ s: String) -> UInt64 {
    var h: UInt64 = 1469598103934665603
    for b in s.utf8 { h = (h ^ UInt64(b)) &* 1099511628211 }
    return h
}

//------------------------------------------------------------------------
/** a passage of the takes to loop, in seconds from their start */
public struct LoopRange: Equatable, Codable {
    public var start: Double
    public var end: Double
    public init(start: Double, end: Double) {
        self.start = start
        self.end = end
    }
    public var length: Double { end - start }
}

/** One clock for every take: the loop is the shortest take (longer ones are cut, said in the notes), optionally
 *  narrowed to a range; switching keeps the position, a new range or a restart carries it over. */
public struct LoopClock: Equatable {
    public let length: Double
    public static let shortestLoop = 0.25 // seconds: anything shorter is not a passage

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

    /** the same with a loop range: playback from 'start' runs to the range's end, then loops the range */
    public func position(elapsed: Double, start: Double, loop: LoopRange?) -> Double {
        guard let l = loop else { return position(elapsed: elapsed, start: start) }
        let p = start + max(0, elapsed)
        if p < l.end { return p }
        return l.start + (p - l.end).truncatingRemainder(dividingBy: l.length)
    }

    /** a loop range from two playhead positions (in any order), inside the takes; nil when it is too short or
     *  covers everything (that is no loop range, the whole passage loops anyway) */
    public func loop(_ a: Double, _ b: Double) -> LoopRange? {
        let s = max(0, min(a, b)), e = min(length, max(a, b))
        guard e - s >= Self.shortestLoop, s > 0 || e < length else { return nil }
        return LoopRange(start: s, end: e)
    }

    /** where playback goes on after a switch of the range or a restart: the same position when it is inside the
     *  range, otherwise the range's start */
    public func carry(_ position: Double, into loop: LoopRange?) -> Double {
        let p = min(max(0, position), length)
        guard let l = loop else { return p >= length ? 0 : p }
        return p >= l.start && p < l.end ? p : l.start
    }
}

/** the playback gain of a take: its matched gain (never above 0 dB, so nothing clips that did not), or unity with
 *  matching off */
public func playbackGain(db: Double, matching: Bool) -> Float {
    matching ? dbToGain(min(0, db)) : 1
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
