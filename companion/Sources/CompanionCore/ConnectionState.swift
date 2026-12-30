// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// What the menu bar shows: one of five states, derived from what could be observed. Pure, so every state can be
// tested without Cubase.
import Foundation

public enum ConnectionState: Equatable {
    case cubaseClosed
    case extensionInactive // Cubase runs, nothing listens: the extension is not activated (or still loading)
    case connectionFailed(String)
    case noProject
    case ready

    public var title: String {
        switch self {
        case .cubaseClosed: return "Cubase is not running"
        case .extensionInactive: return "Extension not active"
        case .connectionFailed: return "Connection problem"
        case .noProject: return "No project open"
        case .ready: return "Ready"
        }
    }

    /** what to do, in one sentence */
    public var advice: String {
        switch self {
        case .cubaseClosed: return "Start Cubase. Assistants can connect as soon as a project is open."
        case .extensionInactive:
            return "Cubase is running but the extension does not answer. If Cubase is still starting, wait a moment; otherwise activate MCP for Cubase (Setup shows how)."
        case let .connectionFailed(why): return "The extension answered with an error: \(why). Try Reconnect; if it stays, quit and restart Cubase."
        case .noProject: return "Open or create a project in Cubase."
        case .ready: return "Assistants can read and edit the open project."
        }
    }

    /** SF Symbol; the state is always written out next to it, never shown by color alone */
    public var symbol: String {
        switch self {
        case .cubaseClosed: return "moon.zzz"
        case .extensionInactive: return "puzzlepiece.extension"
        case .connectionFailed: return "exclamationmark.triangle"
        case .noProject: return "doc.badge.plus"
        case .ready: return "checkmark.circle"
        }
    }

    public var isReady: Bool { self == .ready }

    /** the advice with what assistants may actually do (#38): Cubase being ready does not mean they may edit */
    public func advice(access: EffectiveAccess?) -> String {
        guard self == .ready, let access else { return advice }
        return access.readySentence
    }
}

/** What a new assistant may do, from access.json as the extension reads it (#38). Kept apart from whether Cubase
 *  answers and from whether an assistant was seen. */
public struct EffectiveAccess: Equatable {
    public var mode: AccessMode   // paused wins
    public var perClient: Int     // assistants with their own setting
    public var error: String?
    public var client: String?    // the assistant the mode is for (the one seen last), nil: a new one (the default)

    /** 'client': the assistant that last used MCP for Cubase; its own setting in access.json is what applies to it, not
     *  the default (#38) */
    public init(file: AccessFile?, error: String? = nil, client: String? = nil) {
        self.error = error
        self.client = client
        if error != nil { mode = .observe } // a broken file: the extension lets clients only read until it is fixed
        else if let f = file { mode = client.map { f.mode(for: $0) } ?? (f.paused ? .paused : f.defaultMode) }
        else { mode = .full } // no file: the extension's default
        perClient = (file?.clients ?? []).filter { $0.name != AccessFile.companionClient }.count
    }

    public var canRead: Bool { mode != .paused }
    public var canEdit: Bool { mode == .assist || mode == .full }

    public var summary: String {
        let base: String
        switch mode {
        case .paused: base = "Paused: no assistant can read or change anything"
        case .observe: base = "Observe: assistants can read and listen, not change"
        case .assist: base = "Assist: changes that can be taken back"
        case .full: base = "Full control"
        }
        return (client.map { "\($0): " } ?? "") + base + (perClient > 0 && client == nil ? " (\(perClient) assistant(s) with their own setting)" : "") +
            (error != nil ? " – access.json cannot be read" : "")
    }

    var readySentence: String {
        let who = client ?? "Assistants"
        let one = client != nil
        switch mode {
        case .paused: return one ? "\(who) is paused: it can neither read nor change the project (Access)."
                                 : "MCP for Cubase is paused: assistants can neither read nor change the project until you resume it (Access)."
        case .observe: return "\(who) can read and listen to the open project; changes are off (Observe, see Access)."
        case .assist: return "\(who) can read the open project and make changes that can be taken back (Assist)."
        case .full: return "\(who) can read and edit the open project."
        }
    }
}

/** Whether an assistant other than the companion has used MCP for Cubase successfully (#38), without a write: the extension
 *  counts calls and failures per tool (diagnostics, allowed even when paused); the companion counts its own. What is
 *  left is another client's. The estimate never counts a call that is not there (the companion's calls in flight are
 *  counted before the extension counts them). The stdio test of the companion only calls cubase_status, which is
 *  not counted, like diagnostics. */
public struct AssistantActivity: Equatable {
    public static let notCounted: Set<String> = ["cubase_status", "diagnostics"]

    private var baseServer: [String: (calls: Int, failed: Int)] = [:]
    private var baseOwn: [String: (calls: Int, failed: Int)] = [:]
    private var counted: [String: Int] = [:]
    private var baselined = false
    public private(set) var successes = 0          // successful calls by other clients since the companion started
    public private(set) var lastSuccess: Date?
    public private(set) var lastTool: String?
    public private(set) var lastWasRead = false
    public private(set) var lastProject: String?   // the project open when it was seen
    public private(set) var lastClient: String?    // only known when the extension names it (cubase_status "clients") or from a change set

    public init() {}

    public static func == (a: AssistantActivity, b: AssistantActivity) -> Bool {
        a.successes == b.successes && a.lastSuccess == b.lastSuccess && a.lastTool == b.lastTool && a.lastProject == b.lastProject && a.lastClient == b.lastClient
    }

    public var verified: Bool { lastSuccess != nil }

    static func usage(_ diagnostics: JSON) -> [String: (calls: Int, failed: Int)]? {
        guard let u = diagnostics["tool_usage"] as? JSON else { return nil }
        var out: [String: (calls: Int, failed: Int)] = [:]
        for (k, v) in u {
            guard let o = v as? JSON else { continue }
            out[k] = ((o["calls"] as? Int) ?? 0, (o["failed"] as? Int) ?? 0)
        }
        return out
    }

    /** one look at diagnostics' tool_usage and the companion's own counts. readOnly: the tools the extension marks read-only. */
    public mutating func ingest(diagnostics: JSON, own: (calls: [String: Int], failed: [String: Int]), readOnly: Set<String>, project: String?, now: Date = Date()) {
        guard let server = Self.usage(diagnostics) else { return }
        // the extension's counters start at zero with Cubase: fewer calls than before = a new Cubase session
        let restarted = server.contains { k, v in v.calls < (baseServer[k]?.calls ?? 0) }
        if !baselined || restarted {
            baselined = true
            baseServer = server
            baseOwn = Dictionary(uniqueKeysWithValues: Set(own.calls.keys).union(own.failed.keys).map { ($0, (own.calls[$0] ?? 0, own.failed[$0] ?? 0)) })
            counted = [:]
            return
        }
        for (tool, s) in server where !Self.notCounted.contains(tool) {
            let b = baseServer[tool] ?? (0, 0), ob = baseOwn[tool] ?? (0, 0)
            let calls = (s.calls - b.calls) - ((own.calls[tool] ?? 0) - ob.calls)
            let failed = max(0, (s.failed - b.failed) - ((own.failed[tool] ?? 0) - ob.failed))
            let ok = calls - failed
            let new = ok - (counted[tool] ?? 0)
            if new > 0 {
                counted[tool] = ok
                successes += new
                lastSuccess = now
                lastTool = tool
                lastWasRead = readOnly.contains(tool)
                lastProject = project
                lastClient = nil
            }
        }
    }

    /** a client name the extension reports, if it does: cubase_status "clients": [{name, last_success, last_tool}] */
    public mutating func ingest(status: JSON, companion: String = AccessFile.companionClient, project: String?, now: Date = Date()) {
        guard let clients = status["clients"] as? [JSON] else { return }
        let f = ISO8601DateFormatter()
        f.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        let g = ISO8601DateFormatter()
        let seen = clients.compactMap { c -> (String, Date, String?)? in
            guard let n = c["name"] as? String, !n.lowercased().hasPrefix(companion),
                  let t = (c["last_success"] as? String).flatMap({ f.date(from: $0) ?? g.date(from: $0) }) else { return nil }
            return (n, t, c["last_tool"] as? String)
        }.max { $0.1 < $1.1 }
        guard let (name, time, tool) = seen else { return }
        // the same call may have been seen in diagnostics a moment earlier: then it gets its name
        if let last = lastSuccess, time < last.addingTimeInterval(-10) { return }
        lastClient = name
        if lastSuccess == nil || time > lastSuccess! { lastSuccess = time; lastProject = project }
        if let tool { lastTool = tool }
        successes = max(successes, 1)
    }

    /** a one-line description for Setup and Overview */
    public func describe(currentProject: String?, now: Date = Date()) -> String {
        guard let t = lastSuccess else { return "No assistant has answered yet." }
        let ago = max(0, Int(now.timeIntervalSince(t)))
        let when = ago < 60 ? "\(ago) s ago" : (ago < 3600 ? "\(ago / 60) min ago" : "\(ago / 3600) h ago")
        let who = lastClient ?? "An assistant"
        var s = "\(who) last used \(lastTool ?? "a tool") successfully \(when)"
        if let p = lastProject, let c = currentProject, !c.isEmpty, p != c { s += ", in another project than the one open now" }
        return s + "."
    }
}

public struct Observation {
    public var cubaseRunning: Bool
    public var status: JSON?    // cubase_status, if it answered
    public var error: MCPError? // why not

    public init(cubaseRunning: Bool, status: JSON? = nil, error: MCPError? = nil) {
        self.cubaseRunning = cubaseRunning
        self.status = status
        self.error = error
    }
}

public func deriveState(_ o: Observation) -> ConnectionState {
    if let status = o.status {
        let cubase = status["cubase"] as? JSON ?? [:]
        if cubase["running_in_cubase"] as? Bool != true {
            return .connectionFailed("the server on this port is not running inside Cubase (a test host?)")
        }
        let project = status["project"] as? JSON
        if let err = project?["error"] as? String { return .connectionFailed(err) }
        if project?["open"] as? Bool == false { return .noProject }
        return .ready
    }
    switch o.error {
    case .notReachable?: return o.cubaseRunning ? .extensionInactive : .cubaseClosed
    case let e?: return o.cubaseRunning ? .connectionFailed(e.description) : .cubaseClosed
    case nil: return o.cubaseRunning ? .extensionInactive : .cubaseClosed
    }
}

/** Cubase's bundle identifiers start with this ("com.steinberg.cubase16", ...) */
public func isCubaseBundle(_ id: String?) -> Bool {
    guard let id = id?.lowercased() else { return false }
    return id.hasPrefix("com.steinberg.cubase")
}
