// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A/B listening (issues #13, #14): loudness matching by playback gain, when a difference signal makes sense, and the
// record of one comparison (A before an edit, B after it, the change sets in between, the decision).
import Foundation

public struct Metrics: Codable, Equatable {
    public var lufs: Double?       // integrated; nil = silent or too short
    public var truePeak: Double?   // dBTP
    public var lra: Double?        // loudness range, LU
    public var correlation: Double?
    public var seconds: Double
    public var sampleRate: Double

    public init(lufs: Double?, truePeak: Double?, lra: Double? = nil, correlation: Double? = nil, seconds: Double, sampleRate: Double) {
        self.lufs = lufs
        self.truePeak = truePeak
        self.lra = lra
        self.correlation = correlation
        self.seconds = seconds
        self.sampleRate = sampleRate
    }

    /** from analyze_audio's structured result */
    public init(analysis a: JSON) {
        let loud = a["loudness"] as? JSON ?? [:]
        let silent = a["silent"] as? Bool ?? false
        lufs = silent ? nil : loud["integrated_lufs"] as? Double
        truePeak = silent ? nil : (a["level"] as? JSON)?["true_peak_dbtp"] as? Double
        lra = silent ? nil : loud["range_lu"] as? Double
        correlation = (a["stereo"] as? JSON)?["correlation"] as? Double
        seconds = a["length_s"] as? Double ?? 0
        sampleRate = a["sample_rate"] as? Double ?? 0
    }
}

public struct LevelMatch: Equatable {
    public var gainA: Double // dB applied while playing A (never above 0: matching never adds gain, so it cannot clip)
    public var gainB: Double
    public var matched: Bool
    public var note: String
}

/** The louder version is turned down to the quieter one. Silence or a missing measurement: no matching, said so. */
public func matchLevels(_ a: Metrics, _ b: Metrics, enabled: Bool = true) -> LevelMatch {
    guard enabled else { return LevelMatch(gainA: 0, gainB: 0, matched: false, note: "Level matching is off: you hear both as rendered.") }
    guard let la = a.lufs, let lb = b.lufs else {
        let which = a.lufs == nil && b.lufs == nil ? "Both are silent" : (a.lufs == nil ? "A is silent" : "B is silent")
        return LevelMatch(gainA: 0, gainB: 0, matched: false, note: "\(which): nothing to match, you hear both as rendered.")
    }
    let target = min(la, lb)
    let ga = (target - la * 1.0), gb = (target - lb)
    let diff = lb - la
    let note = abs(diff) < 0.05 ? "Both are equally loud (\(fmt(la)) LUFS)."
        : String(format: "B is %.1f dB %@ than A; the louder one is turned down while you listen. The files stay as they are.", abs(diff), diff > 0 ? "louder" : "quieter")
    return LevelMatch(gainA: ga, gainB: gb, matched: true, note: note)
}

private func fmt(_ v: Double) -> String { String(format: "%.1f", v) }

/** a B-minus-A signal only means something when both cover the same samples */
public func differenceAllowed(_ a: Metrics, _ b: Metrics) -> (Bool, String) {
    if a.sampleRate != b.sampleRate { return (false, "different sample rates") }
    if abs(a.seconds - b.seconds) > 0.002 { return (false, String(format: "different lengths (%.3f s and %.3f s)", a.seconds, b.seconds)) }
    return (true, "")
}

public func dbToGain(_ db: Double) -> Float { Float(pow(10.0, db / 20.0)) }

//------------------------------------------------------------------------
public struct Comparison: Codable, Identifiable, Equatable {
    public enum Status: String, Codable {
        case waitingForEdit // A is rendered; the assistant has not changed anything yet
        case readyToRenderB
        case ready          // A and B can be compared
        case bFailed
        case kept
        case reverted
        case partlyReverted
        case projectGone    // the project was closed: nothing can be rendered or reverted any more
    }

    public var id: String
    public var created: Date
    public var projectId: String
    public var projectName: String
    public var from: String
    public var to: String
    public var tracks: [String]
    public var aFile: String
    public var aMetrics: Metrics?
    public var bFile: String?
    public var bMetrics: Metrics?
    public var changeSets: [String] // ids, oldest first: everything changed between A and B
    public var changeSetNames: [String]
    public var status: Status
    public var message: String?
    // the edit boundaries (#31): change-set numbers (cs_N, counted up by the extension for every set of every client)
    public var aSeq: Int?            // highest number when A started rendering
    public var aSeqEnd: Int?         // ... when A was rendered (different: something changed while A rendered)
    public var bSeq: Int?            // ... when the B you hear started rendering
    public var bSeqEnd: Int?
    public var reviewed: [String]?   // frozen at B: exactly the sets heard in B (oldest first); Revert takes these back
    public var reviewedNames: [String]?
    public var unresolved: [String]? // why Revert could not return exactly to A (missing history, edits during a render)
    public var notes: [String]?      // worth knowing, not blocking (changes by several clients)
    public var later: [String]?      // sets after B: not heard, not reverted
    public var laterNames: [String]?
    // B's revision (#32): every successful render gets its own file B-r<N>.wav; a failed one keeps the previous
    public var bRevision: Int?
    public var bRenderedAt: Date?
    public var bError: String?
    public var mode: String?         // what was rendered, as previewed: "whole mix" or "only: tracks"

    public init(id: String, created: Date, projectId: String, projectName: String, from: String, to: String, tracks: [String], aFile: String) {
        self.id = id
        self.created = created
        self.projectId = projectId
        self.projectName = projectName
        self.from = from
        self.to = to
        self.tracks = tracks
        self.aFile = aFile
        changeSets = []
        changeSetNames = []
        status = .waitingForEdit
    }

    // --- exact scope (#31) ----------------------------------------------------------------------------------

    /** the frozen sets Revert takes back (an old record without boundaries: the sets it listed) */
    public var revertTargets: [String] { reviewed ?? changeSets }
    public var revertTargetNames: [String] { reviewedNames ?? changeSetNames }

    /** A was rendered: remember where the history stood before and after */
    public mutating func recordA(before: [JSON], after: [JSON]) {
        aSeq = History.highest(before)
        aSeqEnd = History.highest(after)
    }

    /** the sets since A, for the waiting states (not frozen: nothing was heard yet) */
    public func pending(_ sets: [JSON], companion: String = AccessFile.companionClient) -> History.Scope? {
        guard let a = aSeq else { return nil }
        return History.scope(sets, project: projectId, after: a, through: History.highest(sets), companion: companion)
    }

    /** freezes exactly what B contains: the sets up to the moment B started rendering; anything made while it rendered
     *  is unresolved (B may or may not contain it), anything later stays outside */
    public mutating func freeze(atStart start: [JSON], atEnd end: [JSON], heard: Bool = true, companion: String = AccessFile.companionClient) {
        bSeq = History.highest(start)
        bSeqEnd = max(History.highest(end), bSeq ?? 0)
        guard let a = aSeq else {
            reviewed = changeSets
            reviewedNames = changeSetNames
            unresolved = ["This comparison was recorded by an older version of the companion, so the exact change sets are not known. Check them in Activity before you rely on Revert."]
            notes = []
            return
        }
        let both = start + end
        let scope = History.scope(both, project: projectId, after: a, through: bSeq!, companion: companion)
        reviewed = scope.included.map(\.id)
        reviewedNames = scope.included.map(\.name)
        changeSets = reviewed!
        changeSetNames = reviewedNames!
        var why: [String] = []
        if !scope.missing.isEmpty {
            why.append("The history no longer lists \(scope.missing.count) change set(s) made since A (\(scope.missing.prefix(5).map { "cs_\($0)" }.joined(separator: ", "))): the extension keeps the last 100. Revert cannot take them back; check Activity.")
        }
        if let ae = aSeqEnd, ae > a {
            let during = History.scope(both, project: projectId, after: a, through: ae, companion: companion).included
            if !during.isEmpty {
                why.append("\(during.map(\.name).joined(separator: ", ")) was made while A was rendering: A may already contain it, so Revert may go back further than A.")
            }
        }
        if bSeqEnd! > bSeq! {
            let during = History.scope(both, project: projectId, after: bSeq!, through: bSeqEnd!, companion: companion).included
            if !during.isEmpty {
                why.append("\(during.map(\.name).joined(separator: ", ")) was made while B was rendering: B may or may not contain it. Render B again to include it; Revert leaves it alone.")
            }
        }
        unresolved = why
        notes = scope.clients.count > 1 ? ["B contains changes by several clients: \(scope.clients.joined(separator: ", "))."] : []
        if !heard { notes!.append("B was not rendered: these are the changes since A, not heard.") }
        later = []
        laterNames = []
    }

    /** the sets made after B (heard nowhere): shown apart, never reverted with B. Returns whether that changed. */
    public mutating func updateLater(_ sets: [JSON], companion: String = AccessFile.companionClient) -> Bool {
        guard let b = bSeqEnd ?? bSeq else { return false }
        let l = History.scope(sets, project: projectId, after: b, through: History.highest(sets), companion: companion).included
        // what the window of the poll no longer shows stays listed
        var ids = later ?? [], names = laterNames ?? []
        for r in l where !ids.contains(r.id) { ids.append(r.id); names.append(r.name) }
        guard ids != (later ?? []) else { return false }
        later = ids
        laterNames = names
        return true
    }

    /** what a revert of the frozen sets means; never "back to A" unless every required set was taken back */
    public func revertOutcome(complete: Bool, applied: [String]) -> (Status, String) {
        let all = complete && Set(applied) == Set(revertTargets) && (unresolved ?? ["?"]).isEmpty
        let keep = (laterNames ?? []).isEmpty ? "" : " Later changes stay: \((laterNames ?? []).joined(separator: ", "))."
        if all { return (.reverted, "Reverted: the project is back where A was rendered." + keep) }
        var why = unresolved ?? []
        if !complete { why.insert("some changes were skipped or refused (see the lines below)", at: 0) }
        return (.partlyReverted, "Partly reverted: the project is not exactly as it was at A – " + why.joined(separator: " ") + keep)
    }

    /** the change sets made after A in A's project, by anyone but the companion, oldest first (by time; kept for old
     *  records, the boundaries above replace it) */
    public static func changesSince(_ sets: [JSON], project: String, aTime: Date, companion: String = AccessFile.companionClient) -> [(id: String, name: String)] {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"
        // the extension prints whole seconds: a set in the same second as A counts (A is rendered before the edit)
        let floor = Date(timeIntervalSince1970: aTime.timeIntervalSince1970.rounded(.down))
        return sets.compactMap { s -> (Date, String, String)? in
            guard let id = s["change_set"] as? String, let started = (s["started"] as? String).flatMap(f.date(from:)),
                  started >= floor, (s["project"] as? String ?? project) == project,
                  !((s["client"] as? String ?? "").lowercased().hasPrefix(companion)),
                  !["reverted"].contains(s["status"] as? String ?? "") else { return nil }
            return (started, id, s["name"] as? String ?? id)
        }
        .sorted { ($0.0, Int($0.1.dropFirst(3)) ?? 0) < ($1.0, Int($1.1.dropFirst(3)) ?? 0) }
        .map { ($0.1, $0.2) }
    }
}

/** The change history as list_changes returns it: ids are cs_<N>, numbered by the extension in order for every set
 *  of every client and project, so "between A and B" is a range of numbers, not of (whole-second) times (#31). */
public enum History {
    public struct Ref: Equatable {
        public var id: String
        public var seq: Int
        public var name: String
        public var client: String
        public var project: String
        public var status: String
    }

    public struct Scope: Equatable {
        public var included: [Ref] // oldest first
        public var missing: [Int]  // numbers in the range the history does not list any more
        public var clients: [String]
    }

    public static func seq(_ id: String) -> Int? { id.hasPrefix("cs_") ? Int(id.dropFirst(3)) : nil }

    public static func refs(_ sets: [JSON]) -> [Ref] {
        var seen = Set<Int>()
        return sets.compactMap { s -> Ref? in
            guard let id = s["change_set"] as? String, let n = seq(id), seen.insert(n).inserted else { return nil }
            return Ref(id: id, seq: n, name: s["name"] as? String ?? id, client: s["client"] as? String ?? "",
                       project: s["project"] as? String ?? "", status: s["status"] as? String ?? "")
        }.sorted { $0.seq < $1.seq }
    }

    /** the highest set number listed (0: none yet) */
    public static func highest(_ sets: [JSON]) -> Int { refs(sets).last?.seq ?? 0 }

    /** sets with after < number <= through in this project, not the companion's own, not reverted */
    public static func scope(_ sets: [JSON], project: String, after: Int, through: Int, companion: String = AccessFile.companionClient) -> Scope {
        guard through > after else { return Scope(included: [], missing: [], clients: []) }
        let byNumber = Dictionary(refs(sets).map { ($0.seq, $0) }, uniquingKeysWith: { a, _ in a })
        var inc: [Ref] = [], missing: [Int] = []
        for n in (after + 1) ... through {
            guard let r = byNumber[n] else { missing.append(n); continue }
            if !r.project.isEmpty && r.project != project { continue }
            if r.client.lowercased().hasPrefix(companion) { continue }
            if r.status == "reverted" { continue }
            inc.append(r)
        }
        var clients: [String] = []
        for r in inc where !clients.contains(r.client) { clients.append(r.client) }
        return Scope(included: inc, missing: missing, clients: clients)
    }
}

/** comparisons live in ~/Library/Application Support/cubase-mcp/comparisons/<id>/ (renders copied out of the
 *  rolling render cache, so they are not removed while compared; record.json survives a restart) */
public struct ComparisonStore {
    public let root: URL

    public init(root: URL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/cubase-mcp/comparisons")) {
        self.root = root
    }

    public func folder(_ id: String) -> URL { root.appendingPathComponent(id, isDirectory: true) }

    public func save(_ c: Comparison) throws {
        try FileManager.default.createDirectory(at: folder(c.id), withIntermediateDirectories: true)
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .deferredToDate // exact: ISO 8601 drops fractions, 1970-based loses bits
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(c).write(to: folder(c.id).appendingPathComponent("record.json"), options: .atomic)
    }

    public func all() -> [Comparison] {
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .deferredToDate
        let dirs = (try? FileManager.default.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)) ?? []
        return dirs.compactMap { try? dec.decode(Comparison.self, from: Data(contentsOf: $0.appendingPathComponent("record.json"))) }
            .sorted { $0.created > $1.created }
    }

    /** copies a render into the comparison's folder (the render cache keeps only the newest 50) */
    public func keep(render: String, as name: String, in id: String) throws -> String {
        let dest = folder(id).appendingPathComponent(name + "." + (render as NSString).pathExtension)
        try FileManager.default.createDirectory(at: folder(id), withIntermediateDirectories: true)
        if FileManager.default.fileExists(atPath: dest.path) { try FileManager.default.removeItem(at: dest) }
        try FileManager.default.copyItem(at: URL(fileURLWithPath: render), to: dest)
        return dest.path
    }

    /** a new B (#32): copied to its own file B-r<N>.wav, decoded and analyzed; only when all worked do file, analysis and
     *  revision change together. A failure removes the new copy and leaves the comparison (and the B you hear) as it was. */
    public func publishB(_ c: inout Comparison, render: String, at date: Date = Date(), decode: (String) throws -> Void = { _ in },
                         analyze: (String) async throws -> Metrics) async throws {
        let rev = (c.bRevision ?? 0) + 1
        let file = try keep(render: render, as: "B-r\(rev)", in: c.id)
        let metrics: Metrics
        // the player must be able to decode it too, before it replaces the B that plays (#32)
        do { try decode(file); metrics = try await analyze(file) } catch {
            try? FileManager.default.removeItem(atPath: file)
            throw error
        }
        let old = c.bFile
        c.bFile = file
        c.bMetrics = metrics
        c.bRevision = rev
        c.bRenderedAt = date
        c.bError = nil
        // the revision before the one replaced is no longer needed (the one replaced may still be playing)
        if rev > 2 {
            let older = folder(c.id).appendingPathComponent("B-r\(rev - 2).wav").path
            if older != old { try? FileManager.default.removeItem(atPath: older) }
        }
    }

    /** removes one comparison's own folder (its copies and record), to the Trash */
    public func remove(_ id: String) throws {
        var trashed: NSURL?
        try FileManager.default.trashItem(at: folder(id), resultingItemURL: &trashed)
    }
}

//------------------------------------------------------------------------
/** What will be rendered as A (#39): a range from the locators, the selection or a cycle marker, or typed; never a
 *  silent default. Built from project_summary and get_selection. */
public struct RangeChoice: Identifiable, Equatable {
    public enum Kind: String { case locators, selection, marker, custom }
    public var kind: Kind
    public var label: String
    public var from: String
    public var to: String
    public var id: String { "\(kind.rawValue):\(label):\(from)-\(to)" }

    public init(kind: Kind, label: String, from: String, to: String) {
        self.kind = kind
        self.label = label
        self.from = from
        self.to = to
    }
}

/** a reason, as an Error for Result */
public struct Why: Error, CustomStringConvertible, Equatable {
    public var text: String
    public init(_ text: String) { self.text = text }
    public var description: String { text }
}

public enum RangeOptions {
    static func items(_ j: Any?) -> [JSON] {
        if let a = j as? [JSON] { return a }
        return ((j as? JSON)?["items"] as? [JSON]) ?? []
    }

    static func bar(_ pos: String) -> Int? { Int(pos.split(separator: ".").first ?? "") }

    /** cycle markers of a summary (name, pos, end) */
    public static func markers(_ summary: JSON) -> [JSON] {
        let sec = summary["sections"] as? JSON ?? [:]
        guard sec["known"] as? Bool == true else { return [] }
        return items(sec["list"]).filter { $0["pos"] is String && $0["end"] is String }
    }

    /** the demo song's project: its tracks and a cycle marker named Chorus */
    public static func isDemo(_ summary: JSON) -> Bool {
        let names = items((summary["tracks"] as? JSON)?["list"]).compactMap { $0["name"] as? String }
        return names.contains { $0.hasPrefix(DemoSong.prefix) } && markers(summary).contains { ($0["name"] as? String) == "Chorus" }
    }

    /** the choices offered: locators (if they span something), the selected parts, each cycle marker */
    public static func choices(summary: JSON, selection: JSON?) -> [RangeChoice] {
        var out: [RangeChoice] = []
        if let l = summary["locators"] as? JSON, let a = l["left"] as? String, let b = l["right"] as? String, a != b {
            out.append(RangeChoice(kind: .locators, label: "Locators \(a) – \(b)", from: a, to: b))
        }
        let parts = items(selection?["parts"]).compactMap { p -> (String, String)? in
            guard let a = p["start"] as? String, let b = p["end"] as? String else { return nil }
            return (a, b)
        }
        if !parts.isEmpty {
            let a = parts.map(\.0).min { comparePos($0, $1) }!, b = parts.map(\.1).max { comparePos($0, $1) }!
            out.append(RangeChoice(kind: .selection, label: "Selected parts (\(parts.count)) \(a) – \(b)", from: a, to: b))
        }
        for m in markers(summary) {
            let name = m["name"] as? String ?? "?"
            out.append(RangeChoice(kind: .marker, label: "\(name) (\(m["pos"]!) – \(m["end"]!))", from: m["pos"] as! String, to: m["end"] as! String))
        }
        return out
    }

    /** "bar.beat.sixteenth.tick" in order */
    public static func comparePos(_ a: String, _ b: String) -> Bool {
        let x = a.split(separator: ".").map { Int($0) ?? 0 }, y = b.split(separator: ".").map { Int($0) ?? 0 }
        for i in 0 ..< max(x.count, y.count) {
            let p = i < x.count ? x[i] : (i == 0 ? 0 : 1), q = i < y.count ? y[i] : (i == 0 ? 0 : 1)
            if p != q { return p < q }
        }
        return false
    }

    /** a typed position as the extension understands it, resolved where the companion can: bars ("9" = 9.1.1.0),
     *  positions, marker:Name and marker:Name@end from the summary's cycle markers */
    public static func resolve(_ typed: String, summary: JSON) -> Result<String, Why> {
        let t = typed.trimmingCharacters(in: .whitespaces)
        if t.isEmpty { return .failure(Why("empty")) }
        if let n = Int(t), n >= 1 { return .success("\(n).1.1.0") }
        if t.range(of: #"^\d+(\.\d+){1,3}$"#, options: .regularExpression) != nil {
            var p = t.split(separator: ".").map(String.init)
            while p.count < 4 { p.append(p.count == 3 ? "0" : "1") }
            return .success(p.joined(separator: "."))
        }
        if t.lowercased().hasPrefix("marker:") {
            var name = String(t.dropFirst(7)), atEnd = false
            if name.lowercased().hasSuffix("@end") { name = String(name.dropLast(4)); atEnd = true }
            let found = markers(summary).filter { ($0["name"] as? String)?.caseInsensitiveCompare(name) == .orderedSame }
            if found.isEmpty {
                let have = markers(summary).compactMap { $0["name"] as? String }
                return .failure(Why("there is no cycle marker '\(name)'" + (have.isEmpty ? " (the project has none)" : " (there are: \(have.joined(separator: ", ")))")))
            }
            if found.count > 1 { return .failure(Why("there are \(found.count) cycle markers named '\(name)': choose one from the list")) }
            return .success((found[0][atEnd ? "end" : "pos"] as? String)!)
        }
        return .failure(Why("'\(t)' is not a bar, a position (9.1.1.0) or marker:Name"))
    }
}

/** everything shown before A is rendered, and what is then passed to export_mix */
public struct RenderPreview: Equatable {
    public var project: String
    public var from: String?
    public var to: String?
    public var tracks: [String]
    public var mode: String
    public var problems: [String]
    public var ok: Bool { problems.isEmpty && from != nil && to != nil }

    public init(project: String, from: String?, to: String?, tracks: [String], mode: String, problems: [String]) {
        self.project = project
        self.from = from
        self.to = to
        self.tracks = tracks
        self.mode = mode
        self.problems = problems
    }

    public var line: String {
        guard let f = from, let t = to else { return "\(project): no valid range" }
        return "\(project): \(mode), bars \(f) – \(t)"
    }

    public static func make(project: String, choice: RangeChoice?, typedFrom: String, typedTo: String, tracks: [String], summary: JSON) -> RenderPreview {
        var problems: [String] = []
        var from: String?, to: String?
        if let c = choice, c.kind != .custom {
            from = c.from
            to = c.to
        } else if typedFrom.trimmingCharacters(in: .whitespaces).isEmpty && typedTo.trimmingCharacters(in: .whitespaces).isEmpty {
            let loc = summary["locators"] as? JSON
            if let l = loc, let a = l["left"] as? String, a == l["right"] as? String, RangeOptions.markers(summary).isEmpty {
                // locators that span nothing are not offered: say why, not "set the locators" (#39)
                problems.append("Both locators are at \(a), so they span nothing: move the right locator in Cubase, select parts, or type From and To.")
            } else {
                problems.append(RangeOptions.markers(summary).isEmpty && loc == nil
                    ? "No range is available: set the locators or cycle markers in Cubase, select parts, or type From and To."
                    : "Choose a range or type From and To.")
            }
        } else {
            switch RangeOptions.resolve(typedFrom, summary: summary) {
            case let .success(p): from = p
            case let .failure(w): problems.append("From: \(w.text)")
            }
            var typedEnd = typedTo
            if typedEnd.trimmingCharacters(in: .whitespaces).isEmpty, typedFrom.lowercased().hasPrefix("marker:") { typedEnd = typedFrom + "@end" }
            switch RangeOptions.resolve(typedEnd, summary: summary) {
            case let .success(p): to = p
            case let .failure(w): problems.append("To: \(w.text)")
            }
        }
        if let f = from, let t = to, !RangeOptions.comparePos(f, t) {
            problems.append("The range ends (\(t)) before it starts (\(f)).")
        }
        let known = RangeOptions.items((summary["tracks"] as? JSON)?["list"]).compactMap { $0["name"] as? String }
        let unknown = tracks.filter { t in !known.contains { $0.caseInsensitiveCompare(t) == .orderedSame } }
        if !unknown.isEmpty && !known.isEmpty {
            problems.append("Not among the tracks with content: \(unknown.joined(separator: ", ")).")
        }
        let mode = tracks.isEmpty ? "whole mix" : "only \(tracks.joined(separator: ", "))"
        return RenderPreview(project: project, from: from, to: to, tracks: tracks, mode: mode, problems: problems)
    }
}

public extension Metrics {
    /** nothing measurable: silence, or an instrument that has not loaded yet (#40) */
    var silent: Bool { lufs == nil }
}
